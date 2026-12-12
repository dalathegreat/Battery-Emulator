// A realtime display of battery status and events, using a I2C-connected 128x64
// OLED display based on the SSD1306 / SSD1309 driver.

#ifndef SMALL_FLASH_DEVICE

#include "../../battery/BATTERIES.h"
#include "../../battery/TESLA-BATTERY.h"
#include "../../datalayer/battery_aggregate.h"
#include "../../datalayer/datalayer.h"
#include "../../datalayer/datalayer_extended.h"
#include "../hal/hal.h"
#include "../hal/i2c_bus.h"
#ifdef HW_UNIFIED_S3
#include "../hal/board_config.h"
#endif
#include "../network/network_status.h"
#include "../utils/events.h"
#include "../utils/logging.h"
#include "display_modes.h"
#include "fonts.h"
#include "ssd130x_init.h"

#include "Arduino.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#define I2C_MASTER_FREQ_HZ 400000  // 400 kHz; reliable for SSD1306 and SSD1309

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

i2c_master_bus_handle_t bus_handle;
i2c_master_dev_handle_t dev_handle;
bool display_initialized = false;
unsigned long lastUpdateMillis = 0;
static std::vector<EventData> order_events;
int num_batteries = 1;

static esp_err_t i2c_write(const uint8_t* data, size_t len) {
  return i2c_master_transmit(dev_handle, data, len, 1000 / portTICK_PERIOD_MS);
}

static void i2c_data(const uint8_t* data, size_t len) {
  uint8_t write_buf[1025];
  write_buf[0] = 0x40;  // Control byte 0x40 for data
  memcpy(&write_buf[1], data, len);
  i2c_write(write_buf, len + 1);
}

static void set_ram_pointer(int x, int y) {
  uint8_t cmd[] = {
      0x80, (uint8_t)(0x00 | (x & 0x0F)),         // Set lower column address
      0x80, (uint8_t)(0x10 | ((x >> 4) & 0x0F)),  // Set higher column address
      0x00, (uint8_t)(0xB0 | (y & 0x0F)),         // Set page address
  };
  i2c_write(cmd, sizeof(cmd));
}

static void write_text(int x, int y, const char* str, bool invert) {
  set_ram_pointer(x, y);

  while (*str) {
    char c = *str++;
    if (c < ' ' || c > '~') {
      c = '!';  // Replace unsupported characters
    }

    uint8_t data[6];
    if (invert) {
      for (int i = 0; i < 6; i++) {
        data[i] = ~font6x8_basic[c - ' '][i];
      }
      i2c_data(data, 6);
    } else {
      i2c_data(font6x8_basic[c - ' '], 6);
    }
  }
}

/*
static void write_big_text(int x, int y, const char* str, bool invert) {
  for (int r = 0; r < 2; r++) {
    set_ram_pointer(x, y + r);

    char* ptr = (char*)str;
    while (*ptr) {
      char c = *ptr++;
      if (c < ' ' || c > '~') {
        c = '!';  // Replace unsupported characters
      }

      char slice[16];
      for (int col = 0; col < 6; col++) {
        uint8_t byte = font6x8_basic[c - ' '][col];

        byte = r == 0 ? (byte & 0xf) : (byte >> 4);
        byte = (byte | (byte << 2)) & 0x33;
        byte = (byte | (byte << 1)) & 0x55;
        byte *= 0x03;

        if(invert) {
          byte = ~byte;
        }

        slice[col * 2] = byte;
        slice[col * 2 + 1] = byte;
      }

      i2c_data((uint8_t*)slice, 12);
    }
  }
}
*/

static void write_tall_text(int x, int y, const char* str, bool invert) {
  for (int r = 0; r < 2; r++) {
    set_ram_pointer(x, y + r);

    char* ptr = (char*)str;
    while (*ptr) {
      char c = *ptr++;
      if (c < ' ' || c > '9') {
        c = '!';  // Replace unsupported characters
      }

      char slice[8];
      for (int col = 0; col < 8; col++) {
        uint8_t byte = font8x8_basic[c - ' '][col];

        byte = r == 0 ? (byte & 0xf) : (byte >> 4);
        byte = (byte | (byte << 2)) & 0x33;
        byte = (byte | (byte << 1)) & 0x55;
        byte *= 0x03;

        if (invert) {
          byte = ~byte;
        }

        slice[col] = byte;
      }

      i2c_data((uint8_t*)slice, 8);
    }
  }
}

