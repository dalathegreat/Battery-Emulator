#include "comm_equipmentstopbutton.h"
#include "../../devboard/hal/hal.h"
#include "../../devboard/safety/safety.h"
#include "../../devboard/utils/debounce_button.h"
#ifdef HW_UNIFIED_S3
#include "../../devboard/hal/board_config.h"
#endif

const STOP_BUTTON_BEHAVIOR stop_button_default_behavior = STOP_BUTTON_BEHAVIOR::NOT_CONNECTED;
STOP_BUTTON_BEHAVIOR equipment_stop_behavior = stop_button_default_behavior;

// Parameters
const unsigned long equipment_button_long_press_duration =
    15000;                                                     // 15 seconds for long press in case of MOMENTARY_SWITCH
const unsigned long equipment_button_debounce_duration = 200;  // 200ms for debouncing the button
unsigned long timeSincePress = 0;                              // Variable to store the time since the last press
DebouncedButton equipment_stop_button;                         // Debounced button object

// Initialization functions
bool init_equipment_stop_button() {
  if (equipment_stop_behavior == STOP_BUTTON_BEHAVIOR::NOT_CONNECTED) {
    return true;
  }

  auto pin = esp32hal->EQUIPMENT_STOP_PIN();
  if (!esp32hal->alloc_pins("Equipment stop button", pin)) {
    return false;
  }

  // External resistors (2k to 3.3V via the switch, 10k pull-down): NC idles HIGH, NO idles LOW
  pinMode(pin, INPUT);
  const SwitchType switch_type = (equipment_stop_behavior == STOP_BUTTON_BEHAVIOR::MOMENTARY_SWITCH_NO) ? NO : NC;
  initDebouncedButton(equipment_stop_button, pin, switch_type, equipment_button_debounce_duration);
#ifdef HW_UNIFIED_S3
  // A board without that external pull-up may ask for the chip's own instead.
  pinMode(pin, board_config.equipment_stop_pull);
#endif

  return true;
}

// Main functions

void monitor_equipment_stop_button() {

  if (equipment_stop_behavior == STOP_BUTTON_BEHAVIOR::NOT_CONNECTED) {
    return;
  }

  ButtonState changed_state = debounceButton(equipment_stop_button, timeSincePress);

  if (equipment_stop_behavior == STOP_BUTTON_BEHAVIOR::LATCHING_SWITCH) {
    if (changed_state == PRESSED) {
      // Changed to ON – initiating equipment stop.
      setBatteryPause(true, false, EquipmentStop::STOP);
    } else if (changed_state == RELEASED) {
      // Changed to OFF – ending equipment stop.
      setBatteryPause(false, false, EquipmentStop::RESUME);
    }
  } else if (equipment_stop_behavior == STOP_BUTTON_BEHAVIOR::MOMENTARY_SWITCH ||
             equipment_stop_behavior == STOP_BUTTON_BEHAVIOR::MOMENTARY_SWITCH_NO) {
    // NC and NO only differ in the idle level, handled by the debouncer's SwitchType
    if (changed_state == RELEASED) {  // button is released

      if (timeSincePress < equipment_button_long_press_duration) {
        // Short press detected, trigger equipment stop
        setBatteryPause(true, false, EquipmentStop::STOP);
      } else {
        // Long press detected, reset equipment stop state
        setBatteryPause(false, false, EquipmentStop::RESUME);
      }
    }
  }
}
