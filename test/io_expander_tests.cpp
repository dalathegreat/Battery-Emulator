#include <gtest/gtest.h>

#include <Arduino.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../Software/src/battery/CHARGEBYTE-CCS.h"
#include "../Software/src/communication/contactorcontrol/comm_contactorcontrol.h"
#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/devboard/hal/hal.h"
#include "../Software/src/devboard/hal/io_expander.h"
#include "../Software/src/devboard/hal/mcp23x17.h"
#include "../Software/src/devboard/safety/safety.h"
#include "../Software/src/devboard/utils/events.h"

/* The pins on GPIO expanders, from the functions in io_pins.h that drivers use down to the bytes on the I2C bus,
   where an MCP23017 made of software answers. It has the registers, the address pointer, the pins and the interrupt
   line that the datasheet describes, so these tests assert on what a real one would be made to do. */

// Mirrors the file-scope FSM in comm_contactorcontrol.cpp. Must match it.
enum SeqState { DISCONNECTED, START_PRECHARGE, PRECHARGE, POSITIVE, PRECHARGE_OFF, COMPLETED, SHUTDOWN_REQUESTED };
extern SeqState contactorStatus;

namespace {

// Registers by their addresses while IOCON.BANK is clear. The one of port B follows that of port A.
enum : uint8_t { IODIR = 0x00, GPINTEN = 0x04, INTCON = 0x08, IOCON = 0x0A, GPPU = 0x0C, LEVELS = 0x12, OLAT = 0x14 };

class SoftwareMcp23017 {
 public:
  bool answers = true;
  uint16_t pulled_low = 0;  // pins that something outside connects to GND
  std::vector<std::vector<uint8_t>> writes;
  int reads = 0;
  std::function<void(uint8_t* read)> garble_next_read;

  // Whether it ever drove a pin high or low, one bit each
  uint16_t drove_high = 0;
  uint16_t drove_low = 0;

  SoftwareMcp23017() { reset(); }

  // As when its supply dips, or its RESET pin is pulled low
  void reset() {
    std::fill(std::begin(registers), std::end(registers), 0);
    registers[IODIR] = registers[IODIR + 1] = 0xFF;
    changed[0] = changed[1] = false;
  }

  uint16_t get(uint8_t first) const { return registers[first] | registers[first + 1] << 8; }
  void set(uint8_t first, uint16_t value) {
    registers[first] = value;
    registers[first + 1] = value >> 8;
  }

  uint16_t outputs() const { return ~get(IODIR); }
  uint16_t levels() const {
    const uint16_t inputs = ~pulled_low & get(GPPU);  // An input that nothing drives reads low here
    return (outputs() & get(OLAT)) | (~outputs() & inputs);
  }
  // What it drives a pin to: 1, 0, or -1 when it does not drive it
  int drives(int bit) const { return outputs() >> bit & 1 ? get(OLAT) >> bit & 1 : -1; }

  void pull_low(int bit, bool low) {
    const uint16_t before = levels();
    pulled_low = low ? pulled_low | 1 << bit : pulled_low & ~(1 << bit);
    for (int port = 0; port < 2; port++) {
      changed[port] |= ((before ^ levels()) & get(GPINTEN)) >> 8 * port & 0xFF;
    }
  }
  bool interrupt_line_low() const { return changed[0] || changed[1]; }

  bool transfer(const uint8_t* written, size_t count, uint8_t* read, size_t read_count) {
    if (!answers) {
      return false;
    }
    uint8_t address = written[0];
    for (size_t i = 1; i < count; i++) {
      write_register(address, written[i]);
      address = next(address);
    }
    if (count > 1) {
      writes.push_back(std::vector<uint8_t>(written, written + count));
    }
    if (read_count > 0) {
      reads++;
      for (size_t i = 0; i < read_count; i++) {
        read[i] = read_register(address);
        address = next(address);
      }
      if (garble_next_read) {
        garble_next_read(read);
        garble_next_read = nullptr;
      }
    }
    return true;
  }

 private:
  uint8_t registers[0x16];
  bool changed[2];

  bool banked() const { return registers[IOCON] & 0x80; }
  // The register behind an address, which IOCON.BANK rearranges, or -1 for none
  int at(uint8_t address) const {
    if (!banked()) {
      return address < sizeof(registers) ? address : -1;
    }
    return (address & 0x0F) <= 0x0A && address < 0x20 ? (address & 0x0F) * 2 + (address >> 4) : -1;
  }
  uint8_t next(uint8_t address) const {
    if (registers[IOCON] & 0x20) {  // SEQOP: stay on the register, or on its pair
      return banked() ? address : address ^ 1;
    }
    return address + 1;
  }

  void write_register(uint8_t address, uint8_t value) {
    const int index = at(address);
    if (index < 0) {
      return;
    }
    registers[index] = value;
    if (index == IOCON || index == IOCON + 1) {
      registers[IOCON] = registers[IOCON + 1] = value;  // One register at two addresses
    }
    drove_high |= outputs() & get(OLAT);
    drove_low |= outputs() & ~get(OLAT);
  }