static void clear() {
  uint8_t blank[128] = {
      0,
  };
  for (int i = 0; i < 8; i++) {
    set_ram_pointer(0, i);
    i2c_data(blank, sizeof(blank));
  }
}

#ifdef HW_UNIFIED_S3
// The display's address: the one the board config gives, if a display answers
// there, or else the first of 0x3C and 0x3D that answers, as the other boards
// look. 0, having logged where it looked, when none does.
static uint16_t find_display_address() {
  const uint16_t configured = board_config.display_address;
  if (configured != 0) {
    if (i2c_master_probe(bus_handle, configured, 100) != ESP_OK) {
      logging.printf("Failed to find I2C Display at 0x%02X\n", configured);
      return 0;
    }
    return configured;
  }
  const bool ack_3c = i2c_master_probe(bus_handle, SSD130X_I2C_ADDR_PRIMARY, 100) == ESP_OK;
  const bool ack_3d = ack_3c ? false : (i2c_master_probe(bus_handle, SSD130X_I2C_ADDR_ALTERNATE, 100) == ESP_OK);
  const uint16_t addr = ssd130x_select_i2c_address(ack_3c, ack_3d);
  if (addr == 0) {
    logging.printf("Failed to find I2C Display at 0x3C/0x3D\n");
  }
  return addr;
}
#endif

void init_display() {
  auto display_sda = esp32hal->DISPLAY_SDA_PIN();
  auto display_scl = esp32hal->DISPLAY_SCL_PIN();

  if (display_sda == GPIO_NUM_NC || display_scl == GPIO_NUM_NC) {
    return;
  }

#ifdef HW_UNIFIED_S3
  // The board config may put other I2C devices on the display's pins, so the
  // display joins the bus they share instead of claiming the pins for its own.
  bus_handle = shared_i2c_bus(display_sda, display_scl);
  if (bus_handle == nullptr) {
    logging.printf("Failed to create I2C bus for Display\n");
    return;
  }
#else
  if (!esp32hal->alloc_pins("I2C Display", display_sda, display_scl)) {
    logging.printf("Failed to allocate pins for I2C Display\n");
    return;
  }

  i2c_master_bus_config_t bus_config = {
      .i2c_port = -1,  // autoselect
      .sda_io_num = display_sda,
      .scl_io_num = display_scl,
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .glitch_ignore_cnt = 7,
      .intr_priority = 0,
      .trans_queue_depth = 0,
      .flags =
          {
              .enable_internal_pullup = true,
              .allow_pd = false,
          },
  };
  if (i2c_new_master_bus(&bus_config, &bus_handle) != ESP_OK) {
    logging.printf("Failed to create I2C bus for Display\n");
    return;
  }
#endif  // HW_UNIFIED_S3

#ifdef HW_UNIFIED_S3
  const uint16_t addr = find_display_address();
  if (addr == 0) {
    return;  // find_display_address() logged where it looked
  }
#else
  // Common OLED addresses: 0x3C default, 0x3D if the address jumper is set.
  const bool ack_3c = i2c_master_probe(bus_handle, SSD130X_I2C_ADDR_PRIMARY, 100) == ESP_OK;
  const bool ack_3d = ack_3c ? false : (i2c_master_probe(bus_handle, SSD130X_I2C_ADDR_ALTERNATE, 100) == ESP_OK);
  const uint16_t addr = ssd130x_select_i2c_address(ack_3c, ack_3d);
  if (addr == 0) {
    logging.printf("Failed to find I2C Display at 0x3C/0x3D\n");
    return;
  }
#endif

  i2c_device_config_t dev_config = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = addr,
#ifdef HW_UNIFIED_S3
      .scl_speed_hz = board_config.display_i2c_hz,
#else
      .scl_speed_hz = I2C_MASTER_FREQ_HZ,
#endif
      .scl_wait_us = 0,
      .flags = {},
  };
  if (i2c_master_bus_add_device(bus_handle, &dev_config, &dev_handle) != ESP_OK) {
    logging.printf("Failed to add I2C Display device\n");
    return;
  }

  // Init sequence shared by 128x64 SSD1306 and SSD1309 panels.
  uint8_t buf[sizeof(SSD130X_INIT_SEQUENCE) * 2];
  for (size_t i = 0; i < sizeof(SSD130X_INIT_SEQUENCE); i++) {
    buf[i * 2] = 0x80;  // Control byte for command
    buf[i * 2 + 1] = SSD130X_INIT_SEQUENCE[i];
  }
  if (i2c_write(buf, sizeof(buf)) != ESP_OK) {
    logging.printf("Failed to initialize I2C Display\n");
    return;
  }
