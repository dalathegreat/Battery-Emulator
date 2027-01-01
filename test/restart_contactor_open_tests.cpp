#include <gtest/gtest.h>

#include <Arduino.h>  // Emul: set_millis64(), get_pin_writes(), get_duty_writes(), delay_hook, restart_hook
#include <initializer_list>

#include "../Software/src/communication/contactorcontrol/comm_contactorcontrol.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/devboard/hal/hal.h"
#include "../Software/src/devboard/safety/safety.h"
#include "../Software/src/devboard/utils/events.h"
#include "../Software/src/devboard/utils/ota_confirm_gate.h"

// A requested restart used to leave the contactors closed for the reset to release. The ESP32's CPU reset
// does not do that, so there they stayed closed until init_contactors() ran in the next boot. Now they are
// opened first, once the pause has stopped the current or has timed out.

// Mirrors the file-scope contactor FSM in comm_contactorcontrol.cpp. Must match the definition there.
enum State { DISCONNECTED, START_PRECHARGE, PRECHARGE, POSITIVE, PRECHARGE_OFF, COMPLETED, SHUTDOWN_REQUESTED };
extern State contactorStatus;

class RestartContactorOpenTest : public ::testing::Test {
 protected:
  static constexpr uint64_t kRequestMs = 100000;
  static constexpr unsigned long kDropOutMs = 200;

  void SetUp() override {
    set_millis64(kRequestMs);
    contactor_control_enabled = true;
    contactor_control_enabled_double_battery = false;
    contactor_control_enabled_triple_battery = false;
    contactor_control_inverted_logic = false;
    pwm_contactor_control = false;
    periodic_bms_reset = false;  // Either of these has init_contactors() drive the BMS power
    remote_bms_reset = false;

    contactorStatus = COMPLETED;
    clear_duty_writes();
    clear_pin_writes();
    digitalWrite(esp32hal->NEGATIVE_CONTACTOR_PIN(), HIGH);
    digitalWrite(esp32hal->POSITIVE_CONTACTOR_PIN(), HIGH);

    restarts = 0;
    open_ms = 0;
    open_ms_at_restart = 0;
    delay_hook = [](unsigned long ms) {
      if (main_contactors_open()) {
        open_ms += ms;
      }
    };
    restart_hook = [] {
      restarts++;
      open_ms_at_restart = open_ms;
    };
  }

  void TearDown() override {
    delay_hook = nullptr;
    restart_hook = nullptr;
    contactor_control_enabled = false;
    contactor_control_enabled_double_battery = false;
    contactor_control_inverted_logic = false;
    pwm_contactor_control = false;
    contactorStatus = DISCONNECTED;
    init_contactors();  // Forgets what a restart left for the next boot
    setBatteryPause(false, false, EquipmentStop::UNCHANGED, false);
    ota_confirm_gate_reset();
    set_millis64(0);
  }

  static void request_restart(int16_t current_dA) {
    datalayer.battery.status.current_dA = current_dA;
    graceful_restart();
  }

  static void progress_at(uint64_t ms_after_request) {
    set_millis64(kRequestMs + ms_after_request);
    update_restart_progress();
  }

  static void boot() {
    reset_all_events();
    init_hal();
    init_contactors();
  }

  static uint8_t level(gpio_num_t pin) {
    uint8_t last = LOW;
    for (const auto& write : get_pin_writes()) {
      if (write.pin == (uint8_t)pin) {
        last = write.value;
      }
    }
    return last;
  }

  static bool main_contactors_open() {
    return level(esp32hal->NEGATIVE_CONTACTOR_PIN()) == LOW && level(esp32hal->POSITIVE_CONTACTOR_PIN()) == LOW &&
           level(esp32hal->PRECHARGE_PIN()) == LOW;
  }

  static int restarts;
  static unsigned long open_ms;  // What delay() was asked to wait while the main contactors were open
  static unsigned long open_ms_at_restart;
};

int RestartContactorOpenTest::restarts;
unsigned long RestartContactorOpenTest::open_ms;
unsigned long RestartContactorOpenTest::open_ms_at_restart;

