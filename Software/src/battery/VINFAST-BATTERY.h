#ifndef VINFAST_BATTERY_H
#define VINFAST_BATTERY_H
#include "../datalayer/datalayer.h"
#include "../devboard/webserver/BatteryHtmlRenderer.h"
#include "CanBattery.h"
#include "VINFAST-UDS.h"

/* VinFast high voltage battery (VF Limo Green, VF3, VF5, read-only support for VF6/VF7/VF9).
 *
 * Decoded from CAN logs of real packs, see docs/vinfast/VINFAST-CAN-ANALYSIS.md for every signal,
 * how it was found and how sure we are of it. In short:
 *  - 500 kbit/s, 11-bit IDs. Most frames carry a CRC8 SAE-J1850 in byte 0 and a 0..14 rolling
 *    counter in the low nibble of byte 1 (AUTOSAR E2E style).
 *  - The BMS is network node 0x13: NM frame 0x513, UDS request 0x693 / response 0x613.
 *  - Three platforms ("families") use different message sets. The driver picks the family from
 *    the first family-specific frame it sees.
 *
 * To make the BMS believe it is still in its car, the driver replays the vehicle-side frames
 * recorded in the logs (VINFAST-TX-TABLES.h), regenerating their CRC and counter. This part is
 * EXPERIMENTAL: the logs were taken on the vehicle bus, so the split between BMS frames and
 * vehicle frames is inferred. Capture a log at the BMS connector with only the pack connected
 * before trusting it (see the analysis document). */
/* VF6/VF7 HV control is on (HV-off frames from vf6.asc, HV-on frames from vf7.asc). The request is
   0x199 VCU_Sts1 byte 2 bits 3..2, as on VF3/VF5 (BA_CAN DBC); 0x104 byte 4 bit 7 only mirrors it. VF9 HV control is EXPERIMENTAL and off by default: vf9.asc shows what looks
   like a challenge/response exchange (0x399 then 0x398, three 7-byte segments each) between the VCU
   waking up and the BMS precharging. If that is an anti-theft check the BMS will refuse to close.
   Build with -D VINFAST_GEN2_HV_EXPERIMENTAL=1 to try it. */
/* BENCH TEST ONLY: -D VINFAST_FORCE_HV_TEST=1 sends the HV request whenever the BMS is talking and the
   emulator is not paused, ignoring pack voltage, BMS_ERR_LEV, the inverter and system faults. The BMS
   still decides whether to close. Pause/resume toggles the request. Never use it with a load connected. */
#ifndef VINFAST_FORCE_HV_TEST
#define VINFAST_FORCE_HV_TEST 0
#endif
#ifndef VINFAST_GEN2_HV_EXPERIMENTAL
#define VINFAST_GEN2_HV_EXPERIMENTAL 0
#endif

class VinFastBattery : public CanBattery, public BatteryHtmlRenderer {
 public:
  enum class Family : uint8_t { Unknown = 0, Limo, VF3VF5, Gen2 };
  // Gen2 models: VF6 and VF7 share their matrix; VF9 adds a second motor and the 0x398/0x399 exchange
  // VF8 and VF9 are the "challenge" Gen2 packs (both broadcast 0x209 + the 0x398/0x399 exchange and
  // are bus-identical to the emulator); VF6/VF7 are the quiet Gen2 packs. VF8 is treated like VF9.
  enum class Gen2Model : uint8_t { Unknown = 0, VF67, VF9, VF8 };
  // What the user picked in the battery list. Auto detects the platform from the frames.
  enum class Model : uint8_t { Auto = 0, Limo, VF3VF5, VF67, VF9, VF8 };
  /* HV (relay) sequence driven by the emulator. The BMS switches its own relays: precharge + total-
     first, then main+, then it opens precharge. The emulator only sends the request (0x0AA on the
     Limo, 0x199 on VF3/VF5 and Gen2) and watches the result in 0x375. */
  enum class HvState : uint8_t { Off = 0, Precharge, On, Opening, Retry, Lockout };

  VinFastBattery(DATALAYER_BATTERY_TYPE* datalayer_ptr, CAN_Interface targetCan) : CanBattery(targetCan) {
    datalayer_battery = datalayer_ptr;
    allows_contactor_closing = nullptr;
  }
  explicit VinFastBattery(Model m = Model::Auto) : selected_model(m) {
    datalayer_battery = &datalayer.battery;
    allows_contactor_closing = &datalayer.system.status.battery_allows_contactor_closing;
  }

