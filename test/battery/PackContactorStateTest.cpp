#include <gtest/gtest.h>

#include "../../Software/src/battery/TEST-FAKE-BATTERY.h"
#include "../../Software/src/communication/contactorcontrol/comm_contactorcontrol.h"
#include "../../Software/src/datalayer/datalayer.h"

// Battery::pack_may_close_contactors() and Battery::report_pack_contactor_state(), used by the drivers
// that close a pack's own contactors over CAN. TestFakeBattery only stands in as a concrete Battery.

namespace {

class PackContactorStateTest : public ::testing::Test {
 protected:
  // The datalayer and the contactor control settings are globals shared by every test, so start each
  // one from the power-on state and put the settings back afterwards
  void SetUp() override {
    datalayer = DataLayer();
    contactor_control_enabled = false;
    contactor_control_enabled_double_battery = false;
    contactor_control_enabled_triple_battery = false;
    pack2.battery_index = 2;
    pack3.battery_index = 3;
  }
  void TearDown() override {
    contactor_control_enabled = false;
    contactor_control_enabled_double_battery = false;
    contactor_control_enabled_triple_battery = false;
  }

  TestFakeBattery pack1;
  TestFakeBattery pack2{&datalayer.battery2, CAN_NATIVE};
  TestFakeBattery pack3{&datalayer.battery3, CAN_NATIVE};
};

// Test: Pack 1 may close exactly while the inverter (or the inter-unit controller) allows it
TEST_F(PackContactorStateTest, Pack1FollowsTheInverterPermission) {
  datalayer.system.status.inverter_allows_contactor_closing = true;
  EXPECT_TRUE(pack1.pack_may_close_contactors());

  datalayer.system.status.inverter_allows_contactor_closing = false;
  EXPECT_FALSE(pack1.pack_may_close_contactors());
}

// Test: On a standalone emulator pack 2 and 3 follow only the inverter, as before inter-unit support (drivers
// with their own voltage gate keep it, see own_join_gate)
TEST_F(PackContactorStateTest, StandaloneExtraPacksFollowOnlyTheInverter) {
  datalayer.system.status.inverter_allows_contactor_closing = true;
  datalayer.system.status.contactors_engaged = 0;  // pack 1 open
  datalayer.system.status.battery2_allowed_contactor_closing = false;
  datalayer.system.status.battery3_allowed_contactor_closing = false;
  for (auto mode : {NODE_STANDALONE, NODE_CONTROLLER}) {
    datalayer.system.status.node_mode = mode;
    EXPECT_TRUE(pack2.pack_may_close_contactors()) << "mode " << (int)mode;
    EXPECT_TRUE(pack3.pack_may_close_contactors()) << "mode " << (int)mode;
  }

  datalayer.system.status.inverter_allows_contactor_closing = false;
  EXPECT_FALSE(pack2.pack_may_close_contactors());
  EXPECT_FALSE(pack3.pack_may_close_contactors());
}

// Test: On a node, pack 2 and 3 also wait for the parallel-battery voltage match, and never close without
// the controller
TEST_F(PackContactorStateTest, NodeExtraPacksWaitForTheVoltageMatch) {
  datalayer.system.status.node_mode = NODE_BATTERY;
  datalayer.system.status.inverter_allows_contactor_closing = true;
  datalayer.system.status.contactors_engaged = 1;  // pack 1 closed
  datalayer.system.status.battery2_allowed_contactor_closing = false;
  datalayer.system.status.battery3_allowed_contactor_closing = false;
  EXPECT_FALSE(pack2.pack_may_close_contactors());
  EXPECT_FALSE(pack3.pack_may_close_contactors());

  datalayer.system.status.battery2_allowed_contactor_closing = true;
  datalayer.system.status.battery3_allowed_contactor_closing = true;
  EXPECT_TRUE(pack2.pack_may_close_contactors());
  EXPECT_TRUE(pack3.pack_may_close_contactors());

  datalayer.system.status.inverter_allows_contactor_closing = false;
  EXPECT_FALSE(pack2.pack_may_close_contactors());
  EXPECT_FALSE(pack3.pack_may_close_contactors());
}

// Test: On a node, pack 2 and 3 join only once pack 1 reports closed, as GPIO contactor control does, even
// with a voltage match (else the node could sit on the shared bus with pack 2 while reporting pack 1 open)
TEST_F(PackContactorStateTest, NodeExtraPacksWaitForPack1ToClose) {
  datalayer.system.status.node_mode = NODE_BATTERY;
  datalayer.system.status.inverter_allows_contactor_closing = true;
  datalayer.system.status.battery2_allowed_contactor_closing = true;
  datalayer.system.status.battery3_allowed_contactor_closing = true;

  for (uint8_t pack1_state : {0, 2, 3}) {  // open, latched open after a fault, precharging
    datalayer.system.status.contactors_engaged = pack1_state;
    EXPECT_FALSE(pack2.pack_may_close_contactors()) << "pack 1 state " << (int)pack1_state;
    EXPECT_FALSE(pack3.pack_may_close_contactors()) << "pack 1 state " << (int)pack1_state;
  }

  datalayer.system.status.contactors_engaged = 1;
  EXPECT_TRUE(pack2.pack_may_close_contactors());
  EXPECT_TRUE(pack3.pack_may_close_contactors());
}

// Test: On a node, a pack 2/3 that is closed stays allowed when the voltages drift apart or pack 1 drops,
// so contactors are not cycled; only the controller's permission opens it
TEST_F(PackContactorStateTest, NodeExtraPackStaysClosedOnceJoined) {
  datalayer.system.status.node_mode = NODE_BATTERY;
  datalayer.system.status.inverter_allows_contactor_closing = true;
  datalayer.system.status.contactors_engaged = 0;
  datalayer.system.status.battery2_allowed_contactor_closing = false;
  datalayer.system.status.battery3_allowed_contactor_closing = false;
  pack2.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, false);
  pack3.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, false);
  EXPECT_TRUE(pack2.pack_may_close_contactors());
  EXPECT_TRUE(pack3.pack_may_close_contactors());

  datalayer.system.status.inverter_allows_contactor_closing = false;
  EXPECT_FALSE(pack2.pack_may_close_contactors());
  EXPECT_FALSE(pack3.pack_may_close_contactors());

  // Once open, it has to join again
  datalayer.system.status.inverter_allows_contactor_closing = true;
  pack2.report_pack_contactor_state(Battery::PACK_CONTACTORS_OPEN, false);
  EXPECT_FALSE(pack2.pack_may_close_contactors());
}

