#include "comm_contactorcontrol.h"
#include "../../battery/BATTERIES.h"
#include "../../datalayer/battery_aggregate.h"
#include "../../devboard/hal/hal.h"
#include "../../devboard/hal/io_expander.h"
#include "../../devboard/hal/io_pins.h"
#include "../../devboard/hal/pin_levels.h"
#include "../../devboard/safety/safety.h"
#include "../../devboard/utils/led_handler.h"
#include "../../inverter/INVERTERS.h"
#include "../inverter_off_grid/comm_inverter_off_grid.h"
#ifndef UNIT_TEST
#include <esp_attr.h>     // RTC_NOINIT_ATTR
#include "driver/gpio.h"  // gpio_hold_en / gpio_hold_dis / gpio_deep_sleep_hold_en
#else
#define RTC_NOINIT_ATTR
#endif
#include <Arduino.h>

// TODO: Ensure valid values at run-time
// User can update all these values via Settings page
bool contactor_control_enabled = false;         //Should GPIO contactor control be performed?
bool contactor_control_inverted_logic = false;  //Should we control NC contactors? Extremely rare option
uint16_t precharge_time_ms = 100;               //Precharge time in ms. Adjust depending on capacitance in inverter
bool pwm_contactor_control = false;             //Should the contactors be economized via PWM after they are engaged?
bool contactor_control_enabled_double_battery = false;  //Should a contactor for the secondary battery be operated?
bool contactor_control_enabled_triple_battery = false;  //Should a contactor for the third battery be operated?
bool remote_bms_reset = false;                          //Is it possible to actuate BMS reset via MQTT?
bool periodic_bms_reset = false;                        //Should periodic BMS reset be performed?
uint16_t periodic_bms_reset_interval_h = 24;            //How often the periodic BMS reset runs, in hours (24 or 48)
bool periodic_bms_reset_defer_low_soc = false;          //Defer the reset while SOC is below BMS_RESET_DEFER_SOC_PPTT
bool periodic_bms_reset_skip_balancing = false;         //Skip one period if the pack is balancing

// Parameters
enum State { DISCONNECTED, START_PRECHARGE, PRECHARGE, POSITIVE, PRECHARGE_OFF, COMPLETED, SHUTDOWN_REQUESTED };
State contactorStatus = DISCONNECTED;

const uint8_t ON = 1;
const uint8_t OFF = 0;

#define MAX_ALLOWED_FAULT_TICKS 1000  //1000 = 10 seconds
#define NEGATIVE_CONTACTOR_TIME_MS \
  500  // Time after negative contactor is turned on, to start precharge (not actual precharge time!)
#define PRECHARGE_COMPLETED_TIME_MS \
  1000  // After successful precharge, resistor is turned off after this delay (and contactors are economized if PWM enabled)
#define ESTOP_OPEN_TIMEOUT_MS \
  7000  // Equipment stop: max time to wait for the pause to reach zero current before opening contactors anyway
uint16_t pwm_frequency = 20000;
uint16_t pwm_hold_duty = 250;
uint32_t bms_power_on_ms = 0;
#define PWM_ON_DUTY 1023
#define PWM_RESOLUTION 10
#define PWM_OFF_DUTY 0  //No need to have this userconfigurable
#define PWM_Positive_Channel 0
#define PWM_Negative_Channel 1
#define PWM_Battery2_Channel 2
#define PWM_Battery3_Channel 3
#define EXTRA_CONTACTOR_PULL_IN_TIME_MS \
  PRECHARGE_COMPLETED_TIME_MS  // Battery 2/3 coils are held at full duty for this long before being economized
#define BMS_POWER_COLD_START_MS \
  100  // After a cold start the BMS power comes on no earlier than this, see init_contactors()
#define CONTACTOR_DROP_OUT_MS 200  // Restart: time for the contactors to open while their pins are still driven
static uint32_t prechargeStartTime = 0;
uint32_t negativeStartTime = 0;
uint32_t prechargeCompletedTime = 0;
uint32_t timeSpentInFaultedMode = 0;
uint32_t currentTime = 0;
uint32_t lastPowerRemovalTime = 0;
static uint32_t estop_open_wait_start_ms = 0;
bool periodicResetDeferred = false;   //True while a due periodic reset is waiting for SOC to recover
bool balancingPeriodSkipped = false;  //True once balancing has cost the reset a period
uint32_t bmsPowerOnTime = 0;
const uint32_t bmsWarmupDuration = 3000;
#define BMS_RESET_DEFER_SOC_PPTT 1500  // 15.00%, below this the low-SOC guard defers the periodic reset

/* The safety layer decrements CAN_battery_still_alive once per second and latches
   EVENT_CAN_BATTERY_MISSING when it reaches zero, so the BMS may only be silent for
   CAN_STILL_ALIVE seconds. A reset that keeps the BMS powered off for longer than that
   would always trip the event, so for those durations we refresh the liveness counters
   ourselves while the reset runs. Refreshing one second before the window closes keeps
   the counter from ever reaching zero. Durations that fit inside the window are left
   alone and keep the original, unmasked behaviour. */
#define BMS_RESET_CAN_KEEPALIVE_INTERVAL_MS ((unsigned long)(CAN_STILL_ALIVE - 1) * 1000UL)
unsigned long lastCanKeepaliveTime = 0;