  uint8_t read_register(uint8_t address) {
    const int index = at(address);
    if (index == LEVELS || index == LEVELS + 1) {
      changed[index - LEVELS] = false;
      return levels() >> 8 * (index - LEVELS);
    }
    return index < 0 ? 0 : registers[index];
  }
};

constexpr int A(int n) {
  return expander_pin(0, n);
}
constexpr int B(int n) {
  return expander_pin(0, 8 + n);
}
constexpr uint16_t bit(int pin) {
  return 1 << expander_bit(pin);
}

class IoExpanderTest : public ::testing::Test {
 protected:
  SoftwareMcp23017 chip;
  IoExpanderConfig config;
  std::unique_ptr<Mcp23017> driver;
  std::unique_ptr<IoExpander> expander;
  unsigned long now = 100000;

  void SetUp() override {
    set_millis64(now);
    i2c_transfer_hook = [this](const uint8_t* written, size_t count, uint8_t* read, size_t read_count) {
      return chip.transfer(written, count, read, read_count);
    };
    config.id = "expander_1";
    config.address = 0x20;
  }

  void TearDown() override {
    io_expanders().clear();
    i2c_transfer_hook = nullptr;
    set_millis64(0);
  }

  // As init_io_expanders() does with one from the board config
  void begin() {
    i2c_master_bus_handle_t bus;
    i2c_new_master_bus(nullptr, &bus);
    driver = std::make_unique<Mcp23017>(config, bus);
    expander = std::make_unique<IoExpander>(*driver, config);
    io_expanders() = {expander.get()};
    expander->begin();
  }

  void advance(unsigned long ms) {
    now += ms;
    set_millis64(now);
  }