#ifdef HW_UNIFIED_S3
  if (board_config.display_rotate_180) {
    // Undoes the init sequence's mirroring in both directions, which turns the
    // picture round for a panel mounted upside down.
    const uint8_t rotate[] = {0x80, 0xa0, 0x80, 0xc0};  // seg remap = 0, com scan = inc
    i2c_write(rotate, sizeof(rotate));
  }
#endif

  clear();
  display_initialized = true;

  // Count configured batteries
  if (battery2)
    num_batteries++;
  if (battery3)
    num_batteries++;
}

static void printn(char* buf, int value, int digits) {
  bool neg = value < 0;
  if (neg)
    value = -value;
  for (int i = digits - 1; i >= 0; i--) {
    buf[i] = '0' + (value % 10);
    if (value < 10) {
      if (neg && i > 0)
        buf[i - 1] = '-';
      break;
    }
    value = value / 10;
  }
}

inline void print2(char* buf, int value) {
  printn(buf, value, 2);
}

inline void print3(char* buf, int value) {
  printn(buf, value, 3);
}

inline void print4(char* buf, int value) {
  printn(buf, value, 4);
}

static void print3d1(char* buf, int value) {
  print3(buf, value / 10);

  buf[3] = '.';
  buf[4] = '0' + (abs(value) % 10);
}

static void print_interval(char* buf, uint64_t elapsed) {
  if (elapsed < 100000) {
    print2(buf, int(elapsed / 1000));
    buf[2] = 's';
  } else if (elapsed < 6000000) {
    print2(buf, int(elapsed / 60000));
    buf[2] = 'm';
  } else if (elapsed < 360000000) {
    print2(buf, int(elapsed / 3600000));
    buf[2] = 'h';
  } else {
    print2(buf, MIN(99, int(elapsed / 86400000)));
    buf[2] = 'd';
  }
}

static void cpy(char* dst, const char* src) {
  while (*src && *dst) {
    *dst++ = *src++;
  }
}

static void print_battery_status(int row, DATALAYER_BATTERY_STATUS_TYPE& status, int num, StatusPage page) {
  char buf[22];
  memset(buf, ' ', sizeof(buf));

  print3(buf, status.reported_soc / 100);
  buf[3] = '%';
  buf[4] = '\0';
  write_tall_text(0, row, buf, false);

  // Top row: signed amps and watts, with the pack number when there are several
  char field[STATUS_FIELD_COLS + 1];
  format_power_row(field, pack_current_dA(status), pack_power_W(status), num_batteries > 1 ? (uint8_t)num : 0);
  if (num_batteries > 1) {
    // The pack number is drawn inverted, in a box one column wider than its glyph
    char digit = field[0];
    if (digit < ' ' || digit > '~') {
      digit = '!';
    }
    uint8_t label[PACK_LABEL_PX];
    pack_label_columns(label, font6x8_basic[digit - ' ']);
    set_ram_pointer(6 * 6, row);
    i2c_data(label, sizeof(label));
    write_text((6 + STATUS_PACK_LABEL_COLS) * 6, row++, field + STATUS_PACK_LABEL_COLS, false);
  } else {
    write_text(6 * 6, row++, field, false);
  }

  memset(buf, ' ', sizeof(buf));
  buf[21] = '\0';

  if (page == StatusPage::VoltageEnergy) {
    print3d1(buf + 6, status.voltage_dV);
    buf[11] = 'V';

    print3d1(buf + 13, status.remaining_capacity_Wh / 100);
    buf[18] = 'k';
    buf[19] = 'W';
    buf[20] = 'h';
  } else if (page == StatusPage::CellRange) {
    format_cell_range(field, status.cell_min_voltage_mV, status.cell_max_voltage_mV);
    memcpy(buf + 6, field, STATUS_FIELD_COLS);
  } else if (page == StatusPage::Temperature) {
    print3d1(buf + 6, status.temperature_min_dC);
    buf[11] = 'c';
    buf[13] = '/';
    print3d1(buf + 15, status.temperature_max_dC);
    buf[20] = 'c';
  } else {
    // System-wide, so shown once per round rather than for each pack
    format_limits(field, datalayer.aggregate.max_charge_current_dA, datalayer.aggregate.max_discharge_current_dA);
    memcpy(buf + 6, field, STATUS_FIELD_COLS);
  }

  write_text(6 * 6, row, buf + 6, false);
}