bool contactor_uses_pwm(int pin) {
  return pwm_contactor_control && !io_on_expander(pin);
}

void set(uint8_t pin, bool direction, uint32_t pwm_freq = 0xFFFF) {

  if (contactor_control_inverted_logic) {
    direction = !direction;  //Invert direction for NC contactors
  }

  if (contactor_uses_pwm(pin)) {
    if (pwm_freq != 0xFFFF) {
      ledcWrite(pin, pwm_freq);
      return;
    }
  }
  if (direction == 1) {
    io_write(pin, OUTPUT_LEVEL(pin, HIGH));
  } else {  // 0
    io_write(pin, OUTPUT_LEVEL(pin, LOW));
  }
}

// Sets up the output of a contactor, released
static void init_contactor_output(gpio_num_t pin, uint8_t pwm_channel) {
  if (contactor_uses_pwm(pin)) {
    ledcAttachChannel(pin, pwm_frequency, PWM_RESOLUTION, pwm_channel);
    APPLY_PWM_POLARITY(pin);
    ledcWrite(pin, PWM_OFF_DUTY);
  } else {
    io_pin_mode(pin, OUTPUT);
    set(pin, OFF);
  }
}

bool bms_power_is_active() {
  return periodic_bms_reset || remote_bms_reset || esp32hal->always_enable_bms_power();
}

// Initialization functions

const char* contactors = "Contactors";

// Kept across a restart, for init_contactors() to report. After a power cycle it holds random data, which the magic value tells apart
static RTC_NOINIT_ATTR uint32_t opened_under_load;
const uint32_t OPENED_UNDER_LOAD_MAGIC = 0x4F50454E;  // "OPEN" in ASCII :-)

bool init_contactors(bool cold_start) {
  if (opened_under_load == OPENED_UNDER_LOAD_MAGIC) {
    set_event(EVENT_ERROR_OPEN_CONTACTOR, 2);
  }
  opened_under_load = 0;

  // Init contactor pins
  if (contactor_control_enabled) {
    auto posPin = esp32hal->POSITIVE_CONTACTOR_PIN();
    auto negPin = esp32hal->NEGATIVE_CONTACTOR_PIN();
    auto precPin = esp32hal->PRECHARGE_PIN();

    if (!esp32hal->alloc_pins(contactors, posPin, negPin, precPin)) {
      DEBUG_PRINTF("GPIO controlled contactor setup failed\n");
      return false;
    }

    init_contactor_output(posPin, PWM_Positive_Channel);
    set_indicator_led(IndicatorLed::CONTACTOR_POS, false);
    init_contactor_output(negPin, PWM_Negative_Channel);
    set_indicator_led(IndicatorLed::CONTACTOR_NEG, false);
    // Precharge never has PWM regardless of setting
    io_pin_mode(precPin, OUTPUT);
    set(precPin, OFF);
    set_indicator_led(IndicatorLed::PRECHARGE, false);
  }

  if (contactor_control_enabled_double_battery) {
    auto second_contactors = esp32hal->SECOND_BATTERY_CONTACTORS_PIN();
    if (!esp32hal->alloc_pins(contactors, second_contactors)) {
      DEBUG_PRINTF("Secondary battery contactor control setup failed\n");
      return false;
    }

    init_contactor_output(second_contactors, PWM_Battery2_Channel);
  }

  if (contactor_control_enabled_triple_battery) {
    auto triple_contactors = esp32hal->TRIPLE_BATTERY_CONTACTORS_PIN();
    if (!esp32hal->alloc_pins(contactors, triple_contactors)) {
      DEBUG_PRINTF("Triple battery contactor control setup failed\n");
      return false;
    }

    init_contactor_output(triple_contactors, PWM_Battery3_Channel);
  }

  // Init BMS contactor
  if (bms_power_is_active()) {
    auto pin = esp32hal->BMS_POWER();
    if (!esp32hal->alloc_pins("BMS power", pin)) {
      DEBUG_PRINTF("BMS power setup failed\n");
      return false;
    }
    /* Where the BMS power feeds the battery's ignition input and its permanent supply comes up with the
       board, the BMS should see the supply first and the ignition after it, as a Nissan LEAF EV pack's
       starting sequence has it (BAT, then IGN). So after a cold start the BMS power waits until
       BMS_POWER_COLD_START_MS after boot. After any other reset the pin may have been held on across it
       (hold_pins_across_reset()), and it is driven on again at once.
       The unified image waits with the pin undriven: a board may be wired to power the BMS by default, and
       switching it off for the wait would cut a BMS that is already running. */
#ifdef HW_UNIFIED_S3
    const uint32_t uptime_ms = millis();
    if (cold_start && uptime_ms < BMS_POWER_COLD_START_MS) {
      delay(BMS_POWER_COLD_START_MS - uptime_ms);
    }
    io_pin_mode(pin, OUTPUT);
#else
    pinMode(pin, OUTPUT);
    if (cold_start && millis() < BMS_POWER_COLD_START_MS) {
      digitalWrite(pin, OUTPUT_LEVEL(pin, LOW));
      delay(BMS_POWER_COLD_START_MS - millis());
    }
#endif
    io_write(pin, OUTPUT_LEVEL(pin, HIGH));
    bms_power_on_ms = millis();
    set_indicator_led(IndicatorLed::BMS_POWER, true);
  }

  return true;
}

