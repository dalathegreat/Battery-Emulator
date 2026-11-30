#ifndef SYSTEM_CLOCK_H
#define SYSTEM_CLOCK_H

#include <stdint.h>

/* The ESP32's system clock, in UTC. NTP sets it once an hour while the Wi-Fi station is online (see
   ntp.h, not on small flash devices), and so does a Fronius inverter, from the clock it sends once an
   hour (BYD HVS/HVM over Modbus). NTP wins: the inverter's time is only taken when NTP has not set
   the clock for 2 hours.
   Until the first time arrives the clock holds no real time, and clock_valid is false.

   A restart of the firmware, such as a reboot, a crash or the inverter's reboot command, keeps the
   clock if it was set in the 2 hours before: the RTC counter runs on through the restart. A power
   cycle starts that counter again, so then the clock waits for NTP or the inverter.

   Time in Battery Emulator is always UTC: the clock is set in UTC, every time it keeps, logs or
   sends is UTC, and no timezone is ever configured. Any timezone or DST handling has to be done in
   the UI. */
extern bool clock_valid;

#ifndef SMALL_FLASH_DEVICE
// Whether NTP set the clock last, rather than the inverter
extern bool clock_from_ntp;

// Sets the clock to a time from NTP, in Unix microseconds, as clock_set_utc() does with the inverter's
bool clock_set_ntp_us(uint64_t utc_us);
#else
constexpr bool clock_from_ntp = false;  // Small flash devices have no NTP
#endif  // SMALL_FLASH_DEVICE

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

#endif
