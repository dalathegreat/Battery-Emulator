#include "logging.h"
#include "../../datalayer/datalayer.h"
#include "../sdcard/sdcard.h"
#include "system_clock.h"
#include "time_format.h"

#include <WiFi.h>
#include <WiFiUdp.h>
#include "../network/hostname.h"        // active_hostname()
#include "../network/network_status.h"  // network_connected()

#define MAX_LINE_LENGTH_PRINTF 128

/* General log lines are stamped with the uptime, and once the clock is valid with the time in UTC,
   without the year: 11.29 21:20:00.123. Syslog lines get it in full as their RFC 5424 TIMESTAMP,
   2026-11-29T21:20:00.123Z. Small flash devices stick to the uptime, and leave syslog's time to the
   syslog server. The stamps are always UTC, with no timezone or DST: showing local time is up to
   the UI, or to the syslog server. */
#ifndef SMALL_FLASH_DEVICE
static constexpr bool UTC_STAMPS = true;
#else
static constexpr bool UTC_STAMPS = false;
#endif  // SMALL_FLASH_DEVICE
#define MAX_LENGTH_TIME_STR (UTC_STAMPS ? 20 : 14)

// The clock a log line is stamped with: UTC ms, 0 while it is not valid
static uint64_t log_clock_ms() {
  return UTC_STAMPS ? clock_utc_ms() : 0;
}

bool previous_message_was_newline = true;

// ---- USB debug-log sink ----
// Writes only when the TX ring buffer has room. This path runs in the core task
// (and others): it must never block on a host that stops draining the port
// (EVENT_TASK_OVERRUN). Lost output is reported with a marker once the port
// recovers, and the marker is always flushed before output resumes so the gap
// is visible at the right place. CAN frame logging has its own equivalent
// implementation of this pattern in comm_can.cpp.
// The drop counter is not atomic; concurrent writers can at worst miscount
// drops slightly, which only affects the marker, never the data path.
static uint32_t usb_log_chunks_dropped = 0;

static void usb_log_write(const uint8_t* buffer, size_t size) {
  static const char marker[] = "\n[USB log output dropped, host not draining port]\n";
  size_t needed = size;
  if (usb_log_chunks_dropped > 0) {
    needed += sizeof(marker) - 1;
  }
  if ((size_t)Serial.availableForWrite() < needed) {
    usb_log_chunks_dropped++;
    return;
  }
  if (usb_log_chunks_dropped > 0) {
    Serial.write((const uint8_t*)marker, sizeof(marker) - 1);
    usb_log_chunks_dropped = 0;
  }
  Serial.write(buffer, size);
}

// ---- Remote syslog sink ----
std::string syslog_ip;
uint16_t syslog_port = 514;
uint8_t syslog_facility = 1;  // 1 = user-level

static const uint8_t SYSLOG_DEFAULT_SEVERITY = 7;  // debug — for messages without an event level
static int syslog_next_severity = -1;              // -1 = use default; set per-line by set_next_severity()
static WiFiUDP syslogUdp;
#define SYSLOG_LINE_MAX 240
static char syslogLine[SYSLOG_LINE_MAX];
static size_t syslogLineLen = 0;

// ---- Syslog queue + sender task ----
// Every assembled line is queued; a dedicated low-priority task does ALL of the UDP sending.
//
// The logging path (which runs in the core task, the MQTT task, arduino_events, ...) therefore
// never touches the network and never blocks -> it cannot cause EVENT_TASK_OVERRUN.
// A single consumer draining a single FIFO also guarantees that lines arrive in order and that
// two tasks can never interleave inside syslogUdp (which produced corrupted packets before).
//
// Lines logged before we have connectivity simply wait in the queue and are sent once the sender
// task sees the link come up. Record layout: [uint8 severity][uint64 UTC ms][task name\0][text\0],
// the UTC ms only with UTC_STAMPS
#define SYSLOG_QUEUE_MAX 4096
#define SYSLOG_MSG_MAX (SYSLOG_LINE_MAX + 24)  // room for the "[boot +N.NNNs] " prefix
static char* syslogQueue = nullptr;
static size_t syslogQueueLen = 0;  // write cursor
static size_t syslogQueuePos = 0;  // read cursor
static uint16_t syslogDropped = 0;

// Guards syslogQueue/Len/Pos only. It is NEVER held while sending, so it is only ever
// owned for a few microseconds (a memcpy) and contention is effectively zero.
static SemaphoreHandle_t syslogMutex = xSemaphoreCreateMutex();

