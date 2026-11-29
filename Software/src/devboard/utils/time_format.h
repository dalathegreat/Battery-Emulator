#pragma once
#include <stddef.h>
#include <stdint.h>

String format_ms_stamp(uint64_t ms);
String format_ms_string(uint64_t ms);

// A time in Unix milliseconds as an RFC 5424 TIMESTAMP, in UTC: "2026-11-29T21:20:00.123Z", then
// end. Returns the length, as snprintf() does
int format_utc_timestamp(char* out, size_t size, uint64_t utc_ms, const char* end = "");
