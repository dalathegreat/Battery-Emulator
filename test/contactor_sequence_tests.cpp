#include <gtest/gtest.h>

#include <Arduino.h>  // Emul: set_millis64() to control the test clock, get_pin_writes()
#include <tuple>
#include <vector>

#include "../Software/src/battery/BATTERIES.h"
#include "../Software/src/battery/TEST-FAKE-BATTERY.h"
#include "../Software/src/communication/contactorcontrol/comm_contactorcontrol.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/devboard/hal/hal.h"
#include "../Software/src/devboard/safety/safety.h"
#include "../Software/src/devboard/utils/events.h"

// Covers the contactor closing sequence in handle_contactors(): the startup
// inhibit, the timed negative -> precharge -> positive -> economize ladder, the
// permission gate, and the unrecoverable fault latch. The equipment-stop
// opening path is covered by estop_graceful_open_tests.cpp; this file starts
// where that one leaves off.
//
// Assertions are on datalayer state (contactors_engaged, dc_bus_live) rather
// than on pin writes: those two are what the webserver, MQTT and the rest of
// the firmware actually read, so they are the observable contract.

// Mirrors the file-scope FSM in comm_contactorcontrol.cpp. Must match it.
// File scope on purpose: an enum in an anonymous namespace has no linkage,
// and then extern contactorStatus cannot name the variable in that file.
enum SeqState { DISCONNECTED, START_PRECHARGE, PRECHARGE, POSITIVE, PRECHARGE_OFF, COMPLETED, SHUTDOWN_REQUESTED };

namespace {

// Values published in datalayer.system.status.contactors_engaged. Named here
// because the production code writes the numbers inline.
constexpr uint8_t kEngagedNone = 0;
constexpr uint8_t kEngagedEconomized = 1;
constexpr uint8_t kEngagedFaultLatched = 2;
constexpr uint8_t kEngagedClosing = 3;

// Timings from comm_contactorcontrol.cpp. Kept in step with it deliberately:
// if the ladder is retimed these tests must be revisited, not silently pass.
constexpr unsigned long kNegativeToPrechargeMs = 500;
constexpr unsigned long kPrechargeToEconomizeMs = 1000;
constexpr unsigned long kFaultTicksBeforeShutdown = 1000;
constexpr unsigned long kBootMs = 100000;  // Well past INTERVAL_10_S

}  // namespace

extern SeqState contactorStatus;

// A pack whose BMS has to allow its contactors to close, as a Nissan LEAF's does. Created with new: the
// global test listener deletes the battery instances before each test.
class GatedBattery : public TestFakeBattery {
 public:
  GatedBattery() = default;
  explicit GatedBattery(DATALAYER_BATTERY_TYPE* pack) : TestFakeBattery(pack, CAN_Interface::CAN_NATIVE) {}
  bool contactors_may_close() override { return may_close; }
  bool bms_follows_relays() override { return follows; }
  bool may_close = false;
  bool follows = false;
};

class ContactorSequenceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    datalayer = DataLayer();
    reset_all_events();
    init_hal();
    set_millis64(kBootMs);
    contactor_control_enabled = true;
    contactorStatus = DISCONNECTED;
    emulator_pause_status = NORMAL;
    battery_detected = true;
    datalayer.system.status.system_status = ACTIVE;
    datalayer.system.status.inverter_allows_contactor_closing = true;
    datalayer.system.info.equipment_stop_active = false;

    // handle_contactors() counts consecutive faulted ticks in a file-static
    // that nothing resets, so a test that ran the system in FAULT would leave
    // the next one closer to the shutdown latch than it expects. One pass with
    // the system healthy zeroes it; the state it advances is put back after.
    handle_contactors();
    contactorStatus = DISCONNECTED;
    reset_all_events();
  }

  void TearDown() override {
    contactor_control_enabled = false;
    contactor_control_enabled_double_battery = false;
    remote_bms_reset = false;
    contactorStatus = DISCONNECTED;
    emulator_pause_status = NORMAL;
    datalayer.system.info.equipment_stop_active = false;
    set_millis64(0);
  }

  // Advances the clock and runs one pass of the state machine.
  static void tick_at(unsigned long ms) {
    set_millis64(ms);
    handle_contactors();
  }
};

