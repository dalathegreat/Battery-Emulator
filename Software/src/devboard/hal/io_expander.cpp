#include "io_expander.h"

// The expanders exist in the Unified firmware only. The host tests build all but the task that talks to them.
#if defined(HW_UNIFIED) || defined(UNIT_TEST)

#include "../utils/events.h"
#include "driver/gpio.h"

namespace {

// How often to talk to an expander, in ms
constexpr uint32_t CHECK_INTERVAL = 100;  // to notice one that was reset, or a change its interrupt line missed
constexpr uint32_t POLL_INTERVAL = 50;    // for inputs without an interrupt line
constexpr uint32_t RETRY_INTERVAL = 10;   // after it did not answer
constexpr uint32_t INTERRUPT_GAP = 5;     // at least, so that an input that never rests does not take up the bus

// How long an expander can go without answering before it counts as gone, which rides out what contactors
// switching close to its bus disturb
constexpr uint32_t GONE_AFTER = 500;

constexpr uint32_t both_halves(uint16_t pins) {
  return (uint32_t)pins << 16 | pins;
}

}  // namespace

void IoExpander::set_input(int bit, bool pull_up) {
  const uint16_t pin = 1 << bit;
  claimed.fetch_and(~(uint32_t)pin);
  outputs.fetch_and(~((uint32_t)pin << 16));
  if (!pull_up) {
    inputs.fetch_and(~(uint32_t)pin);
  }
  inputs.fetch_or(pull_up ? both_halves(pin) : (uint32_t)pin << 16);
  sampled.fetch_and(~(uint32_t)pin);
}

void IoExpander::set_output(int bit) {
  const uint16_t pin = 1 << bit;
  inputs.fetch_and(~both_halves(pin));
  claimed.fetch_or(pin);
}

bool IoExpander::write(int bit, bool level) {
  const uint16_t pin = 1 << bit;
  if (!(claimed & pin)) {
    return false;
  }
  const uint32_t before = outputs;
  // The level first, as service() can take the pin for an output from the moment it is marked as one
  if (level) {
    outputs.fetch_or(pin);
  } else {
    outputs.fetch_and(~(uint32_t)pin);
  }
  outputs.fetch_or((uint32_t)pin << 16);
  return outputs != before;
}

bool IoExpander::settled(int bit) const {
  const uint16_t pin = 1 << bit;
  if ((inputs >> 16) & pin) {
    return sampled & pin;
  }
  return ((outputs ^ driven) & both_halves(pin)) == 0;
}

bool IoExpander::take_dropped(int bit) {
  const uint16_t pin = 1 << bit;
  if (!(dropped & pin)) {
    return false;
  }
  outputs.fetch_and(~((uint32_t)pin << 16));  // Released until the next write()
  dropped.fetch_and(~(uint32_t)pin);
  return true;
}

bool IoExpander::begin() {
  if (config.reset_pin != GPIO_NUM_NC) {
    // The level first, so that the pin does not go low on the way and reset a chip that holds outputs
    gpio_set_level(config.reset_pin, 1);
    pinMode(config.reset_pin, OUTPUT);
    gpio_hold_dis(config.reset_pin);  // see hold_io_expander_outputs()
  }

  // The restart can have cut off a transfer, with the chip still holding the bus until a failed try clears it
  for (int attempt = 0; attempt < 3; attempt++) {
    ExpanderPins found;
    bool intact;
    uint16_t levels;
    if (chip.read(found, intact, levels)) {
      outputs = (uint32_t)(found.outputs & config.held) << 16 | found.levels;
      break;
    }
  }
  return service();
}

void IoExpander::release_unclaimed() {
  outputs.fetch_and(claimed << 16 | 0xFFFF);
}

void IoExpander::release_all(bool but_held) {
  claimed = 0;
  outputs.fetch_and((uint32_t)(but_held ? config.held : 0) << 16 | 0xFFFF);
}

bool IoExpander::service() {
  const bool answered = exchange();
  last_service = millis();
  if (answered) {
    failing = false;
    gone = false;
  } else if (!failing) {
    failing = true;
    failing_since = last_service;
  } else if (last_service - failing_since >= GONE_AFTER) {
    gone = true;
  }
  return answered;
}

uint32_t IoExpander::due_in(bool line_low) const {
  uint32_t interval = CHECK_INTERVAL;
  if (failing) {
    interval = gone ? CHECK_INTERVAL : RETRY_INTERVAL;
  } else if (wanted() != confirmed) {
    return 0;
  } else if (line_low) {
    interval = INTERRUPT_GAP;
  } else if (inputs != 0 && config.interrupt_pin == GPIO_NUM_NC) {
    interval = POLL_INTERVAL;
  }
  const uint32_t elapsed = millis() - last_service;
  return elapsed < interval ? interval - elapsed : 0;
}

ExpanderPins IoExpander::wanted() const {
  const uint32_t out = outputs;
  const uint32_t in = inputs;
  ExpanderPins pins;
  pins.outputs = (out >> 16) & ~dropped;
  pins.levels = out;
  pins.pull_ups = in;
  pins.watched = config.interrupt_pin != GPIO_NUM_NC ? in >> 16 : 0;
  return pins;
}