  static constexpr const char* Name = "VinFast (auto detect)";
  static constexpr const char* NameLimo = "VinFast VF Limo Green";
  static constexpr const char* NameVF3VF5 = "VinFast VF3 / VF5";
  static constexpr const char* NameVF67 = "VinFast VF6 / VF7";
  static constexpr const char* NameVF9 = "VinFast VF9 (HV control experimental)";
  static constexpr const char* NameVF8 = "VinFast VF8 (HV control experimental)";
  static const char* name_for(Model m);

  virtual void setup(void);
  virtual void handle_incoming_can_frame(CAN_frame rx_frame);
  virtual void update_values();
  virtual void transmit_can(unsigned long currentMillis);

  BatteryHtmlRenderer& get_status_renderer() { return *this; }
  String get_status_html();
  bool renders_own_battery_data() { return true; }

  // Exposed for the unit tests
  static uint8_t crc8(const uint8_t* data, uint8_t len);
  Family family() const { return detected_family; }
  Gen2Model gen2_model() const { return gen2_model_; }
  static const uint16_t GEN2_MODEL_DETECT_MS = 3000;  // no VF9-only frame for this long = VF6/VF7
  uint16_t raw_soc_dpct() const { return soc_dpct; }
  uint32_t crc_errors() const { return crc_error_count; }
  uint8_t main_relay_state() const { return relay_main_pos; }
  HvState hv_state() const { return hv_state_; }
  bool hv_request_sent() const { return hv_request_out; }
  uint8_t hv_attempts() const { return hv_attempts_; }
  void enable_gen2_hv(bool on) { gen2_hv_enabled = on; }  // the build flag sets the default
  uint16_t auth_frames_seen() const { return auth_398_seen + auth_399_seen; }
  uint32_t bms_charge_allowed_W() const { return (uint32_t)chg_power_alw_dkW * 100; }
  uint32_t bms_discharge_allowed_W() const { return (uint32_t)dischg_power_alw_dkW * 100; }

  // Live BMS data for the /vinfastuds web page (decoded from the broadcast frames above).
  uint16_t pack_voltage_dv() const { return pack_voltage_dV; }
  int16_t pack_current_da() const { return pack_current_dA; }
  uint16_t soc_pct_x10() const { return soc_actual_dpct ? soc_actual_dpct : soc_dpct; }
  uint8_t soh_halfpct_raw() const { return soh_halfpct; }
  uint16_t cell_min_mv() const { return cell_min_mV; }
  uint16_t cell_max_mv() const { return cell_max_mV; }
  uint8_t cell_min_num() const { return cell_min_no; }
  uint8_t cell_max_num() const { return cell_max_no; }
  uint16_t cell_diff_mv() const { return status_206; }
  int16_t temp_min_dc() const { return temp_min_dC; }
  int16_t temp_max_dc() const { return temp_max_dC; }
  uint16_t nominal_energy_hwh() const { return nominal_energy_hWh; }
  uint16_t insulation_kohm() const { return insul_res_kohm; }
  uint8_t contactor_aging() const { return contactor_aging_pct; }

  static const uint16_t HV_WARMUP_MS = 1000;             // vehicle frames in the off state before a request
  static const uint16_t HV_BMS_STALE_MS = 1000;          // no 0x176 for this long = BMS not talking
  static const uint16_t HV_PRECHARGE_TIMEOUT_MS = 3000;  // 0.39 s in vf_limo.asc
  static const uint16_t HV_RETRY_DELAY_MS = 5000;
  static const uint8_t HV_MAX_ATTEMPTS = 3;
  static const uint16_t HV_OPEN_TIMEOUT_MS = 1500;  // wait this long for the current to fall before opening
  static const int16_t HV_OPEN_CURRENT_DA = 20;     // 2 A
  static const uint16_t HV_UNEXPECTED_OPEN_MS = 300;

  // UDS client (web page /vinfastuds) and the charge / discharge energy counters of the main battery
  static VinFastBattery* active;
  VinFastUds& uds() { return uds_; }
  double energy_charged_Wh() const { return charged_Wh; }
  double energy_discharged_Wh() const { return discharged_Wh; }
  void request_energy_reset() { energy_reset_req = true; }      // done in the next update_values()
  static const uint16_t ENERGY_SAVE_STEP_WH = 100;              // write to flash every 0.1 kWh
  static const uint32_t VF67_DEFAULT_CAPACITY_WH = 59600;       // VF6 LFP, used while 0x332 is absent
  static const uint32_t DATALAYER_DEFAULT_CAPACITY_WH = 30000;  // datalayer.h start value (no setting saved)

