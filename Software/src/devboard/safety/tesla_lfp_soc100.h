#ifndef TESLA_LFP_SOC100_H
#define TESLA_LFP_SOC100_H

#include <stdint.h>

// "Balancing at SOC100%" (Tesla Model 3/Y with LFP chemistry only).
//
// When enabled, each time the pack reaches 100 % SOC the emulator
//   - pauses charge/discharge 2 s later (same as the "Pause charge/discharge" button), and
//   - opens the contactors 10 s later (same as the "Open Contactors" button, i.e. equipment stop).
//
// The sequence fires on the rising edge only: the pack must first have been seen below
// TESLA_LFP_SOC100_REARM_PPTT since boot / since the last run. This stops it from firing
// again straight after the user closes the contactors at 100 %, or after a reboot at 100 %
// (the equipment stop is stored in flash and survives the reboot anyway).

// Setting, loaded from NVM key "TESLABAL100"
extern bool user_selected_tesla_lfp_balancing_soc100;

static const uint16_t TESLA_LFP_SOC100_TRIGGER_PPTT = 10000;  // 100.00 %
static const uint16_t TESLA_LFP_SOC100_REARM_PPTT = 9900;     // 99.00 %, re-arm hysteresis
static const uint32_t TESLA_LFP_SOC100_PAUSE_DELAY_MS = 2000;
static const uint32_t TESLA_LFP_SOC100_OPEN_DELAY_MS = 10000;

enum class TeslaLfpSoc100State : uint8_t {
  WaitingForRearm = 0,  // Waiting for a valid SOC below the re-arm level
  Armed = 1,            // Waiting for SOC 100 %
  WaitingForPause = 2,  // SOC 100 % reached, pause after 2 s
  WaitingForOpen = 3,   // Paused, open contactors 10 s after SOC 100 %
};

// True when the feature applies: setting on, battery type Tesla Model 3/Y, chemistry LFP.
bool tesla_lfp_soc100_active();

// Call periodically (the 10 ms task). currentMillis is millis().
void update_tesla_lfp_soc100(uint32_t currentMillis);

TeslaLfpSoc100State get_tesla_lfp_soc100_state();
void reset_tesla_lfp_soc100();  // For unit tests

#endif
