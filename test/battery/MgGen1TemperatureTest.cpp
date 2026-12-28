#include <gtest/gtest.h>

#include <cstring>

#include "../../Software/src/battery/MG-GEN1-BATTERY.h"
#include "../../Software/src/datalayer/datalayer.h"

namespace {

constexpr uint32_t MG5_50_LFP = 0x3650424B;  // "6PBK"
constexpr uint32_t MG5_52_NMC = 0x36504544;  // "6PED"

void feed(MgGen1Battery& battery, uint32_t id, const uint8_t (&data)[8]) {
  CAN_frame frame = {};
  frame.ID = id;
  frame.DLC = 8;
  memcpy(frame.data.u8, data, 8);
  battery.handle_incoming_can_frame(frame);
}

// Runs a pack at 50% SoC with mid-range cells and generous BMS limits, so that
// only the temperature (or the overall 50kW cap) can limit the power.
void run_at(uint32_t type, int16_t temp_dC) {
  datalayer = DataLayer();
  MgGen1Battery battery;
  battery.setup();
  battery.got_battery_type(type);
  // Limits: 154kW discharge, 54.2kW charge.
  feed(battery, 0x172, {0x60, 0x41, 0x0F, 0x60, 0x41, 0x0F, 0x00, 0x00});
  // Cells at 3350mV
  feed(battery, 0x173, {0x00, 0x00, 0xC8, 0xC8, 0x0D, 0x16, 0x0D, 0x16});
  datalayer.battery.status.real_soc = 5000;
  datalayer.battery.status.temperature_min_dC = temp_dC;
  datalayer.battery.status.temperature_max_dC = temp_dC;
  battery.update_values();
}

TEST(MgGen1TemperatureTest, LfpChargeRampsUpFromZeroDegrees) {
  const struct {
    int16_t temp_dC;
    uint32_t charge_W;
    uint32_t discharge_W;
  } cases[] = {{-50, 0, 50000},    {0, 0, 50000},       {25, 5000, 50000},
               {50, 10000, 50000}, {100, 20000, 50000}, {200, 40000, 42000}};
  for (const auto& c : cases) {
    run_at(MG5_50_LFP, c.temp_dC);
    EXPECT_EQ(datalayer.battery.status.max_charge_power_W, c.charge_W) << c.temp_dC << " dC";
    // Low temperatures don't limit discharge (at 20C the high side ramp does).
    EXPECT_EQ(datalayer.battery.status.max_discharge_power_W, c.discharge_W) << c.temp_dC << " dC";
  }
}

TEST(MgGen1TemperatureTest, NmcChargeRampsUpFromMinusTenDegrees) {
  const struct {
    int16_t temp_dC;
    uint32_t charge_W;
  } cases[] = {{-100, 0}, {-75, 7000}, {-50, 14000}, {0, 28000}};
  for (const auto& c : cases) {
    run_at(MG5_52_NMC, c.temp_dC);
    EXPECT_EQ(datalayer.battery.status.max_charge_power_W, c.charge_W) << c.temp_dC << " dC";
  }
}

}  // namespace
