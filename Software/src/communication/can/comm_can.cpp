#include "comm_can.h"
#include "../../lib/mcp2515_lite/mcp2515_lite.h"
#include "../../lib/mcp2518fd_lite/mcp2518fd_lite.h"
#include "../../lib/pierremolinaro-acan-esp32/ACAN_ESP32.h"
#include "CanReceiver.h"
#include "comm_can.h"
#include "src/datalayer/datalayer.h"
#include "src/devboard/hal/board_config.h"
#include "src/devboard/hal/hal.h"
#include "src/devboard/hal/pin_levels.h"
#include "src/devboard/hal/spi_bus.h"
#include "src/devboard/safety/safety.h"
#include "src/devboard/sdcard/sdcard.h"
#include "src/devboard/utils/events.h"
#include "src/devboard/utils/logging.h"
#include "src/devboard/webserver/webserver_can_streaming.h"
#include "utils.h"

#include <esp_private/periph_ctrl.h>

#include <algorithm>
#include <map>

volatile CAN_Configuration can_config = {.battery = CAN_NATIVE,
                                         .inverter = CAN_NATIVE,
                                         .battery_double = CAN_ADDON_MCP2515,
                                         .battery_triple = CAN_ADDON_MCP2515,
#ifndef SMALL_FLASH_DEVICE
                                         .charger = CAN_NATIVE,
#endif  // SMALL_FLASH_DEVICE
                                         .shunt = CAN_NATIVE};

struct CanReceiverRegistration {
  CanReceiver* receiver;
  CAN_Speed speed;
};

static std::multimap<CAN_Interface, CanReceiverRegistration> can_receivers;

static void receive_frame_can_native();
static void receive_frame_can_addon();
static void receive_frame_canfd_addon();
static void receive_frame_canfd_addon_2();
static void map_can_frame_to_variable(CAN_frame* rx_frame, CAN_Interface interface);
static void print_can_frame(CAN_frame frame, CAN_Interface interface, frameDirection msgDir);
static uint32_t init_native_can(CAN_Speed speed, gpio_num_t tx_pin, gpio_num_t rx_pin);
static bool begin_canfd();
static bool begin_canfd_2();
#ifdef HW_UNIFIED_S3
static void receive_frame_canfd_extra(int i);
#endif

void register_can_receiver(CanReceiver* receiver, CAN_Interface interface, CAN_Speed speed) {
  can_receivers.insert({interface, {receiver, speed}});
  DEBUG_PRINTF("CAN receiver registered, total: %d\n", can_receivers.size());
}

static ACAN_ESP32_Settings* settingsespcan = nullptr;
static CAN_Speed native_can_speed;

static uint32_t quartz_frequency;

static MCP2515_Lite* can2515 = nullptr;

static MCP2518FD_Lite* canfd = nullptr;
static MCP2518FD_Lite_Speed settings2517;
static uint8_t canfd_clko_div = 3;
static MCP2518FD_Lite* canfd_2 = nullptr;
static MCP2518FD_Lite_Speed settings2517_2;
static uint8_t canfd_2_clko_div = 3;
#ifdef HW_UNIFIED_S3
// The 3rd and 4th MCP2518FD, which only a board configuration gives: the
// mcp2518fd ports with interface 3 and 4.
static const CAN_Interface kCanFdExtra[2] = {CANFD_ADDON_MCP2518_3, CANFD_ADDON_MCP2518_4};
static MCP2518FD_Lite* canfd_extra[2] = {nullptr, nullptr};
static MCP2518FD_Lite_Speed settings2517_extra[2];
#endif

// The HAL names buses the Arduino way
static spi_host_device_t spi_host_for_bus(uint8_t arduino_bus) {
#ifdef CONFIG_IDF_TARGET_ESP32
  return arduino_bus == VSPI ? SPI3_HOST : SPI2_HOST;
#else
  return arduino_bus == HSPI ? SPI3_HOST : SPI2_HOST;
#endif
}

#ifndef SMALL_FLASH_DEVICE  // The SPI metrics page is left out of the small flash devices
// For the SPI metrics page: the name the settings give the interface, or a plain one where they show none
static void label_spi_device(AsyncSpiDevice* dev, comm_interface iface, const char* fallback) {
  const char* name = esp32hal->name_for_comm_interface(iface);
  dev->label = name && *name ? name : fallback;
}
#else
static inline void label_spi_device(AsyncSpiDevice*, comm_interface, const char*) {}
#endif  // SMALL_FLASH_DEVICE

static bool native_can_initialized = false;

