#ifndef TESLA_LFP_SOC100_H
#define TESLA_LFP_SOC100_H

#include <stdint.h>
#include <string>

// "Balancing at full charge", only for Tesla Model 3/Y with a known LFP version, see tesla_lfp_cells().
//
// The BMS only bleeds its cells when they differ by more than 5 mV, the lowest one is above about 90 % SOC, the current
// is below 20 A, and its state is not DRIVE or CHARGE. With closed contactors it is DRIVE. At full charge (a cell or
// the pack at its voltage limit, or SOC 100 %) it tells how much bleed time it needs. 30 minutes or more:
// charge/discharge is paused and the contactors are opened, the same as with the buttons on the main page. If the user
// wants, they are closed again when balancing has ended. It runs once per full charge: the SOC must drop by 4 %, and
// below 95 %, before the next run. In a heavily imbalanced pack one cell reaches its limit much earlier, so the voltage
// limits count from 50 % SOC.
//
// Older battery software only tells if it is bleeding, not how much time it needs. Then a cell delta of 50 mV at full charge
// opens the contactors, and balancing ends by the cell delta or after an hour without bleeding. When the BMS does not even
// tell if it is bleeding, the contactors are closed 12 hours after its last word.
//
// With "Inverter run entirely offgrid" the house has no other source, so only the user opens the contactors. The same while
// the inverter reports running off grid, see inverter_off_grid_takeover(). Going off grid during a run closes them early, if
// the user wants them closed by itself.

// Settings with their NVM keys, in use as soon as they are saved
extern bool user_selected_tesla_lfp_balancing_soc100;       // TESLABAL100
extern bool user_selected_tesla_lfp_balancing_resume;       // TESLABALRES: close the contactors after balancing
extern uint8_t user_selected_tesla_lfp_balancing_delta_mV;  // TESLABALMV: a cell delta that is small enough
extern uint8_t user_selected_tesla_lfp_balancing_hours;     // TESLABALHOURS: close them after this time, 0 = no limit

// No other run until the SOC in % has been below this, 0 = ready. Kept in flash (TESLABALREARM)
extern uint8_t tesla_lfp_balancing_rearm;

// Stored as a number: keep the order
enum class TeslaLfpCheckResult : uint32_t { None, Needed, NotNeeded, Balanced, NotFinished, NotStarted };

// The last check at full charge and the last run, kept in flash, because a restart empties the events page. Times are Unix
// seconds, 0 = not known
struct TeslaLfpBalancingHistory {
  uint32_t check_utc_s;
  TeslaLfpCheckResult result;
  uint32_t run_end_utc_s;
  uint16_t run_start_mV;  // Cell delta
  uint16_t run_end_mV;
};
extern TeslaLfpBalancingHistory tesla_lfp_balancing_history;

enum class TeslaLfpSoc100State : uint8_t {
  WaitingForRearm,  // After a run: for a lower SOC
  Armed,            // For full charge
  Pulsing,          // At full charge, contactors closed: does the BMS need to bleed?
  NotNeeded,
  WaitingForPause,  // Needed. The pause comes after 5 s
  WaitingForOpen,   // Paused, the contactors open once the current is low
  Balancing,        // Contactors open
  NotStarted,       // Contactors open, but the BMS does not bleed
  Finished,         // Contactors still open
  Stopped,          // Contactors still open, the BMS has stopped although cells need more time
  Closing,          // Contactors closing, still paused
};

bool tesla_lfp_soc100_active();              // Setting on, and a known LFP version
void update_tesla_lfp_soc100(uint32_t now);  // Call every second
void tesla_lfp_soc100_note_pause_request();  // A pause or stop by anyone else cancels the automatic closing
TeslaLfpSoc100State get_tesla_lfp_soc100_state();
std::string get_tesla_lfp_soc100_status_text();  // For the main page
bool tesla_lfp_soc100_warning();                 // Shown in yellow: it did not start, or a fault
std::string get_tesla_lfp_last_balanced_text();  // For More Battery Info
std::string get_tesla_lfp_last_check_text();

void reset_tesla_lfp_soc100();  // For unit tests

#endif