//The battery's say in it, see Battery::contactors_may_close(). No battery means nothing to wait for.
static bool battery_lets_contactors_close(Battery* pack) {
  return (pack == nullptr) || pack->contactors_may_close();
}

/* The relays as a BMS that is told about each of them is to see them (datalayer reported_*). Across a BMS
   reset that keeps the contactors closed, such a BMS stops as if they had opened, and starts over as if
   they closed again, as the Nissan LEAF's does. So from when the reset cuts the BMS power they read open,
   and once it is back they close again with the timing of a cold start: not before the ladder could start
   after one, INTERVAL_10_S from a boot BMS_POWER_COLD_START_MS before the BMS power came on, nor before
   the battery's BMS allows it, and then step by step as the ladder would close them, battery 2 and 3
   joining as it completes. The reset keeps the system paused until the ladder has, as a cold start does
   until the contactors have closed. Only for a battery that asks for it (Battery::bms_follows_relays()). */
static bool replay_pending = false;  //Contactors kept closed across a BMS reset, still to be shown closing
static bool replay_started = false;
static uint32_t replay_start_ms = 0;  //When the replayed ladder closed the negative contactor
static bool replay_battery2 = false;  //Battery 2 still to be shown joining
static bool replay_battery3 = false;

static uint32_t replayed_ladder_ms() {
  return NEGATIVE_CONTACTOR_TIME_MS + precharge_time_ms + PRECHARGE_COMPLETED_TIME_MS;
}

//The reset waits for it. Asked from the reset's own state machine, so it checks for itself that a replay
//still applies rather than relying on update_reported_relays() having run since.
static bool replaying_ladder() {
  return replay_pending && (contactorStatus == COMPLETED) && (battery != nullptr) && battery->bms_follows_relays() &&
         (!replay_started || (millis() - replay_start_ms) < replayed_ladder_ms());
}

static void update_reported_relays() {
  DATALAYER_SYSTEM_STATUS_TYPE& status = datalayer.system.status;
  const uint32_t now = millis();

  //What is driven, from where the ladder is: each state is named after the step it waits to take
  bool negative = false;
  bool precharge = false;
  bool positive = false;
  if (contactor_control_enabled) {
    negative = (contactorStatus == PRECHARGE) || (contactorStatus == POSITIVE) || (contactorStatus == PRECHARGE_OFF) ||
               (contactorStatus == COMPLETED);
    precharge = (contactorStatus == POSITIVE) || (contactorStatus == PRECHARGE_OFF);
    positive = (contactorStatus == PRECHARGE_OFF) || (contactorStatus == COMPLETED);
  }
  bool battery2_closed = status.contactors_battery2_engaged;
  bool battery3_closed = status.contactors_battery3_engaged;

  if ((contactorStatus != COMPLETED) || (battery == nullptr) || !battery->bms_follows_relays()) {
    replay_pending = false;  //Opened, or never closed: what is driven is what is seen
  } else if (status.bms_reset_status == BMS_RESET_POWERED_OFF) {
    replay_pending = true;
    replay_started = false;
    replay_battery2 = battery2_closed;
    replay_battery3 = battery3_closed;
  } else if (replay_pending && !replay_started && (now - bms_power_on_ms) >= INTERVAL_10_S - BMS_POWER_COLD_START_MS &&
             battery_lets_contactors_close(battery)) {
    replay_started = true;
    replay_start_ms = now;
  }

  if (replay_pending) {
    const uint32_t since = now - replay_start_ms;
    if (!replay_started) {
      negative = precharge = positive = false;
    } else if (since < replayed_ladder_ms()) {
      negative = true;
      precharge = (since >= NEGATIVE_CONTACTOR_TIME_MS);
      positive = (since >= NEGATIVE_CONTACTOR_TIME_MS + precharge_time_ms);
    } else {
      if (replay_battery2 && battery_lets_contactors_close(battery2)) {
        replay_battery2 = false;
      }
      if (replay_battery3 && battery_lets_contactors_close(battery3)) {
        replay_battery3 = false;
      }
      replay_pending = replay_battery2 || replay_battery3;
    }
    battery2_closed = battery2_closed && !replay_battery2;
    battery3_closed = battery3_closed && !replay_battery3;
  }

  status.reported_negative_closed = negative;
  status.reported_precharge_closed = precharge;
  status.reported_positive_closed = positive;
  status.reported_battery2_closed = battery2_closed;
  status.reported_battery3_closed = battery3_closed;
}

static void dbg_contactors(const char* state) {
  logging.print("[");
  logging.print(millis());
  logging.print(" ms] contactors control: ");
  logging.println(state);
}