bool init_CAN() {
  // Native CAN (onboard the ESP32)

  auto nativeIt = can_receivers.find(CAN_NATIVE);

  if (nativeIt != can_receivers.end()) {
    auto se_pin = esp32hal->CAN_SE_PIN();
    auto tx_pin = esp32hal->CAN_TX_PIN();
    auto rx_pin = esp32hal->CAN_RX_PIN();

    if (se_pin != GPIO_NUM_NC) {
      if (!esp32hal->alloc_pins("CAN", se_pin)) {
        return false;
      }
      pinMode(se_pin, OUTPUT);
      digitalWrite(se_pin, OUTPUT_LEVEL(se_pin, LOW));
    }

    if (!esp32hal->alloc_pins("CAN", tx_pin, rx_pin)) {
      return false;
    }

    const uint32_t errorCode = init_native_can(nativeIt->second.speed, tx_pin, rx_pin);
    if (errorCode == 0) {
      native_can_initialized = true;
      logging.println("Native Can ok");
      logging.print("Bit Rate prescaler: ");
      logging.println(settingsespcan->mBitRatePrescaler);
      logging.print("Time Segment 1:     ");
      logging.println(settingsespcan->mTimeSegment1);
      logging.print("Time Segment 2:     ");
      logging.println(settingsespcan->mTimeSegment2);
      logging.print("RJW:                ");
      logging.println(settingsespcan->mRJW);
      logging.print("Triple Sampling:    ");
      logging.println(settingsespcan->mTripleSampling ? "yes" : "no");
      logging.print("Actual bit rate:    ");
      logging.print(settingsespcan->actualBitRate());
      logging.println(" bit/s");
      logging.print("Exact bit rate ?    ");
      logging.println(settingsespcan->exactBitRate() ? "yes" : "no");
      logging.print("Sample point:       ");
      logging.print(settingsespcan->samplePointFromBitStart());
      logging.println("%");
    } else {
      logging.print("Error Native Can: 0x");
      logging.println(errorCode, HEX);
      return false;
    }
  }

  // Add-on CAN interface (via MCP2515)

  auto addonIt = can_receivers.find(CAN_ADDON_MCP2515);
  if (addonIt != can_receivers.end()) {
    auto cs_pin = esp32hal->MCP2515_CS();
    auto int_pin = esp32hal->MCP2515_INT();
    auto sck_pin = esp32hal->MCP2515_SCK();
    auto miso_pin = esp32hal->MCP2515_MISO();
    auto mosi_pin = esp32hal->MCP2515_MOSI();
    auto rst_pin = esp32hal->MCP2515_RST();

#ifdef HW_UNIFIED_S3
    // The bus lines belong to the board config's spi port, which other
    // controllers may share, so only this chip's own pins are reserved here.
    if (!reserve_spi_bus(esp32hal->MCP2515_BUS()) || !esp32hal->alloc_pins("CAN", cs_pin, int_pin)) {
      return false;
    }
#else
    if (!esp32hal->alloc_pins("CAN", cs_pin, int_pin, sck_pin, miso_pin, mosi_pin)) {
      return false;
    }
#endif

    logging.println("Dual CAN Bus (ESP32+MCP2515) selected");

    if (rst_pin != GPIO_NUM_NC) {
      pinMode(rst_pin, OUTPUT);
      digitalWrite(rst_pin, HIGH);
      delay(100);
      digitalWrite(rst_pin, LOW);
      delay(100);
      digitalWrite(rst_pin, HIGH);
      delay(100);
    }

    can2515 = new MCP2515_Lite(spi_host_for_bus(esp32hal->MCP2515_BUS()), sck_pin, mosi_pin, miso_pin, cs_pin, int_pin);
    label_spi_device(can2515, comm_interface::CanAddonMcp2515, "CAN add-on");

    quartz_frequency = esp32hal->MCP2515_FREQ();
    if (quartz_frequency == 0) {
      quartz_frequency = can2515->autodetectOscillatorFrequency();
    }

    if (can2515->begin({(int)addonIt->second.speed * 1000UL, quartz_frequency})) {
      logging.println("MCP2515 CAN ok");
    } else {
      logging.println("MCP2515 CAN init failed");
      set_event(EVENT_CANMCP2515_INIT_FAILURE, 1);
      // This will leak, but we have failed and won't try to reinit.
      can2515 = nullptr;
      return false;
    }
  }

  // FD interface(s) (via MCP2518FD)

  auto fdNativeIt = can_receivers.find(CANFD_NATIVE);
  auto fdAddonIt = can_receivers.find(CANFD_ADDON_MCP2518);
  auto fdAddonIt_2 = can_receivers.find(CANFD_ADDON_MCP2518_2);

#ifndef HW_UNIFIED_S3  // there each interface reserves the bus it is on, below
  if (fdNativeIt != can_receivers.end() || fdAddonIt != can_receivers.end() || fdAddonIt_2 != can_receivers.end()) {
    // (The driver sets up the SPI bus)
    auto sck_pin = esp32hal->MCP2517_SCK();
    auto sdo_pin = esp32hal->MCP2517_SDO();
    auto sdi_pin = esp32hal->MCP2517_SDI();

    if (!esp32hal->alloc_pins("CANFD", sck_pin, sdo_pin, sdi_pin)) {
      return false;
    }
  }
#endif

  // If the second CAN FD is in use, init and set its CS high now. Otherwise
  // a pin that defaults low (eg, pulled down) will let the second chip see
  // the first chip's entire init as one long transaction.
  gpio_num_t cs2_pin = GPIO_NUM_NC;
  gpio_num_t int2_pin = GPIO_NUM_NC;
  if (fdAddonIt_2 != can_receivers.end()) {
    cs2_pin = esp32hal->MCP2517_CS2();
    int2_pin = esp32hal->MCP2517_INT2();

#ifdef HW_UNIFIED_S3
    if (!reserve_spi_device("CANFD2", esp32hal->MCP2517_BUS2(), cs2_pin, int2_pin)) {
      return false;
    }
#else
    if (!esp32hal->alloc_pins("CANFD2", cs2_pin, int2_pin)) {
      return false;
    }
#endif
    gpio_set_level(cs2_pin, 1);
    gpio_set_direction(cs2_pin, GPIO_MODE_OUTPUT);
  }

#ifdef HW_UNIFIED_S3
  // An MCP2518FD that nothing uses is never started, so its INT pin keeps the
  // push-pull output it wakes up with. On an INT line shared with ones in use,
  // that holds the line high against them, so such a chip is reset and set to
  // open-drain before the others start.
  const bool fd_used[kMcp2518fdInterfaces] = {fdNativeIt != can_receivers.end() || fdAddonIt != can_receivers.end(),
                                              fdAddonIt_2 != can_receivers.end(),
                                              can_receivers.find(CANFD_ADDON_MCP2518_3) != can_receivers.end(),
                                              can_receivers.find(CANFD_ADDON_MCP2518_4) != can_receivers.end()};
  for (int i = 0; i < kMcp2518fdInterfaces; i++) {
    const McpPorts& idle = board_config.mcp2518fd[i];
    bool line_in_use = false;
    for (int j = 0; j < kMcp2518fdInterfaces; j++) {
      line_in_use = line_in_use || (fd_used[j] && board_config.mcp2518fd[j].intr == idle.intr);
    }
    if (fd_used[i] || !line_in_use || idle.intr == GPIO_NUM_NC || idle.intr != spi_bus_shared_int(idle.bus)) {
      continue;
    }
    auto* chip = new MCP2518FD_Lite(spi_host_for_bus(idle.bus), idle.sck, idle.sdi, idle.sdo, idle.cs, -1);
    if (!reserve_spi_bus(idle.bus) || !chip->releaseInt()) {
      logging.printf("Could not release the shared INT line of idle CAN FD controller %d\n", i + 1);
    }
    delete chip;
  }
#endif

  if (fdNativeIt != can_receivers.end() || fdAddonIt != can_receivers.end()) {

    auto speed = (fdNativeIt != can_receivers.end()) ? fdNativeIt->second.speed : fdAddonIt->second.speed;

    auto cs_pin = esp32hal->MCP2517_CS();
    auto int_pin = esp32hal->MCP2517_INT();

#ifdef HW_UNIFIED_S3
    if (!reserve_spi_device("CANFD", esp32hal->MCP2517_BUS(), cs_pin, int_pin)) {
      return false;
    }
#else
    if (!esp32hal->alloc_pins("CANFD", cs_pin, int_pin)) {
      return false;
    }
#endif

    canfd = new MCP2518FD_Lite(spi_host_for_bus(esp32hal->MCP2517_BUS()), esp32hal->MCP2517_SCK(),
                               esp32hal->MCP2517_SDI(), esp32hal->MCP2517_SDO(), cs_pin, int_pin);
#ifdef HW_UNIFIED_S3
    if (int_pin == spi_bus_shared_int(esp32hal->MCP2517_BUS())) {
      canfd->shareInt();
    }
#endif

    logging.println("CAN FD add-on (ESP32+MCP2517) selected");
    label_spi_device(
        canfd, fdNativeIt != can_receivers.end() ? comm_interface::CanFdNative : comm_interface::CanFdAddonMcp2518,
        "CAN FD add-on");

    // Data bit rate is 4x the arbitration bit rate. An f_osc of 0 autodetects.
    auto bitRate = (int)speed * 1000UL;
    settings2517 = {bitRate, bitRate * 4, esp32hal->MCP2517_FREQ()};

    // Set up clock output divider (some hardware uses this for the second CAN FD add-on)
    canfd_clko_div = esp32hal->MCP2517_CLKODIV() & 0x03;

    if (!begin_canfd()) {
      return false;
    }
  }

  if (fdAddonIt_2 != can_receivers.end()) {

    auto cs_pin = cs2_pin;
    auto int_pin = int2_pin;

    auto sck_pin = esp32hal->MCP2517_SCK2();
    auto sdo_pin = esp32hal->MCP2517_SDO2();
    auto sdi_pin = esp32hal->MCP2517_SDI2();

#ifdef HW_UNIFIED_S3
    if (!reserve_spi_bus(esp32hal->MCP2517_BUS2())) {
      return false;
    }
#else
    // Don't init the pins twice if both buses are sharing
    if (esp32hal->MCP2517_BUS() != esp32hal->MCP2517_BUS2()) {
      if (!esp32hal->alloc_pins("CANFD2", sck_pin, sdo_pin, sdi_pin)) {
        return false;
      }
    }
#endif

    canfd_2 =
        new MCP2518FD_Lite(spi_host_for_bus(esp32hal->MCP2517_BUS2()), sck_pin, sdi_pin, sdo_pin, cs_pin, int_pin);
#ifdef HW_UNIFIED_S3
    if (int_pin == spi_bus_shared_int(esp32hal->MCP2517_BUS2())) {
      canfd_2->shareInt();
    }
#endif

    logging.println("CAN FD add-on 2 (ESP32+MCP2517) selected");
#ifdef HW_UNIFIED_S3
    canfd_2_clko_div = board_config.mcp2518fd[1].clkodiv & 0x03;
#endif

    auto speed = fdAddonIt_2->second.speed;
    auto bitRate = (int)speed * 1000UL;
    // Arbitration bit rate: 250/500 kbit/s, data bit rate: 1/2 Mbit/s
    settings2517_2 = {bitRate, bitRate * 4, esp32hal->MCP2517_FREQ2()};
    label_spi_device(canfd_2, comm_interface::CanFdAddonMcp2518_2, "CAN FD add-on 2");

    if (!begin_canfd_2()) {
      return false;
    }
  }

#ifdef HW_UNIFIED_S3
  for (int i = 0; i < 2; i++) {
    auto it = can_receivers.find(kCanFdExtra[i]);
    if (it == can_receivers.end()) {
      continue;
    }
    const McpPorts& port = board_config.mcp2518fd[2 + i];
    if (!reserve_spi_device(i == 0 ? "CANFD3" : "CANFD4", port.bus, port.cs, port.intr)) {
      return false;
    }
    auto* chip = new MCP2518FD_Lite(spi_host_for_bus(port.bus), port.sck, port.sdi, port.sdo, port.cs, port.intr);
    if (port.intr == spi_bus_shared_int(port.bus)) {
      chip->shareInt();
    }
    logging.printf("CAN FD add-on %d (ESP32+MCP2517) selected\n", 3 + i);
    label_spi_device(chip, i == 0 ? comm_interface::CanFdAddonMcp2518_3 : comm_interface::CanFdAddonMcp2518_4,
                     i == 0 ? "CAN FD add-on 3" : "CAN FD add-on 4");

    auto bitRate = (int)it->second.speed * 1000UL;
    settings2517_extra[i] = {bitRate, bitRate * 4, port.freq};
    if (!chip->begin(settings2517_extra[i], port.clkodiv & 0x03)) {
      logging.printf("CAN-FD %d init failed\n", 3 + i);
      set_event(EVENT_CANMCP2518FD_INIT_FAILURE, 1);
      // This will leak, but we have failed and won't try to reinit.
      return false;
    }
    canfd_extra[i] = chip;
  }
#endif

  return true;
}

