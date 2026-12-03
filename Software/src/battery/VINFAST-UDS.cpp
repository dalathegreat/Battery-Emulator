#include "VINFAST-UDS.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace {
const uint16_t TIMEOUT_SESSION_MS = 1000;
const uint16_t TIMEOUT_DTC_MS = 2000;
const uint16_t TIMEOUT_DID_MS = 200;
const uint16_t TIMEOUT_RAW_MS = 2000;
const uint16_t TIMEOUT_PENDING_MS = 5000;  // after NRC 0x78 "response pending"
const uint16_t TESTER_PRESENT_MS = 2000;
const uint16_t SCAN_GIVE_UP_TIMEOUTS = 20;  // in a row: the BMS is not answering

const uint16_t TIMEOUT_UNLOCK_MS = 1000;  // seed and key-exchange answers

// Embedded secret for VinFast diagnostic Security Access level 1 (service 0x27),
// recovered from the manufacturer udsDll (platform VFe34). key = HMAC-SHA1(secret, seed)[:16].
const uint8_t SA1_SECRET[8] = {0x0A, 0xBA, 0x22, 0x10, 0x69, 0x38, 0xB4, 0xC7};

// --- Small, self-contained SHA-1 and HMAC-SHA1 (so it builds on the host tests and the ESP32) ---
struct Sha1 {
  uint32_t h[5];
  uint64_t len;
  uint8_t buf[64];
  uint8_t n;
  void init() {
    h[0] = 0x67452301;
    h[1] = 0xEFCDAB89;
    h[2] = 0x98BADCFE;
    h[3] = 0x10325476;
    h[4] = 0xC3D2E1F0;
    len = 0;
    n = 0;
  }
  static uint32_t rol(uint32_t v, int b) { return (v << b) | (v >> (32 - b)); }
  void block(const uint8_t* p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
      w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    }
    for (int i = 16; i < 80; i++) {
      w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
      uint32_t f, k;
      if (i < 20) {
        f = (b & c) | (~b & d);
        k = 0x5A827999;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDC;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
      }
      uint32_t t = rol(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = rol(b, 30);
      b = a;
      a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
  }
  void update(const uint8_t* p, uint32_t l) {
    len += l;
    while (l) {
      uint8_t take = (uint8_t)(64 - n < l ? 64 - n : l);
      memcpy(buf + n, p, take);
      n += take;
      p += take;
      l -= take;
      if (n == 64) {
        block(buf);
        n = 0;
      }
    }
  }
  void final(uint8_t out[20]) {
    uint64_t bits = len * 8;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0;
    while (n != 56) {
      update(&zero, 1);
    }
    uint8_t lb[8];
    for (int i = 0; i < 8; i++) {
      lb[i] = (uint8_t)(bits >> (56 - i * 8));
    }
    update(lb, 8);
    for (int i = 0; i < 5; i++) {
      out[i * 4] = (uint8_t)(h[i] >> 24);
      out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
      out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
      out[i * 4 + 3] = (uint8_t)h[i];
    }
  }
};

void hmac_sha1(const uint8_t* key, uint16_t key_len, const uint8_t* msg, uint16_t msg_len, uint8_t out[20]) {
  uint8_t k[64] = {0};
  if (key_len > 64) {
    Sha1 s;
    s.init();
    s.update(key, key_len);
    s.final(k);  // 20 bytes, rest already 0
  } else {
    memcpy(k, key, key_len);
  }
  uint8_t ipad[64], opad[64];
  for (int i = 0; i < 64; i++) {
    ipad[i] = k[i] ^ 0x36;
    opad[i] = k[i] ^ 0x5C;
  }
  uint8_t inner[20];
  Sha1 s;
  s.init();
  s.update(ipad, 64);
  s.update(msg, msg_len);
  s.final(inner);
  s.init();
  s.update(opad, 64);
  s.update(inner, 20);
  s.final(out);
}

const char* nrc_name(uint8_t nrc) {
  switch (nrc) {
    case 0x10:
      return "generalReject";
    case 0x11:
      return "serviceNotSupported";
    case 0x12:
      return "subFunctionNotSupported";
    case 0x13:
      return "incorrectMessageLength";
    case 0x22:
      return "conditionsNotCorrect";
    case 0x31:
      return "requestOutOfRange";
    case 0x24:
      return "requestSequenceError";
    case 0x33:
      return "securityAccessDenied";
    case 0x35:
      return "invalidKey";
    case 0x36:
      return "exceededNumberOfAttempts";
    case 0x37:
      return "requiredTimeDelayNotExpired";
    case 0x7E:
      return "subFunctionNotSupportedInActiveSession";
    case 0x7F:
      return "serviceNotSupportedInActiveSession";
    default:
      return "";
  }
}
}  // namespace