// One round with the chip. Returns true once it confirms that it does all that is wanted.
bool IoExpander::exchange() {
  const uint16_t in_use = inputs >> 16;
  ExpanderPins want = wanted();

  // New levels go out first, to be on the pins without delay
  if (want.levels != confirmed.levels) {
    sent_levels = want.levels;
    if (!chip.write_levels(want.levels)) {
      return false;
    }
  }

  // Mostly the first look finds all as it should be. If not, the chip is set up and looked at again.
  for (int attempt = 0; attempt < 2; attempt++) {
    ExpanderPins found;
    bool intact;
    uint16_t levels;
    if (!chip.read(found, intact, levels)) {
      return false;
    }

    // The outputs that are no longer as the chip last confirmed them, although nobody asked for it
    const auto lost_outputs = [&]() -> uint16_t {
      const uint16_t flipped = (found.levels ^ confirmed.levels) & (found.levels ^ sent_levels);
      return confirmed.outputs & want.outputs & (~found.outputs | flipped);
    };

    // Noise on the bus can garble what is read. So that it cannot open contactors, a lost output and an input that
    // changed only count when a second look says the same.
    uint16_t lost = lost_outputs();
    if (lost != 0 || ((levels ^ pin_levels) & in_use) != 0) {
      const uint16_t first_look = levels;
      if (!chip.read(found, intact, levels)) {
        return false;
      }
      lost &= lost_outputs();
      const uint16_t unsure = first_look ^ levels;
      levels = (levels & ~unsure) | (pin_levels & unsure);
    }

    // A chip that was reset is just set up again, except for the contactors that were on. Those have opened, and
    // closing them now would skip the precharge, so that is left to the contactor control.
    if (lost != 0) {
      dropped.fetch_or(lost & config.contactors & (confirmed.levels ^ config.active_low));
      want.outputs &= ~dropped;
      confirmed.outputs &= ~lost;
      was_reset = true;
    }

    if (intact && found == want) {
      confirmed = want;
      sent_levels = want.levels;
      driven = (uint32_t)want.outputs << 16 | want.levels;
      pin_levels = levels;
      sampled = in_use;
      return true;
    }
    sent_levels = want.levels;
    if (!chip.write_all(want)) {
      return false;
    }
  }
  return false;
}

// ── Pins by number ──────────────────────────────────────────────────────────────────────────────────────────

std::vector<IoExpander*>& io_expanders() {
  static std::vector<IoExpander*> expanders;
  return expanders;
}

const char* io_expander_id(size_t index) {
  return index < io_expanders().size() ? io_expanders()[index]->id() : "";
}

static IoExpander* expander_with(int pin) {
  const size_t index = expander_of(pin);
  return io_on_expander(pin) && index < io_expanders().size() ? io_expanders()[index] : nullptr;
}

#ifdef HW_UNIFIED
static void serve(IoExpander& expander);
#else
static void serve(IoExpander& expander) {
  expander.service();
}
#endif

void io_pin_mode(int pin, uint8_t mode) {
  if (!io_on_expander(pin)) {
    pinMode(pin, mode);
  } else if (IoExpander* expander = expander_with(pin)) {
    if ((mode & OUTPUT) == OUTPUT) {
      expander->set_output(expander_bit(pin));
    } else {
      expander->set_input(expander_bit(pin), mode == INPUT_PULLUP);
      serve(*expander);
    }
  }
}

void io_write(int pin, uint8_t level) {
  if (!io_on_expander(pin)) {
    digitalWrite(pin, level);
  } else if (IoExpander* expander = expander_with(pin)) {
    if (expander->write(expander_bit(pin), level != LOW)) {
      serve(*expander);
    }
  }
}

int io_read(int pin) {
  if (!io_on_expander(pin)) {
    return digitalRead(pin);
  }
  const IoExpander* expander = expander_with(pin);
  return expander != nullptr && expander->read(expander_bit(pin)) ? HIGH : LOW;
}

bool io_settled(int pin) {
  const IoExpander* expander = expander_with(pin);
  return expander == nullptr || expander->settled(expander_bit(pin));
}

bool io_take_dropped(int pin) {
  IoExpander* expander = expander_with(pin);
  return expander != nullptr && expander->take_dropped(expander_bit(pin));
}

// ── Events ──────────────────────────────────────────────────────────────────────────────────────────────────