// --- The startup inhibit ---------------------------------------------------

// The ladder must not start inside the first 10 seconds after boot. That window
// exists so the battery has a chance to report a fault before anything closes.
TEST_F(ContactorSequenceTest, DoesNotCloseContactorsDuringTheStartupWindow) {
  contactorStatus = START_PRECHARGE;

  for (unsigned long t = 0; t < INTERVAL_10_S; t += 1000) {
    tick_at(t);
    ASSERT_EQ(contactorStatus, START_PRECHARGE) << "the ladder advanced at t=" << t << ", inside the startup window";
  }

  tick_at(INTERVAL_10_S + 1);
  EXPECT_EQ(contactorStatus, PRECHARGE) << "the ladder must start once the window has passed";
}

// No battery communication means nothing is known about the pack, so the ladder
// stays put however long the system has been up.
TEST_F(ContactorSequenceTest, DoesNotCloseContactorsBeforeBatteryIsDetected) {
  battery_detected = false;
  contactorStatus = START_PRECHARGE;

  for (int i = 0; i < 10; ++i) {
    tick_at(kBootMs + i * 1000);
  }

  EXPECT_EQ(contactorStatus, START_PRECHARGE);
}

// --- The permission gate ---------------------------------------------------

TEST_F(ContactorSequenceTest, StaysDisconnectedWithoutInverterPermission) {
  datalayer.system.status.inverter_allows_contactor_closing = false;

  tick_at(kBootMs);

  EXPECT_EQ(contactorStatus, DISCONNECTED);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, kEngagedNone);
}

TEST_F(ContactorSequenceTest, StaysDisconnectedWhileEquipmentStopIsActive) {
  datalayer.system.info.equipment_stop_active = true;

  tick_at(kBootMs);

  EXPECT_EQ(contactorStatus, DISCONNECTED);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, kEngagedNone);
}

// The DISCONNECTED check and the ladder's switch both run in the same pass, so
// permission being granted closes the negative contactor on that very tick -
// START_PRECHARGE is never observable from outside. Pinned because it means
// there is no tick of "permitted but nothing driven" to rely on.
TEST_F(ContactorSequenceTest, LeavesDisconnectedOncePermittedAndNoStop) {
  tick_at(kBootMs);

  EXPECT_EQ(contactorStatus, PRECHARGE);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, kEngagedClosing);
}

// The battery's BMS gets its say before anything closes: the ladder waits where it started, with nothing
// driven, for as long as it is withheld, and goes ahead on the pass it is given.
TEST_F(ContactorSequenceTest, WaitsForTheBatteryBeforeClosingAnything) {
  auto* gated = new GatedBattery();
  battery = gated;

  for (int i = 0; i < 10; ++i) {
    tick_at(kBootMs + i * 1000);
  }
  EXPECT_EQ(contactorStatus, DISCONNECTED);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, kEngagedNone);
  EXPECT_FALSE(datalayer.system.status.reported_negative_closed);

  gated->may_close = true;
  tick_at(kBootMs + 10000);
  EXPECT_EQ(contactorStatus, PRECHARGE);
  EXPECT_TRUE(datalayer.system.status.reported_negative_closed);
}

// However long the battery takes, an equipment stop raised meanwhile still counts once it allows it
TEST_F(ContactorSequenceTest, AnEquipmentStopRaisedWhileWaitingForTheBatteryStillCounts) {
  auto* gated = new GatedBattery();
  battery = gated;
  tick_at(kBootMs);
  datalayer.system.info.equipment_stop_active = true;
  tick_at(kBootMs + 1000);

  gated->may_close = true;
  tick_at(kBootMs + 2000);
  EXPECT_EQ(contactorStatus, DISCONNECTED);
  EXPECT_FALSE(datalayer.system.status.reported_negative_closed);
}

