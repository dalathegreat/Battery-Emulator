#ifndef _TEMPERATURE_SOURCE_H_
#define _TEMPERATURE_SOURCE_H_

#include <stdint.h>

/* Some integrations ask for a temperature that no battery reports, such as that of the air or of the BMS itself, and
   are given one of the battery's instead. In the Unified firmware, a dallas_temp sensor can be picked for it in the
   settings: one for the inverter, and one for the QNHCK2-16. */

#if defined(HW_UNIFIED_S3) || defined(UNIT_TEST)

// Takes the ids of the picked sensors' ports from the settings. Empty for the battery's temperature.
void set_temperature_sources(const char* inverter_sensor_id, const char* qnhck_sensor_id);

// The temperature of the picked sensor in 0.1 °C. False when it is the battery's turn: no sensor is picked, it has no
// reading, or its port is not in the board config any more. Call from the core task only.
bool inverter_sensor_temperature_dC(int16_t& temperature_dC);
bool qnhck_sensor_temperature_dC(int16_t& temperature_dC);

#else

inline bool inverter_sensor_temperature_dC(int16_t&) {
  return false;
}
inline bool qnhck_sensor_temperature_dC(int16_t&) {
  return false;
}

#endif  // HW_UNIFIED_S3 || UNIT_TEST

// The temperature of the sensor picked for the inverter, or the battery's
inline int16_t inverter_temperature_dC(int16_t battery_dC) {
  int16_t sensor_dC;
  return inverter_sensor_temperature_dC(sensor_dC) ? sensor_dC : battery_dC;
}

#endif  // _TEMPERATURE_SOURCE_H_
