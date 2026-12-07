#ifndef _HW_SETTINGS_FILTER_H_
#define _HW_SETTINGS_FILTER_H_

#ifdef HW_UNIFIED_S3

#include <WString.h>
#include "../../battery/Battery.h"
#include "../../inverter/InverterProtocol.h"

// How the settings page follows the ports the board config enables.
//
// CSS hiding each setting whose port the file does not enable: its whole row,
// help button included, and the fields that open beneath it. A hidden field
// still holds its saved value, so saving the page keeps it, and comm_nvm ignores
// it while the port is missing; the setting comes back as it was if the port does.
String unavailable_settings_css();

// The ports a battery or inverter integration cannot run without that the file
// does not enable, by type and separated by spaces ("chademo contactor_control");
// empty when it enables them all, or when the integration needs none. The lists
// still offer such an integration, and a note under the list names these ports
// while it is selected (PORT_NOTE_SCRIPT in settings_html.cpp).
String missing_ports(BatteryType type);
String missing_ports(InverterProtocolType type);

#endif  // HW_UNIFIED_S3

#endif  // _HW_SETTINGS_FILTER_H_
