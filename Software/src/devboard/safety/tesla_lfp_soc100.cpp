#include "tesla_lfp_soc100.h"
#include "../../battery/BATTERIES.h"
#include "../../datalayer/datalayer.h"
#include "../utils/events.h"
#include "../utils/logging.h"
#include "safety.h"

bool user_selected_tesla_lfp_balancing_soc100 = false;

static TeslaLfpSoc100State state = TeslaLfpSoc100State::WaitingForRearm;
static uint32_t soc100_reached_ms = 0;

bool tesla_lfp_soc100_active() {
  return user_selected_tesla_lfp_balancing_soc100 && user_selected_battery_type == BatteryType::TeslaModel3Y &&
         user_selected_battery_chemistry == battery_chemistry_enum::LFP;
}

// A pack counts when it is configured and has been heard from on CAN at least once
// (real_soc is 0 until the first SOC frame, which must not count as a valid low SOC).
static bool pack_soc_valid(const DATALAYER_BATTERY_TYPE& b) {
  return b.status.CAN_battery_still_alive > 0 && b.status.real_soc > 0;
}

// Highest valid SOC among the packs in use, or -1 if none is valid yet.
static int32_t highest_valid_soc_pptt() {
  int32_t highest = -1;
  if (battery && pack_soc_valid(datalayer.battery)) {
    highest = datalayer.battery.status.real_soc;
  }
  if (battery2 && pack_soc_valid(datalayer.battery2) && datalayer.battery2.status.real_soc > highest) {
    highest = datalayer.battery2.status.real_soc;
  }
  if (battery3 && pack_soc_valid(datalayer.battery3) && datalayer.battery3.status.real_soc > highest) {
    highest = datalayer.battery3.status.real_soc;
  }
  return highest;
}

void update_tesla_lfp_soc100(uint32_t currentMillis) {
  if (!tesla_lfp_soc100_active()) {
    state = TeslaLfpSoc100State::WaitingForRearm;
    return;
  }

  const int32_t soc = highest_valid_soc_pptt();

  switch (state) {
    case TeslaLfpSoc100State::WaitingForRearm:
      if (soc >= 0 && soc < TESLA_LFP_SOC100_REARM_PPTT) {
        state = TeslaLfpSoc100State::Armed;
      }
      break;

    case TeslaLfpSoc100State::Armed:
      if (soc >= TESLA_LFP_SOC100_TRIGGER_PPTT) {
        soc100_reached_ms = currentMillis;
        state = TeslaLfpSoc100State::WaitingForPause;
        logging.println("Balancing at SOC100%: SOC 100% reached, pausing in 2 s, opening contactors in 10 s");
      }
      break;

    case TeslaLfpSoc100State::WaitingForPause:
      // Unsigned subtraction is safe across millis() wrap-around
      if ((uint32_t)(currentMillis - soc100_reached_ms) >= TESLA_LFP_SOC100_PAUSE_DELAY_MS) {
        if (!emulator_pause_request_ON) {
          // Same as the "Pause charge/discharge" button
          setBatteryPause(true, false);
          logging.println("Balancing at SOC100%: charge/discharge paused");
        }
        state = TeslaLfpSoc100State::WaitingForOpen;
      }
      break;

    case TeslaLfpSoc100State::WaitingForOpen:
      if ((uint32_t)(currentMillis - soc100_reached_ms) >= TESLA_LFP_SOC100_OPEN_DELAY_MS) {
        if (!datalayer.system.info.equipment_stop_active) {
          // Same as the "Open Contactors" button: equipment stop, stored in flash
          setBatteryPause(true, false, EquipmentStop::STOP);
          logging.println("Balancing at SOC100%: contactors opened (equipment stop)");
        }
        state = TeslaLfpSoc100State::WaitingForRearm;
      }
      break;
  }
}

TeslaLfpSoc100State get_tesla_lfp_soc100_state() {
  return state;
}

void reset_tesla_lfp_soc100() {
  state = TeslaLfpSoc100State::WaitingForRearm;
  soc100_reached_ms = 0;
}
