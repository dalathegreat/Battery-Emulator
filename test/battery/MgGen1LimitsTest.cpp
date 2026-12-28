#include <gtest/gtest.h>

#include <cstring>

#include "../../Software/src/battery/MG-GEN1-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"

namespace {

struct Case {
  uint8_t data[8];
  int32_t discharge_W;
  int32_t charge_W;
};

// 0x172 payloads from CAN logs in experiments/mghs/CANLogs.
TEST(MgGen1LimitsTest, DecodesLoggedFrames) {
  const Case cases[] = {
      {{0x88, 0xC1, 0x4F, 0x88, 0xC1, 0x4F, 0x00, 0x00}, 218800, 67000},   // 108s pack, 79% SoC
      {{0x7B, 0xE1, 0xE2, 0x7B, 0xE1, 0xE2, 0x00, 0x00}, 198200, 96400},   // 108s pack, 47% SoC
      {{0x01, 0xE1, 0x4E, 0x88, 0xE1, 0x4E, 0x00, 0x00}, 3000, 66800},     // AC charge mode
      {{0x60, 0x41, 0x0F, 0x60, 0x41, 0x0F, 0x00, 0x00}, 154000, 54200},   // Lars, cold LFP
      {{0x85, 0x82, 0x9D, 0x85, 0x82, 0x9D, 0x00, 0x00}, 213600, 133800},  // MG_Hybrid
  };
  for (const auto& c : cases) {
    int32_t dis = -1, chg = -1;
    ASSERT_TRUE(MgGen1Battery::decode_bms_limits(c.data, &dis, &chg));
    EXPECT_EQ(dis, c.discharge_W);
    EXPECT_EQ(chg, c.charge_W);
  }
}

TEST(MgGen1LimitsTest, RejectsStartupAndFlaggedFrames) {
  int32_t dis = -1, chg = -1;
  const uint8_t startup[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00};
  EXPECT_FALSE(MgGen1Battery::decode_bms_limits(startup, &dis, &chg));
  // Valid-looking values but with the flag bits (11-12) set.
  const uint8_t flagged[8] = {0x88, 0xD9, 0x4F, 0x88, 0xC1, 0x4F, 0x00, 0x00};
  EXPECT_FALSE(MgGen1Battery::decode_bms_limits(flagged, &dis, &chg));
  // Charge field alone at 0x7FF.
  const uint8_t charge_invalid[8] = {0x88, 0xC7, 0xFF, 0x88, 0xC7, 0xFF, 0x00, 0x00};
  EXPECT_FALSE(MgGen1Battery::decode_bms_limits(charge_invalid, &dis, &chg));
  EXPECT_EQ(dis, -1);
  EXPECT_EQ(chg, -1);
}

void feed(MgGen1Battery& battery, uint32_t id, const uint8_t (&data)[8]) {
  CAN_frame frame = {};
  frame.ID = id;
  frame.DLC = 8;
  memcpy(frame.data.u8, data, sizeof(data));
  battery.handle_incoming_can_frame(frame);
}

// Near full/empty the BMS limits apply as they are, with no SoC taper of ours.
TEST(MgGen1LimitsTest, FollowsBmsLimitsNearFullAndEmpty) {
  for (const uint16_t soc : {100, 5000, 9900}) {
    datalayer = DataLayer();
    MgGen1Battery battery;
    battery.setup();
    battery.got_battery_type(0x36504544);  // MG5 52kWh NMC
    // Limits: 3kW each way (the old SoC taper gave 2.8kW at 1% and 99%).
    feed(battery, 0x172, {0x01, 0xE0, 0x0F, 0x01, 0xE0, 0x0F, 0x00, 0x00});
    // Cells at 3700mV
    feed(battery, 0x173, {0x00, 0x00, 0xC8, 0xC8, 0x0E, 0x74, 0x0E, 0x74});
    datalayer.battery.status.real_soc = soc;
    datalayer.battery.status.temperature_min_dC = 200;
    datalayer.battery.status.temperature_max_dC = 200;
    battery.update_values();
    EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 3000u) << soc;
    EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 3000u) << soc;
  }
}

// Feeds BMS limits above the cap (154kW discharge, 54.2kW charge), with the
// temperature (10C) well away from any derating.
void run_with_high_bms_limits(MgGen1Battery& battery, uint16_t cell_mV = 3700) {
  feed(battery, 0x172, {0x60, 0x41, 0x0F, 0x60, 0x41, 0x0F, 0x00, 0x00});
  const uint8_t hi = cell_mV >> 8, lo = cell_mV & 0xFF;
  feed(battery, 0x173, {0x00, 0x00, 0xC8, 0xC8, hi, lo, hi, lo});
  datalayer.battery.status.temperature_min_dC = 100;
  datalayer.battery.status.temperature_max_dC = 100;
  battery.update_values();
}

TEST(MgGen1LimitsTest, NoPowerUntilIdentifiedThenCapped) {
  datalayer = DataLayer();
  MgGen1Battery battery;
  battery.setup();
  run_with_high_bms_limits(battery);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 0u);

  // An unknown pack still gets nothing.
  battery.got_battery_type(0x58585858);
  run_with_high_bms_limits(battery);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 0u);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 0u);

  battery.got_battery_type(0x36504544);  // MG5 52kWh NMC
  run_with_high_bms_limits(battery);
  EXPECT_EQ(datalayer.battery.status.max_charge_power_W, 50000u);
  EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, 50000u);
}

TEST(MgGen1LimitsTest, CellVoltageTapersOver100mV) {
  const struct {
    uint16_t cell_mV;
    uint32_t charge_W;
    uint32_t discharge_W;
  } cases[] = {{3300, 50000, 0},     {3350, 50000, 25000}, {3400, 50000, 50000},
               {4100, 50000, 50000}, {4150, 25000, 50000}, {4200, 0, 50000}};
  for (const auto& c : cases) {
    datalayer = DataLayer();
    MgGen1Battery battery;
    battery.setup();
    battery.got_battery_type(0x36504544);  // MG5 52kWh NMC
    run_with_high_bms_limits(battery, c.cell_mV);
    EXPECT_EQ(datalayer.battery.status.max_charge_power_W, c.charge_W) << c.cell_mV << " mV";
    EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, c.discharge_W) << c.cell_mV << " mV";
  }
}

}  // namespace