// Main functions of the handle_contactors include checking if inverter allows for closing, checking battery 2, checking BMS power output, and actual contactor closing/precharge via GPIO
static void run_contactors() {
  if (inverter && inverter->controls_contactor()) {
    datalayer.system.status.inverter_allows_contactor_closing = inverter->allows_contactor_closing();
  }

  auto posPin = esp32hal->POSITIVE_CONTACTOR_PIN();
  auto negPin = esp32hal->NEGATIVE_CONTACTOR_PIN();
  auto prechargePin = esp32hal->PRECHARGE_PIN();
  auto bms_power_pin = esp32hal->BMS_POWER();

  if (bms_power_pin != GPIO_NUM_NC) {
    handle_BMSpower();  // Some batteries need to be periodically power cycled
  }

  if (contactor_control_enabled_double_battery) {
    handle_contactors_battery2();
  }

  if (contactor_control_enabled_triple_battery) {
    handle_contactors_battery3();
  }

  if (contactor_control_enabled) {
    // DC is only live to the inverter once precharge is fully complete (COMPLETED). Re-evaluated every
    // call, so any transition (open, fault-latch, precharge) is reflected within one 10 ms tick.
    datalayer.system.status.dc_bus_live = (contactorStatus == COMPLETED);

    // First check if we have any active errors, incase we do, turn off the battery
    if (datalayer.system.status.system_status == FAULT) {
      timeSpentInFaultedMode++;
    } else {
      timeSpentInFaultedMode = 0;
    }

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)  // Only the Unified firmware has GPIO expanders
    // An expander that lost power or was reset has let go of the contactors on it. They may only close
    // in their sequence, and what made it happen can do so again, so this latches like a fault does.
    for (gpio_num_t pin : {posPin, negPin, prechargePin, esp32hal->SECOND_BATTERY_CONTACTORS_PIN(),
                           esp32hal->TRIPLE_BATTERY_CONTACTORS_PIN()}) {
      if (io_take_dropped(pin) && contactorStatus != DISCONNECTED && contactorStatus != SHUTDOWN_REQUESTED) {
        dbg_contactors("OPEN (GPIO expander was reset, latched)");
        set_event_latched(EVENT_GPIO_EXPANDER_RESET, expander_of(pin));
        contactorStatus = SHUTDOWN_REQUESTED;
      }
    }
#endif  // HW_UNIFIED_S3 || UNIT_TEST

    //handle contactor control SHUTDOWN_REQUESTED. Logged on entry only: the fault counter keeps
    //counting while latched, so this condition stays true on every following pass
    if ((timeSpentInFaultedMode > MAX_ALLOWED_FAULT_TICKS) && (contactorStatus != SHUTDOWN_REQUESTED)) {
      dbg_contactors("OPEN (fault, latched)");
      contactorStatus = SHUTDOWN_REQUESTED;
    }

    if (contactorStatus == SHUTDOWN_REQUESTED) {
      set(prechargePin, OFF);
      set(negPin, OFF, PWM_OFF_DUTY);
      set(posPin, OFF, PWM_OFF_DUTY);
      set_indicator_led(IndicatorLed::PRECHARGE, false);
      set_indicator_led(IndicatorLed::CONTACTOR_NEG, false);
      set_indicator_led(IndicatorLed::CONTACTOR_POS, false);
      set_event(EVENT_ERROR_OPEN_CONTACTOR, 0);
      datalayer.system.status.contactors_engaged = 2;
      return;  // A fault scenario latches the contactor control. It is not possible to recover without a powercycle (and investigation why fault occured)
    }

    // After that, check if we are OK to start turning on the battery
    if (contactorStatus == DISCONNECTED) {
      set(prechargePin, OFF);
      set(negPin, OFF, PWM_OFF_DUTY);
      set(posPin, OFF, PWM_OFF_DUTY);
      set_indicator_led(IndicatorLed::PRECHARGE, false);
      set_indicator_led(IndicatorLed::CONTACTOR_NEG, false);
      set_indicator_led(IndicatorLed::CONTACTOR_POS, false);
      datalayer.system.status.contactors_engaged = 0;

      if (datalayer.system.status.inverter_allows_contactor_closing && !datalayer.system.info.equipment_stop_active) {
        contactorStatus = START_PRECHARGE;
      }
    }

    // In case the inverter or the equipment stop requests contactors to open, jump to Disconnected (recoverable)
    if (contactorStatus == COMPLETED) {
      if (!datalayer.system.status.inverter_allows_contactor_closing) {
        // Inverter-commanded opening stays immediate: the inverter has already
        // stopped power transfer before revoking its permission
        dbg_contactors("OPEN (inverter request)");
        contactorStatus = DISCONNECTED;
      } else if (datalayer.system.info.equipment_stop_active) {
        // Equipment stop: every e-stop entry point also issues a battery pause,
        // so hold the contactors until the pause state machine reports PAUSED
        // (current below 1.8 A) - opening under load risks arcing/welding.
        // Bounded: after ESTOP_OPEN_TIMEOUT_MS we open anyway and raise an
        // event, mirroring the BMS-reset give-up behavior.
        uint32_t now = millis();
        if (estop_open_wait_start_ms == 0) {
          estop_open_wait_start_ms = now;
        }
        bool paused = (emulator_pause_status == PAUSED);
        bool timed_out = (now - estop_open_wait_start_ms) > ESTOP_OPEN_TIMEOUT_MS;
        if (paused || timed_out) {
          if (timed_out) {
            LOG_SET_NEXT_SEVERITY(4);  // warning
            logging.printf("Contactors: Equipment stop wait timed out, opening under load\n");
            set_event(EVENT_ERROR_OPEN_CONTACTOR, 1);
          }
          estop_open_wait_start_ms = 0;
          dbg_contactors("OPEN (equipment stop)");
          contactorStatus = DISCONNECTED;
        }
      } else {
        estop_open_wait_start_ms = 0;
      }
      // Skip running the state machine below if it has already completed
      return;
    }

    currentTime = millis();

    if ((currentTime < INTERVAL_10_S) || !battery_detected) {
      // Skip running the state machine before system has started up. Conditions are 10sec post boot, and battery comms established
      // Gives the system some time to detect any faults from battery before blindly just engaging the contactors
      return;
    }

    // A contactor on a GPIO expander switches a moment after its step, and not at all while the expander does not
    // answer. The steps are timed from when all contactors are where they should be, so that none closes without
    // the one before it.
    if (!io_settled(negPin) || !io_settled(prechargePin) || !io_settled(posPin)) {
      prechargeStartTime = currentTime;
      negativeStartTime = currentTime;
      prechargeCompletedTime = currentTime;
      if (contactorStatus == START_PRECHARGE) {
        contactorStatus = DISCONNECTED;  // Nothing is closed yet, so what has to allow it is asked again
      }
      return;
    }

    // Handle actual state machine. This first turns on Negative, then Precharge, then Positive, and finally turns OFF precharge
    switch (contactorStatus) {
      case START_PRECHARGE:
        //Nothing is closed yet, so this is where the battery's BMS gets its say. Until it allows it, the
        //ladder waits where it started, so the inverter's permission and the equipment stop count as well.
        if (!battery_lets_contactors_close(battery)) {
          contactorStatus = DISCONNECTED;
          break;
        }
        set(negPin, ON, PWM_ON_DUTY);
        set_indicator_led(IndicatorLed::CONTACTOR_NEG, true);
        dbg_contactors("NEGATIVE");
        prechargeStartTime = currentTime;
        contactorStatus = PRECHARGE;
        datalayer.system.status.contactors_engaged = 3;
        break;

      case PRECHARGE:
        if (currentTime - prechargeStartTime >= NEGATIVE_CONTACTOR_TIME_MS) {
          set(prechargePin, ON);
          set_indicator_led(IndicatorLed::PRECHARGE, true);
          dbg_contactors("PRECHARGE");
          negativeStartTime = currentTime;
          contactorStatus = POSITIVE;
          datalayer.system.status.contactors_engaged = 3;
        }
        break;

      case POSITIVE:
        if (currentTime - negativeStartTime >= precharge_time_ms) {
          set(posPin, ON, PWM_ON_DUTY);
          set_indicator_led(IndicatorLed::CONTACTOR_POS, true);
          dbg_contactors("POSITIVE");
          prechargeCompletedTime = currentTime;
          contactorStatus = PRECHARGE_OFF;
          datalayer.system.status.contactors_engaged = 3;
        }
        break;

      case PRECHARGE_OFF:
        if (currentTime - prechargeCompletedTime >= PRECHARGE_COMPLETED_TIME_MS) {
          set(prechargePin, OFF);
          set(negPin, ON, pwm_hold_duty);
          set(posPin, ON, pwm_hold_duty);
          set_indicator_led(IndicatorLed::PRECHARGE, false);
          dbg_contactors("PRECHARGE_OFF");
          contactorStatus = COMPLETED;
          datalayer.system.status.contactors_engaged = 1;
        }
        break;
      default:
        break;
    }
  }
}