  // What the task does: a service whenever one is due
  void run_for(unsigned long ms) {
    for (unsigned long i = 0; i < ms; i++) {
      advance(1);
      if (expander->due_in(config.interrupt_pin != GPIO_NUM_NC && chip.interrupt_line_low()) == 0) {
        expander->service();
      }
    }
  }
};

// ── The numbers ──────────────────────────────────────────────────────────────────────────────────────────────

TEST(IoPinNumbers, StayClearOfThePinsWithAMeaning) {
  EXPECT_FALSE(io_on_expander(GPIO_NUM_NC));
  EXPECT_FALSE(io_on_expander(48)) << "the ESP32-S3's last pin";
  EXPECT_FALSE(io_on_expander(48 + 49)) << "RGB_BUILTIN of the Arduino core";
  EXPECT_FALSE(io_on_expander((uint8_t)GPIO_NUM_NC));
  EXPECT_TRUE(io_on_expander(expander_pin(0, 0)));
  EXPECT_TRUE(io_on_expander(expander_pin(MAX_IO_EXPANDERS - 1, 15)));
  EXPECT_LE(expander_pin(MAX_IO_EXPANDERS - 1, 15), 254) << "drivers pass pins as uint8_t";
  for (int pin = expander_pin(0, 0); pin <= expander_pin(MAX_IO_EXPANDERS - 1, 15); pin++) {
    EXPECT_EQ(expander_pin(expander_of(pin), expander_bit(pin)), pin);
  }
}

TEST(IoPinNumbers, PinsOfTheEsp32GoToTheArduinoFunctions) {
  clear_pin_writes();
  io_write(5, HIGH);
  ASSERT_EQ(get_pin_writes().size(), 1u);
  EXPECT_EQ(get_pin_writes()[0].pin, 5);
  EXPECT_EQ(get_pin_writes()[0].value, HIGH);
  EXPECT_TRUE(io_settled(5));
  EXPECT_FALSE(io_take_dropped(5));
}

// ── The reset pin ────────────────────────────────────────────────────────────────────────────────────────────

// Until the firmware drives it, a pull-down resistor can keep the chip in reset, where it does not answer
TEST_F(IoExpanderTest, LeavesResetBeforeAnythingElse) {
  static bool in_reset;
  in_reset = true;
  pin_mode_hook = [](uint8_t pin, uint8_t mode) {
    // The pin drives whatever level was set last, and low if none was
    const auto& writes = get_pin_writes();
    in_reset = pin != GPIO_NUM_6 || mode != OUTPUT || writes.empty() || writes.back().value != HIGH;
  };
  i2c_transfer_hook = [transfer = i2c_transfer_hook](const uint8_t* written, size_t count, uint8_t* read,
                                                     size_t read_count) {
    EXPECT_FALSE(in_reset);
    return transfer(written, count, read, read_count);
  };
  clear_pin_writes();
  config.reset_pin = GPIO_NUM_6;
  begin();
  pin_mode_hook = nullptr;

  EXPECT_GT(chip.reads, 0);
  ASSERT_EQ(get_pin_writes().size(), 1u) << "the pin stays high";
  EXPECT_EQ(get_pin_writes()[0].pin, GPIO_NUM_6);
}

TEST_F(IoExpanderTest, NeedsNoResetPin) {
  clear_pin_writes();
  begin();
  EXPECT_TRUE(get_pin_writes().empty());
}

// ── Outputs ──────────────────────────────────────────────────────────────────────────────────────────────────

TEST_F(IoExpanderTest, AnOutputStartsAtTheLevelItIsGiven) {
  begin();
  io_pin_mode(B(1), OUTPUT);
  EXPECT_EQ(chip.drives(9), -1) << "no level has been asked for yet";

  io_write(B(1), HIGH);
  EXPECT_EQ(chip.drives(9), 1);
  EXPECT_EQ(chip.drove_low, 0) << "an active low relay would have clicked";
  EXPECT_EQ(chip.outputs(), bit(B(1))) << "a pin that no port uses is left alone";
  EXPECT_EQ(chip.get(GPPU), 0);

  io_write(B(1), LOW);
  EXPECT_EQ(chip.drives(9), 0);
}

TEST_F(IoExpanderTest, ANewLevelIsTheFirstThingSent) {
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_write(A(0), LOW);
  chip.writes.clear();

  io_write(A(0), HIGH);
  ASSERT_EQ(chip.writes.size(), 1u) << "nothing else has to be set up again";
  EXPECT_EQ(chip.writes[0], (std::vector<uint8_t>{OLAT, 0x01, 0x00}));

  chip.writes.clear();
  const int reads = chip.reads;
  io_write(A(0), HIGH);
  EXPECT_TRUE(chip.writes.empty());
  EXPECT_EQ(chip.reads, reads) << "the same level again takes no transfer";
}

TEST_F(IoExpanderTest, AnOutputIsSettledOnceTheChipConfirmsIt) {
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_write(A(0), LOW);
  EXPECT_TRUE(io_settled(A(0)));

  chip.answers = false;
  io_write(A(0), HIGH);
  EXPECT_FALSE(io_settled(A(0)));
  chip.answers = true;
  run_for(10);
  EXPECT_TRUE(io_settled(A(0)));
  EXPECT_EQ(chip.drives(0), 1);
}

TEST_F(IoExpanderTest, IgnoresWritesToAPinThatIsNoOutput) {
  begin();
  io_write(A(0), HIGH);
  EXPECT_EQ(chip.outputs(), 0);
  io_pin_mode(A(0), INPUT);
  io_write(A(0), HIGH);
  EXPECT_EQ(chip.outputs(), 0);
}

// ── Inputs ───────────────────────────────────────────────────────────────────────────────────────────────────

TEST_F(IoExpanderTest, AnInputFollowsItsPin) {
  begin();
  io_pin_mode(A(2), INPUT_PULLUP);
  EXPECT_EQ(chip.get(GPPU), bit(A(2)));
  EXPECT_TRUE(io_settled(A(2)));
  EXPECT_EQ(io_read(A(2)), HIGH);

  chip.pull_low(2, true);
  run_for(50);
  EXPECT_EQ(io_read(A(2)), LOW);
  chip.pull_low(2, false);
  run_for(50);
  EXPECT_EQ(io_read(A(2)), HIGH);

  io_pin_mode(A(2), INPUT);
  EXPECT_EQ(chip.get(GPPU), 0) << "without the pull-up";
  EXPECT_EQ(io_read(A(2)), LOW);
}

TEST_F(IoExpanderTest, AnInputIsNotSettledBeforeItHasBeenRead) {
  chip.answers = false;
  begin();
  io_pin_mode(A(2), INPUT_PULLUP);
  EXPECT_FALSE(io_settled(A(2)));
  chip.answers = true;
  run_for(100);
  EXPECT_TRUE(io_settled(A(2)));
  EXPECT_EQ(io_read(A(2)), HIGH);
}

TEST_F(IoExpanderTest, ReadsBackTheLevelOfAnOutput) {
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_write(A(0), HIGH);
  EXPECT_EQ(io_read(A(0)), HIGH);
  io_write(A(0), LOW);
  EXPECT_EQ(io_read(A(0)), LOW);
}

TEST_F(IoExpanderTest, TheInterruptLineReportsBothEdgesOfTheInputsInUse) {
  config.interrupt_pin = GPIO_NUM_5;
  begin();
  io_pin_mode(A(2), INPUT_PULLUP);
  io_pin_mode(B(3), OUTPUT);
  io_write(B(3), HIGH);
  EXPECT_EQ(chip.get(GPINTEN), bit(A(2)));
  EXPECT_EQ(chip.get(INTCON), 0) << "compare with the last level, so that every change counts";
  EXPECT_EQ(chip.get(IOCON), 0x4040) << "INTA and INTB both report either port, active low";

  for (bool low : {true, false}) {
    advance(20);
    chip.pull_low(2, low);
    ASSERT_TRUE(chip.interrupt_line_low());
    EXPECT_EQ(expander->due_in(true), 0u);
    expander->service();
    EXPECT_EQ(io_read(A(2)), low ? LOW : HIGH);
    EXPECT_FALSE(chip.interrupt_line_low()) << "reading the levels releases the line";
  }
}

TEST_F(IoExpanderTest, TheInterruptLineCanBeOpenDrain) {
  config.interrupt_pin = GPIO_NUM_5;
  config.open_drain_interrupt = true;
  begin();
  io_pin_mode(A(2), INPUT_PULLUP);
  EXPECT_EQ(chip.get(IOCON), 0x4444);
}

// ── How often the chip is asked ──────────────────────────────────────────────────────────────────────────────

TEST_F(IoExpanderTest, IsAskedNoMoreOftenThanNeeded) {
  begin();
  EXPECT_EQ(expander->due_in(false), 100u) << "to notice a chip that was reset";
  io_pin_mode(A(0), INPUT);
  EXPECT_EQ(expander->due_in(false), 50u) << "to poll the input";
  advance(20);
  EXPECT_EQ(expander->due_in(false), 30u);

  expander->set_output(1);
  EXPECT_TRUE(expander->write(1, true));
  EXPECT_EQ(expander->due_in(false), 0u) << "a new level does not wait";
}

TEST_F(IoExpanderTest, WithAnInterruptLineItsInputsAreNotPolled) {
  config.interrupt_pin = GPIO_NUM_5;
  begin();
  io_pin_mode(A(0), INPUT);
  EXPECT_EQ(expander->due_in(false), 100u);
  EXPECT_EQ(expander->due_in(true), 5u) << "an input that never rests must not take up the bus";
}

TEST_F(IoExpanderTest, ItsInterruptLineMattersWithInputsOnly) {
  begin();
  io_pin_mode(A(0), INPUT);
  EXPECT_FALSE(expander->watches_line()) << "there is none";

  config.interrupt_pin = GPIO_NUM_5;
  begin();
  io_pin_mode(A(0), OUTPUT);
  EXPECT_FALSE(expander->watches_line());
  io_pin_mode(A(1), INPUT);
  EXPECT_TRUE(expander->watches_line());
}

TEST_F(IoExpanderTest, IsRetriedSoonAndLaterLessOften) {
  begin();
  io_pin_mode(A(0), OUTPUT);
  chip.answers = false;
  io_write(A(0), HIGH);
  EXPECT_EQ(expander->due_in(false), 10u);
  run_for(490);
  EXPECT_FALSE(expander->missing()) << "contactors switching nearby may disturb it for a while";
  run_for(20);
  EXPECT_TRUE(expander->missing());
  EXPECT_LE(expander->due_in(false), 100u);
  EXPECT_GT(expander->due_in(false), 10u);

  chip.answers = true;
  run_for(100);
  EXPECT_FALSE(expander->missing());
  EXPECT_EQ(chip.drives(0), 1) << "with what was asked for meanwhile";
}

TEST_F(IoExpanderTest, IsNotMissedWhileNothingUsesIt) {
  chip.answers = false;
  begin();
  run_for(2000);
  EXPECT_FALSE(expander->missing());
}

TEST_F(IoExpanderTest, AnInputKeepsItsLevelWhileTheChipIsGone) {
  begin();
  io_pin_mode(A(0), INPUT_PULLUP);
  ASSERT_EQ(io_read(A(0)), HIGH);
  chip.answers = false;
  chip.pull_low(0, true);
  run_for(1000);
  EXPECT_TRUE(expander->missing());
  EXPECT_EQ(io_read(A(0)), HIGH);
  chip.answers = true;
  run_for(100);
  EXPECT_EQ(io_read(A(0)), LOW);
}

// ── A chip that loses its setup ──────────────────────────────────────────────────────────────────────────────

TEST_F(IoExpanderTest, AChipThatWasResetIsSetUpAgain) {
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_write(A(0), HIGH);
  io_pin_mode(A(1), INPUT_PULLUP);
  EXPECT_FALSE(expander->take_reset()) << "the first setup is none that got lost";

  chip.reset();
  ASSERT_EQ(chip.drives(0), -1);
  run_for(100);
  EXPECT_EQ(chip.drives(0), 1);
  EXPECT_EQ(chip.drove_low, 0);
  EXPECT_EQ(chip.get(GPPU), bit(A(1)));
  EXPECT_FALSE(io_take_dropped(A(0))) << "it is no contactor";
  EXPECT_TRUE(expander->take_reset());
  EXPECT_FALSE(expander->take_reset()) << "once each time";
}

TEST_F(IoExpanderTest, AContactorThatWasOnStaysOpenAfterAReset) {
  config.contactors = bit(A(0)) | bit(A(1));
  begin();
  for (int pin : {A(0), A(1), A(2)}) {
    io_pin_mode(pin, OUTPUT);
  }
  io_write(A(0), HIGH);
  io_write(A(1), LOW);
  io_write(A(2), HIGH);

  chip.reset();
  chip.drove_high = 0;
  run_for(200);
  EXPECT_EQ(chip.drives(0), -1) << "closing it now would skip the precharge";
  EXPECT_EQ(chip.drives(1), 0) << "this one was off anyway";
  EXPECT_EQ(chip.drives(2), 1) << "and this one is no contactor";
  EXPECT_FALSE(io_settled(A(0)));

  io_write(A(0), HIGH);
  run_for(200);
  EXPECT_EQ(chip.drove_high & bit(A(0)), 0) << "not before the contactor control has dealt with it";

  EXPECT_FALSE(io_take_dropped(A(1)));
  EXPECT_TRUE(io_take_dropped(A(0)));
  EXPECT_FALSE(io_take_dropped(A(0)));
  run_for(200);
  EXPECT_EQ(chip.drives(0), -1) << "released until it is written again";
  io_write(A(0), LOW);
  EXPECT_EQ(chip.drives(0), 0);
  EXPECT_TRUE(io_settled(A(0)));
}

TEST_F(IoExpanderTest, AnActiveLowContactorIsOnWhileLow) {
  config.contactors = config.active_low = bit(A(0)) | bit(A(1));
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_pin_mode(A(1), OUTPUT);
  io_write(A(0), LOW);
  io_write(A(1), HIGH);
  chip.reset();
  run_for(100);
  EXPECT_TRUE(io_take_dropped(A(0)));
  EXPECT_FALSE(io_take_dropped(A(1)));
}

TEST_F(IoExpanderTest, NoiseInOneTransferChangesNothing) {
  config.contactors = bit(A(0));
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_write(A(0), HIGH);
  io_pin_mode(A(1), INPUT_PULLUP);

  chip.garble_next_read = [](uint8_t* read) {
    read[IODIR] = 0xFF;
  };
  run_for(60);
  EXPECT_FALSE(io_take_dropped(A(0)));
  chip.garble_next_read = [](uint8_t* read) {
    read[OLAT] = 0;
  };
  run_for(60);
  EXPECT_FALSE(io_take_dropped(A(0)));
  chip.garble_next_read = [](uint8_t* read) {
    read[LEVELS] = 0;
  };
  advance(50);
  expander->service();
  EXPECT_EQ(io_read(A(1)), HIGH);

  EXPECT_EQ(chip.drives(0), 1);
  EXPECT_EQ(chip.drove_low, 0);
  EXPECT_FALSE(expander->take_reset());
}

// IOCON.BANK moves the registers, and IOCON.SEQOP stops the address from counting up. With either set by noise the
// chip takes everything that is sent for something else.
TEST_F(IoExpanderTest, RecoversAChipWithAGarbledConfiguration) {
  for (uint8_t noise : {0x80, 0x20, 0xA0}) {
    SCOPED_TRACE((int)noise);
    chip.reset();
    begin();
    io_pin_mode(A(0), OUTPUT);
    io_write(A(0), HIGH);
    io_pin_mode(B(1), INPUT_PULLUP);
    chip.set(IOCON, noise << 8 | noise);
    run_for(100);
    EXPECT_EQ(chip.get(IOCON), 0);
    EXPECT_EQ(chip.drives(0), 1);
    EXPECT_EQ(chip.outputs(), bit(A(0)));
    EXPECT_EQ(chip.get(GPPU), bit(B(1)));
    EXPECT_FALSE(expander->missing());
  }
}

// ── Restarts of the ESP32, which the chip does not see ───────────────────────────────────────────────────────

TEST_F(IoExpanderTest, ReleasesWhatIsStillOnFromBeforeARestart) {
  chip.set(IODIR, ~(bit(A(0)) | bit(A(3))));
  chip.set(OLAT, bit(A(0)) | bit(A(3)));
  config.held = bit(A(3));
  begin();
  EXPECT_EQ(chip.drives(0), -1);
  EXPECT_EQ(chip.drives(3), 1) << "held, so that a BMS keeps its power";

  io_pin_mode(A(3), OUTPUT);
  io_write(A(3), HIGH);
  EXPECT_EQ(chip.drove_low, 0);
  expander->release_unclaimed();
  run_for(100);
  EXPECT_EQ(chip.drives(3), 1);
}

TEST_F(IoExpanderTest, ReleasesAHeldOutputThatIsNoLongerUsed) {
  chip.set(IODIR, ~bit(A(3)));
  chip.set(OLAT, bit(A(3)));
  config.held = bit(A(3));
  begin();
  ASSERT_EQ(chip.drives(3), 1);
  expander->release_unclaimed();
  run_for(100);
  EXPECT_EQ(chip.drives(3), -1) << "with the BMS reset switched off in the settings, for example";
}

TEST_F(IoExpanderTest, ReleasesItsOutputsBeforeARestart) {
  config.held = bit(A(3));
  begin();
  for (int pin : {A(0), A(3)}) {
    io_pin_mode(pin, OUTPUT);
    io_write(pin, HIGH);
  }

  expander->release_all(true);
  EXPECT_FALSE(expander->released());
  run_for(1);
  EXPECT_TRUE(expander->released());
  EXPECT_EQ(chip.drives(0), -1);
  EXPECT_EQ(chip.drives(3), 1);

  io_write(A(0), HIGH);
  run_for(100);
  EXPECT_EQ(chip.drives(0), -1) << "the core loop goes on until the restart, and writes its contactors";

  expander->release_all(false);
  run_for(1);
  EXPECT_EQ(chip.outputs(), 0);
  EXPECT_FALSE(expander->take_reset()) << "it was asked to";
}

// ── A chip without inputs that cannot be read ────────────────────────────────────────────────────────────────

// The driver of such a chip, a shift register, does what io_expander.h asks of it
class ShiftRegister : public ExpanderChip {
 public:
  uint16_t pins = 0xA5;  // What it drives. Nobody knows that before the first write

