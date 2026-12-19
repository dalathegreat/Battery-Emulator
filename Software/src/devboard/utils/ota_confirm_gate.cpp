#include "ota_confirm_gate.h"

namespace {

/* Two flags, written from different tasks, and no lock - which is safe here
 * because of what they are, not because it is usually fine.
 *
 * Each transition has exactly one writer (the CHECK side only ever sets `owed`,
 * the WRITE side only ever clears it and sets `taken`), each is a single
 * aligned word, and neither ever moves back. The worst a torn read could do is
 * miss the flag for one pass, and the next pass is a millisecond away.
 */
volatile bool confirmation_owed = false;
volatile bool confirmation_taken = false;

// Same single-writer reasoning: only the write side touches these.
volatile bool write_active = false;
volatile bool write_ended = false;
volatile uint32_t write_end_ms = 0;

}  // namespace

void ota_confirm_check(uint32_t uptime_ms) {
  if (!confirmation_taken && uptime_ms >= OTA_CONFIRM_UPTIME_MS) {
    confirmation_owed = true;
  }
}

void ota_confirm_request(void) {
  if (!confirmation_taken) {
    confirmation_owed = true;
  }
}

bool ota_confirm_take_pending(void) {
  if (!confirmation_owed) {
    return false;
  }
  confirmation_owed = false;
  confirmation_taken = true;
  return true;
}

void ota_confirm_write_begin(void) {
  write_active = true;
}

void ota_confirm_write_end(uint32_t now_ms) {
  write_end_ms = now_ms;
  write_ended = true;
  write_active = false;
}

bool ota_confirm_stall_expected(uint32_t now_ms) {
  return write_active || (write_ended && now_ms - write_end_ms < OTA_CONFIRM_STALL_GRACE_MS);
}

#ifdef UNIT_TEST
void ota_confirm_gate_reset(void) {
  confirmation_owed = false;
  confirmation_taken = false;
  write_active = false;
  write_ended = false;
  write_end_ms = 0;
}
#endif
