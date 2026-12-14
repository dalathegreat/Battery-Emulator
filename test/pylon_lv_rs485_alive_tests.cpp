#include <HardwareSerial.h>
#include <gtest/gtest.h>

#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/devboard/utils/events.h"
#include "../Software/src/inverter/PYLON-LV-RS485.h"

// Only a whole request with a valid checksum counts as the inverter, not a fragment or line noise.
TEST(PylonLvRs485Alive, OnlyAWholeRequestCountsAsTheInverter) {
  Serial2.rx_buffer.clear();
  Serial2.tx_buffer.clear();
  PylonLV485InverterProtocol pylon;
  for (int i = 0; i < 12; i++) {
    pylon.update_values();  // Runs the alive counter down, as 60 s of silence do
  }
  ASSERT_EQ(get_event_pointer(EVENT_MODBUS_INVERTER_MISSING)->state, EVENT_STATE_ACTIVE);

  Serial2.rx_buffer = "~20\r";  // A fragment
  pylon.receive();
  pylon.update_values();
  EXPECT_EQ(get_event_pointer(EVENT_MODBUS_INVERTER_DETECTED)->occurences, 0);
  EXPECT_EQ(get_event_pointer(EVENT_MODBUS_INVERTER_MISSING)->state, EVENT_STATE_ACTIVE);

  Serial2.rx_buffer = "~200246630000FDA8\r";  // Whole length, but the checksum is wrong (line noise)
  pylon.receive();
  pylon.update_values();
  EXPECT_EQ(get_event_pointer(EVENT_MODBUS_INVERTER_DETECTED)->occurences, 0);
  EXPECT_EQ(get_event_pointer(EVENT_MODBUS_INVERTER_MISSING)->state, EVENT_STATE_ACTIVE);

  Serial2.rx_buffer = "~200246630000FDA9\r";  // A whole request with a valid checksum
  pylon.receive();
  pylon.update_values();
  EXPECT_EQ(get_event_pointer(EVENT_MODBUS_INVERTER_DETECTED)->occurences, 1);
  EXPECT_EQ(get_event_pointer(EVENT_MODBUS_INVERTER_MISSING)->state, EVENT_STATE_INACTIVE);
  Serial2.rx_buffer.clear();
  Serial2.tx_buffer.clear();
}