// Once something has closed the ladder runs to its end: stopping it would leave the precharge resistor
// carrying the DC link, and the battery's say is only about starting.
TEST_F(ContactorSequenceTest, RunsToTheEndOnceStarted) {
  auto* gated = new GatedBattery();
  gated->may_close = true;
  battery = gated;
  tick_at(kBootMs);
  ASSERT_EQ(contactorStatus, PRECHARGE);

  gated->may_close = false;
  tick_at(kBootMs + kNegativeToPrechargeMs);
  tick_at(kBootMs + kNegativeToPrechargeMs + precharge_time_ms);
  tick_at(kBootMs + kNegativeToPrechargeMs + precharge_time_ms + kPrechargeToEconomizeMs);
  EXPECT_EQ(contactorStatus, COMPLETED);
}

// --- The closing ladder ----------------------------------------------------

// Negative first, then precharge after a settling delay, then positive once the
// precharge timer expires, and only then is the precharge resistor removed and
// the coils economized. Each step is gated on its own timer; running them early
// would close the positive contactor before the DC link has charged.
TEST_F(ContactorSequenceTest, ClosesInOrderWithEachStepGatedOnItsTimer) {
  const unsigned long negative_closed_at = kBootMs;

  // One pass: permission granted and the negative contactor closed.
  tick_at(negative_closed_at);
  ASSERT_EQ(contactorStatus, PRECHARGE);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, kEngagedClosing);

  // Too early for precharge.
  tick_at(negative_closed_at + kNegativeToPrechargeMs - 1);
  EXPECT_EQ(contactorStatus, PRECHARGE) << "precharge engaged before the negative settling time elapsed";

  tick_at(negative_closed_at + kNegativeToPrechargeMs);
  ASSERT_EQ(contactorStatus, POSITIVE);
  const unsigned long precharge_started_at = negative_closed_at + kNegativeToPrechargeMs;

  // Too early for the positive contactor.
  tick_at(precharge_started_at + precharge_time_ms - 1);
  EXPECT_EQ(contactorStatus, POSITIVE) << "positive contactor closed before precharge finished";

  tick_at(precharge_started_at + precharge_time_ms);
  ASSERT_EQ(contactorStatus, PRECHARGE_OFF);
  const unsigned long positive_closed_at = precharge_started_at + precharge_time_ms;

  // Too early to drop the precharge resistor.
  tick_at(positive_closed_at + kPrechargeToEconomizeMs - 1);
  EXPECT_EQ(contactorStatus, PRECHARGE_OFF);

  tick_at(positive_closed_at + kPrechargeToEconomizeMs);
  EXPECT_EQ(contactorStatus, COMPLETED);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, kEngagedEconomized);
}

// What each step drives is published for the battery to follow (a Nissan LEAF tells its LBC about the
// precharge and the positive relay), and all of it goes as the contactors open.
TEST_F(ContactorSequenceTest, PublishesWhatItDrives) {
  const DATALAYER_SYSTEM_STATUS_TYPE& status = datalayer.system.status;
  auto relays = [&]() {
    return std::make_tuple(status.reported_negative_closed, status.reported_precharge_closed,
                           status.reported_positive_closed);
  };
  const unsigned long t = kBootMs;

  tick_at(t);
  EXPECT_EQ(relays(), std::make_tuple(true, false, false));
  tick_at(t + kNegativeToPrechargeMs);
  EXPECT_EQ(relays(), std::make_tuple(true, true, false));
  tick_at(t + kNegativeToPrechargeMs + precharge_time_ms);
  EXPECT_EQ(relays(), std::make_tuple(true, true, true));
  tick_at(t + kNegativeToPrechargeMs + precharge_time_ms + kPrechargeToEconomizeMs);
  ASSERT_EQ(contactorStatus, COMPLETED);
  EXPECT_EQ(relays(), std::make_tuple(true, false, true));

  datalayer.system.status.inverter_allows_contactor_closing = false;
  tick_at(t + 5000);
  tick_at(t + 5001);
  EXPECT_EQ(relays(), std::make_tuple(false, false, false));
}

