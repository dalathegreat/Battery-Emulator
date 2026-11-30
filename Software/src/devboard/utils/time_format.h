#pragma once
#include <stddef.h>
#include <stdint.h>

String format_ms_stamp(uint64_t ms);
String format_ms_string(uint64_t ms);

// A time in Unix milliseconds, in UTC, as an RFC 5424 TIMESTAMP: "2026-11-29T21:20:00.123Z". With
// log_line, as a general log line starts, without the year: "11.29 21:20:00.123 ". Returns the
// length, as snprintf() does. Always UTC, never local time: any timezone or DST handling has to be
// done in the UI
int format_utc_timestamp(char* out, size_t size, uint64_t utc_ms, bool log_line = false);