void VinFastUds::format_dtc(const uint8_t* r, char* out) {
  static const char letters[] = "PCBU";
  snprintf(out, 12, "%c%X%X%02X-%02X", letters[r[0] >> 6], (r[0] >> 4) & 3, r[0] & 0x0F, r[1], r[2]);
}

void VinFastUds::compute_key(const uint8_t* seed, uint16_t seed_len, uint8_t out16[16]) {
  uint8_t digest[20];
  hmac_sha1(SA1_SECRET, sizeof(SA1_SECRET), seed, seed_len, digest);
  memcpy(out16, digest, 16);
}

bool VinFastUds::request_dtc() {
  if (busy()) {
    return false;
  }
  pending_job = Job::Dtc;
  return true;
}

bool VinFastUds::request_scan(uint16_t from, uint16_t to, ScanKind kind, bool unlock_first, bool ride_session) {
  if (busy() || to < from) {
    return false;
  }
  req_from = from;
  req_to = to;
  req_kind = kind;
  req_unlock = unlock_first && !ride_session;
  req_ride = ride_session;
  pending_job = Job::Scan;
  return true;
}

bool VinFastUds::request_raw(const uint8_t* bytes, uint8_t len) {
  if (busy() || len == 0 || len > 7) {
    return false;
  }
  memcpy(req_raw, bytes, len);
  req_raw_len = len;
  pending_job = Job::Raw;
  return true;
}

bool VinFastUds::request_unlock() {
  if (busy()) {
    return false;
  }
  pending_job = Job::Unlock;
  return true;
}

void VinFastUds::logf(const char* fmt, ...) {
  if (log_full) {
    return;
  }
  uint16_t len = log_len;
  va_list ap;
  va_start(ap, fmt);
  const int n = vsnprintf(log_buf + len, LOG_SIZE + 1 - len, fmt, ap);
  va_end(ap);
  if (n < 0) {
    return;
  }
  if (len + n >= LOG_SIZE - 40) {
    len = (uint16_t)(LOG_SIZE - 40);
    const int m = snprintf(log_buf + len, 41, "\n... log full, press Clear log ...\n");
    log_len = (uint16_t)(len + (m > 0 ? m : 0));
    log_full = true;
    return;
  }
  log_len = (uint16_t)(len + n);
}

void VinFastUds::log_hex(const uint8_t* d, uint16_t n) {
  for (uint16_t i = 0; i < n; i++) {
    logf("%02X ", d[i]);
  }
}

void VinFastUds::send_raw_frame(const uint8_t* d8) {
  if (!send_fn) {
    return;
  }
  CAN_frame f = {.FD = false, .ext_ID = false, .DLC = 8, .ID = req_id, .data = {0}};
  memcpy(f.data.u8, d8, 8);
  send_fn(send_ctx, f);
}

void VinFastUds::send_request(const uint8_t* d, uint8_t n, unsigned long now, uint16_t timeout_ms) {
  uint8_t f[8] = {0};
  f[0] = n;  // single frame
  memcpy(&f[1], d, n);
  send_raw_frame(f);
  last_sid = d[0];
  waiting = true;
  rx_active = false;
  deadline = now + timeout_ms;
}