// Test: With GPIO contactor control for an extra pack, its relay does the joining, so the pack's own
// contactors only follow the controller
TEST_F(PackContactorStateTest, GpioControlledExtraPackSkipsTheVoltageMatch) {
  datalayer.system.status.node_mode = NODE_BATTERY;
  datalayer.system.status.inverter_allows_contactor_closing = true;
  datalayer.system.status.battery2_allowed_contactor_closing = false;
  datalayer.system.status.battery3_allowed_contactor_closing = false;
  contactor_control_enabled_double_battery = true;
  contactor_control_enabled_triple_battery = true;

  EXPECT_TRUE(pack2.pack_may_close_contactors());
  EXPECT_TRUE(pack3.pack_may_close_contactors());
}

// Test: A driver's own voltage gate for pack 2/3 is kept on a standalone emulator and left to
// pack_may_close_contactors() on a node; pack 1 and a missing gate pass through unchanged
TEST_F(PackContactorStateTest, OwnJoinGateOnlyStandsAsideOnANode) {
  bool closed = false;
  bool allowed = true;
  EXPECT_TRUE(pack1.own_join_gate(nullptr));
  EXPECT_TRUE(pack2.own_join_gate(nullptr));
  for (auto mode : {NODE_STANDALONE, NODE_CONTROLLER, NODE_BATTERY}) {
    datalayer.system.status.node_mode = mode;
    EXPECT_FALSE(pack1.own_join_gate(&closed)) << "mode " << (int)mode;
    EXPECT_TRUE(pack1.own_join_gate(&allowed)) << "mode " << (int)mode;
    EXPECT_TRUE(pack2.own_join_gate(&allowed)) << "mode " << (int)mode;
    EXPECT_EQ(pack2.own_join_gate(&closed), mode == NODE_BATTERY) << "mode " << (int)mode;
    EXPECT_EQ(pack3.own_join_gate(&closed), mode == NODE_BATTERY) << "mode " << (int)mode;
  }
}