  // HV relay control mode (web page). AutoSafe: close only when an inverter is connected and allows it.
  // ForceOpen: never close (hold the pack relays open). ForceClose: close for a bench test, ignoring the
  // inverter (still needs the BMS talking and a real pack voltage).
  enum class HvMode : uint8_t { AutoSafe = 0, ForceOpen = 1, ForceClose = 2 };
  void set_hv_mode(uint8_t m) {
    hv_mode_req = (m <= 2) ? (HvMode)m : HvMode::AutoSafe;
    hv_mode_save_req = true;
    hv_manual_ = HvManual::None;  // picking a mode hands control back to it
  }
  uint8_t hv_mode() const { return (uint8_t)hv_mode_; }
  // Manual HV request (web page buttons). On: send the "close relays" request to the BMS (0x0AA / 0x199
  // per family) right away, with no inverter, fault, pack-voltage or retry condition, because
  // an inverter can only handshake once the pack terminals are live. Off: send "open". None: follow
  // the mode above. Not saved: a reboot always comes back to None. Choosing a mode clears it.
  enum class HvManual : uint8_t { None = 0, On = 1, Off = 2 };
  void set_hv_manual(uint8_t m) { hv_manual_ = (m <= 2) ? (HvManual)m : HvManual::None; }
  uint8_t hv_manual() const { return (uint8_t)hv_manual_; }
  bool relays_closed() const { return (relay_main_pos == 2 && relay_total_neg == 2) || bms_hv_onoff_sts == 2; }
  bool inverter_alive() const;

 private:
  DATALAYER_BATTERY_TYPE* datalayer_battery;
  bool* allows_contactor_closing;

  static const uint8_t LIMO_CELL_FRAMES = 30;    // 0x4A8, 0x4A9, 0x4AC..0x4C7, 4 cells each (last has 2)
  static const uint8_t VF5_CELL_SLOTS = 39 * 3;  // 0x5E0 multiplexed 1..39, 3 cells each
  static const uint8_t MAX_TEMPS = 28;
  static const uint8_t MAX_TX = 64;

  // LFP limits used for the Gen1 packs (Limo, VF3, VF5)
  static const uint16_t LFP_MAX_CELL_MV = 3650;
  static const uint16_t LFP_MIN_CELL_MV = 2800;
  static const uint16_t LFP_CHARGE_STOP_CELL_MV = 3550;     // stop charging above this cell voltage
  static const uint16_t LFP_DISCHARGE_STOP_CELL_MV = 2950;  // stop discharging below this cell voltage
  static const uint16_t MAX_CELL_DEVIATION_MV = 250;

  Family detected_family = Family::Unknown;

  void set_family(Family f);
  bool frame_crc_ok(const CAN_frame& f);
  void send_table(unsigned long currentMillis);

