#ifndef _COMM_EQUIPMENTSTOPBUTTON_H_
#define _COMM_EQUIPMENTSTOPBUTTON_H_

/**
 * @brief Initialization of equipment stop button
 *
 * @param[in] void
 *
 * @return void
 */
bool init_equipment_stop_button();

/**
 * @brief Monitor equipment stop button
 *
 * @param[in] void
 *
 * @return void
 */
void monitor_equipment_stop_button();

// Values are stored in NVM ("EQSTOP"): never renumber, only append before Highest.
// LATCHING_SWITCH and MOMENTARY_SWITCH are normally closed (NC). MOMENTARY_SWITCH_NO is a normally open
// push button on the same wiring (idle LOW via the 10k pull-down, pressed HIGH).
enum class STOP_BUTTON_BEHAVIOR {
  NOT_CONNECTED = 0,
  LATCHING_SWITCH = 1,
  MOMENTARY_SWITCH = 2,
  MOMENTARY_SWITCH_NO = 3,
  Highest
};

extern STOP_BUTTON_BEHAVIOR equipment_stop_behavior;

#endif