static bool syslog_online(void) {
  // Sendable when connected to a network OR when a client is on our SoftAP.
  return network_connected() || (WiFi.softAPgetStationNum() > 0);
}

// Called ONLY from syslog_task, and never with the mutex held.
static void syslog_send(uint8_t sev, uint64_t utc_ms, const char* proc, const char* msg) {
  if (syslog_ip.empty()) {
    return;
  }
  uint8_t pri = (uint8_t)((syslog_facility & 0x1F) * 8 + (sev & 0x07));
  // When the line was logged. While the clock is not valid, NILVALUE '-' -> the syslog server
  // stamps on receipt.
  const char* timestamp = "-";
  char stamp[25];
  if (UTC_STAMPS && utc_ms != 0) {
    format_utc_timestamp(stamp, sizeof(stamp), utc_ms);
    timestamp = stamp;
  }
  if (syslogUdp.beginPacket(syslog_ip.c_str(), syslog_port)) {
    // RFC 5424: <PRI>1 TIMESTAMP HOSTNAME APP PROCID MSGID MSG
    // APP-NAME carries the FreeRTOS task that produced the line.
    syslogUdp.printf("<%u>1 %s %s %s - - - %s", pri, timestamp, active_hostname().c_str(), proc, msg);
    syslogUdp.endPacket();
  }
}

// Called from the logging path, in whatever task did the logging. Does no I/O.
static void syslog_queue_push(uint8_t sev, const char* msg) {
  // MUST be read here: we are in the caller's task. Reading it in syslog_task
  // would label every line "syslog".
  const char* proc = pcTaskGetName(nullptr);
  if (proc == nullptr || proc[0] == '\0') {
    proc = "-";  // NILVALUE
  }
  size_t plen = strlen(proc);
  const uint64_t utc_ms = log_clock_ms();
  char rec[SYSLOG_MSG_MAX];
  int n;
  if (syslog_online() || utc_ms != 0) {
    n = snprintf(rec, sizeof(rec), "%s", msg);
  } else {
    // No valid clock yet and the server stamps on receipt, so carry the uptime in MSG.
    // Without this, everything logged before the link came up looks simultaneous.
    unsigned long ms = millis();
    n = snprintf(rec, sizeof(rec), "[boot +%lu.%03lus] %s", ms / 1000, ms % 1000, msg);
  }
  if (n < 0 || syslogMutex == nullptr) {
    return;
  }
  // Short timeout: the holder only ever does a memcpy, so this never actually waits.
  if (xSemaphoreTake(syslogMutex, pdMS_TO_TICKS(2)) != pdTRUE) {
    return;
  }

  if (syslogQueue == nullptr) {
    if (syslog_ip.empty()) {
      xSemaphoreGive(syslogMutex);  // no syslog server configured -> never allocate
      return;
    }
    syslogQueue = (char*)malloc(SYSLOG_QUEUE_MAX);
    if (syslogQueue == nullptr) {
      xSemaphoreGive(syslogMutex);  // out of heap -> drop; logging must never be fatal
      return;
    }
  }

  size_t need = 1 + (UTC_STAMPS ? sizeof(utc_ms) : 0) + plen + 1 + (size_t)n + 1;
  if (syslogQueueLen + need > SYSLOG_QUEUE_MAX && syslogQueuePos > 0) {
    // Tail hit the cap but the head is already sent: slide the pending region down.
    memmove(syslogQueue, syslogQueue + syslogQueuePos, syslogQueueLen - syslogQueuePos);
    syslogQueueLen -= syslogQueuePos;
    syslogQueuePos = 0;
  }
  if (syslogQueueLen + need > SYSLOG_QUEUE_MAX) {
    if (syslogDropped < UINT16_MAX) {
      syslogDropped++;  // genuinely full -> keep the earliest lines
    }
    xSemaphoreGive(syslogMutex);
    return;
  }

  syslogQueue[syslogQueueLen++] = (char)sev;
  if (UTC_STAMPS) {
    memcpy(syslogQueue + syslogQueueLen, &utc_ms, sizeof(utc_ms));
    syslogQueueLen += sizeof(utc_ms);
  }
  memcpy(syslogQueue + syslogQueueLen, proc, plen + 1);
  syslogQueueLen += plen + 1;
  memcpy(syslogQueue + syslogQueueLen, rec, n + 1);
  syslogQueueLen += n + 1;
  xSemaphoreGive(syslogMutex);
}