static bool begin_canfd() {
  if (!canfd->begin(settings2517, canfd_clko_div)) {
    logging.println("CAN-FD init failed");
    set_event(EVENT_CANMCP2518FD_INIT_FAILURE, 1);
    // This will leak, but we have failed and won't try to reinit.
    canfd = nullptr;
    return false;
  }
  return true;
}

static bool begin_canfd_2() {
  if (!canfd_2->begin(settings2517_2, canfd_2_clko_div)) {
    logging.println("CAN-FD 2 init failed");
    set_event(EVENT_CANMCP2518FD_INIT_FAILURE, 1);
    // This will leak, but we have failed and won't try to reinit.
    canfd_2 = nullptr;
    return false;
  }
  return true;
}

void transmit_can_frame_to_interface(const CAN_frame* tx_frame, CAN_Interface interface) {
  if (!allowed_to_send_CAN) {
    return;
  }
  print_can_frame(*tx_frame, interface, frameDirection(MSG_TX));

#ifdef SDCARD
  if (datalayer.system.info.CAN_SD_logging_active) {
    add_can_frame_to_buffer(*tx_frame, interface, frameDirection(MSG_TX));
  }
#endif

  switch (interface) {
    case CAN_NATIVE: {
      if (tx_frame->DLC > sizeof(CANMessage::data)) {
        // An FD-length frame cannot be sent on a classic CAN interface (a CAN-FD
        // battery configured on it produces these), and copying it below would
        // overflow frame.data on the stack.
        datalayer.system.info.can_native_send_fail = true;
        break;
      }
      CANMessage frame;
      frame.id = tx_frame->ID;
      frame.ext = tx_frame->ext_ID;
      frame.len = tx_frame->DLC;
      for (uint8_t i = 0; i < frame.len; i++) {
        frame.data[i] = tx_frame->data.u8[i];
      }

      if (!ACAN_ESP32::can.tryToSend(frame)) {
        datalayer.system.info.can_native_send_fail = true;
      }
    } break;
    case CAN_ADDON_MCP2515: {
      if (tx_frame->DLC > sizeof(MCP2515_Lite_Frame::data)) {
        // Same as CAN_NATIVE: an FD-length frame cannot travel over the MCP2515.
        datalayer.system.info.can_2515_send_fail = true;
        break;
      }
      MCP2515_Lite_Frame mcp2515_frame;
      copy_can_frame_to_mcp2515_lite_frame(*tx_frame, mcp2515_frame);

      if (can2515 == nullptr || !can2515->sendFrame(mcp2515_frame)) {
        datalayer.system.info.can_2515_send_fail = true;
      }
    } break;
    case CANFD_NATIVE:
    case CANFD_ADDON_MCP2518: {
      MCP2518FD_Lite_Frame MCP2518Frame;
      copy_can_frame_to_mcp2518fd_lite_frame(*tx_frame, MCP2518Frame);

      if (canfd == nullptr || !canfd->sendFrame(MCP2518Frame)) {
        datalayer.system.info.can_2518_send_fail = true;
      }
    } break;
    case CANFD_ADDON_MCP2518_2: {
      MCP2518FD_Lite_Frame MCP2518Frame;
      copy_can_frame_to_mcp2518fd_lite_frame(*tx_frame, MCP2518Frame);

      if (canfd_2 == nullptr || !canfd_2->sendFrame(MCP2518Frame)) {
        datalayer.system.info.can_2518_2_send_fail = true;
      }
    } break;
#ifdef HW_UNIFIED_S3
    case CANFD_ADDON_MCP2518_3:
    case CANFD_ADDON_MCP2518_4: {
      const int i = interface == CANFD_ADDON_MCP2518_3 ? 0 : 1;
      MCP2518FD_Lite_Frame MCP2518Frame;
      copy_can_frame_to_mcp2518fd_lite_frame(*tx_frame, MCP2518Frame);

      if (canfd_extra[i] == nullptr || !canfd_extra[i]->sendFrame(MCP2518Frame)) {
        (i == 0 ? datalayer.system.info.can_2518_3_send_fail : datalayer.system.info.can_2518_4_send_fail) = true;
      }
    } break;
#endif
    default:
      // Invalid interface sent with function call. TODO: Raise event that coders messed up
      break;
  }
}