void VinFastUds::send_isotp(const uint8_t* d, uint16_t n, unsigned long now, uint16_t timeout_ms) {
  last_sid = d[0];
  waiting = true;
  rx_active = false;
  tx_active = false;
  deadline = now + timeout_ms;
  if (n <= 7) {
    uint8_t f[8] = {0};
    f[0] = (uint8_t)n;  // single frame
    memcpy(&f[1], d, n);
    send_raw_frame(f);
    return;
  }
  // First frame, then wait for the BMS flow control (0x30) before the consecutive frames.
  if (n > sizeof(tx_buf)) {
    n = sizeof(tx_buf);
  }
  memcpy(tx_buf, d, n);
  tx_len = n;
  uint8_t f[8];
  f[0] = (uint8_t)(0x10 | ((n >> 8) & 0x0F));
  f[1] = (uint8_t)(n & 0xFF);
  memcpy(&f[2], tx_buf, 6);
  send_raw_frame(f);
  tx_off = 6;
  tx_seq = 1;
  tx_active = true;
}

bool VinFastUds::on_frame(const CAN_frame& f, unsigned long now) {
  if (f.ID != resp_id || f.ext_ID) {
    return false;
  }
  const uint8_t* d = f.data.u8;
  const uint8_t pci = d[0] >> 4;
  if (pci == 0) {  // single frame
    uint8_t n = d[0] & 0x0F;
    if (n > 7) {
      n = 7;
    }
    rx_active = false;
    on_response(&d[1], n, now);
  } else if (pci == 1) {  // first frame
    rx_total = (uint16_t)(((d[0] & 0x0F) << 8) | d[1]);
    if (rx_total > RX_MAX) {
      rx_total = RX_MAX;  // keep the start, drop the rest
    }
    rx_have = rx_total < 6 ? rx_total : 6;
    memcpy(rx_buf, &d[2], rx_have);
    rx_seq = 1;
    rx_active = true;
    const uint8_t fc[8] = {0x30, 0x00, 0x00, 0, 0, 0, 0, 0};  // continue, no block limit, no gap
    send_raw_frame(fc);
    if (waiting) {
      deadline = now + TIMEOUT_DTC_MS;
    }
  } else if (pci == 3 && tx_active) {  // flow control for our multi-frame transmit
    const uint8_t fs = d[0] & 0x0F;
    if (fs == 1) {  // wait
      if (waiting) {
        deadline = now + TIMEOUT_UNLOCK_MS;
      }
      return true;
    }
    if (fs != 0) {  // overflow / abort
      logf("  (flow control %02X from BMS, transmit aborted)\n", d[0]);
      tx_active = false;
      return true;
    }
    // Clear to send: send every remaining consecutive frame back to back.
    while (tx_off < tx_len) {
      uint8_t cf[8] = {0};
      cf[0] = (uint8_t)(0x20 | (tx_seq & 0x0F));
      uint16_t take = (uint16_t)(tx_len - tx_off);
      if (take > 7) {
        take = 7;
      }
      memcpy(&cf[1], tx_buf + tx_off, take);
      send_raw_frame(cf);
      tx_off += take;
      tx_seq++;
    }
    tx_active = false;
    if (waiting) {
      deadline = now + TIMEOUT_UNLOCK_MS;  // now wait for the service answer
    }
  } else if (pci == 2 && rx_active) {  // consecutive frame
    if ((d[0] & 0x0F) != (rx_seq & 0x0F)) {
      logf("  (ISO-TP sequence error, answer dropped)\n");
      rx_active = false;
      return true;
    }
    rx_seq++;
    uint16_t take = (uint16_t)(rx_total - rx_have);
    if (take > 7) {
      take = 7;
    }
    memcpy(rx_buf + rx_have, &d[1], take);
    rx_have += take;
    if (rx_have >= rx_total) {
      rx_active = false;
      on_response(rx_buf, rx_total, now);
    }
  }
  return true;
}

const char* VinFastUds::scan_label() const {
  switch (scan_kind) {
    case ScanKind::Rid:
      return "RID";
    case ScanKind::Io:
      return "IO-DID";
    default:
      return "DID";
  }
}