// Pops one record under the lock, then sends it with the lock released.
static void syslog_task(void* arg) {
  char msg[SYSLOG_MSG_MAX];
  char proc[configMAX_TASK_NAME_LEN];
  uint8_t sev = 0;
  uint64_t utc_ms = 0;
  uint16_t dropped = 0;

  for (;;) {
    bool have = false;

    if (syslog_online() && syslogMutex != nullptr && xSemaphoreTake(syslogMutex, pdMS_TO_TICKS(20)) == pdTRUE) {
      if (syslogQueue != nullptr && syslogQueuePos < syslogQueueLen) {
        sev = (uint8_t)syslogQueue[syslogQueuePos++];
        if (UTC_STAMPS) {
          memcpy(&utc_ms, &syslogQueue[syslogQueuePos], sizeof(utc_ms));
          syslogQueuePos += sizeof(utc_ms);
        }
        const char* rec = &syslogQueue[syslogQueuePos];
        snprintf(proc, sizeof(proc), "%s", rec);  // task name
        syslogQueuePos += strlen(rec) + 1;
        rec = &syslogQueue[syslogQueuePos];
        snprintf(msg, sizeof(msg), "%s", rec);  // message; copy out so we can send unlocked
        syslogQueuePos += strlen(rec) + 1;
        have = true;

        if (syslogQueuePos >= syslogQueueLen) {  // drained -> rewind
          syslogQueuePos = 0;
          syslogQueueLen = 0;
          dropped = syslogDropped;
          syslogDropped = 0;
        }
      }
      xSemaphoreGive(syslogMutex);
    }

    if (have) {
      syslog_send(sev, utc_ms, proc, msg);  // UDP happens OUTSIDE the lock
    }
    if (dropped) {
      char note[64];
      snprintf(note, sizeof(note), "syslog queue was full, %u line(s) dropped", dropped);
      syslog_send(4, log_clock_ms(), "syslog", note);  // severity 4 = warning
      dropped = 0;
    }

    // 2 ms between packets paces the boot replay without touching the core loop.
    vTaskDelay(pdMS_TO_TICKS(have ? 2 : 50));
  }
}

// Starts the sender task. Safe to call more than once.
void syslog_start(void) {
  static bool started = false;
  if (!started) {
    started = true;
    xTaskCreate(syslog_task, "syslog", 3072, nullptr, tskIDLE_PRIORITY + 1, nullptr);
  }
}

void Logging::set_next_severity(uint8_t sev) {
  syslog_next_severity = (int)sev;
}

static void syslog_flush_line(void) {
  int sev_override = syslog_next_severity;
  syslog_next_severity = -1;  // consume regardless of outcome
  size_t len = syslogLineLen;
  syslogLineLen = 0;
  if (len == 0) {
    return;
  }
  syslogLine[len] = '\0';
  uint8_t sev = (sev_override >= 0) ? (uint8_t)sev_override : SYSLOG_DEFAULT_SEVERITY;
  syslog_queue_push(sev, syslogLine);
}

static void syslog_emit(const uint8_t* buffer, size_t size) {
  if (!datalayer.system.info.syslog_logging_active) {
    return;
  }
  // No connectivity check: lines logged before the link is up are queued and sent later.
  for (size_t i = 0; i < size; i++) {
    char c = (char)buffer[i];
    if (c == '\r') {
      continue;
    }
    if (c == '\n') {
      syslog_flush_line();
    } else {
      syslogLine[syslogLineLen++] = c;
      if (syslogLineLen >= SYSLOG_LINE_MAX - 1) {
        syslog_flush_line();
      }
    }
  }
}

void Logging::add_timestamp(size_t size) {

  size_t offset =
      datalayer.system.info.logged_can_messages_offset;  // Keeps track of the current position in the buffer
  size_t message_string_size = LOGGED_CAN_MESSAGES_SIZE;
  unsigned long currentTime = millis();
  char* timestr;
  static char timestr_buffer[MAX_LENGTH_TIME_STR];

  if (datalayer.system.info.web_logging_active) {
    /* If web debug is active, we use the debug logging memory directly for writing the timestring */
    if (offset + size + MAX_LENGTH_TIME_STR > message_string_size) {
      offset = 0;
    }
    timestr = datalayer.system.info.logged_can_messages + offset;
  } else {
    timestr = timestr_buffer;
  }

  const uint64_t utc_ms = log_clock_ms();
  int length;
  if (utc_ms != 0) {
    length = format_utc_timestamp(timestr, MAX_LENGTH_TIME_STR, utc_ms, true);  // "11.29 21:20:00.123 "
  } else {
    length = snprintf(timestr, MAX_LENGTH_TIME_STR, "%8lu.%03lu ", currentTime / 1000, currentTime % 1000);
  }
  length = min(MAX_LENGTH_TIME_STR - 1, length);
  offset += length;

  if (datalayer.system.info.web_logging_active) {
    datalayer.system.info.logged_can_messages_offset = offset;  // Update offset in buffer
  }

#ifdef SDCARD
  if (datalayer.system.info.SD_logging_active) {
    add_log_to_buffer((uint8_t*)timestr, length);
  }
#endif

  if (datalayer.system.info.usb_logging_active) {
    usb_log_write((const uint8_t*)timestr, strlen(timestr));
  }
}