  explicit ShiftRegister(const IoExpanderConfig& config) : active_low(config.active_low) {}

  bool write_all(const ExpanderPins& wanted) override {
    last = wanted;
    written = true;
    pins = (wanted.outputs & wanted.levels) | (~wanted.outputs & active_low);
    return true;
  }
  bool write_levels(uint16_t levels) override {
    ExpanderPins wanted = last;
    wanted.levels = levels;
    return write_all(wanted);
  }
  bool read(ExpanderPins& found, bool& intact, uint16_t& levels) override {
    found = last;
    intact = written;
    levels = pins;
    return true;
  }

 private:
  const uint16_t active_low;
  ExpanderPins last;
  bool written = false;
};

TEST(ShiftRegisterTest, ItsPinsAreOffUntilTheyAreUsedAndOnceTheyAreReleased) {
  IoExpanderConfig config;
  config.active_low = 0x04;
  ShiftRegister chip(config);
  IoExpander expander(chip, config);
  EXPECT_TRUE(expander.begin());
  EXPECT_EQ(chip.pins, 0x04) << "all off, whatever they were";

  expander.set_output(0);
  expander.set_output(2);
  EXPECT_TRUE(expander.service());
  EXPECT_EQ(chip.pins, 0x04) << "off until the first write()";

  expander.write(0, true);
  expander.write(2, false);
  EXPECT_FALSE(expander.settled(0));
  EXPECT_TRUE(expander.service());
  EXPECT_TRUE(expander.settled(0));
  EXPECT_EQ(chip.pins, 0x01) << "both on";

  expander.release_all(false);
  EXPECT_TRUE(expander.service());
  EXPECT_TRUE(expander.released());
  EXPECT_EQ(chip.pins, 0x04) << "all off again";
}

// ── Events ───────────────────────────────────────────────────────────────────────────────────────────────────

std::string message(EVENTS_ENUM_TYPE event) {
  return get_event_message_string(event).c_str();
}

TEST_F(IoExpanderTest, RaisesAnEventWhileAnExpanderInUseIsMissing) {
  init_events();
  begin();
  io_pin_mode(A(0), INPUT_PULLUP);
  monitor_io_expanders();
  EXPECT_NE(get_event_pointer(EVENT_GPIO_EXPANDER_MISSING)->state, EVENT_STATE_ACTIVE);

  chip.answers = false;
  run_for(1000);
  monitor_io_expanders();
  monitor_io_expanders();
  EXPECT_EQ(get_event_pointer(EVENT_GPIO_EXPANDER_MISSING)->state, EVENT_STATE_ACTIVE);
  EXPECT_EQ(get_event_pointer(EVENT_GPIO_EXPANDER_MISSING)->occurences, 1);
  EXPECT_NE(message(EVENT_GPIO_EXPANDER_MISSING).find("expander_1 does not respond"), std::string::npos);
  EXPECT_EQ(datalayer.system.status.system_status, FAULT) << "its inputs could be an equipment stop";

  chip.answers = true;
  run_for(100);
  monitor_io_expanders();
  EXPECT_NE(get_event_pointer(EVENT_GPIO_EXPANDER_MISSING)->state, EVENT_STATE_ACTIVE);
  EXPECT_NE(datalayer.system.status.system_status, FAULT);
}

TEST_F(IoExpanderTest, MarksEachReset) {
  init_events();
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_write(A(0), HIGH);
  monitor_io_expanders();
  EXPECT_EQ(get_event_pointer(EVENT_GPIO_EXPANDER_RESET)->occurences, 0);
  chip.reset();
  run_for(100);
  monitor_io_expanders();
  EXPECT_EQ(get_event_pointer(EVENT_GPIO_EXPANDER_RESET)->occurences, 1);
  EXPECT_NE(get_event_pointer(EVENT_GPIO_EXPANDER_RESET)->state, EVENT_STATE_ACTIVE) << "the output is back on";
  EXPECT_NE(message(EVENT_GPIO_EXPANDER_RESET).find("expander_1 was reset"), std::string::npos);
}

// The contactor control takes note of them itself. Others that switch contactors, as Chargebyte CCS does, need not.
TEST_F(IoExpanderTest, AResetThatOpenedContactorsStaysActive) {
  init_events();
  config.contactors = bit(A(0));
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_write(A(0), HIGH);
  chip.reset();
  run_for(100);
  monitor_io_expanders();
  EXPECT_EQ(get_event_pointer(EVENT_GPIO_EXPANDER_RESET)->state, EVENT_STATE_ACTIVE_LATCHED);
  EXPECT_EQ(datalayer.system.status.system_status, FAULT);
}

// ── Contactors ───────────────────────────────────────────────────────────────────────────────────────────────

constexpr uint8_t kNativePositive = 3;
constexpr uint8_t kNativeNegative = 4;

// The board of the example in the docs: positive and negative on the ESP32, precharge on the expander. The second
// battery's contactor is on the expander as well.
class ExpanderHal : public Esp32Hal {
 public:
  const char* name() override { return "Expander test board"; }
  std::vector<comm_interface> available_interfaces() override { return {}; }
  gpio_num_t POSITIVE_CONTACTOR_PIN() override { return static_cast<gpio_num_t>(positive); }
  gpio_num_t NEGATIVE_CONTACTOR_PIN() override { return static_cast<gpio_num_t>(kNativeNegative); }
  gpio_num_t PRECHARGE_PIN() override { return static_cast<gpio_num_t>(B(1)); }
  gpio_num_t SECOND_BATTERY_CONTACTORS_PIN() override { return static_cast<gpio_num_t>(B(2)); }

