#ifndef GIVENERGY_LV_RS485_H
#define GIVENERGY_LV_RS485_H

#include "GIVENERGY-LV-FRAMES.h"
#include "Rs485InverterProtocol.h"

// Answers a GivEnergy LV inverter (tested against a G3 5 kW hybrid) as its
// battery: device 1 is the pack, devices 2 to 5 are empty slots.
class GivEnergyLvRs485Inverter : public Rs485InverterProtocol {
 public:
  GivEnergyLvRs485Inverter();
  const char* name() override { return Name; }
  bool setup() override;
  void receive() override;
  void update_values() override;
  static constexpr const char* Name = "GivEnergy LV battery via RS485";

  // Wire values for the current datalayer. Public for the unit tests.
  static givenergy_lv::Snapshot snapshot_from_datalayer();

  // The snapshot the replies are built from. Public for the unit tests.
  const givenergy_lv::Snapshot& snapshot() const { return reply_snapshot; }
  // Whether an inverter-requested restart is counting down, and how many restarts the module has
  // started (see restart_emulator()). Public for the unit tests.
  bool restart_pending() const { return restart_is_pending; }
  uint32_t restarts_requested() const { return restart_count; }

 private:
  int baud_rate() override { return 9600; }
  void handle_request(uint32_t now_ms);
  void send_reply();
  void apply_direction_latch(givenergy_lv::Snapshot& s);
  void handle_restart_write(uint8_t device, uint16_t value);
  void restart_emulator();

  // Wait before replying. Modbus RTU only needs 3.5 character times (3.6 ms at 9600), but a G3
  // isn't ready to receive that soon after its own request: replies sent up to 25 ms after it fail,
  // and from 30 ms they work. A real GivEnergy battery replies 72 to 96 ms after the end of each
  // request (median 93 ms), so wait inside that range. Even a 61-byte HR reply then ends well inside
  // the G3's 240 ms poll cycle.
  static constexpr uint32_t TURNAROUND_MS = 75;
  // The holding register a GivEnergy inverter writes 1 to when it wants the battery to restart. A
  // real battery takes the write addressed to any device up to 6.
  static constexpr uint16_t RESTART_REGISTER = 4;
  static constexpr uint8_t RESTART_MAX_DEVICE = 6;
  // A real GivEnergy BMS (3020 and 3022) resets about 20 s after the write.
  static constexpr uint64_t RESTART_DELAY_MS = 20000;
  // A G3 sends about ten restart writes over 2.4 s. A declined request is reported again only
  // after this long without one, so one burst raises the event once.
  static constexpr uint64_t RESTART_BURST_GAP_MS = 60000;
  // As PYLON-LV-RS485: 12 updates of 1 s (about 12 s) without a request raise the missing event.
  static constexpr uint8_t RS485_HEALTHY = 12;

  givenergy_lv::Snapshot reply_snapshot;
  uint8_t request[givenergy_lv::REQUEST_LEN] = {};
  size_t request_len = 0;
  uint8_t reply[givenergy_lv::MAX_REPLY_LEN] = {};
  size_t reply_len = 0;
  uint32_t request_ms = 0;
  uint8_t incoming_message_counter = RS485_HEALTHY;
  bool inverter_detected = false;
  // Set once two consecutive looks at the datalayer (the constructor, then each update_values())
  // have found a real pack voltage from the battery module. Until then, receive() parses and
  // discards requests without replying, so the inverter is never sent a DataLayer default as real.
  // One look is not enough: the battery's voltage frame can arrive before its cell frames, and
  // the safety layer then blocks charge on the 3700 mV cell defaults. Once true, stays true.
  bool ready = false;
  // Whether the previous look found a real pack voltage.
  bool pack_voltage_seen;
  // HR19 bits 0 and 1 (see apply_direction_latch()): the last non-zero current's direction, kept
  // while the current reads exactly zero. Per instance, so a restart (or a new instance in the
  // tests) starts again from DIRECTION_DISCHARGING.
  static constexpr uint16_t DIRECTION_MASK = 0x0003;
  static constexpr uint8_t DIRECTION_CHARGING = 2;
  static constexpr uint8_t DIRECTION_DISCHARGING = 3;
  uint8_t direction = DIRECTION_DISCHARGING;
  // An inverter-requested restart (see handle_restart_write()). restart_since_ms is when the
  // first write of the request arrived; last_declined_ms is when the last declined one did.
  bool restart_is_pending = false;
  uint64_t restart_since_ms = 0;
  uint8_t restart_device = 0;  // The slot the pending request was addressed to
  uint32_t restart_count = 0;
  bool restart_declined = false;
  uint64_t last_declined_ms = 0;
};

#endif