size_t Logging::write(const uint8_t* buffer, size_t size) {
  // Check if any logging is enabled at runtime
  if (!datalayer.system.info.web_logging_active && !datalayer.system.info.usb_logging_active &&
#ifdef SDCARD
      !datalayer.system.info.SD_logging_active &&
#endif
      !datalayer.system.info.syslog_logging_active) {
    return 0;
  }

  // If size is 0, we can skip all the processing and just return
  if (size == 0) {
    return 0;
  }

  if (previous_message_was_newline) {
    add_timestamp(size);
  }

#ifdef SDCARD
  if (datalayer.system.info.SD_logging_active) {
    add_log_to_buffer(buffer, size);
  }
#endif

  if (datalayer.system.info.usb_logging_active) {
    usb_log_write(buffer, size);
  }

  syslog_emit(buffer, size);

  if (datalayer.system.info.web_logging_active) {
    char* message_string = datalayer.system.info.logged_can_messages;
    size_t offset =
        datalayer.system.info.logged_can_messages_offset;  // Keeps track of the current position in the buffer
    size_t message_string_size = LOGGED_CAN_MESSAGES_SIZE;

    if (offset + size > message_string_size) {
      offset = 0;
    }
    memcpy(message_string + offset, buffer, size);
    datalayer.system.info.logged_can_messages_offset = offset + size;  // Update offset in buffer
  }

  previous_message_was_newline = buffer[size - 1] == '\n';
  return size;
}

void Logging::printf(const char* fmt, ...) {
  // Check if any logging is enabled at runtime
  if (!datalayer.system.info.web_logging_active && !datalayer.system.info.usb_logging_active &&
#ifdef SDCARD
      !datalayer.system.info.SD_logging_active &&
#endif
      !datalayer.system.info.syslog_logging_active) {
    return;
  }

  if (previous_message_was_newline) {
    add_timestamp(MAX_LINE_LENGTH_PRINTF);
  }

  char* message_string = datalayer.system.info.logged_can_messages;
  size_t message_string_size = LOGGED_CAN_MESSAGES_SIZE;
  size_t offset =
      datalayer.system.info.logged_can_messages_offset;  // Keeps track of the current position in the buffer
  static char buffer[MAX_LINE_LENGTH_PRINTF];
  char* message_buffer;

  if (datalayer.system.info.web_logging_active) {
    /* If web debug is active, we use the debug logging memory directly for writing the output */
    if (offset + MAX_LINE_LENGTH_PRINTF > message_string_size) {
      // Not enough space, reset and start from the beginning
      offset = 0;
    }
    message_buffer = message_string + offset;
  } else {
    message_buffer = buffer;
  }

  va_list args;
  va_start(args, fmt);
  int needed = vsnprintf(message_buffer, MAX_LINE_LENGTH_PRINTF, fmt, args);
  va_end(args);

  // Nothing usable was produced (encoding error, or an empty message)
  if (needed <= 0) {
    return;
  }

  int size = min(MAX_LINE_LENGTH_PRINTF - 1, needed);

  /* vsnprintf returns the length the line WOULD have had, so a larger value means the output
     was truncated and any trailing newline went with it. Terminate the line ourselves. Without
     this previous_message_was_newline stays false, and the next message - which may be logged
     hours later - is appended to this line instead of starting a new one with its own
     timestamp. */
  if (needed >= MAX_LINE_LENGTH_PRINTF) {
    message_buffer[size - 1] = '\n';
  }

#ifdef SDCARD
  if (datalayer.system.info.SD_logging_active) {
    add_log_to_buffer((uint8_t*)message_buffer, size);
  }
#endif

  if (datalayer.system.info.usb_logging_active) {
    usb_log_write((const uint8_t*)message_buffer, size);
  }

  syslog_emit((const uint8_t*)message_buffer, size);

  if (datalayer.system.info.web_logging_active) {
    // Data was already added to buffer, just move offset
    datalayer.system.info.logged_can_messages_offset =
        offset + size;  // Keeps track of the current position in the buffer
  }

  previous_message_was_newline = message_buffer[size - 1] == '\n';
}