// Receive functions
void receive_can() {
  if (native_can_initialized) {
    receive_frame_can_native();  // Receive CAN messages from native CAN port
  }

  if (can2515) {
    receive_frame_can_addon();  // Receive CAN messages on add-on MCP2515 chip
  }

  if (canfd) {
    receive_frame_canfd_addon();  // Receive CAN-FD messages.
  }

  if (canfd_2) {
    receive_frame_canfd_addon_2();  // Receive CAN-FD messages on 2nd CAN-FD add-on.
  }

#ifdef HW_UNIFIED_S3
  for (int i = 0; i < 2; i++) {
    if (canfd_extra[i]) {
      receive_frame_canfd_extra(i);  // ... and on the 3rd and 4th
    }
  }
#endif
}

static void
receive_frame_can_native() {  // This section checks if we have a complete CAN message incoming on native CAN port
  CANMessage frame;

  uint8_t count = 0;
  while (count++ < 16 && ACAN_ESP32::can.available()) {
    if (ACAN_ESP32::can.receive(frame)) {

      CAN_frame rx_frame = {};
      rx_frame.ID = frame.id;
      rx_frame.ext_ID = frame.ext;
      rx_frame.DLC = frame.len;
      rx_frame.FD = false;
      for (uint8_t i = 0; i < frame.len && i < 8; i++) {
        rx_frame.data.u8[i] = frame.data[i];
      }

      //message incoming, pass it on to the handler
      map_can_frame_to_variable(&rx_frame, CAN_NATIVE);
    }
  }

  auto flags = ACAN_ESP32::can.statusRegister();
  if ((flags & TWAI_BUS_OFF_ST) != 0) {
    // Bus off, reset the CAN controller
    change_can_speed(CAN_Interface::CAN_NATIVE, native_can_speed);
    datalayer.system.info.can_native_bus_error = true;
  }
  if ((flags & TWAI_ERR_ST) != 0) {
    datalayer.system.info.can_native_bus_error = true;
  }
}