static const int PRE_SCROLL = 4;   // How long to wait before scrolling
static const int POST_SCROLL = 4;  // How long to wait after scrolling
int scroll_x = 0;

static void print_events(int row, int count) {
  char buf[22];

  // Collect all events
  order_events.clear();
  for (int i = 0; i < EVENT_NOF_EVENTS; i++) {
    auto event_pointer = get_event_pointer((EVENTS_ENUM_TYPE)i);
    if (event_pointer->occurences > 0 && event_pointer->level > EVENT_LEVEL_INFO) {
      order_events.push_back({static_cast<EVENTS_ENUM_TYPE>(i), event_pointer});
    }
  }
  // Sort events by timestamp
  std::sort(order_events.begin(), order_events.end(), compareEventsByTimestampDesc);
  uint64_t current_timestamp = millis64();
  int longest_event_str = 0;

  int i;
  for (i = 0; i < order_events.size() && i < count; i++) {
    memset(buf, ' ', sizeof(buf));

    auto ev = order_events[i];
    uint64_t elapsed = MAX((int64_t)(current_timestamp - ev.event_pointer->timestamp), 0);
    print_interval(buf, elapsed);

    const char* event_str = get_event_enum_string(ev.event_handle);
    int event_str_len = strlen(event_str);
    longest_event_str = MAX(longest_event_str, event_str_len);

    buf[21] = '\0';
    cpy(buf + 4, event_str + MIN(MAX(scroll_x - PRE_SCROLL, 0), MAX(event_str_len - 17, 0)));

    // Error-level events are highlighted
    write_text(0, i + row, buf, get_event_level() == EVENT_LEVEL_ERROR && ev.event_pointer->level == EVENT_LEVEL_ERROR);
  }

  // Clear remaining lines
  memset(buf, ' ', sizeof(buf));
  buf[21] = '\0';
  for (; i < count; i++) {
    write_text(0, i + row, buf, false);
  }

  // Update scrolling (if event names are too long)
  if (longest_event_str > 17) {
    scroll_x++;
    if (scroll_x > longest_event_str - 17 + PRE_SCROLL + POST_SCROLL) {
      scroll_x = 0;
    }
  } else {
    scroll_x = 0;
  }
}

static bool oled_bus_live(uint8_t alive) {
  // The counter is CAN_STILL_ALIVE - 1 before any frame, then set to CAN_STILL_ALIVE on each one
  // and counted down once a second. A rise, or a full count, is a frame. Until then the datalayer
  // still holds boot defaults, which must not be drawn as a pack.
  static bool inited = false;
  static uint8_t last = 0;
  static bool seen = false;
  if (!inited) {
    last = alive;
    inited = true;
    return false;
  }
  if (alive > last || alive >= CAN_STILL_ALIVE) {
    seen = true;
  }
  last = alive;
  return seen && alive > 0;
}

static bool oled_tesla_pack() {
  return user_selected_battery_type == BatteryType::TeslaModel3Y ||
         user_selected_battery_type == BatteryType::TeslaModelSX ||
         user_selected_battery_type == BatteryType::TeslaLegacy;
}

