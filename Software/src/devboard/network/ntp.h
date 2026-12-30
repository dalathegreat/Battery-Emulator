#pragma once

/* Sets the clock (see system_clock.h) from NTP, with lwIP's own SNTP client: the first time a few
   seconds after the Wi-Fi station gets an IP, then once an hour while it stays online. NTP's time is
   UTC, and the clock keeps it so: any timezone or DST handling has to be done in the UI. */
#include <WString.h>
#include <string>

// The server from the settings. Empty: the one DHCP hands out, and none at all if it hands out none
extern std::string ntp_server;

// Before the station connects, as DHCP hands its server over when the lease arrives
void ntp_init();
// When the station gets an IP and when it loses the link: syncing only runs while it is online
void ntp_start();
void ntp_stop();

// The server DHCP handed out, or "" when it handed out none or one is set in the settings
String ntp_dhcp_server();