static void
receive_frame_can_addon() {  // This section checks if we have a complete CAN message incoming on add-on CAN port
  MCP2515_Lite_Frame rx_frame;
  CAN_frame full_frame;

  int count = 0;
  while (count++ < 16 && can2515->receiveFrame(rx_frame)) {
    copy_mcp2515_lite_frame_to_can_frame(rx_frame, full_frame);
    map_can_frame_to_variable(&full_frame, CAN_ADDON_MCP2515);
  }

  if (can2515->hasErrors()) {
    datalayer.system.info.can_2515_bus_error = true;
  }
}

static void _receive_frame_canfd(MCP2518FD_Lite* canfd, bool first) {
  MCP2518FD_Lite_Frame MCP2518frame;
  int count = 0;
  while (count++ < 16 && canfd->receiveFrame(MCP2518frame)) {
    CAN_frame rx_frame;
    copy_mcp2518fd_lite_frame_to_can_frame(MCP2518frame, rx_frame);
    //message incoming, pass it on to the handler
    if (first) {
      map_can_frame_to_variable(&rx_frame, CANFD_ADDON_MCP2518);
      map_can_frame_to_variable(&rx_frame, CANFD_NATIVE);
    } else {
      map_can_frame_to_variable(&rx_frame, CANFD_ADDON_MCP2518_2);
    }
  }

  if (canfd->hasErrors()) {
    if (first) {
      datalayer.system.info.can_2518_bus_error = true;
    } else {
      datalayer.system.info.can_2518_2_bus_error = true;
    }
  }
}