// Battery 2 joins once its own BMS allows it too, and stays joined if it later stops allowing it: that is
// no reason to open under load.
TEST_F(ContactorSequenceTest, SecondBatteryJoinsOnlyOnceItsBmsAllowsIt) {
  contactor_control_enabled_double_battery = true;
  contactorStatus = COMPLETED;
  datalayer.system.status.battery2_allowed_contactor_closing = true;
  auto* gated = new GatedBattery(&datalayer.battery2);
  gated->battery_index = 2;
  battery2 = gated;

  set_millis64(kBootMs);
  handle_contactors_battery2();
  EXPECT_FALSE(datalayer.system.status.contactors_battery2_engaged);

  gated->may_close = true;
  set_millis64(kBootMs + 10);
  handle_contactors_battery2();
  EXPECT_TRUE(datalayer.system.status.contactors_battery2_engaged);

  gated->may_close = false;
  set_millis64(kBootMs + 20);
  handle_contactors_battery2();
  EXPECT_TRUE(datalayer.system.status.contactors_battery2_engaged);
}

// --- Across a BMS reset ------------------------------------------------------

// The relays as a BMS that is told about each of them sees them: the main pack's three and battery 2's
static std::tuple<bool, bool, bool, bool> reported() {
  const DATALAYER_SYSTEM_STATUS_TYPE& status = datalayer.system.status;
  return std::make_tuple(status.reported_negative_closed, status.reported_precharge_closed,
                         status.reported_positive_closed, status.reported_battery2_closed);
}

// Such a BMS starts over when a BMS reset cuts its power with the contactors kept closed, as if they had
// opened. They are shown open from then, and once the power is back closing again as after a cold start:
// not before the ladder could start after one, 10 s from a boot 100 ms before the power came on, and then
// step by step. The reset keeps the system paused until the ladder is done, and battery 2 is shown joining
// once its own BMS allows it, as after a cold start.
TEST_F(ContactorSequenceTest, ShowsTheContactorsClosingAgainAfterABmsResetAsAfterAColdStart) {
  remote_bms_reset = true;
  contactor_control_enabled_double_battery = true;
  datalayer.battery_settings.user_set_bms_reset_duration_ms = 30000;
  datalayer.system.status.battery2_allowed_contactor_closing = true;
  auto* pack = new GatedBattery();
  pack->follows = true;
  pack->may_close = true;
  battery = pack;
  auto* pack2 = new GatedBattery(&datalayer.battery2);
  pack2->battery_index = 2;
  pack2->follows = true;
  pack2->may_close = true;
  battery2 = pack2;
  contactorStatus = COMPLETED;
  tick_at(kBootMs);
  ASSERT_TRUE(datalayer.system.status.contactors_battery2_engaged);
  EXPECT_EQ(reported(), std::make_tuple(true, false, true, true));

  start_bms_reset();
  tick_at(kBootMs + 10);
  EXPECT_EQ(contactorStatus, COMPLETED);  // Kept closed
  EXPECT_TRUE(datalayer.system.status.contactors_battery2_engaged);
  EXPECT_EQ(reported(), std::make_tuple(false, false, false, false));

  const unsigned long on = kBootMs + 30000;
  tick_at(on);
  ASSERT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_POWERING_ON);
  pack2->may_close = false;
  const unsigned long ladder = on + 9900;
  tick_at(ladder - 10);
  EXPECT_EQ(reported(), std::make_tuple(false, false, false, false));
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_POWERING_ON);  // Past the 3 s warmup

  tick_at(ladder);
  EXPECT_EQ(reported(), std::make_tuple(true, false, false, false));
  tick_at(ladder + kNegativeToPrechargeMs);
  EXPECT_EQ(reported(), std::make_tuple(true, true, false, false));
  tick_at(ladder + kNegativeToPrechargeMs + precharge_time_ms);
  EXPECT_EQ(reported(), std::make_tuple(true, true, true, false));
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_POWERING_ON);

  const unsigned long done = ladder + kNegativeToPrechargeMs + precharge_time_ms + kPrechargeToEconomizeMs;
  tick_at(done);
  EXPECT_EQ(reported(), std::make_tuple(true, false, true, false));  // Battery 2 waits for its BMS
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_IDLE);

  pack2->may_close = true;
  tick_at(done + 10);
  EXPECT_EQ(reported(), std::make_tuple(true, false, true, true));
}