void handle_contactors() {
  run_contactors();
  update_reported_relays();
}

/* Battery 2 and 3 each have a single contactor and no precharge stage of their own, they simply
   close once the main ladder reaches COMPLETED. Every set() here passes an explicit duty so the
   PWM path is taken when the user enabled economizing: full duty to pull the coil in, hold duty
   once it has closed, and 0% to release it. Without PWM the duty argument is ignored and set()
   falls back to io_write exactly as before, so one call site serves both modes.
   Note that millis() is read here rather than reusing the file-scope currentTime: these handlers
   run before handle_contactors() refreshes it, and it is not refreshed at all on the COMPLETED
   pass, which is precisely when these contactors are closed.
   Both edges are logged next to the main ladder's steps, so the log shows when each extra
   battery actually joined the DC link and when it left it again, not just what the main one did.
   Joining also waits for the pack's BMS to allow it (Battery::contactors_may_close()), as the main
   ladder does before it closes anything. Once joined, that is not asked again: it is no reason to
   open under load. */
static void handle_extra_contactor(gpio_num_t pin, bool close_allowed, bool& engaged, uint32_t& pull_in_start,
                                   const char* join_log, const char* leave_log) {
  if (close_allowed) {
    if (!engaged) {  // Rising edge, start the pull-in window
      pull_in_start = millis();
      engaged = true;
      dbg_contactors(join_log);
    }
    // Economize only after the coil has had the same pull-in time the main pair gets between
    // closing and PRECHARGE_OFF. Dropping to hold duty any earlier risks the contactor not seating.
    bool economize = pwm_contactor_control && ((millis() - pull_in_start) >= EXTRA_CONTACTOR_PULL_IN_TIME_MS);
    set(pin, ON, economize ? pwm_hold_duty : PWM_ON_DUTY);
  } else {  // Closing contactors on this battery not allowed
    set(pin, OFF, PWM_OFF_DUTY);
    if (engaged) {  // Falling edge. Only once, not on every pass while it stays open
      dbg_contactors(leave_log);
    }
    engaged = false;
  }
}

void handle_contactors_battery2() {
  static uint32_t pull_in_start = 0;

  handle_extra_contactor(
      esp32hal->SECOND_BATTERY_CONTACTORS_PIN(),
      (contactorStatus == COMPLETED) && datalayer.system.status.battery2_allowed_contactor_closing &&
          (datalayer.system.status.contactors_battery2_engaged || battery_lets_contactors_close(battery2)),
      datalayer.system.status.contactors_battery2_engaged, pull_in_start, "JOIN Battery 2", "LEAVE Battery 2");
}