static HealthInputs collect_health(bool live) {
  HealthInputs in{};
  const auto& status = datalayer.battery.status;
  const auto& info = datalayer.battery.info;
  const DATALAYER_INFO_TESLA& tesla = datalayer_extended.tesla;

  if (oled_tesla_pack()) {
    // real_soc is the held UI SOC (0.01 %). It matches the raw 0.1 % field only while that hold
    // is a reading: after the pack's own 30 minute hold expires, real_soc is 0 and the raw field
    // is not, which is "no SOC" rather than a measured 0 %.
    if (live && tesla.battery_soc_ui <= 1000 && status.real_soc == tesla.battery_soc_ui * 10) {
      in.soc = true;
      in.soc_pptt = status.real_soc;
    }
    // nominal_full_held_x10 is the current full-pack energy (0.1 kWh), 0 when it is not known.
    // info.total_capacity_Wh on a Tesla is the capacity when new, or a nameplate, not this number.
    if (live && TeslaBattery::energy_x10_plausible(tesla.nominal_full_held_x10)) {
      in.capacity = true;
      in.capacity_x10 = tesla.nominal_full_held_x10;
    }
    // Legacy S/X uses the hardware-id nameplate as the SOH denominator. That is not the pack's
    // own capacity when new, so the SOH row stays unavailable there. 3/Y and new S/X publish both
    // operands from the pack, and soh_estimate_known means the estimate was actually calculated.
    const bool pack_soh = user_selected_battery_type != BatteryType::TeslaLegacy && tesla.soh_estimate_known &&
                          TeslaBattery::energy_x10_plausible(tesla.battery_beginning_of_life);
    if (live && in.capacity && pack_soh) {
      in.soh = true;
      in.soh_current_x10 = tesla.nominal_full_held_x10;
      in.soh_new_x10 = tesla.battery_beginning_of_life;
    }
    if (live && tesla.cac_valid && tesla_cac_plausible(tesla.cac_min_x10, tesla.cac_avg_x10, tesla.cac_max_x10)) {
      in.cac = true;
      in.cac_min_x10 = tesla.cac_min_x10;
      in.cac_max_x10 = tesla.cac_max_x10;
      in.cac_avg_x10 = tesla.cac_avg_x10;
    }
    if (live && tesla.battery_soc_max > 0 && tesla.battery_soc_max <= 1000 &&
        tesla.battery_soc_min <= tesla.battery_soc_max) {
      in.socimb = true;
      in.soc_min_x10 = (uint16_t)tesla.battery_soc_min;
      in.soc_max_x10 = (uint16_t)tesla.battery_soc_max;
    }
  } else if (live && status.voltage_dV > 0) {
    in.soc = true;
    in.soc_pptt = status.real_soc;
    if (info.total_capacity_Wh > 0) {
      const uint32_t x10 = (info.total_capacity_Wh + 50u) / 100u;
      if (x10 > 0 && x10 <= 65535u) {
        in.capacity = true;
        in.capacity_x10 = (uint16_t)x10;
      }
    }
  }

  uint8_t cells = info.number_of_cells;
  if (cells > MAX_AMOUNT_CELLS) {
    cells = MAX_AMOUNT_CELLS;
  }
  uint16_t min_mV = 0;
  uint16_t max_mV = 0;
  unsigned valid_cells = 0;
  for (uint8_t i = 0; i < cells; i++) {
    const uint16_t mV = status.cell_voltages_mV[i];
    if (mV == 0) {
      continue;
    }
    if (valid_cells == 0 || mV < min_mV) {
      min_mV = mV;
    }
    if (valid_cells == 0 || mV > max_mV) {
      max_mV = mV;
    }
    valid_cells++;
  }
  if (live && valid_cells >= 2 && max_mV >= min_mV) {
    in.imbalance = true;
    in.imbalance_mV = (uint16_t)(max_mV - min_mV);
  }
  return in;
}

static void framebuffer_text(uint8_t* frame, int x, const char* str) {
  while (*str && x < 128) {
    char c = *str++;
    if (c < ' ' || c > '~') {
      c = '!';
    }
    const uint8_t* glyph = font6x8_basic[c - ' '];
    for (int col = 0; col < 6 && x < 128; col++, x++) {
      frame[x] = glyph[col];
    }
  }
}

// Sends the screen one 128-byte page at a time, so no 1 KB frame is kept. Page 0 is the text row,
// and column[x] lights the bottom column[x] pixel rows of x (bars never reach page 0).
static void write_cell_bars(const char* text, const uint8_t* column) {
  for (int page = 0; page < 8; page++) {
    uint8_t buf[128] = {0};
    if (page == 0) {
      framebuffer_text(buf, 0, text);
    } else if (column != nullptr) {
      for (int x = 0; x < 128; x++) {
        const int skip = 64 - column[x] - page * 8;  // unlit rows at the top of this page
        buf[x] = skip <= 0 ? 0xFF : skip >= 8 ? 0 : (uint8_t)(0xFF << skip);
      }
    }
    set_ram_pointer(0, page);
    i2c_data(buf, sizeof(buf));
  }
}

static void print_cell_bars() {
  static CellHold hold{};
  const bool live = oled_bus_live(datalayer.battery.status.CAN_battery_still_alive);
  uint16_t count = datalayer.battery.info.number_of_cells;
  if (count > MAX_AMOUNT_CELLS) {
    count = MAX_AMOUNT_CELLS;
  }
  const bool draw = cell_hold_step(hold, live, datalayer.battery.status.cell_voltages_mV, count, millis());

  uint8_t column[128];
  const CellScale scale = cell_voltage_scale(hold.mv, hold.count);
  char header[22];
  if (!draw || !layout_cell_bars(hold.mv, hold.count, column) ||
      !format_cell_header(header, scale.min_mV, scale.max_mV)) {
    write_cell_bars("no cell data", nullptr);
    return;
  }
  write_cell_bars(header, column);
}