// The replayed ladder waits for the battery's BMS as the real one does
TEST_F(ContactorSequenceTest, ReplaysTheLadderOnlyOnceTheBatteryAllowsIt) {
  remote_bms_reset = true;
  datalayer.battery_settings.user_set_bms_reset_duration_ms = 30000;
  auto* pack = new GatedBattery();
  pack->follows = true;
  pack->may_close = true;
  battery = pack;
  contactorStatus = COMPLETED;
  tick_at(kBootMs);
  start_bms_reset();
  pack->may_close = false;
  tick_at(kBootMs + 10);
  const unsigned long on = kBootMs + 30000;
  tick_at(on);

  tick_at(on + 20000);
  EXPECT_EQ(reported(), std::make_tuple(false, false, false, false));
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_POWERING_ON);

  pack->may_close = true;
  tick_at(on + 20010);
  EXPECT_EQ(reported(), std::make_tuple(true, false, false, false));
}

// A battery whose BMS is not told about the relays sees them as driven throughout, and the reset ends
// after its warmup as it always has
TEST_F(ContactorSequenceTest, LeavesOtherBatteriesAsTheyWereAcrossABmsReset) {
  remote_bms_reset = true;
  datalayer.battery_settings.user_set_bms_reset_duration_ms = 30000;
  auto* pack = new GatedBattery();
  pack->may_close = true;
  battery = pack;
  contactorStatus = COMPLETED;
  tick_at(kBootMs);
  start_bms_reset();
  tick_at(kBootMs + 10);
  EXPECT_EQ(reported(), std::make_tuple(true, false, true, false));

  const unsigned long on = kBootMs + 30000;
  tick_at(on);
  tick_at(on + 3000);
  EXPECT_EQ(datalayer.system.status.bms_reset_status, BMS_RESET_IDLE);
  EXPECT_EQ(reported(), std::make_tuple(true, false, true, false));
}

// dc_bus_live is what tells the rest of the firmware that the DC link is
// energized. It must be false for every step of the closing ladder and true
// only once the sequence has completed.
TEST_F(ContactorSequenceTest, DcBusIsLiveOnlyWhenTheSequenceHasCompleted) {
  const unsigned long t = kBootMs;

  tick_at(t);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live) << "reported live while only the negative contactor is closed";

  tick_at(t + kNegativeToPrechargeMs);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live) << "reported live during precharge";

  tick_at(t + kNegativeToPrechargeMs + precharge_time_ms);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live) << "reported live before the sequence completed";

  tick_at(t + kNegativeToPrechargeMs + precharge_time_ms + kPrechargeToEconomizeMs);
  ASSERT_EQ(contactorStatus, COMPLETED);
  // Still false on the completing tick: the flag is computed from the status at
  // the top of the pass, before the ladder advances.
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);

  tick_at(t + kNegativeToPrechargeMs + precharge_time_ms + kPrechargeToEconomizeMs + 1);
  EXPECT_TRUE(datalayer.system.status.dc_bus_live);
}

// --- The fault latch -------------------------------------------------------

// A sustained FAULT opens the contactors and latches: recovery requires a power
// cycle, deliberately, so a fault that comes and goes cannot re-close the
// contactors behind the operator's back.
TEST_F(ContactorSequenceTest, SustainedFaultLatchesShutdownAndDoesNotRecover) {
  contactorStatus = COMPLETED;
  datalayer.system.status.system_status = FAULT;

  // The latch is a tick count, not a wall-clock time. Tick until it trips
  // rather than assuming which iteration does it, so the assertions below
  // describe the transition itself and not a position in the loop.
  unsigned long tick = kBootMs;
  for (unsigned long i = 0; i <= kFaultTicksBeforeShutdown + 1; ++i) {
    tick_at(tick++);
    if (contactorStatus == SHUTDOWN_REQUESTED) {
      break;
    }
  }

  ASSERT_EQ(contactorStatus, SHUTDOWN_REQUESTED);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, kEngagedFaultLatched);

  // dc_bus_live is computed from the status at the top of the pass, so on the
  // tick that latches the shutdown it still reads true even though the pins
  // have just been driven open. It corrects itself on the following pass.
  EXPECT_TRUE(datalayer.system.status.dc_bus_live) << "one tick of staleness is the current behaviour";
  tick_at(tick++);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);

  // Fault clears and everything is permitted again: the latch must hold.
  datalayer.system.status.system_status = ACTIVE;
  datalayer.system.status.inverter_allows_contactor_closing = true;
  for (int i = 0; i < 50; ++i) {
    tick_at(kBootMs + kFaultTicksBeforeShutdown + 100 + i);
  }

  EXPECT_EQ(contactorStatus, SHUTDOWN_REQUESTED) << "the fault latch must survive the fault clearing";
  EXPECT_EQ(datalayer.system.status.contactors_engaged, kEngagedFaultLatched);
}