void handle_contactors_battery3() {
  static uint32_t pull_in_start = 0;

  handle_extra_contactor(
      esp32hal->TRIPLE_BATTERY_CONTACTORS_PIN(),
      (contactorStatus == COMPLETED) && datalayer.system.status.battery3_allowed_contactor_closing &&
          (datalayer.system.status.contactors_battery3_engaged || battery_lets_contactors_close(battery3)),
      datalayer.system.status.contactors_battery3_engaged, pull_in_start, "JOIN Battery 3", "LEAVE Battery 3");
}

void open_contactors_before_restart() {
  // Not for NC contactors: a reset that lets go of the pins would close them again, without a precharge
  if (!contactor_control_enabled || contactor_control_inverted_logic) {
    return;
  }

  if (contactorStatus == COMPLETED && emulator_pause_status != PAUSED) {
    LOG_SET_NEXT_SEVERITY(4);  // warning
    logging.printf("Contactors: Restart wait timed out, opening under load\n");
    opened_under_load = OPENED_UNDER_LOAD_MAGIC;
  }

  dbg_contactors("OPEN (restart)");
  contactorStatus = DISCONNECTED;
  set(esp32hal->PRECHARGE_PIN(), OFF);
  set(esp32hal->NEGATIVE_CONTACTOR_PIN(), OFF, PWM_OFF_DUTY);
  set(esp32hal->POSITIVE_CONTACTOR_PIN(), OFF, PWM_OFF_DUTY);

  // These two open theirs as soon as the main ones are not COMPLETED
  if (contactor_control_enabled_double_battery) {
    handle_contactors_battery2();
  }
  if (contactor_control_enabled_triple_battery) {
    handle_contactors_battery3();
  }

  delay(CONTACTOR_DROP_OUT_MS);
}

/* PERIODIC_BMS_RESET - Once every configured interval (24h or 48h) we remove power from the BMS_power pin for 30 seconds.
The user can optionally defer the reset while SOC is low, and skip a single period while balancing. On the Unified
firmware every period is skipped while the inverter reports running off grid, unless that is switched off.
REMOTE_BMS_RESET - Allows the user to remotely powercycle the BMS by sending a command to the emulator via MQTT.

This makes the BMS recalculate all SOC% and avoid memory leaks
During that time we also set the emulator state to paused in order to not try and send CAN messages towards the battery
Feature is only used if user has enabled PERIODIC_BMS_RESET */

void bms_power_off() {
  io_write(esp32hal->BMS_POWER(), OUTPUT_LEVEL(esp32hal->BMS_POWER(), LOW));
  set_indicator_led(IndicatorLed::BMS_POWER, false);
}

void bms_power_on() {
  io_write(esp32hal->BMS_POWER(), OUTPUT_LEVEL(esp32hal->BMS_POWER(), HIGH));
  bms_power_on_ms = millis();
  set_indicator_led(IndicatorLed::BMS_POWER, true);
}

// Configured period between two automatic resets. Guarded to 24h in case the stored
// value is missing or nonsensical, see load_settings().
static uint32_t bms_reset_interval_ms() {
  uint32_t hours = periodic_bms_reset_interval_h;
  if (hours == 0) {
    hours = 24;
  }
  return (uint32_t)hours * 60UL * 60UL * 1000UL;
}

/* The guards behave differently on purpose, so the decision is more than a plain yes/no. The SOC
   and balancing guards only affect the periodic reset, a remote reset requested by the user via
   MQTT is always carried out. The off grid guard holds that one back as well, see mqtt.cpp. */
enum class PeriodicResetVerdict {
  Run,         // Nothing in the way, reset now
  Defer,       // Stay due and reset as soon as the condition clears
  SkipPeriod,  // Give up this occurrence, try again one full period later
  SkipOffGrid  // As SkipPeriod, but for every occurrence that falls due while the inverter is off grid
};

/* Decides what should happen to a periodic reset whose interval has elapsed. On a non-Run
   verdict the reason is written to the out parameter for logging, and always points at a
   string literal. Note that an unknown SOC reads as 0 and therefore also defers the reset
   while the low SOC guard is enabled, which is the safe direction. */
