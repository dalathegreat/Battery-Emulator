#ifndef SAFETY_H
#define SAFETY_H
#include <stdint.h>
#include <string>

#define MAX_CAN_FAILURES 50
#define BATTERY_MAX_TEMPERATURE_DEVIATION 150  // 150 = 15.0 °C
#define BATTERY_MAXTEMPERATURE 500             // 500 = 50.0 °C, overheat trips above this
#define BATTERY_MAXTEMPERATURE_RECOVER 480     // 480 = 48.0 °C, overheat clears at or below this
#define BATTERY_MINTEMPERATURE -250
#define MAX_CHARGE_DISCHARGE_LIMIT_FAILURES 5
// The charge current forced recovery allows, in deciAmpere. Applied by update_aggregate_limits()
#define MAX_CHARGEPOWER_RECOVERY_CHARGE_DA 50

//battery pause status begin
enum battery_pause_status { NORMAL = 0, PAUSING = 1, PAUSED = 2, RESUMING = 3 };
extern bool emulator_pause_request_ON;
extern bool emulator_pause_CAN_send_ON;
extern battery_pause_status emulator_pause_status;
extern bool allowed_to_send_CAN;
//battery pause status end

extern bool battery_detected;
extern bool battery2_detected;
extern bool battery3_detected;

extern void store_settings_equipment_stop();

void update_machineryprotection(uint32_t currentMillis);
void update_remote_limit_expiry(uint32_t currentMillis);
void graceful_restart();
void update_restart_progress();
void sync_state_events();

typedef enum : uint8_t { UNCHANGED = 0, STOP = 1, RESUME = 2 } EquipmentStop;

//battery pause status begin
void setBatteryPause(bool pause_battery, bool pause_CAN, EquipmentStop equipment_stop = UNCHANGED,
                     bool store_settings = true);
// How many times a pause was requested since boot. One that paused on its own can tell from it
// whether anyone else asked for a pause since, and leave resuming to them if so.
uint32_t battery_pause_requests();
void update_pause_state();
std::string get_emulator_pause_status();
//battery pause status end

#endif