static void receive_frame_canfd_addon() {
  _receive_frame_canfd(canfd, true);
}

static void receive_frame_canfd_addon_2() {
  _receive_frame_canfd(canfd_2, false);
}

#ifdef HW_UNIFIED_S3
static void receive_frame_canfd_extra(int i) {
  MCP2518FD_Lite_Frame MCP2518frame;
  int count = 0;
  while (count++ < 16 && canfd_extra[i]->receiveFrame(MCP2518frame)) {
    CAN_frame rx_frame;
    copy_mcp2518fd_lite_frame_to_can_frame(MCP2518frame, rx_frame);
    map_can_frame_to_variable(&rx_frame, kCanFdExtra[i]);
  }

  if (canfd_extra[i]->hasErrors()) {
    (i == 0 ? datalayer.system.info.can_2518_3_bus_error : datalayer.system.info.can_2518_4_bus_error) = true;
  }
}
#endif

// Support functions
static void print_can_frame(CAN_frame frame, CAN_Interface interface, frameDirection msgDir) {

  if (datalayer.system.info.CAN_usb_logging_active) {
    // Build the whole line first, then write it in one go - and only if the TX
    // buffer has room. This path runs in the core task: a blocked/slow USB host
    // must never stall it (EVENT_TASK_OVERRUN). Frames that don't fit are
    // counted and reported as a gap marker once the port drains.
    static char usb_line[288];  // header + up to 64 CAN-FD data bytes at 3 chars each
    static uint32_t usb_frames_dropped = 0;
    unsigned long currentTime = millis();
    size_t size = snprintf(usb_line, sizeof(usb_line), "(%lu.%02lu) %s%d %lX [%u] ", currentTime / 1000,
                           (currentTime % 1000) / 10, (msgDir == MSG_RX) ? "RX" : "TX",
                           (msgDir == MSG_RX) ? (int)(interface * 2) : (int)(interface * 2) + 1, frame.ID, frame.DLC);
    for (uint8_t i = 0; i < frame.DLC; i++) {
      size += snprintf(usb_line + size, sizeof(usb_line) - size, (i < frame.DLC - 1) ? "%02X " : "%02X\r\n",
                       frame.data.u8[i]);
    }
    if (frame.DLC == 0) {
      size += snprintf(usb_line + size, sizeof(usb_line) - size, "\r\n");
    }

    if ((size_t)Serial.availableForWrite() >= size) {
      if (usb_frames_dropped > 0) {
        char marker[48];
        int marker_len =
            snprintf(marker, sizeof(marker), "[%lu CAN frames not printed]\r\n", (unsigned long)usb_frames_dropped);
        if ((size_t)Serial.availableForWrite() >= size + (size_t)marker_len) {
          Serial.write((const uint8_t*)marker, marker_len);
          usb_frames_dropped = 0;
        }
      }
      Serial.write((const uint8_t*)usb_line, size);
    } else {
      usb_frames_dropped++;
    }
  }

  if (datalayer.system.info.can_streaming_active) {
    stream_can_frame(frame, interface, msgDir);
  }
}