  int positive = kNativePositive;
};

class ExpanderContactorTest : public IoExpanderTest {
 protected:
  ExpanderHal hal;

  void SetUp() override {
    IoExpanderTest::SetUp();
    config.contactors = bit(A(0)) | bit(B(1)) | bit(B(2));
    esp32hal = &hal;
    init_events();
    periodic_bms_reset = false;  // This board has no BMS power pin, which either of these would take
    remote_bms_reset = false;
    contactor_control_enabled = true;
    contactorStatus = DISCONNECTED;
    emulator_pause_status = NORMAL;
    battery_detected = true;
    datalayer.system.status.system_status = ACTIVE;
    datalayer.system.status.inverter_allows_contactor_closing = true;
    datalayer.system.info.equipment_stop_active = false;
    clear_pin_writes();
    clear_duty_writes();
  }

  void TearDown() override {
    contactor_control_enabled = false;
    contactor_control_enabled_double_battery = false;
    pwm_contactor_control = false;
    contactorStatus = DISCONNECTED;
    init_hal();
    IoExpanderTest::TearDown();
  }

  // The core loop's pass every 10 ms, next to the expander's task
  void loop_for(unsigned long ms) {
    for (unsigned long i = 0; i < ms; i += 10) {
      run_for(10);
      handle_contactors();
      monitor_io_expanders();
    }
  }

