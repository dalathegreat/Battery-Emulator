#pragma once

#include <stdint.h>
#include <stdio.h>

/* A SOC in hundredths of a percent (9550 = 95.50%) as text with 0, 1 or 2 decimals, rounded half up. The
   web page uses the decimals the battery really has ("24%" rather than "24.0%", "24.30%" for a pack that
   reports hundredths), so it never prints a digit the battery did not give. */
inline void format_soc_pptt(char* out, size_t size, uint16_t pptt, uint8_t precision) {
  if (precision == 0) {
    snprintf(out, size, "%u", (unsigned)((pptt + 50u) / 100u));
  } else if (precision == 1) {
    const unsigned tenths = (pptt + 5u) / 10u;
    snprintf(out, size, "%u.%u", tenths / 10u, tenths % 10u);
  } else {
    snprintf(out, size, "%u.%02u", (unsigned)(pptt / 100u), (unsigned)(pptt % 100u));
  }
}