VinFastUds::SeedResult VinFastUds::handle_seed(const uint8_t* d, uint16_t n, uint8_t nrc, bool negative,
                                               unsigned long now) {
  if (negative) {
    logf("Request seed (27 01): refused, NRC %02X %s\n", nrc, nrc_name(nrc));
    return SeedResult::Failed;
  }
  if (n < 3 || d[0] != 0x67 || d[1] != 0x01) {
    logf("Request seed (27 01): unexpected answer ");
    log_hex(d, n);
    logf("\n");
    return SeedResult::Failed;
  }
  const uint16_t seed_len = (uint16_t)(n - 2);
  logf("Seed (%u bytes): ", seed_len);
  log_hex(&d[2], seed_len);
  logf("\n");
  uint8_t all_zero = 0;
  for (uint16_t i = 0; i < seed_len; i++) {
    all_zero |= d[2 + i];
  }
  if (all_zero == 0) {
    logf("Seed is all zero: already unlocked, or not in a session that allows 27. Nothing to send.\n");
    return SeedResult::AlreadyOpen;
  }
  if (seed_len != 16) {
    logf("Note: expected a 16-byte seed, got %u. Sending the key over the received length.\n", seed_len);
  }
  uint8_t key[16];
  compute_key(&d[2], seed_len, key);
  logf("Key (16 bytes): ");
  log_hex(key, 16);
  logf("\n");
  uint8_t msg[18];
  msg[0] = 0x27;
  msg[1] = 0x02;
  memcpy(&msg[2], key, 16);
  send_isotp(msg, 18, now, TIMEOUT_UNLOCK_MS);
  return SeedResult::KeySent;
}

bool VinFastUds::handle_key(const uint8_t* d, uint16_t n, uint8_t nrc, bool negative) {
  if (!negative && n >= 2 && d[0] == 0x67 && d[1] == 0x02) {
    logf("Send key (27 02): OK, security access level 1 UNLOCKED.\n");
    return true;
  }
  if (negative) {
    logf("Send key (27 02): refused, NRC %02X %s%s\n", nrc, nrc_name(nrc),
         nrc == 0x35   ? " (wrong key)"
         : nrc == 0x36 ? " (too many tries, locked out)"
                       : "");
  } else {
    logf("Send key (27 02): unexpected answer ");
    log_hex(d, n);
    logf("\n");
  }
  return false;
}

void VinFastUds::handle_scan_answer(const uint8_t* d, uint16_t n, uint8_t nrc, bool negative) {
  static const uint16_t MAX_REFUSAL_LINES = 300;
  const uint8_t sid = scan_kind == ScanKind::Rid ? 0x31 : scan_kind == ScanKind::Io ? 0x2F : 0x22;
  if (!negative && d[0] == (uint8_t)(sid + 0x40)) {
    n_positive++;
    if (scan_kind == ScanKind::Did) {
      if (n < 3) {
        return;
      }
      logf("DID %02X%02X (%u bytes): ", d[1], d[2], n - 3);
      log_hex(&d[3], (uint16_t)(n - 3));
      logf("| ");
      for (uint16_t i = 3; i < n; i++) {
        logf("%c", (d[i] >= 0x20 && d[i] < 0x7F) ? d[i] : '.');
      }
      logf("\n");
    } else {
      logf("%s %04X: EXISTS, answer ", scan_label(), scan_did);
      log_hex(d, n);
      logf("\n");
    }
    return;
  }
  if (negative && nrc == 0x31) {
    n_out_of_range++;  // this ID does not exist
    return;
  }
  if (negative && nrc == 0x33) {
    n_denied++;
    logf("%s %04X: securityAccessDenied (exists, needs a higher 27 level)\n", scan_label(), scan_did);
    return;
  }
  if (scan_kind == ScanKind::Did) {
    n_other_neg++;
    if (n_other_neg <= 10) {
      logf("DID %04X: ", scan_did);
      log_hex(d, n);
      logf("%s\n", negative ? nrc_name(nrc) : "");
    }
    return;
  }
  // RID / IO-DID: any other NRC than 31 usually means the ID is known to the ECU but the request was
  // refused (wrong sub-function or length, routine not started yet, conditions not met...).
  if (negative && (nrc == 0x11 || nrc == 0x7F)) {
    n_other_neg++;  // service itself not available: counted, the summary says so
    if (n_other_neg <= 3) {
      logf("%s %04X: %02X %s (service not available in this session)\n", scan_label(), scan_did, nrc, nrc_name(nrc));
    }
    return;
  }
  n_exists++;
  if (n_logged < MAX_REFUSAL_LINES) {
    n_logged++;
    logf("%s %04X: exists? ", scan_label(), scan_did);
    log_hex(d, n);
    if (negative) {
      logf("NRC %02X %s", nrc, nrc_name(nrc));
    }
    logf("\n");
  } else if (n_logged == MAX_REFUSAL_LINES) {
    n_logged++;
    logf("(more refusals not logged, see the counts at the end)\n");
  }
}

