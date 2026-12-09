#pragma once

#include <stdint.h>
#include <stdio.h>

/* A SOC in hundredths of a percent (9550 = 95.50%) as text, rounded to 0 or 1 decimals. The web page
   shows one decimal, or none for a pack whose BMS only reports whole percent, so it never prints a
   digit the battery did not give ("24%" rather than "24.0%", "24.3%" rather than "24.30%"). */
inline void format_soc_pptt(char* out, size_t size, uint16_t pptt, bool whole_percent) {
  if (whole_percent) {
    snprintf(out, size, "%u", (unsigned)((pptt + 50u) / 100u));
  } else {
    const unsigned tenths = (pptt + 5u) / 10u;
    snprintf(out, size, "%u.%u", tenths / 10u, tenths % 10u);
  }
}