  // Decoded values
  uint16_t pack_voltage_dV = 0;
  int16_t pack_current_dA = 0;
  uint16_t soc_dpct = 0;            // 0.1 %, from 0x214
  uint8_t soc_display_halfpct = 0;  // 0.5 %, from 0x215 byte 6
  bool soc_from_214 = false;
  uint16_t cell_min_mV = 0, cell_max_mV = 0;
  uint8_t cell_min_no = 0, cell_max_no = 0;
  int16_t temp_max_dC = 0, temp_min_dC = 0;
  uint8_t temp_max_no = 0, temp_min_no = 0;
  bool temps_from_245 = false;
  uint16_t nominal_energy_hWh = 0;   // 0x332 bytes 2-3, 0.1 kWh (BMS_PackCNom)
  int16_t pack_temp_dC = 0;          // 0x332 byte 4, BMS_PackTemp (0.1 C)
  uint16_t insul_res_kohm = 0;       // 0x305 BMS_PackInsuRes, kOhm
  uint8_t insul_mon_sts = 0;         // 0x305 BMS_VCU_Insulation_Mon_Sts
  uint8_t contactor_aging_pct = 0;   // 0x330 BMS_ContactorAging, %
  uint16_t raw_limit_a[2] = {0, 0};  // Limo 0x126 / VF3-5 0x126: likely charge limits, unit unconfirmed
  uint16_t raw_limit_b[2] = {0, 0};  // Limo 0x128 / VF3-5 0x125: likely discharge limits, unit unconfirmed
  uint16_t status_206 = 0;           // 0x206: max - min cell voltage, mV
  // From the BMS matrix DBC (PT_CAN-BMS_Matrix_V1_92)
  uint16_t soc_actual_dpct = 0;                                    // 0x215 BMS_SocActual_EST, 0.1 %
  uint8_t soh_halfpct = 0;                                         // 0x215 BMS_SOH, 0.5 %
  uint8_t bms_hv_onoff_sts = 0;                                    // 0x215 BMS_HVOnOff_STS
  uint8_t bms_err_lev = 0;                                         // 0x215 BMS_ERR_LEV
  uint8_t bms_sys_sts = 0;                                         // 0x215 BMS_Sys_STS
  uint8_t bms_hv_sts = 0;                                          // 0x215 BMS_HV_Sts
  uint8_t bms_balance_active = 0;                                  // 0x215 BMS_Balance_STS
  uint16_t chg_power_alw_dkW = 0, dischg_power_alw_dkW = 0;        // 0x209, 0.1 kW
  uint16_t chg_power_peak_x02kW = 0, dischg_power_peak_x02kW = 0;  // 0x209, 0.2 kW
  bool power_limits_seen = false;
  uint8_t relay_main_pos = 0, relay_precharge = 0, relay_total_neg = 0, relay_err_bits = 0;  // 0x375
  bool hv_on_requested() const;
  void run_hv_sequence(unsigned long now);
  void set_hv_state(HvState s, unsigned long now);
  HvState hv_state_ = HvState::Off;
  unsigned long hv_state_ms = 0;
  unsigned long hv_retry_at_ms = 0;
  unsigned long hv_main_open_since_ms = 0;
  bool hv_main_open_timing = false;
  uint8_t hv_attempts_ = 0;
  bool hv_request_out = false;
  bool hv_want_prev = false;
  bool tx_started = false;
  unsigned long tx_start_ms = 0;
  uint32_t rx_176_count = 0, rx_176_count_seen = 0;
  unsigned long last_176_ms = 0;
  bool welded_reported = false;
  bool gen2_hv_enabled = VINFAST_GEN2_HV_EXPERIMENTAL != 0;
  uint16_t auth_398_seen = 0, auth_399_seen = 0;
  Model selected_model = Model::Auto;
  Gen2Model gen2_model_ = Gen2Model::Unknown;
  bool gen2_timer_started = false;
  unsigned long gen2_first_ms = 0;
  bool hv_controlled() const {
    return detected_family == Family::Limo || detected_family == Family::VF3VF5 ||
           (detected_family == Family::Gen2 &&
            (gen2_model_ == Gen2Model::VF67 ||
             ((gen2_model_ == Gen2Model::VF9 || gen2_model_ == Gen2Model::VF8) && gen2_hv_enabled)));
  }
  uint16_t link_voltage_dV = 0;  // 0x176 b4-5: voltage behind the relays (inverter side), 0.1 V
  uint32_t crc_error_count = 0;

  uint16_t limo_cells[LIMO_CELL_FRAMES * 4] = {0};
  uint16_t vf5_cells[VF5_CELL_SLOTS] = {0};
  int8_t temps_C[MAX_TEMPS] = {0};
  uint8_t temps_seen = 0;

  VinFastUds uds_;
  static void uds_send(void* ctx, const CAN_frame& f);
  // Energy counters: integral of 0x176 voltage x 0x174 current, kept in flash (Preferences "vinfast")
  void update_energy(unsigned long now);
  void save_energy();
  double charged_Wh = 0, discharged_Wh = 0;
  double saved_charged_Wh = 0, saved_discharged_Wh = 0;
  unsigned long last_energy_ms = 0;
  bool energy_timer_started = false;
  uint32_t energy_176_seen = 0;
  volatile bool energy_reset_req = false;

  // HV relay control mode, kept in flash (Preferences "vinfast" key "hvMode")
  HvMode hv_mode_ = HvMode::AutoSafe;
  volatile HvMode hv_mode_req = HvMode::AutoSafe;
  volatile bool hv_mode_save_req = false;
  volatile HvManual hv_manual_ = HvManual::None;
  void apply_hv_mode();
  void save_hv_mode();

  unsigned long last_tx_ms[MAX_TX] = {0};
  uint8_t tx_counter[MAX_TX] = {0};
};

#endif
