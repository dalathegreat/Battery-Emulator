#ifndef _PIN_LEVELS_H_
#define _PIN_LEVELS_H_

// The level to drive on an output. A board whose hardware inverts an output - a
// transistor stage, an optocoupler, a relay module with active-low inputs - says
// so in its board config, and the unified image flips the level for those pins.
// Every other board drives each pin exactly as written, so on those builds this
// expands to the level alone and the pin expression is never evaluated.
#ifdef HW_UNIFIED_S3
#include "board_config.h"
#define OUTPUT_LEVEL(pin, level) board_config.output_level((pin), (level))
#else
#define OUTPUT_LEVEL(pin, level) (level)
#endif

#endif  // _PIN_LEVELS_H_