static PeriodicResetVerdict periodic_bms_reset_verdict(const char** reason) {
  /* An inverter running off grid has the battery as its only source besides PV, and the reset
     pauses the battery, so the backed up loads would lose their power. Checked first, so that no
     other guard lets the reset through meanwhile. */
  if (inverter_off_grid_takeover()) {
    *reason = "inverter is off grid";
    return PeriodicResetVerdict::SkipOffGrid;
  }

  // Low SOC defers: there is little point recalibrating against a nearly empty pack, and we
  // want the reset to happen as soon as it is worthwhile rather than a whole period later.
  if (periodic_bms_reset_defer_low_soc) {
    if (datalayer.battery.status.real_soc < BMS_RESET_DEFER_SOC_PPTT) {
      *reason = "real SOC below 15 percent";
      return PeriodicResetVerdict::Defer;
    }
    if (datalayer.aggregate.reported_soc < BMS_RESET_DEFER_SOC_PPTT) {
      *reason = "scaled SOC below 15 percent";
      return PeriodicResetVerdict::Defer;
    }
  }

  /* Balancing costs the reset a single period. If balancing is still active when the next
     period comes around the reset goes ahead anyway, so a pack that reports balancing more
     or less permanently cannot suppress the reset indefinitely.
     Batteries that are not present report BALANCING_STATUS_UNKNOWN, so they never skip. */
  if (periodic_bms_reset_skip_balancing && !balancingPeriodSkipped) {
    if (datalayer.battery.status.balancing_status == BALANCING_STATUS_ACTIVE) {
      *reason = "balancing active on battery";
      return PeriodicResetVerdict::SkipPeriod;
    }
    if (datalayer.battery2.status.balancing_status == BALANCING_STATUS_ACTIVE) {
      *reason = "balancing active on battery 2";
      return PeriodicResetVerdict::SkipPeriod;
    }
    if (datalayer.battery3.status.balancing_status == BALANCING_STATUS_ACTIVE) {
      *reason = "balancing active on battery 3";
      return PeriodicResetVerdict::SkipPeriod;
    }
  }

  return PeriodicResetVerdict::Run;
}

/* True when the configured off time outlasts the CAN liveness window and the reset therefore
   needs the counters held up. Only the off time matters here: the surrounding pause and warmup
   phases are short and the BMS is on the bus for part of them. To test the statement in Leaf 
   "GEN4_e_Battery_control_spec_ver1.0.pdf" page 4, "IGN to be OFF for more than 6 min 30 seconds every day. "*/
static bool bms_reset_needs_can_keepalive() {
  return datalayer.battery_settings.user_set_bms_reset_duration_ms > BMS_RESET_CAN_KEEPALIVE_INTERVAL_MS;
}

/* Pretends the batteries were just heard from, and restarts the keepalive interval.
   Batteries that are not configured are skipped, since the safety layer does not look at
   their counters either. */
static void bms_reset_refresh_can_alive() {
  lastCanKeepaliveTime = currentTime;
  datalayer.battery.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  if (battery2) {
    datalayer.battery2.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  }
  if (battery3) {
    datalayer.battery3.status.CAN_battery_still_alive = CAN_STILL_ALIVE;
  }
}

// Called on every pass through the powered-off and powering-on states of a long reset.
static void bms_reset_can_keepalive_tick() {
  if (!bms_reset_needs_can_keepalive()) {
    return;
  }
  if (currentTime - lastCanKeepaliveTime < BMS_RESET_CAN_KEEPALIVE_INTERVAL_MS) {
    return;
  }
  bms_reset_refresh_can_alive();
}

void handle_BMSpower() {
  //Skip running the BMS reset state machine if equipment stop is active, as we don't want to powercycle the BMS during that time
  if (datalayer.system.info.equipment_stop_active) {
    return;
  }

  if (periodic_bms_reset || remote_bms_reset) {
    currentTime = millis();

    if (datalayer.system.status.bms_reset_status == BMS_RESET_IDLE) {
      // Idle state, no reset ongoing

      // Check if it's time to perform a periodic BMS reset
      if (periodic_bms_reset && currentTime - lastPowerRemovalTime >= bms_reset_interval_ms()) {
        const char* reason = nullptr;
        switch (periodic_bms_reset_verdict(&reason)) {
          case PeriodicResetVerdict::Defer:
            /* Leave lastPowerRemovalTime alone so the reset stays due. start_bms_reset()
               re-anchors it when the reset finally runs, which is what moves the following
               24h/48h periods to start from the deferred point. Logged once per episode,
               since this branch is evaluated on every loop while the reset is due. */
            if (!periodicResetDeferred) {
              periodicResetDeferred = true;
              logging.printf("BMS reset: Periodic reset deferred, %s.\n", reason);
            }
            break;

          case PeriodicResetVerdict::SkipPeriod:
            // Restarting the interval here is what turns this into a one period skip.
            lastPowerRemovalTime = currentTime;
            balancingPeriodSkipped = true;
            logging.printf("BMS reset: Periodic reset skipped for one period, %s.\n", reason);
            break;

          case PeriodicResetVerdict::SkipOffGrid:
            /* Unlike balancing, being off grid uses up no allowance: every occurrence that falls due
               meanwhile is given up, and the reset only runs again a full period after the last one
               skipped. That also ends a deferral, the next try is a new one. */
            lastPowerRemovalTime = currentTime;
            periodicResetDeferred = false;
            logging.printf("BMS reset: Periodic reset skipped, %s.\n", reason);
            break;

          case PeriodicResetVerdict::Run:
            if (periodicResetDeferred) {
              periodicResetDeferred = false;
              logging.printf("BMS reset: Running previously deferred periodic reset.\n");
            }
            balancingPeriodSkipped = false;  // Each reset restores the one period allowance
            start_bms_reset();
            break;
        }
      }
    } else if (datalayer.system.status.bms_reset_status == BMS_RESET_WAITING_FOR_PAUSE) {
      // We've already issued a pause, now we're waiting for that to take effect.

      // Pack 1's through pack_current_dA(): a current sensor fitted in place of its own stands in
      int16_t battery_current_dA = pack_current_dA(datalayer.battery.status);
      int16_t battery2_current_dA = datalayer.battery2.status.current_dA;  // Should be 0 if no battery2
      int16_t battery3_current_dA = datalayer.battery3.status.current_dA;  // Should be 0 if no battery3

      if (
          // No current, safe to cut power
          (battery_current_dA == 0 && battery2_current_dA == 0 && battery3_current_dA == 0)
          // or reasonably low current and 5 seconds has passed
          || (abs(battery_current_dA) < 10 && abs(battery2_current_dA) < 10 && abs(battery3_current_dA) < 10 &&
              currentTime - lastPowerRemovalTime >= 5000)) {

        bms_power_off();
        lastPowerRemovalTime = currentTime;
        datalayer.system.status.bms_reset_status = BMS_RESET_POWERED_OFF;
      } else if (currentTime - lastPowerRemovalTime >= 10000) {
        // There's still current, and we don't want to weld the contactors, so give up.

        datalayer.system.status.bms_reset_status = BMS_RESET_IDLE;
        set_event(EVENT_PERIODIC_BMS_RESET_FAILURE, 0);  // also printing a log entry
        clear_event(EVENT_PERIODIC_BMS_RESET_FAILURE);
      }
    } else if (datalayer.system.status.bms_reset_status == BMS_RESET_POWERED_OFF) {
      bms_reset_can_keepalive_tick();

      // Check if the user configured duration has passed
      if (currentTime - lastPowerRemovalTime >= datalayer.battery_settings.user_set_bms_reset_duration_ms) {
        bms_power_on();
        bmsPowerOnTime = currentTime;
        /* The last periodic refresh can have been up to a full interval ago, which would leave
           the BMS only a sliver of the window to get back on the bus. Refreshing here gives it
           the whole window from power-on, measured from the same moment for every off time. */
        if (bms_reset_needs_can_keepalive()) {
          bms_reset_refresh_can_alive();
        }
        datalayer.system.status.bms_reset_status = BMS_RESET_POWERING_ON;
      }
    } else if (datalayer.system.status.bms_reset_status == BMS_RESET_POWERING_ON) {
      bms_reset_can_keepalive_tick();

      // Wait for BMS to start up before unpausing, and for the contactors it was shown open to be shown
      // closed again, see update_reported_relays()
      if (currentTime - bmsPowerOnTime >= bmsWarmupDuration && !replaying_ladder()) {
        // Unpause the battery
        setBatteryPause(false, false, EquipmentStop::UNCHANGED, false);

        // Reset is complete

        datalayer.system.status.bms_reset_status = BMS_RESET_IDLE;
        set_event(EVENT_PERIODIC_BMS_RESET, 0);
        clear_event(EVENT_PERIODIC_BMS_RESET);
      }
    }
  }
}

