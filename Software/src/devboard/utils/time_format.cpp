#include <stdint.h>
#include <cstdio>
#ifdef UNIT_TEST
#include "WString.h"
#else
#include <Arduino.h>
#endif
#include "time_format.h"

struct TimeBreakdown {
  unsigned long days;
  unsigned long hours;
  unsigned long minutes;
  unsigned long seconds;
};

static TimeBreakdown ms_to_parts(uint64_t ms) {
  uint64_t s = ms / 1000;
  return {
      .days = (unsigned long)(s / 86400),
      .hours = (unsigned long)((s % 86400) / 3600),
      .minutes = (unsigned long)((s % 3600) / 60),
      .seconds = (unsigned long)(s % 60),
  };
}

String format_ms_stamp(uint64_t ms) {
  TimeBreakdown t = ms_to_parts(ms);
  char buf[24];
  snprintf(buf, sizeof(buf), "%lud%02luh%02lum%02lus", t.days, t.hours, t.minutes, t.seconds);
  return buf;
}

// Shows only the significant units: "S seconds", "M minutes, S seconds",
// "H hours, M minutes" or "D days, H hours, M minutes".
String format_ms_string(uint64_t ms) {
  static const char* const unit[] = {"days", "hours", "minutes", "seconds"};
  TimeBreakdown t = ms_to_parts(ms);
  const unsigned long v[] = {t.days, t.hours, t.minutes, t.seconds};
  unsigned i = 0;
  while (i < 3 && v[i] == 0) {
    i++;
  }
  const unsigned last = (i < 2) ? 2 : 3;  // seconds are dropped once hours are shown
  char buf[48];                           // worst case "4294967295 days, 23 hours, 59 minutes, "
  int n = 0;
  for (; i <= last; i++) {
    n += snprintf(buf + n, sizeof(buf) - n, "%lu %s, ", v[i], unit[i]);
  }
  buf[n - 2] = '\0';  // drop the trailing separator
  return buf;
}

// The date is worked out like Howard Hinnant's civil_from_days(), in a fraction of the flash that
// newlib's gmtime_r() takes. There is no local time to work out: Battery Emulator keeps UTC, and the
// UI handles any timezone or DST
int format_utc_timestamp(char* out, size_t size, uint64_t utc_ms, bool log_line) {
  const unsigned long days = utc_ms / 86400000 + 719468;  // Since 0000-03-01, so a leap day ends the year
  const unsigned long era = days / 146097;                // 400 years
  const unsigned long doe = days % 146097;
  const unsigned long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned long mp = (5 * doy + 2) / 153;  // Month, March first
  const unsigned long month = mp < 10 ? mp + 3 : mp - 9;
  const unsigned long day = doy - (153 * mp + 2) / 5 + 1;
  const unsigned long ms = utc_ms % 86400000;
  if (log_line) {
    return snprintf(out, size, "%02lu.%02lu %02lu:%02lu:%02lu.%03lu ", month, day, ms / 3600000, ms / 60000 % 60,
                    ms / 1000 % 60, ms % 1000);
  }
  return snprintf(out, size, "%04lu-%02lu-%02luT%02lu:%02lu:%02lu.%03luZ", era * 400 + yoe + (mp >= 10), month, day,
                  ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
}