void VinFastUds::on_response(const uint8_t* d, uint16_t n, unsigned long now) {
  if (n == 0) {
    return;
  }
  if (!waiting) {
    if (job == Job::None) {
      logf("Unrequested answer: ");
      log_hex(d, n);
      logf("\n");
    }
    return;
  }
  if (d[0] == 0x7F && n >= 3 && d[2] == 0x78) {
    deadline = now + TIMEOUT_PENDING_MS;  // BMS is busy, keep waiting
    return;
  }
  waiting = false;
  consecutive_timeouts = 0;
  const bool negative = d[0] == 0x7F && n >= 3;
  const uint8_t nrc = negative ? d[2] : 0;

  switch (job) {
    case Job::Dtc:
    case Job::Scan:
      if (step == 0) {  // 10 03
        if (negative) {
          logf("Extended session (10 03): refused, NRC %02X %s. Going on in the default session.\n", nrc,
               nrc_name(nrc));
        } else {
          logf("Extended session (10 03): OK\n");
        }
        step = (job == Job::Scan && scan_unlock) ? 2 : 1;
        next_step(now);
        return;
      }
      if (job == Job::Scan && step == 2) {  // answer to 27 01
        const SeedResult r = handle_seed(d, n, nrc, negative, now);
        if (r == SeedResult::KeySent) {
          step = 3;
          return;
        }
        if (r == SeedResult::Failed) {
          logf("Scanning without security access.\n");
        }
        step = 1;
        next_step(now);
        return;
      }
      if (job == Job::Scan && step == 3) {  // answer to 27 02
        if (handle_key(d, n, nrc, negative)) {
          keepalive = true;
        } else {
          logf("Scanning without security access.\n");
        }
        step = 1;
        next_step(now);
        return;
      }
      if (job == Job::Dtc) {
        if (negative) {
          logf("Read DTC (19 02 FF): refused, NRC %02X %s\n", nrc, nrc_name(nrc));
        } else if (n >= 3 && d[0] == 0x59) {
          const uint16_t count = (uint16_t)((n - 3) / 4);
          logf("Read DTC (19 02 FF): status mask %02X, %u DTC(s)\n", d[2], count);
          for (uint16_t i = 0; i < count; i++) {
            const uint8_t* r = &d[3 + 4 * i];
            char code[12];
            format_dtc(r, code);
            const uint8_t st = r[3];
            logf("  %s  raw %02X%02X%02X  status %02X%s%s%s%s\n", code, r[0], r[1], r[2], st,
                 (st & 0x01) ? " testFailed" : "", (st & 0x04) ? " pending" : "", (st & 0x08) ? " confirmed" : "",
                 (st & 0x80) ? " warningLamp" : "");
          }
        } else {
          logf("Read DTC: unexpected answer ");
          log_hex(d, n);
          logf("\n");
        }
        finish("done");
        return;
      }
      handle_scan_answer(d, n, nrc, negative);
      if (scan_did >= scan_to) {
        finish("done");
        return;
      }
      scan_did++;
      next_step(now);
      return;
    case Job::Raw:
      logf("Answer: ");
      log_hex(d, n);
      if (negative) {
        logf(" (negative, NRC %02X %s)", nrc, nrc_name(nrc));
      }
      logf("\n");
      finish("done");
      return;
    case Job::Unlock:
      if (step == 0) {  // 10 03
        if (negative) {
          logf("Extended session (10 03): refused, NRC %02X %s. Trying 27 01 anyway.\n", nrc, nrc_name(nrc));
        } else {
          logf("Extended session (10 03): OK\n");
        }
        step = 1;
        next_step(now);
        return;
      }
      if (step == 1) {  // answer to 27 01 (request seed)
        const SeedResult r = handle_seed(d, n, nrc, negative, now);
        if (r == SeedResult::KeySent) {
          step = 2;
          return;
        }
        if (r == SeedResult::AlreadyOpen) {
          keepalive = true;
        }
        finish(r == SeedResult::AlreadyOpen ? "done" : "failed");
        return;
      }
      // step 2: answer to 27 02 (send key)
      if (handle_key(d, n, nrc, negative)) {
        keepalive = true;
        logf("Keeping the session open (3E 80 every 2 s) for manual requests. Press 'Keep session off' to stop.\n");
        finish("done");
      } else {
        finish("failed");
      }
      return;
    default:
      return;
  }
}