// A fault shorter than the allowance must not latch: brief faults are expected
// during normal operation and latching on them would strand the system.
TEST_F(ContactorSequenceTest, BriefFaultDoesNotLatchShutdown) {
  contactorStatus = COMPLETED;
  datalayer.system.status.system_status = FAULT;

  // Each episode is most of the allowance, so together they comfortably exceed
  // it: if the recovery did not zero the counter, the second episode would
  // latch and this test would catch it.
  const unsigned long episode = kFaultTicksBeforeShutdown - 100;
  unsigned long tick = kBootMs;
  for (unsigned long i = 0; i < episode; ++i) {
    tick_at(tick++);
  }
  ASSERT_EQ(contactorStatus, COMPLETED);

  // Recovering resets the counter, so the next fault starts from zero.
  datalayer.system.status.system_status = ACTIVE;
  tick_at(tick++);

  datalayer.system.status.system_status = FAULT;
  for (unsigned long i = 0; i < episode; ++i) {
    tick_at(tick++);
  }

  EXPECT_EQ(contactorStatus, COMPLETED) << "two short faults must not add up to a latch";
}

// The latch is strictly greater-than the allowance, so exactly the allowance
// must not trip it. An off-by-one here would open the contactors a tick early.
TEST_F(ContactorSequenceTest, ExactlyTheAllowedFaultTicksDoesNotLatch) {
  contactorStatus = COMPLETED;
  datalayer.system.status.system_status = FAULT;

  for (unsigned long i = 0; i < kFaultTicksBeforeShutdown; ++i) {
    tick_at(kBootMs + i);
  }

  EXPECT_EQ(contactorStatus, COMPLETED) << "latched at the threshold instead of beyond it";
}

TEST_F(ContactorSequenceTest, ShutdownLatchRaisesTheOpenContactorEvent) {
  contactorStatus = COMPLETED;
  datalayer.system.status.system_status = FAULT;

  for (unsigned long i = 0; i <= kFaultTicksBeforeShutdown + 1 && contactorStatus != SHUTDOWN_REQUESTED; ++i) {
    tick_at(kBootMs + i);
  }
  ASSERT_EQ(contactorStatus, SHUTDOWN_REQUESTED);

  const EVENTS_STRUCT_TYPE* entry = get_event_pointer(EVENT_ERROR_OPEN_CONTACTOR);
  EXPECT_TRUE(entry->state == EVENT_STATE_ACTIVE || entry->state == EVENT_STATE_ACTIVE_LATCHED);
}

TEST_F(ContactorSequenceTest, EquipmentStopDoesNotLatchShutdown) {
  init_events();
  contactorStatus = COMPLETED;
  emulator_pause_status = PAUSED;
  datalayer.system.info.equipment_stop_active = true;
  set_event(EVENT_EQUIPMENT_STOP, 1);
  ASSERT_EQ(datalayer.system.status.system_status, FAULT);

  unsigned long tick = kBootMs;
  for (unsigned long i = 0; i <= kFaultTicksBeforeShutdown + 100; ++i) {
    tick_at(tick++);
  }
  EXPECT_EQ(contactorStatus, DISCONNECTED);

  datalayer.system.info.equipment_stop_active = false;
  clear_event(EVENT_EQUIPMENT_STOP);
  ASSERT_EQ(datalayer.system.status.system_status, ACTIVE);
  tick_at(tick++);

  EXPECT_EQ(contactorStatus, PRECHARGE);
}

