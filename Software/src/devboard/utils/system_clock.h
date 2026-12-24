#ifndef SYSTEM_CLOCK_H
#define SYSTEM_CLOCK_H

#include <stdint.h>

/* The ESP32's system clock, in UTC. Battery Emulator has no network time, so only the inverter sets
   it, from the clock the inverter sends: a Fronius once an hour (Fronius Generic Storage v1 and v2), an SMA
   every 100 ms (the BYD over SMA CAN protocols), a Sungrow every 10 s (BYD HVS/HVM over CAN) or while
   it starts talking to the battery (Sungrow SBRXXX over CAN). Those that send it more often than
   hourly set the clock through HourlyClockSync.
   Until the first time arrives the clock holds no real time, and clock_valid is false.

   A restart of the firmware, such as a reboot, a crash or the inverter's reboot command, keeps the
   clock if it was set in the 2 hours before: the RTC counter runs on through the restart. A power
   cycle starts that counter again, so then the clock waits for NTP or the inverter.

   Time in Battery Emulator is always UTC: the clock is set in UTC, every time it keeps, logs or
   sends is UTC, and no timezone is ever configured. Any timezone or DST handling has to be done in
   the UI. */
extern bool clock_valid;

// Whether NTP set the clock last, rather than the inverter
extern bool clock_from_ntp;

// Sets the clock to a time from NTP, in Unix microseconds, as clock_set_utc() does with the inverter's
bool clock_set_ntp_us(uint64_t utc_us);

// Sets the clock to utc_s, the inverter's time in Unix seconds, and marks it valid. A time before
// 2025 is not a real date but an inverter clock that was never set, so it is ignored, and so is any
// time in the 2 hours after NTP set the clock. Returns whether the clock was set
bool clock_set_utc(uint64_t utc_s);

// The clock in Unix seconds, or 0 while it is not valid
uint64_t clock_utc_s();

// The clock in Unix milliseconds, or 0 while it is not valid
uint64_t clock_utc_ms();

// At startup: after a restart of the firmware, works the time out again from the RTC counter
void clock_restore();

/* For an inverter that sends its time more often than once an hour. The first time it offers sets
   the clock. After that, times are ignored until an hour has passed since one last set it, and then
   the next one does, as if the inverter sent it hourly like a Fronius. Each inverter protocol keeps
   its own, so after a start or a restart of the firmware the first time offered always sets it. */
class HourlyClockSync {
 public:
  // utc_s is the inverter's time, in Unix seconds. Returns whether it set the clock. A time that does
  // not, such as one before 2025, leaves the next one offered to try again
  bool offer(uint64_t utc_s);

 private:
  bool synced = false;     // Whether an offered time has set the clock yet
  uint64_t synced_ms = 0;  // millis64() when one last did
};

#endif