// Test: Pack 1 publishes the system contactor state and the DC bus, only CLOSED makes the bus live
TEST_F(PackContactorStateTest, Pack1ReportsTheSystemState) {
  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSING, true);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, 3);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);

  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, true);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, 1);
  EXPECT_TRUE(datalayer.system.status.dc_bus_live);

  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_OPEN, true);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, 0);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);
}

// Test: An extra pack reports into its own field and never overwrites pack 1's state (an open pack 2
// must not hide a closed pack 1 from an inter-unit controller, nor the reverse)
TEST_F(PackContactorStateTest, ExtraPacksReportIntoTheirOwnField) {
  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, true);
  pack2.report_pack_contactor_state(Battery::PACK_CONTACTORS_OPEN, true);
  pack3.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, true);

  EXPECT_EQ(datalayer.system.status.contactors_engaged, 1);
  EXPECT_TRUE(datalayer.system.status.dc_bus_live);
  EXPECT_FALSE(datalayer.system.status.contactors_battery2_engaged);
  EXPECT_TRUE(datalayer.system.status.contactors_battery3_engaged);

  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_OPEN, true);
  pack2.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, true);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, 0);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);
  EXPECT_TRUE(datalayer.system.status.contactors_battery2_engaged);

  // Precharge is not closed yet for an extra pack's yes/no field
  pack2.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSING, true);
  EXPECT_FALSE(datalayer.system.status.contactors_battery2_engaged);
}

// Test: A driver that leaves dc_bus_live alone still reports pack 1's contactor state
TEST_F(PackContactorStateTest, DcBusLiveIsOptIn) {
  datalayer.system.status.dc_bus_live = true;
  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_OPEN, false);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, 0);
  EXPECT_TRUE(datalayer.system.status.dc_bus_live);

  datalayer.system.status.dc_bus_live = false;
  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, false);
  EXPECT_EQ(datalayer.system.status.contactors_engaged, 1);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);
}

// Test: A pack whose battery CAN has gone silent is reported open, whatever its driver last decoded
TEST_F(PackContactorStateTest, SilentBatteryCanIsReportedOpen) {
  datalayer.battery.status.CAN_battery_still_alive = 0;
  datalayer.battery2.status.CAN_battery_still_alive = 0;

  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, true);
  pack2.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, true);
  pack3.report_pack_contactor_state(Battery::PACK_CONTACTORS_CLOSED, true);  // pack 3 still alive

  EXPECT_EQ(datalayer.system.status.contactors_engaged, 0);
  EXPECT_FALSE(datalayer.system.status.dc_bus_live);
  EXPECT_FALSE(datalayer.system.status.contactors_battery2_engaged);
  EXPECT_TRUE(datalayer.system.status.contactors_battery3_engaged);
}

// Test: Where GPIO contactor control switches a pack, the contactor state machine owns its field
TEST_F(PackContactorStateTest, GpioControlOwnsTheField) {
  contactor_control_enabled = true;
  contactor_control_enabled_double_battery = true;
  datalayer.system.status.contactors_engaged = 2;
  datalayer.system.status.dc_bus_live = true;
  datalayer.system.status.contactors_battery2_engaged = true;

  pack1.report_pack_contactor_state(Battery::PACK_CONTACTORS_OPEN, true);
  pack2.report_pack_contactor_state(Battery::PACK_CONTACTORS_OPEN, true);

  EXPECT_EQ(datalayer.system.status.contactors_engaged, 2);
  EXPECT_TRUE(datalayer.system.status.dc_bus_live);
  EXPECT_TRUE(datalayer.system.status.contactors_battery2_engaged);
}

}  // namespace