void monitor_io_expanders() {
  int missing = -1;
  for (size_t i = 0; i < io_expanders().size(); i++) {
    if (missing < 0 && io_expanders()[i]->missing()) {
      missing = i;
    }
    if (io_expanders()[i]->take_reset()) {
      if (io_expanders()[i]->has_dropped()) {
        // Contactors of a driver other than the contactor control. They stay open, and so the event stays active.
        set_event_latched(EVENT_GPIO_EXPANDER_RESET, i);
      } else if (get_event_pointer(EVENT_GPIO_EXPANDER_RESET)->state != EVENT_STATE_ACTIVE_LATCHED) {
        // Only a record of it
        set_event(EVENT_GPIO_EXPANDER_RESET, i);
        clear_event(EVENT_GPIO_EXPANDER_RESET);
      }
    }
  }

  const EVENTS_STRUCT_TYPE* event = get_event_pointer(EVENT_GPIO_EXPANDER_MISSING);
  if (missing < 0) {
    clear_event(EVENT_GPIO_EXPANDER_MISSING);
  } else if (event->state != EVENT_STATE_ACTIVE || event->data != missing) {
    set_event(EVENT_GPIO_EXPANDER_MISSING, missing);
  }
}

#endif  // HW_UNIFIED || UNIT_TEST

#ifdef HW_UNIFIED

#include <algorithm>
#include "../../system_settings.h"
#include "../utils/logging.h"
#include "board_config.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal.h"

static TaskHandle_t setup_task = nullptr;     // runs setup(), and talks to the expanders itself until
static TaskHandle_t expander_task = nullptr;  // this one takes over, in start_io_expanders()
static bool outputs_held = false;

static void serve(IoExpander& expander) {
  if (setup_task != nullptr && xTaskGetCurrentTaskHandle() == setup_task) {
    expander.service();
  } else if (expander_task != nullptr) {
    xTaskNotifyGive(expander_task);
  }
}

// An ESP32 can miss edges on the INT lines of the CAN controllers while another pin of the same group, IO0-31 or
// IO32-39, has an interrupt too (erratum GPIO-3.14). So the task looks at the line there, every INTERRUPT_GAP ms.
#ifdef CONFIG_IDF_TARGET_ESP32
static constexpr bool LINE_INTERRUPTS = false;
#else
static constexpr bool LINE_INTERRUPTS = true;
#endif

static void IRAM_ATTR on_interrupt_line() {
  BaseType_t woken = pdFALSE;
  vTaskNotifyGiveFromISR(expander_task, &woken);
  portYIELD_FROM_ISR(woken);
}

static void run_io_expanders(void*) {
  uint32_t wait_ms = 0;
  while (true) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
    wait_ms = CHECK_INTERVAL;
    for (IoExpander* expander : io_expanders()) {
      const gpio_num_t line = expander->interrupt_pin();
      const uint32_t due = expander->due_in(line != GPIO_NUM_NC && digitalRead(line) == LOW);
      if (due == 0) {
        expander->service();
      }
      wait_ms = std::min(wait_ms, due);
      if (!LINE_INTERRUPTS && expander->watches_line()) {
        wait_ms = std::min(wait_ms, INTERRUPT_GAP);
      }
    }
  }
}

// The firmware or board config that starts next may not know of the expander, which would go on driving its
// outputs. So they are released first, as the ESP32's own are when it resets.
static void release_before_restart() {
  for (IoExpander* expander : io_expanders()) {
    expander->release_all(outputs_held);
  }
  xTaskNotifyGive(expander_task);
  const auto all_released = [] {
    return std::all_of(io_expanders().begin(), io_expanders().end(),
                       [](const IoExpander* expander) { return expander->released(); });
  };
  for (int ms = 0; ms < 100 && !all_released(); ms++) {
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

void init_io_expanders() {
  setup_task = xTaskGetCurrentTaskHandle();
  for (const IoExpanderConfig& config : board_config.expanders) {
    IoExpander* expander = new IoExpander(*config.model->create(config), config);
    io_expanders().push_back(expander);
    logging.printf("GPIO expander %s: %s\n", expander->id(), expander->begin() ? "ready" : "does not respond");
  }
}

void start_io_expanders() {
  if (io_expanders().empty()) {
    return;
  }
  setup_task = nullptr;
  for (IoExpander* expander : io_expanders()) {
    expander->release_unclaimed();
  }
  // Next to the core loop and ahead of it. It mostly waits for the bus, so it takes little time from the loop.
  xTaskCreatePinnedToCore(run_io_expanders, "io_expanders", 3072, nullptr, TASK_EXPANDER_PRIO, &expander_task,
                          esp32hal->CORE_FUNCTION_CORE());
  for (const IoExpander* expander : io_expanders()) {
    if (expander->interrupt_pin() != GPIO_NUM_NC) {
      pinMode(expander->interrupt_pin(), INPUT_PULLUP);
      if (LINE_INTERRUPTS) {
        attachInterrupt(expander->interrupt_pin(), on_interrupt_line, FALLING);
      }
    }
  }
  if (esp_register_shutdown_handler(release_before_restart) != ESP_OK) {
    logging.println("GPIO expanders: outputs stay on across a restart, no room for the shutdown handler");
  }
}

void hold_io_expander_outputs() {
  outputs_held = true;
  // An expander that is reset along with the ESP32 would let go of them, so its reset pin is latched as it is, high
  for (const IoExpanderConfig& config : board_config.expanders) {
    if (config.held != 0 && config.reset_pin != GPIO_NUM_NC) {
      gpio_hold_en(config.reset_pin);
    }
  }
}

#endif  // HW_UNIFIED