static void print_battery_health() {
  static HealthHold hold{};
  const bool live = oled_bus_live(datalayer.battery.status.CAN_battery_still_alive);
  const HealthInputs shown = health_hold_step(hold, collect_health(live), millis());
  HealthRows rows;
  format_health(shown, rows);
  for (int row = 0; row < 8; row++) {
    write_text(0, row, rows.line[row], false);
  }
}

static void print_network_status(int row) {
  char buf[22];
  memset(buf, ' ', sizeof(buf));
  buf[21] = '\0';

  if (network_connected()) {
    cpy(buf, network_localIP().toString().c_str());
    print3(buf + 16, WiFi.RSSI());
    buf[19] = 'd';
    buf[20] = 'B';
  }

  write_text(0, row, buf, false);
}

static void print_status_pages(uint32_t elapsed_ms) {
  // Each pack's pages in turn, then the system limits, STATUS_PAGE_MS each
  const StatusSlot slot = status_page_slot(elapsed_ms, (uint32_t)num_batteries);

  if (slot.battery == 0) {
    print_battery_status(0, datalayer.battery.status, 1, slot.page);
  } else if (slot.battery == 1) {
    print_battery_status(0, datalayer.battery2.status, 2, slot.page);
  } else {
    print_battery_status(0, datalayer.battery3.status, 3, slot.page);
  }

  write_text(0, 2, "---------------------", false);

  // Print the events below
  print_events(3, 3);

  write_text(0, 6, "---------------------", false);

  // Then IP/RSSI at the bottom
  print_network_status(7);
}

void update_display() {
  if (!display_initialized) {
    return;
  }

  // Status stays on its existing 500 ms cadence. Health and cell bars refresh at 1 Hz.
  // Cycle picks one of those three with a millis difference, so a page change does not wait
  // out the previous page's period and does not block the task.
  auto currentMillis = millis();
  const DisplayMode selected = user_selected_display_mode;
  static uint32_t cycle_origin_ms = 0;
  static bool cycle_running = false;
  if (selected == DisplayMode::Cycle) {
    if (!cycle_running) {
      cycle_origin_ms = currentMillis;
      cycle_running = true;
    }
  } else {
    cycle_running = false;
  }
  // Status stays up for one full round of its pages, which depends on the pack count.
  const DisplayMode mode =
      selected == DisplayMode::Cycle
          ? display_cycle_page((uint32_t)(currentMillis - cycle_origin_ms), status_dwell_ms((uint32_t)num_batteries))
          : selected;

  static DisplayMode painted = DisplayMode::Status;
  static bool have_painted = false;
  const bool page_changed = have_painted && painted != mode;

  // Entering Status starts its pages from the first one, so each gets its full 3 s, and a new
  // page is drawn when its time comes rather than on the next 500 ms tick.
  static uint32_t status_origin_ms = 0;
  static uint32_t status_slot_painted = 0;
  const bool status_entered = mode == DisplayMode::Status && (!have_painted || painted != DisplayMode::Status);
  if (status_entered) {
    status_origin_ms = currentMillis;
  }
  const uint32_t status_elapsed_ms = (uint32_t)(currentMillis - status_origin_ms);
  const uint32_t status_slot = status_elapsed_ms / STATUS_PAGE_MS;
  const bool slot_changed = mode == DisplayMode::Status && !status_entered && status_slot != status_slot_painted;

  const uint32_t period_ms = mode == DisplayMode::Status ? 500 : 1000;
  if (!page_changed && !slot_changed && (uint32_t)(currentMillis - lastUpdateMillis) < period_ms) {
    return;
  }

  // A mode change has to wipe the previous page. Status itself is not cleared between frames.
  if (page_changed) {
    clear();
  }
  painted = mode;
  have_painted = true;

  if (mode == DisplayMode::Health) {
    print_battery_health();
  } else if (mode == DisplayMode::CellBars) {
    print_cell_bars();
  } else {
    print_status_pages(status_elapsed_ms);
    status_slot_painted = status_slot;
  }
  lastUpdateMillis = currentMillis;
}

#endif  // SMALL_FLASH_DEVICE