TEST_F(RestartContactorOpenTest, OpensBeforeTheRestartOncePaused) {
  request_restart(0);
  ASSERT_EQ(emulator_pause_status, PAUSED);

  progress_at(5000);
  EXPECT_FALSE(main_contactors_open()) << "the inverter has 5 s to wind down, whatever the current reads";
  EXPECT_EQ(restarts, 0);

  progress_at(6000);
  EXPECT_EQ(restarts, 1);
  EXPECT_TRUE(main_contactors_open());
  EXPECT_GE(open_ms_at_restart, kDropOutMs) << "the contactors need time to open before the pins are let go";

  boot();
  EXPECT_EQ(get_event_pointer(EVENT_ERROR_OPEN_CONTACTOR)->occurences, 0) << "opening without current is not an event";
}

TEST_F(RestartContactorOpenTest, OpensUnderLoadOnlyAfterTheTimeoutAndReportsItAfterTheRestart) {
  request_restart(-500);  // An inverter that does not follow the pause

  progress_at(10000);
  EXPECT_FALSE(main_contactors_open());
  EXPECT_EQ(restarts, 0);

  progress_at(11000);
  EXPECT_EQ(restarts, 1);
  EXPECT_GE(open_ms_at_restart, kDropOutMs);

  boot();
  EXPECT_EQ(get_event_pointer(EVENT_ERROR_OPEN_CONTACTOR)->state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(get_event_pointer(EVENT_ERROR_OPEN_CONTACTOR)->data, 2);

  boot();
  EXPECT_EQ(get_event_pointer(EVENT_ERROR_OPEN_CONTACTOR)->occurences, 0) << "one restart is reported once";
}

TEST_F(RestartContactorOpenTest, OpensWhateverStateTheSequenceIsIn) {
  // DISCONNECTED included: the pins only follow on the pass after the one that changed the state
  for (State state : {DISCONNECTED, PRECHARGE, POSITIVE, PRECHARGE_OFF}) {
    SCOPED_TRACE(state);
    contactorStatus = state;
    digitalWrite(esp32hal->NEGATIVE_CONTACTOR_PIN(), HIGH);
    digitalWrite(esp32hal->PRECHARGE_PIN(), HIGH);

    set_millis64(kRequestMs);
    request_restart(0);
    progress_at(6000);
    EXPECT_TRUE(main_contactors_open());
  }
  EXPECT_EQ(restarts, 4);
}

TEST_F(RestartContactorOpenTest, OpensTheContactorOfBattery2) {
  contactor_control_enabled_double_battery = true;
  datalayer.system.status.battery2_allowed_contactor_closing = true;
  datalayer.system.status.contactors_battery2_engaged = true;
  digitalWrite(esp32hal->SECOND_BATTERY_CONTACTORS_PIN(), HIGH);

  request_restart(0);
  progress_at(6000);

  EXPECT_EQ(level(esp32hal->SECOND_BATTERY_CONTACTORS_PIN()), LOW);
  EXPECT_FALSE(datalayer.system.status.contactors_battery2_engaged);
}

TEST_F(RestartContactorOpenTest, ReleasesEconomizedContactors) {
  pwm_contactor_control = true;

  request_restart(0);
  progress_at(6000);

  for (gpio_num_t pin : {esp32hal->NEGATIVE_CONTACTOR_PIN(), esp32hal->POSITIVE_CONTACTOR_PIN()}) {
    SCOPED_TRACE(pin);
    bool released = false;
    for (const auto& write : get_duty_writes()) {
      if (write.pin == (uint8_t)pin) {
        released = (write.duty == 0);
      }
    }
    EXPECT_TRUE(released);
  }
}

// Without drive they are closed, so opening them would only have the reset close them without a precharge
TEST_F(RestartContactorOpenTest, LeavesNormallyClosedContactorsAlone) {
  contactor_control_inverted_logic = true;
  clear_pin_writes();

  request_restart(-500);
  progress_at(11000);

  EXPECT_EQ(restarts, 1);
  EXPECT_TRUE(get_pin_writes().empty());

  boot();
  EXPECT_EQ(get_event_pointer(EVENT_ERROR_OPEN_CONTACTOR)->occurences, 0);
}

TEST_F(RestartContactorOpenTest, DrivesNothingWithoutContactorControl) {
  contactor_control_enabled = false;
  clear_pin_writes();

  request_restart(0);
  progress_at(6000);

  EXPECT_EQ(restarts, 1);
  EXPECT_TRUE(get_pin_writes().empty());
}