void start_bms_reset() {
  if (periodic_bms_reset || remote_bms_reset) {
    if (datalayer.system.status.bms_reset_status == BMS_RESET_IDLE) {
      // Record when we started the BMS reset process
      lastPowerRemovalTime = millis();
      // Anchor the keepalive here so the first refresh lands one interval into the reset,
      // rather than immediately or after a gap left over from a previous reset.
      lastCanKeepaliveTime = lastPowerRemovalTime;

      // Issue a pause, which should stop charge/discharge whilst the reset is ongoing
      setBatteryPause(true, false, EquipmentStop::UNCHANGED, false);

      if (contactor_control_enabled) {
        // We power the contactors directly, so we can avoid closing/opening them
        // during reset.

        // Thus we can cut the BMS power now
        bms_power_off();

        // and jump straight to powered off state, no need to wait.
        datalayer.system.status.bms_reset_status = BMS_RESET_POWERED_OFF;
      } else {
        // The BMS powers the contactors, so we need to wait for the pause to
        // take effect before cutting power to it, or the contactors might drop
        // out under load and be damaged.

        datalayer.system.status.bms_reset_status = BMS_RESET_WAITING_FOR_PAUSE;
      }
    }
  }
}

// Decide whether a specific candidate pin should be latched. Only latch pins the firmware
// is actively driving to a defined level — otherwise there's nothing meaningful to preserve,
// and latching a floating/undriven pin could freeze it in an unwanted state.
static bool should_hold_pin(gpio_num_t pin) {
  if (pin == GPIO_NUM_NC) {
    return false;
  }
  if (pin == esp32hal->BMS_POWER()) {
    return bms_power_is_active();
  }
  return false;  // unknown pins are not held until explicitly supported
}

void hold_pins_across_reset() {
#ifdef HW_UNIFIED_S3
  hold_io_expander_outputs();  // Those need no latch, as an expander does not restart with the ESP32
#endif
  const auto pins = esp32hal->reset_hold_pins();
  if (pins.empty()) {
    return;
  }
#ifndef UNIT_TEST
  bool any_held = false;
  for (auto pin : pins) {
    if (should_hold_pin(pin)) {
      gpio_hold_en(pin);  // freeze the pad at its current (driven) level
      any_held = true;
    }
  }
  if (any_held) {
    gpio_deep_sleep_hold_en();  // keep the hold(s) engaged through the reset
  }
#endif
}

void release_pins_across_reset() {
#ifndef UNIT_TEST
  // Release every candidate pin unconditionally. gpio_hold_dis() is a no-op on a pin that
  // isn't held, so this also clears a stale hold left over from a previous session in which
  // the feature was enabled but is now disabled.
  for (auto pin : esp32hal->reset_hold_pins()) {
    if (pin != GPIO_NUM_NC) {
      gpio_hold_dis(pin);
    }
  }
#endif
}