TEST_F(ContactorSequenceTest, FaultOutlastingAnEquipmentStopLatchesShutdownOnRelease) {
  init_events();
  contactorStatus = COMPLETED;
  emulator_pause_status = PAUSED;
  datalayer.system.info.equipment_stop_active = true;
  set_event(EVENT_EQUIPMENT_STOP, 1);
  set_event(EVENT_BATTERY_OVERHEAT, 0, 1);

  unsigned long tick = kBootMs;
  for (unsigned long i = 0; i <= kFaultTicksBeforeShutdown + 100; ++i) {
    tick_at(tick++);
  }
  EXPECT_EQ(contactorStatus, DISCONNECTED);

  datalayer.system.info.equipment_stop_active = false;
  clear_event(EVENT_EQUIPMENT_STOP);
  ASSERT_EQ(datalayer.system.status.system_status, FAULT);
  for (int i = 0; i <= 10; ++i) {
    ASSERT_NE(contactorStatus, COMPLETED);
    tick_at(tick += 10);
  }

  EXPECT_EQ(contactorStatus, SHUTDOWN_REQUESTED);
}

TEST_F(ContactorSequenceTest, PassBetweenTheStopEventAndItsFaultClearingDoesNotLatch) {
  init_events();
  contactorStatus = COMPLETED;
  emulator_pause_status = PAUSED;
  datalayer.system.info.equipment_stop_active = true;
  set_event(EVENT_EQUIPMENT_STOP, 1);

  unsigned long tick = kBootMs;
  for (unsigned long i = 0; i <= kFaultTicksBeforeShutdown + 100; ++i) {
    tick_at(tick++);
  }

  datalayer.system.info.equipment_stop_active = false;
  clear_event(EVENT_EQUIPMENT_STOP);
  datalayer.system.status.system_status = FAULT;
  tick_at(tick++);
  datalayer.system.status.system_status = ACTIVE;
  tick_at(tick++);

  EXPECT_EQ(contactorStatus, PRECHARGE);
}

// --- Disabled control ------------------------------------------------------

// With contactor control off the firmware drives no contactors at all; the
// state machine must stay where it is rather than tracking permissions.
TEST_F(ContactorSequenceTest, DoesNothingWhenContactorControlIsDisabled) {
  contactor_control_enabled = false;

  for (int i = 0; i < 20; ++i) {
    tick_at(kBootMs + i * 100);
  }

  EXPECT_EQ(contactorStatus, DISCONNECTED);
}

// --- The BMS power at start ------------------------------------------------

// After a cold start the BMS power waits until 100 ms after boot: a Nissan LEAF EV pack wants its ignition
// input after its permanent supply, which comes up with the board. After any other reset it goes straight
// on, as it may have been held on across it. delay() does not move the emulated clock, so these see the
// levels driven, not the wait.
class BmsPowerStartTest : public ::testing::Test {
 protected:
  void SetUp() override {
    contactor_control_enabled = false;
    contactor_control_enabled_double_battery = false;
    contactor_control_enabled_triple_battery = false;
    periodic_bms_reset = true;  // Has init_contactors() drive the BMS power
    remote_bms_reset = false;
    clear_pin_writes();
  }

  void TearDown() override {
    periodic_bms_reset = false;
    set_millis64(0);
  }

  static std::vector<uint8_t> bms_power_levels() {
    std::vector<uint8_t> levels;
    for (const auto& write : get_pin_writes()) {
      if (write.pin == (uint8_t)esp32hal->BMS_POWER()) {
        levels.push_back(write.value);
      }
    }
    return levels;
  }
};

TEST_F(BmsPowerStartTest, HoldsItOffFirstAfterAColdStart) {
  set_millis64(40);
  ASSERT_TRUE(init_contactors(true));
  EXPECT_EQ(bms_power_levels(), (std::vector<uint8_t>{LOW, HIGH}));
}

TEST_F(BmsPowerStartTest, SwitchesItOnStraightAwayOnceThatTimeHasPassed) {
  set_millis64(150);
  ASSERT_TRUE(init_contactors(true));
  EXPECT_EQ(bms_power_levels(), (std::vector<uint8_t>{HIGH}));
}

TEST_F(BmsPowerStartTest, SwitchesItOnStraightAwayAfterAnyOtherReset) {
  set_millis64(40);
  ASSERT_TRUE(init_contactors(false));
  EXPECT_EQ(bms_power_levels(), (std::vector<uint8_t>{HIGH}));
}