static void map_can_frame_to_variable(CAN_frame* rx_frame, CAN_Interface interface) {
  if (interface !=
      CANFD_NATIVE) {  //Avoid printing twice due to receive_frame_canfd_addon sending to both FD interfaces
    //TODO: This check can be removed later when refactored to use inline functions for logging
    print_can_frame(*rx_frame, interface, frameDirection(MSG_RX));
  }

#ifdef SDCARD
  if (datalayer.system.info.CAN_SD_logging_active) {
    if (interface !=
        CANFD_NATIVE) {  //Avoid printing twice due to receive_frame_canfd_addon sending to both FD interfaces
      //TODO: This check can be removed later when refactored to use inline functions for logging
      add_can_frame_to_buffer(*rx_frame, interface, frameDirection(MSG_RX));
    }
  }
#endif

  // Send the frame to all the receivers registered for this interface.
  auto receivers = can_receivers.equal_range(interface);

  for (auto it = receivers.first; it != receivers.second; ++it) {
    auto& receiver = it->second;
    receiver.receiver->receive_can_frame(rx_frame);
  }
}

// For formatting CAN frames considerably faster than using snprintf
static const char* hex = "0123456789abcdef";

static char* put_hex(char* ptr, uint32_t value, uint8_t digits) {
  for (int i = digits - 1; i >= 0; i--) {
    *ptr++ = hex[(value >> (i * 4)) & 0x0f];
  }
  return ptr;
}

static char* put_time(char* ptr, unsigned long time) {
  // Wrap around after 100000 seconds (about 27.7 hours)
  if (time >= 100000000)
    time = time % 100000000;

  char buf[8];
  int i = 0;
  do {
    buf[i++] = (time % 10) + '0';
    time /= 10;
  } while (time > 0);
  while (i > 0) {
    *ptr++ = buf[--i];
    if (i == 3) {
      *ptr++ = '.';
    }
  }
  return ptr;
}