void VinFastUds::next_step(unsigned long now) {
  switch (job) {
    case Job::Dtc:
    case Job::Scan:
      if (step == 0) {
        const uint8_t r[] = {0x10, 0x03};
        send_request(r, 2, now, TIMEOUT_SESSION_MS);
      } else if (job == Job::Dtc) {
        const uint8_t r[] = {0x19, 0x02, 0xFF};
        send_request(r, 3, now, TIMEOUT_DTC_MS);
      } else if (step == 2) {
        const uint8_t r[] = {0x27, 0x01};  // request seed
        send_request(r, 2, now, TIMEOUT_UNLOCK_MS);
      } else {
        if (now - last_tester_present >= TESTER_PRESENT_MS) {
          last_tester_present = now;
          const uint8_t tp[8] = {0x02, 0x3E, 0x80, 0, 0, 0, 0, 0};  // keep the session, no answer
          send_raw_frame(tp);
        }
        const uint8_t hi = (uint8_t)(scan_did >> 8), lo = (uint8_t)(scan_did & 0xFF);
        if (scan_kind == ScanKind::Rid) {
          // 31 03 = requestRoutineResults: only asks, never starts a routine
          const uint8_t r[] = {0x31, 0x03, hi, lo};
          send_request(r, 4, now, TIMEOUT_DID_MS);
        } else if (scan_kind == ScanKind::Io) {
          // 2F .. 00 = returnControlToECU: hands control back, never forces an output
          const uint8_t r[] = {0x2F, hi, lo, 0x00};
          send_request(r, 4, now, TIMEOUT_DID_MS);
        } else {
          const uint8_t r[] = {0x22, hi, lo};
          send_request(r, 3, now, TIMEOUT_DID_MS);
        }
      }
      break;
    case Job::Raw:
      send_request(req_raw, req_raw_len, now, TIMEOUT_RAW_MS);
      break;
    case Job::Unlock:
      if (step == 0) {
        const uint8_t r[] = {0x10, 0x03};
        send_request(r, 2, now, TIMEOUT_SESSION_MS);
      } else if (step == 1) {
        const uint8_t r[] = {0x27, 0x01};  // request seed
        send_request(r, 2, now, TIMEOUT_UNLOCK_MS);
      }
      break;
    default:
      break;
  }
}

void VinFastUds::finish(const char* why) {
  if (job == Job::Scan) {
    if (scan_kind == ScanKind::Did) {
      logf(
          "Scan %s at DID %04X: %lu answered, %lu security denied, %lu out of range, %lu other refusals, %lu "
          "timeouts\n",
          why, scan_did, (unsigned long)n_positive, (unsigned long)n_denied, (unsigned long)n_out_of_range,
          (unsigned long)n_other_neg, (unsigned long)n_timeout);
    } else {
      logf(
          "Scan %s %s at %04X: %lu EXISTS (positive), %lu exists-but-refused, %lu security denied, %lu not "
          "present (NRC 31), %lu service not available, %lu timeouts\n",
          scan_label(), why, scan_did, (unsigned long)n_positive, (unsigned long)n_exists, (unsigned long)n_denied,
          (unsigned long)n_out_of_range, (unsigned long)n_other_neg, (unsigned long)n_timeout);
      if (n_other_neg > 0 && n_positive + n_exists + n_denied + n_out_of_range == 0) {
        logf(scan_ride ? "The BMS refuses the service itself here: the session or unlock may have dropped. Press "
                         "Unlock Lv1 again, then scan.\n"
                       : "The BMS refuses the service itself here: try with 'Unlock Lv1 first' ticked.\n");
      }
    }
  } else {
    logf("-- %s\n", why);
  }
  logf("\n");
  job = Job::None;
  waiting = false;
  rx_active = false;
  tx_active = false;
}

