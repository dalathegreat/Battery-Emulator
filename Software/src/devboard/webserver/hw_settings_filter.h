#ifndef _HW_SETTINGS_FILTER_H_
#define _HW_SETTINGS_FILTER_H_

#ifdef HW_UNIFIED_S3

#include <WString.h>
#include "../../battery/Battery.h"
#include "../../inverter/InverterProtocol.h"

// The settings page offers only what the board config can back with a port.
//
// CSS hiding each setting whose port the file does not enable: its whole row,
// help button included, and the fields that open beneath it. A hidden field
// still holds its saved value, so saving the page keeps it, and comm_nvm ignores
// it while the port is missing; the setting comes back as it was if the port does.
String unavailable_settings_css();

// The ports a battery or inverter integration cannot run without, when the file
// does not enable all of them, as text for the dropdown ("battery_wakeup");
// nullptr when it does, or when the integration needs none.
const char* missing_ports(BatteryType type);
const char* missing_ports(InverterProtocolType type);

#endif  // HW_UNIFIED_S3

#endif  // _HW_SETTINGS_FILTER_H_
