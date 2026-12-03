#ifndef VINFAST_UDS_H
#define VINFAST_UDS_H
#include <stdint.h>
#include "../devboard/utils/types.h"

/* Small UDS (ISO 14229 over ISO-TP) client for the VinFast BMS: request 0x693, response 0x613.
   It only runs when the user starts a job on the /vinfastuds page, and writes what it finds into a
   text log that the page shows and offers for download. Jobs:
    - Read DTC: 10 03 (extended session), then 19 02 FF (all DTCs with their status).
    - Scan DID: 10 03, then 22 hi lo for every DID in a range. Positive answers and "security access
      denied" (NRC 33) are logged one by one, the other negative answers are only counted.
    - Scan RID: 31 03 hi lo (RoutineControl, requestRoutineResults) for every routine ID in a range.
      Only asks for results, it never starts a routine (31 01 is never sent by a scan).
    - Scan IO-DID: 2F hi lo 00 (InputOutputControl, returnControlToECU) for every DID in a range.
      Only hands control back to the ECU, it never forces an output (option 03 is never sent by a scan).
      Scans can first do Security Access level 1 (27 01 / 27 02) in the same extended session.
    - Raw: one request of 1..7 bytes, the answer is logged as hex.
    - Keep session: while no job runs, send 3E 80 every 2 s so the extended session and the
      unlocked security level stay open for manual raw requests. Switched on by a successful unlock.
   Single-frame requests only; multi-frame answers are reassembled (a flow control 30 00 00 is sent). */
class VinFastUds {
 public:
  typedef void (*SendFn)(void* ctx, const CAN_frame& f);
  static const uint16_t REQ_ID = 0x693;   // default target: BMS request
  static const uint16_t RESP_ID = 0x613;  // default target: BMS answer
  static const uint16_t LOG_SIZE = 16384;
  static const uint16_t RX_MAX = 512;

  enum class Job : uint8_t { None = 0, Dtc, Scan, Raw, Unlock };
  enum class ScanKind : uint8_t { Did = 0, Rid, Io };

  void set_sender(SendFn fn, void* ctx) {
    send_fn = fn;
    send_ctx = ctx;
  }

  // Choose which ECU to talk to (11-bit CAN IDs). Ignored while a job runs. Default is the BMS.
  bool set_ids(uint16_t req, uint16_t resp) {
    if (busy() || req > 0x7FF || resp > 0x7FF) {
      return false;
    }
    req_id = req;
    resp_id = resp;
    return true;
  }
  uint16_t request_id() const { return req_id; }
  uint16_t response_id() const { return resp_id; }

  // Called from the web server task: the job starts on the next poll()
  bool request_dtc();
  // ride_session: send no 10 03 and no unlock, scan inside the session (and Security Access) already open.
  // A 10 03 makes the BMS drop the unlock, so this is the way to see which IDs Lv1 opens.
  bool request_scan(uint16_t from, uint16_t to, ScanKind kind = ScanKind::Did, bool unlock_first = false,
                    bool ride_session = false);
  bool request_raw(const uint8_t* bytes, uint8_t len);
  bool request_unlock();  // Security Access level 1: 27 01 -> key -> 27 02
  void request_stop() { stop_req = true; }
  void set_keepalive(bool on) { keepalive = on; }
  bool keepalive_on() const { return keepalive; }
  void request_clear_log() { clear_req = true; }

  // Called from the CAN loop
  void poll(unsigned long now);
  bool on_frame(const CAN_frame& f, unsigned long now);  // true if it was 0x613

  bool busy() const { return job != Job::None || pending_job != Job::None; }
  const char* log_text() const { return log_buf; }
  uint16_t log_length() const { return log_len; }
  uint16_t scan_current() const { return scan_did; }
  uint16_t scan_last() const { return scan_to; }
  static void format_dtc(const uint8_t* rec3, char* out);  // 3 DTC bytes -> "P0A7D-00"
  // Security Access level 1 key = HMAC-SHA1(secret, seed) truncated to 16 bytes.
  static void compute_key(const uint8_t* seed, uint16_t seed_len, uint8_t out16[16]);

 private:
  void logf(const char* fmt, ...);
  void log_hex(const uint8_t* d, uint16_t n);
  void send_request(const uint8_t* d, uint8_t n, unsigned long now, uint16_t timeout_ms);
  void send_isotp(const uint8_t* d, uint16_t n, unsigned long now, uint16_t timeout_ms);  // single or multi-frame
  void send_raw_frame(const uint8_t* d8);
  void on_response(const uint8_t* d, uint16_t n, unsigned long now);
  void next_step(unsigned long now);
  enum class SeedResult : uint8_t { KeySent, AlreadyOpen, Failed };
  SeedResult handle_seed(const uint8_t* d, uint16_t n, uint8_t nrc, bool negative, unsigned long now);
  bool handle_key(const uint8_t* d, uint16_t n, uint8_t nrc, bool negative);
  void handle_scan_answer(const uint8_t* d, uint16_t n, uint8_t nrc, bool negative);
  const char* scan_label() const;
  void finish(const char* why);

  SendFn send_fn = nullptr;
  void* send_ctx = nullptr;
  uint16_t req_id = REQ_ID;
  uint16_t resp_id = RESP_ID;

  volatile Job pending_job = Job::None;
  volatile bool stop_req = false;
  volatile bool clear_req = false;
  uint16_t req_from = 0, req_to = 0;
  ScanKind req_kind = ScanKind::Did;
  bool req_unlock = false;
  bool req_ride = false;
  volatile bool keepalive = false;
  uint8_t req_raw[7] = {0};
  uint8_t req_raw_len = 0;

  Job job = Job::None;
  uint8_t step = 0;
  bool waiting = false;
  unsigned long deadline = 0;
  unsigned long last_tester_present = 0;
  uint8_t last_sid = 0;
  uint16_t scan_did = 0, scan_to = 0;
  ScanKind scan_kind = ScanKind::Did;
  bool scan_unlock = false;
  bool scan_ride = false;
  uint32_t n_exists = 0;  // RID / IO scan: refused with an NRC that means "it exists" (12, 13, 22, 24, 7E...)
  uint16_t n_logged = 0;  // RID / IO scan: lines logged for refusals, capped so the log does not fill up
  uint16_t consecutive_timeouts = 0;
  uint32_t n_positive = 0, n_denied = 0, n_out_of_range = 0, n_other_neg = 0, n_timeout = 0;

  // ISO-TP reassembly
  uint8_t rx_buf[RX_MAX];
  uint16_t rx_total = 0, rx_have = 0;
  uint8_t rx_seq = 0;
  bool rx_active = false;

  // ISO-TP multi-frame transmit (for the 18-byte 27 02 + key request)
  uint8_t tx_buf[32];
  uint16_t tx_len = 0, tx_off = 0;
  uint8_t tx_seq = 0;
  bool tx_active = false;

  char log_buf[LOG_SIZE + 1] = {0};
  volatile uint16_t log_len = 0;
  bool log_full = false;
};

#endif
