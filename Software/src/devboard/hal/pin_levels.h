#ifndef _PIN_LEVELS_H_
#define _PIN_LEVELS_H_

// The level to drive on an output. A board whose hardware inverts an output - a
// transistor stage, an optocoupler, a relay module with active-low inputs - says
// so in its board config, and the unified image flips the level for those pins.
// Every other board drives each pin exactly as written, so on those builds this
// expands to the level alone and the pin expression is never evaluated.
//
// An active-low output that carries PWM has the signal inverted in hardware
// instead, with APPLY_PWM_POLARITY() once the pin is attached to its channel,
// so a duty keeps meaning the same on time either way.
#ifdef HW_UNIFIED_S3
#include "board_config.h"
#define OUTPUT_LEVEL(pin, level) board_config.output_level((pin), (level))
#define APPLY_PWM_POLARITY(pin) ledcOutputInvert((pin), board_config.output_level((pin), HIGH) == LOW)
#else
#define OUTPUT_LEVEL(pin, level) (level)
#define APPLY_PWM_POLARITY(pin)
#endif

#endif  // _PIN_LEVELS_H_