  static int last_level(uint8_t pin) {
    int level = -1;
    for (const auto& write : get_pin_writes()) {
      level = write.pin == pin ? write.value : level;
    }
    return level;
  }
};

TEST_F(ExpanderContactorTest, CloseInSequenceAcrossBothKindsOfPins) {
  begin();
  ASSERT_TRUE(init_contactors());
  EXPECT_EQ(chip.drives(9), 0);

  while (contactorStatus != POSITIVE && now < 200000) {
    EXPECT_NE(chip.drives(9), 1);
    loop_for(10);
  }
  EXPECT_EQ(last_level(kNativeNegative), HIGH);
  EXPECT_EQ(chip.drives(9), 1) << "precharge";
  EXPECT_EQ(last_level(kNativePositive), LOW);

  loop_for(precharge_time_ms + 20);
  EXPECT_EQ(last_level(kNativePositive), HIGH);
  loop_for(1100);
  EXPECT_EQ(contactorStatus, COMPLETED);
  EXPECT_EQ(chip.drives(9), 0) << "precharge off";
}

// Without precharge the positive contactor would close onto the inverter's discharged capacitors.
TEST_F(ExpanderContactorTest, PositiveDoesNotCloseWithoutAConfirmedPrecharge) {
  begin();
  ASSERT_TRUE(init_contactors());
  while (contactorStatus != PRECHARGE && now < 200000) {
    loop_for(10);
  }
  chip.answers = false;
  loop_for(5000);
  EXPECT_EQ(contactorStatus, POSITIVE) << "waiting for the precharge";
  EXPECT_EQ(last_level(kNativePositive), LOW);
  EXPECT_EQ(datalayer.system.status.system_status, FAULT) << "while the missing expander is a fault";

  chip.answers = true;
  loop_for(110);
  ASSERT_EQ(chip.drives(9), 1);
  EXPECT_EQ(last_level(kNativePositive), LOW) << "the precharge time starts with the precharge";
  loop_for(precharge_time_ms + 20);
  EXPECT_EQ(last_level(kNativePositive), HIGH);
}

TEST_F(ExpanderContactorTest, OpenAndStayOpenOnceAnExpanderLetGoOfOne) {
  hal.positive = A(0);
  begin();
  ASSERT_TRUE(init_contactors());
  loop_for(5000);
  ASSERT_EQ(contactorStatus, COMPLETED);
  ASSERT_EQ(chip.drives(0), 1);
  ASSERT_EQ(last_level(kNativeNegative), HIGH);

  chip.reset();
  loop_for(110);
  EXPECT_EQ(contactorStatus, SHUTDOWN_REQUESTED);
  EXPECT_EQ(last_level(kNativeNegative), LOW) << "the others open as well";
  EXPECT_EQ(chip.drives(0), 0);
  EXPECT_EQ(get_event_pointer(EVENT_GPIO_EXPANDER_RESET)->state, EVENT_STATE_ACTIVE_LATCHED);
  EXPECT_EQ(get_event_pointer(EVENT_GPIO_EXPANDER_RESET)->occurences, 1);
  EXPECT_EQ(datalayer.system.status.system_status, FAULT);

  chip.drove_high = 0;
  loop_for(30000);
  chip.reset();
  loop_for(30000);
  EXPECT_EQ(contactorStatus, SHUTDOWN_REQUESTED);
  EXPECT_EQ(chip.drove_high, 0);
  EXPECT_EQ(get_event_pointer(EVENT_GPIO_EXPANDER_RESET)->state, EVENT_STATE_ACTIVE_LATCHED) << "the next one too";
}

TEST_F(ExpanderContactorTest, AResetWhileAllAreOpenIsNoReasonToLatch) {
  datalayer.system.status.inverter_allows_contactor_closing = false;
  begin();
  ASSERT_TRUE(init_contactors());
  loop_for(500);
  chip.reset();
  loop_for(500);
  EXPECT_EQ(contactorStatus, DISCONNECTED);
  EXPECT_EQ(chip.drives(9), 0);
  datalayer.system.status.inverter_allows_contactor_closing = true;
  loop_for(5000);
  EXPECT_EQ(contactorStatus, COMPLETED);
}

TEST_F(ExpanderContactorTest, PwmIsLeftToThePinsOfTheEsp32) {
  pwm_contactor_control = true;
  contactor_control_enabled_double_battery = true;
  datalayer.system.status.battery2_allowed_contactor_closing = true;
  begin();
  ASSERT_TRUE(init_contactors());
  loop_for(8000);
  ASSERT_EQ(contactorStatus, COMPLETED);
  EXPECT_EQ(chip.drives(10), 1) << "the second battery's contactor is just on";

  bool economized = false;
  for (const auto& write : get_duty_writes()) {
    EXPECT_FALSE(io_on_expander(write.pin));
    economized |= write.pin == kNativePositive && write.duty == pwm_hold_duty;
  }
  EXPECT_TRUE(economized);
  EXPECT_TRUE(contactor_uses_pwm(kNativePositive));
  EXPECT_FALSE(contactor_uses_pwm(B(2)));
}

// It has a sequence of its own, with its precharge contactor on the pin of the positive one and the main contactor on
// that of the negative one.
TEST_F(ExpanderContactorTest, ChargebyteCcsWaitsForItsPrecharge) {
  contactor_control_enabled = false;
  hal.positive = A(0);
  begin();
  io_pin_mode(A(0), OUTPUT);
  io_write(A(0), LOW);
  ChargebyteCCSBattery charger;
  const auto run = [&](unsigned long ms) {
    for (unsigned long i = 0; i < ms; i += 10) {
      run_for(10);
      charger.handle_precharge();
    }
  };
  CAN_frame state = {.FD = false, .ext_ID = true, .DLC = 8, .ID = 0x100, .data = {}};
  state.data.u8[1] = 6;  // Charging
  charger.handle_incoming_can_frame(state);

  chip.answers = false;
  run(20000);
  EXPECT_NE(last_level(kNativeNegative), HIGH) << "no precharge, no main contactor";
  chip.answers = true;
  run(8900);
  EXPECT_EQ(chip.drives(0), 1);
  EXPECT_NE(last_level(kNativeNegative), HIGH);
  run(300);
  EXPECT_EQ(last_level(kNativeNegative), HIGH);
  run(2000);
  EXPECT_EQ(chip.drives(0), 0);

  state.data.u8[1] = 0;
  charger.handle_incoming_can_frame(state);
  run(10);
  EXPECT_EQ(last_level(kNativeNegative), LOW);
}

}  // namespace
