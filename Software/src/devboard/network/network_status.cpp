#include "network_status.h"

#include <WiFi.h>

#include "../utils/logging.h"       // logging, syslog_start()
#include "../utils/system_clock.h"  // clock_start_ntp()
#include "../wifi/wifi.h"           // wifi_connected()
#include "mdns.h"                   // init_mDNS()

bool network_connected() {
  return wifi_connected();
}

IPAddress network_localIP() {
  return WiFi.localIP();
}

void network_bring_services_up(const IPAddress& ip) {
  LOG_SET_NEXT_SEVERITY(5);  // notice
  logging.printf("Got IP address: %s\n", ip.toString().c_str());
  syslog_start();     // safe to call more than once
  clock_start_ntp();  // safe to call more than once
#ifndef SMALL_FLASH_DEVICE
  init_mDNS();
#endif
}