// CAN log formatter: "(12345.678) RX0 123 [8] 01 02 03 ... 0A\n".
size_t format_can_frame(char* buffer, size_t len, const CAN_frame& frame, CAN_Interface interface,
                        frameDirection msgDir) {
  // Worst-case line length: '(' + up-to-8-digit time + optional '.' + ')' + ' '
  // + "RX"/"TX" + channel digits + ' ' + 8-hex ID + ' ' + '[' + 2-digit DLC + ']'
  // + 3 bytes per data byte + '\n'.
#ifdef HW_UNIFIED_S3
  const size_t channel_digits = 2;  // CAN FD 3 and 4 are channels 10 to 13
#else
  const size_t channel_digits = 1;
#endif
  const size_t needed = 1 + 9 + 1 + 1 + 2 + channel_digits + 1 + 8 + 1 + 1 + 2 + 1 + (size_t)frame.DLC * 3 + 1;
  if (needed > len) {
    if (len > 0) {
      buffer[0] = '\0';
    }
    return 0;
  }

  char* ptr = buffer;
  const unsigned long currentTime = millis();
  *ptr++ = '(';
  ptr = put_time(ptr, currentTime);
  *ptr++ = ')';
  *ptr++ = ' ';
  if (msgDir == MSG_RX) {
    *ptr++ = frame.FD ? 'R' : 'r';
    *ptr++ = frame.FD ? 'X' : 'x';
    *ptr++ = '0' + ((int)interface * 2);
  } else {
    *ptr++ = frame.FD ? 'T' : 't';
    *ptr++ = frame.FD ? 'X' : 'x';
    *ptr++ = '1' + ((int)interface * 2);
  }
#ifdef HW_UNIFIED_S3
  // Channels from 10 up, those of CAN FD 3 and 4, take two digits
  const int channel = (int)interface * 2 + (msgDir == MSG_RX ? 0 : 1);
  if (channel > 9) {
    ptr[-1] = '0' + channel / 10;
    *ptr++ = '0' + channel % 10;
  }
#endif
  *ptr++ = ' ';
  if (frame.ext_ID)
    ptr = put_hex(ptr, frame.ID, 8);
  else
    ptr = put_hex(ptr, frame.ID, 3);
  *ptr++ = ' ';
  *ptr++ = '[';
  if (frame.DLC > 9) {
    *ptr++ = '0' + (frame.DLC / 10);
    *ptr++ = '0' + (frame.DLC % 10);
  } else
    *ptr++ = '0' + (frame.DLC);
  *ptr++ = ']';
  for (int i = 0; i < frame.DLC; i++) {
    *ptr++ = ' ';
    ptr = put_hex(ptr, frame.data.u8[i], 2);
  }
  *ptr++ = '\n';
  *ptr = '\0';
  return (size_t)(ptr - buffer);
}

void stop_can() {
  if (can_receivers.find(CAN_NATIVE) != can_receivers.end()) {
    ACAN_ESP32::can.end();
  }

  if (can2515) {
    can2515->pause(true);
  }

  if (canfd) {
    canfd->pause(true);
  }

  if (canfd_2) {
    canfd_2->pause(true);
  }

#ifdef HW_UNIFIED_S3
  for (MCP2518FD_Lite* chip : canfd_extra) {
    if (chip) {
      chip->pause(true);
    }
  }
#endif
}

void restart_can() {
  if (can_receivers.find(CAN_NATIVE) != can_receivers.end()) {
    ACAN_ESP32::can.begin(*settingsespcan);
  }

  if (can2515) {
    can2515->pause(false);
  }

  if (canfd) {
    canfd->pause(false);
  }

  if (canfd_2) {
    canfd_2->pause(false);
  }

#ifdef HW_UNIFIED_S3
  for (MCP2518FD_Lite* chip : canfd_extra) {
    if (chip) {
      chip->pause(false);
    }
  }
#endif
}

// Initialize the native CAN interface with the given speed and pins.
// This can be called repeatedly to change the interface speed (as some
// batteries require).
static uint32_t init_native_can(CAN_Speed speed, gpio_num_t tx_pin, gpio_num_t rx_pin) {

  // TODO: check whether this is necessary? It seems to help with
  // reinitialization.
  twai_periph_reset(0);

  if (settingsespcan != nullptr) {
    delete settingsespcan;
  }

  native_can_speed = speed;

  // Create a new settings object (as it does the bitrate calcs in the constructor)
  settingsespcan = new ACAN_ESP32_Settings((int)speed * 1000UL);
  settingsespcan->mRequestedCANMode = ACAN_ESP32_Settings::NormalMode;
  settingsespcan->mTxPin = tx_pin;
  settingsespcan->mRxPin = rx_pin;

  // (Re)start the CAN interface
  return ACAN_ESP32::can.begin(*settingsespcan);
}

// Change the speed of the given CAN interface. Returns true if successful.
bool change_can_speed(CAN_Interface interface, CAN_Speed speed) {
  if (interface == CAN_Interface::CAN_NATIVE && settingsespcan != nullptr) {
    // Reinitialize the native CAN interface with the new speed
    const uint32_t errorCode = init_native_can(speed, settingsespcan->mTxPin, settingsespcan->mRxPin);
    if (errorCode != 0) {
      logging.print("Error Native Can: 0x");
      logging.println(errorCode, HEX);
      return false;
    }
    return true;
  } else if (interface == CAN_Interface::CAN_ADDON_MCP2515 && can2515) {
    can2515->changeSpeed({(int)speed * 1000UL, quartz_frequency});
    return true;
  }

  return false;
}