void VinFastUds::poll(unsigned long now) {
  if (clear_req) {
    clear_req = false;
    log_len = 0;
    log_buf[0] = '\0';
    log_full = false;
  }
  if (stop_req) {
    stop_req = false;
    pending_job = Job::None;
    if (job != Job::None) {
      finish("stopped by user");
    }
  }
  if (job == Job::None && pending_job != Job::None) {
    job = pending_job;
    step = 0;
    consecutive_timeouts = 0;
    n_positive = n_denied = n_out_of_range = n_other_neg = n_timeout = n_exists = 0;
    n_logged = 0;
    last_tester_present = now;
    switch (job) {
      case Job::Dtc:
        logf("== Read DTC (0x%03X -> 0x%03X)\n", req_id, resp_id);
        break;
      case Job::Scan:
        scan_did = req_from;
        scan_to = req_to;
        scan_kind = req_kind;
        scan_unlock = req_unlock;
        scan_ride = req_ride;
        logf("== Scan %s %04X..%04X%s (0x%03X -> 0x%03X)%s\n", scan_label(), req_from, req_to,
             scan_kind == ScanKind::Rid  ? " with 31 03 (results only, no start)"
             : scan_kind == ScanKind::Io ? " with 2F .. 00 (return control, no output forced)"
                                         : " with 22",
             req_id, resp_id,
             scan_ride     ? ", current session (no 10 03, no unlock)"
             : scan_unlock ? ", unlock Lv1 first"
                           : "");
        if (scan_ride) {
          // Skip 10 03 and 27: they would reset the Security Access the user opened.
          logf("Using the session already open%s. 3E 80 is sent every 2 s during the scan.\n",
               keepalive ? " (kept open by 3E 80)" : ", but 'Keep session on' is OFF: it may have timed out");
          keepalive = true;
          step = 1;
        }
        break;
      case Job::Raw:
        logf("== Raw request: ");
        log_hex(req_raw, req_raw_len);
        logf("\n");
        step = 1;
        break;
      case Job::Unlock:
        logf("== Unlock Security Access level 1 (0x%03X -> 0x%03X)\n", req_id, resp_id);
        break;
      default:
        break;
    }
    pending_job = Job::None;
    next_step(now);
    return;
  }
  if (job == Job::None) {
    if (keepalive && now - last_tester_present >= TESTER_PRESENT_MS) {
      last_tester_present = now;
      const uint8_t tp[8] = {0x02, 0x3E, 0x80, 0, 0, 0, 0, 0};
      send_raw_frame(tp);
    }
    return;
  }
  if (!waiting || (long)(now - deadline) < 0) {
    return;
  }
  // Timeout
  waiting = false;
  rx_active = false;
  consecutive_timeouts++;
  n_timeout++;
  if (job == Job::Raw) {
    logf("No answer within %u ms\n", TIMEOUT_RAW_MS);
    finish("done");
    return;
  }
  if (step == 0) {
    logf("Extended session (10 03): no answer. Going on in the default session.\n");
    step = (job == Job::Scan && scan_unlock) ? 2 : 1;
    next_step(now);
    return;
  }
  if (job == Job::Dtc) {
    logf("Read DTC (19 02 FF): no answer. Is the BMS awake (KL15) and on this CAN bus?\n");
    finish("failed");
    return;
  }
  if (job == Job::Unlock) {
    logf("No answer to the %s. Is the BMS awake and does it allow 27 on this bus?\n",
         step == 1 ? "seed request (27 01)" : "key (27 02)");
    finish("failed");
    return;
  }
  if (step == 2 || step == 3) {
    logf("No answer to the %s. Scanning without security access.\n",
         step == 2 ? "seed request (27 01)" : "key (27 02)");
    step = 1;
    consecutive_timeouts = 0;
    next_step(now);
    return;
  }
  if (consecutive_timeouts >= SCAN_GIVE_UP_TIMEOUTS) {
    logf("No answer to %u requests in a row, BMS not answering.\n", SCAN_GIVE_UP_TIMEOUTS);
    finish("stopped");
    return;
  }
  if (scan_did >= scan_to) {
    finish("done");
    return;
  }
  scan_did++;
  next_step(now);
}
