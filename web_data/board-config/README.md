# Board configuration

A board config file describes the IO wiring of one physical board. It lets a single
firmware image run on any board of the same CPU architecture, so there is one
ESP32-S3 build and one ESP32 build rather than one build per board. `board.mcu` says
which chip a file is for, `esp32s3` or `esp32`; the other chip's firmware refuses it.
The optional `board.flash_mb` is the board's flash size: a board with less flash refuses
the file, one with more takes it.

Files here are plain JSON, validated against `board-config-schema-1.json`. Point your
editor at that schema (the `$schema` key at the top of each file already does this in
VS Code) to get completion and typo checking while editing.

Each release copies these files to the web installer, sorted by `board.mcu` into
`configs/<release>/unified_esp32s3/` and `configs/<release>/unified_esp32/` of
BE-Web-Installer. It offers them with that release's Unified images for the same chip,
`BE_<release>_UnifiedESP32-S3_16M.factory.bin` and `BE_<release>_UnifiedESP32_8M.factory.bin`,
which are named after the flash size they are built for: each file with the images its
`board.flash_mb` has room for, and a file without it with every image.

## Loading

The active configuration lives on the filesystem partition as `/board.json`. The
partition is the one labelled `spiffs` in the existing partition tables, so nothing
about the flash layout changes, but LittleFS is what is put in it.

There is no configuration compiled into the firmware. A freshly flashed board comes up
in **minimal mode**: Wi-Fi, the web server and the BOOT button on IO0, and nothing
else. The main page shows one card and a short row of buttons, and the settings page
offers only the network and web interface sections. Uploading a configuration and
rebooting unlocks the rest. On a board with its button on another pin, such as the
DFRobot Edge101, the button works from then on.

The upload path never destroys a working configuration:

1. the uploaded file is parsed and validated entirely in RAM;
2. on success the previous file is renamed to `/board.json.bak` and the new one is
   written as `/board.json`; if that write fails, the previous file is put back;
3. on failure nothing is written and the findings are shown on the upload page.

If a file that was valid at upload time fails to load at boot - a corrupted
filesystem, or a firmware upgrade that tightened validation - it is moved to
`/board.invalid.json`, the device falls back to minimal mode, and the file stays
downloadable so the problem can be seen rather than guessed at. The same happens to a
file the web installer wrote to a board with less flash than the file gives, as the
installer does not know how much the board has.

A factory reset formats the partition, since the configuration does not live in NVS
and clearing settings alone would leave the board configured.

### Moving over from a board-specific image

A Unified image has the partition table of a board-specific one, so it can replace that
by an OTA update, and the settings stay. The ESP32-S3 image has the table of the 16 MB
boards. The ESP32 image has the one of the Stark CMR v2, 8 MB with two app slots of
3.2 MB, and also goes on a board with larger slots, such as the DFRobot Edge101, which
keeps its own 16 MB table. It is too large for the 1.9 MB slots of the 4 MB boards: the
LilyGo T-CAN485, the ESP32 DevKit V1 and the Stark CMR v1.

## The hardware page

`/hardware` is headed by the board's `name`, followed by its `pin_layout` when the file
gives one, as in `Waveshare ESP32-S3-RS485-CAN - Triple battery`: files describing
different wirings of the same board share the name and differ in the pin layout. Below
that the page lists every port type the firmware supports. First come the ports the file
describes, in file order, with the pins each one claims, as `sck: IO12` (or just `IO5`
for a port whose only pin is `pin`) - followed by `id: spi_1` on a bus port, and by
`bus id: spi_1` on a device that sits on that bus - and what became of it:

- **active** - enabled and applied;
- **not enabled** - described in the file but not claimed, so its pins stay free;
- **invalid** - enabled but rejected, so nothing was applied. The reason is in the
  findings below the table.

Then come the port types the file does not mention, by type alone, as **not configured**;
without a file, in minimal mode, that is all of them. The help button next to **Ports**,
above the table, links to the port reference in the wiki.

Below that comes the validation card. On top it names the chip the firmware runs on, as in
`ESP32-D0WD (revision v1.0), Flash size: 8MB, MAC: 4c:11:ae:e5:e5:34`. The flash size is
what the flash chip reports, so it is the one for a file's `board.flash_mb`, even where the
image is built for less. Under **Validation** follow the findings, each prefixed `Error:`
or `Warning:`, or the title reads **Validation passed** when there are none. Without a file
there is nothing to validate, and the card only names the chip.

Last come the **Upload a configuration** card, whose help button links to the compatible
boards in the wiki for the ready-made files, and a **Backup** card listing every file on
the partition with a download link. The quickest way to support a new board is to download
the closest existing file, change the pins and upload it back. `GET /board.json` also
serves the active file directly.

## Ports

`ports` is an array, not an object, because the same port type may appear several
times to describe alternative wiring of the same board. Each entry needs a `type`,
which the firmware matches on, and an `enabled` flag.

| Type | Pins | Extra fields |
|---|---|---|
| `statusled` | `pin` | `led_count`, `max_brightness`, `color_order` |
| `i2c` | `sda`, `scl` | `id`, `freq_hz` |
| `mcp23017` | `interrupt_pin`, `reset_pin` | `id`, `bus`, `address`, `open_drain_interrupt` |
| `display_ssd1306` | none, its bus has them | `bus`, `address`, `rotate_180` |
| `precharge_dac` | none, its bus has them | `bus`, `address` |
| `contactor_control` | `positive`, `negative`, `precharge` | `active_low` |
| `contactor_second_battery` | `pin` | `active_low` |
| `contactor_third_battery` | `pin` | `active_low` |
| `bms_power` | `pin` | `active_low`, `always_on`, `reset_hold` |
| `precharge_control` | `hia4v1`, `inverter_disconnect` | |
| `sma_enable` | `pin`, `led` | `pull`, `active_low` |
| `inverter_off_grid` | `pin` | `pull`, `active_low`, `return_delay` |
| `nativecan` | `tx`, `rx`, `se` | `active_low` |
| `spi` | `sck`, `mosi`, `miso` | `id`, `spi_bus` |
| `mcp2515` | `cs`, `int`, `rst` | `bus`, `freq_hz` |
| `mcp2518fd` | `cs`, `int` | `interface`, `bus`, `freq_hz`, `clkodiv` |
| `rs485` | `tx`, `rx`, `de_re`, `en`, `se`, `pin_5v_en` | `de_active_high`, `active_low` |
| `e_stop` | `pin` | `pull`, `active_low` |
| `longpress_reset` | `pin` | `pull` |
| `battery_wakeup` | `wup1`, `wup2` | |
| `chademo` | `pin2`, `pin4`, `pin7`, `pin10`, `lock`, `ct` | |
| `current_sensor_adc` | `pin` | |
| `sdcard` | `cs` | `bus` |
| `powersupply_ac_ok` | `pin` | `pull`, `active_low` |
| `powersupply_bat_low` | `pin` | `pull`, `active_low` |

Pins are IO numbers under `gpio`. Some may be on a GPIO expander instead, under
`mcp23017_io`: see [GPIO expanders](#gpio-expanders).

`pull` picks the chip's own pull resistor for an input: `up`, `down` or `none`, for a
board that fits its own. It defaults to `none` for `e_stop` and `sma_enable`, whose
inputs have an external resistor on main's boards, and to `up` for `longpress_reset`,
`powersupply_ac_ok` and `powersupply_bat_low`. `active_low` on `sma_enable` means the
inverter allows the contactors to close by pulling the input low.

`powersupply_ac_ok` and `powersupply_bat_low` read the "AC OK" and "Bat. Low" alarm
outputs of a power supply with a backup battery, such as the Mean Well DRC-40A. They
raise the `SUPPLY_AC_FAULT` and `SUPPLY_BATTERY_LOW` warnings, and with
`powersupply_bat_low` the settings page offers to pause charge and discharge while the
backup battery is low without mains. Their `active_low` defaults to `true`: the signal is asserted - AC
present, battery low - while the input reads low, which is what the DRC series' open
collector or relay contact does against the default pull-up. Set it to `false` for a
supply whose output works the other way round.

On `e_stop`, `active_low` says which level means stop. It defaults to `true`: low, as
with a normally closed switch to 3.3 V. A normally closed switch to GND reads high when
pressed, so it needs `false`. Without an external resistor, set `pull` to the stop
level - `down` for `true`, `up` for `false` - or the button does not work. With a
latching switch, a broken wire then stops the system as well.

`active_low` on an output port flips the level the firmware drives, for outputs the
board's hardware inverts: a transistor stage, an optocoupler, a relay module with
active-low inputs. `true` covers every output of the port, a list such as `["en"]`
only the ones it names. On `rs485` that is `en`, `se` and `pin_5v_en`; the direction
pin keeps `de_active_high`. Contactors running the PWM economizer get the signal
inverted in hardware, so the duty still means the same. This is about the board, and
separate from the NC contactor setting in the web UI, which describes the contactors.

`inverter_off_grid` reads the off grid signal of an inverter with a full backup
function - the 12 or 24 V output it drives while it runs the house off grid, such as
IO 0 of the Fronius GEN24 - through an optocoupler. It raises the `INVERTER_OFF_GRID`
event, and with the settings page's "Keep battery available when inverter goes off
grid" on, the default, holds back what would take the battery from the house until the
inverter is back on grid: the periodic and MQTT BMS resets, restarts asked for over
MQTT or by the inverter, and BYD Atto 3 balancing cycles. An MQTT discharge limit is
set aside meanwhile, and a missing inverter only raises a warning. Without the port
the setting is left out. The input counts as off grid while it reads high, with the
optocoupler's transistor between 3.3 V and the input: `pull` defaults to `down` and
`active_low` to `false`. For an optocoupler that pulls the input to GND instead, set
`pull` to `up` and `active_low` to `true`. `return_delay`, 0 to 300 seconds, 0 by
default, is how long the input has to read on grid before the inverter counts as back
on grid, when longer than the usual second: for a signal that comes back before the
inverter reconnects, such as the grid's own voltage sensed ahead of the inverter.

`color_order` replaces the three GRB LED modes of the T-2CAN build: set it to `grb`
for an LED that shows red when all is well, and the usual LED modes then apply.

`bms_power` is only driven while a BMS power reset is enabled in the web UI; without one,
the wiring decides whether the BMS has power. `always_on` switches the power on at boot
even then, for wiring that leaves the BMS without it; an enabled reset still cuts it.
Its `active_low` goes by the BMS supply: `true` when driving the pin high removes power
from the BMS. So an active-low relay module needs `true` when it feeds the BMS through
its NO contact, and `false` through its NC contact.

`sdcard` adds an SD card for the SD logging options, on an `spi` port whose bus
carries no CAN controller (see Buses below). Without an `sdcard` port the SD settings
stay hidden.

`precharge_dac` is the MCP4725 that sets the vehicle-side precharge voltage for the
Chargebyte CCS battery. Main puts it on IO13 and IO19, the Stark CMR's pins; on the
ESP32-S3 IO19 is the USB port, so the unified image only drives the DAC on the I2C
bus this port names, and without one the battery runs with the precharge voltage
uncontrolled.

### Enabled and disabled ports

A disabled port is still parsed and validated, but its pins are not allocated. Pin
conflicts are only checked between *enabled* ports, which is what lets one file carry
several wiring options for the same pins.

- At most one enabled port per type, or per `(type, interface)` pair for `mcp2518fd`.
  Bus ports are the exception: there may be several, but each enabled one needs an
  `id` of its own.
- Two enabled ports of the same type is an error.
- No enabled port of a type simply means the feature is absent on this board.
- Several GPIO expanders may be enabled too, each with an `id` of its own.

`enabled` describes what the board has, not what the installation uses. Whether a
second battery is actually connected, what kind of switch is wired to the equipment
stop input, and which inverter protocol is running all stay user settings in the web
UI. The file only says which pins exist and where they go.

The settings page follows the file the other way round too: it leaves out a setting
whose port no enabled port provides, with the fields beneath it - equipment stop
(`e_stop`), contactor control and its PWM options (`contactor_control`,
`contactor_second_battery`, `contactor_third_battery`), the BMS power resets
(`bms_power`), HIA4V1 precharge (`precharge_control`), the status LED pattern
(`statusled`), SD logging (`sdcard`), the QNHCK2-16 and Custom Clamp current
measurements (`current_sensor_adc`, the `ct` pin of `chademo`), the double battery
option of the BMW i3 (the `wup2` pin of `battery_wakeup`), and the pause on a low
power supply battery (`powersupply_bat_low`). A value saved for a missing port is kept
but ignored until the port is back.

The battery and inverter lists offer every integration, but some cannot run without a
port: BMW i3 and CMP Smart Car need `battery_wakeup`, CHAdeMO needs `chademo` and
`contactor_control`, Chargebyte CCS needs `contactor_control` and `bms_power`, and the
three BYD-over-SMA inverters need `sma_enable`. While one of them is selected, a note
under the list names the ports the file does not enable, with a link to the Hardware
configuration page.

### Port names

`name` is free text and is what the web UI shows. For the ports that carry a
communication interface - `nativecan`, `mcp2515`, `mcp2518fd` and `rs485` - it is also
the name that appears in the battery, inverter and shunt interface selectors on the
settings page, so a file naming its ports `CAN`, `CAN FD 1`, `CAN FD 2` and `RS485`
produces exactly those four entries. Only configured interfaces are listed and
initialised; an interface with no port behind it never appears.

### CAN FD interfaces

The firmware has two CAN FD interfaces for MCP2517FD/MCP2518FD controllers, each with a
driver of its own, and an `mcp2518fd` port's `interface` - 1 or 2, and 1 when left out -
says which of them the controller is. The interface settings store the interface that
was picked, not the port, so they stay with the same controller when ports are
reordered or disabled. `bus` cannot take its place: both controllers may share one SPI
bus, as on the BECom. The MCP2515 has a single driver, so `mcp2515` has no such field.

### GPIO expanders

A GPIO expander is a port that adds pins for other ports to use. The one there is, the
`mcp23017`, sits on an `i2c` port, whose id it gives in `bus`, and has 16: `A0`-`A7` and
`B0`-`B7`. It needs an `id`, for the other ports to name it by, and an `address`,
0x20-0x27 as its A0, A1 and A2 pins are wired. Up to eight fit, with an `id` each, and an
`address` each on the same bus.

A port lists its pins on an expander under `mcp23017_io`, by the names they have in
`gpio`, next to the id of the expander in `mcp23017_id`. It may have some of its pins in
`gpio` and others there, and `mcp23017_io` may be a list, for pins from several expanders:

```json
{ "type": "mcp23017", "id": "expander_1", "name": "MCP23017", "enabled": true,
  "bus": "i2c_1", "address": "0x20", "gpio": { "interrupt_pin": 5 } },
{ "type": "contactor_control", "name": "Primary battery contactors", "enabled": true,
  "gpio": { "positive": 15, "negative": 16 },
  "mcp23017_io": { "mcp23017_id": "expander_1", "precharge": "B1" } }
```

The hardware page shows such a pin as `precharge: expander_1 B1`.

Whether a pin becomes an input or an output is up to the port that uses it. Which pins may
be on an expander is up to its type, since one chip or bus is faster than another: each
type has a list of its own in `io_expander.h`, and the same one in the schema. An
`mcp23017` takes every pin of `contactor_control`, `contactor_second_battery`,
`contactor_third_battery`, `bms_power`, `sma_enable`, `inverter_off_grid`, `e_stop`,
`battery_wakeup`, `powersupply_ac_ok` and `powersupply_bat_low`, the `se` of `nativecan`,
the `en`, `se` and `pin_5v_en` of `rs485`, and the `int` of `mcp2515` and `mcp2518fd`.
Bus, serial, PWM, ADC and LED data lines are not among them, as they need the hardware or
the speed of the board's own pins: an MCP23017 switches and reads its pins a moment later.

With an `interrupt_pin`, wired to the chip's INTA or INTB, the expander reports every
change of an input, rising and falling. Several expanders may share that pin. Without it,
the firmware polls the inputs every 50 ms. `open_drain_interrupt` makes INTA and INTB
open-drain outputs, for an MCP23017 powered from more than 3.3 V, which takes a pull-up to
3.3 V. Expanders that share an `interrupt_pin` always run it this way.

A `reset_pin`, wired to the chip's RESET, goes high right after boot, before the firmware
talks to the expander, and stays high. Several expanders may share it. A pull-down
resistor of 10 kΩ on it keeps the expander in reset, with its outputs off, whenever the
firmware does not drive the pin, as while it boots or after a crash. That rules out IO0,
where the resistor would keep the board from booting. Without a `reset_pin`, RESET has to
be wired to the chip's supply.

What differs from the board's own pins:

- The inputs have pull-ups only, so `pull` cannot be `down`, which is the default of
  `inverter_off_grid`. `A7` and `B7` can only be outputs, which the datasheet says since
  2022, as reading them can disturb the I2C bus.
- There is no PWM, so a contactor on an expander is not economized. The settings page
  leaves the PWM options out when no contactor is on one of the board's own pins.
- `reset_hold` works on any pin. The expander does not restart with the firmware, which
  releases all its other outputs before a restart, and again when it starts. A `reset_pin`
  is latched high meanwhile. On the ESP32-S3 it has to be one of IO0-21 for that, while
  the ESP32 can latch any pin that can be an output.
- A CAN controller with its `int` on an expander is polled over SPI instead, as the
  expander would take longer to pass it on than a frame lasts. The MCP2518FD's FIFO makes
  up for that. The MCP2515 driver has room for one received frame, so it polls every
  150 µs at 500 kbit/s, which takes CPU time and can still lose frames on a busy bus.
- An expander that does not respond for half a second while its pins are in use raises
  `GPIO_EXPANDER_MISSING`. Its outputs stay as they are meanwhile. One that was reset is
  set up again within 100 ms and raises `GPIO_EXPANDER_RESET`. Contactors that were closed
  on it stay open then, as closing them again would skip the precharge, and the contactor
  control opens all others too, until the next reboot.

Drivers reach these pins through `io_pins.h`, and how to add another expander chip is
described in `io_expander.h`. A new type brings its own `<type>_io` and `<type>_id` keys,
and its own list of pins.

### Buses

SPI and I2C devices sit on a bus port. An `spi` port gives a bus its `sck`, `mosi` and
`miso`, an `i2c` port its `sda` and `scl`, and each has an `id`: letters, digits, `_` and
`-`. A device port names the bus it sits on by that id in `bus`, and lists only its own
pins - `cs`, `int` and `rst` for the SPI devices, none for the I2C ones.

```json
{ "type": "spi", "id": "spi_can", "name": "SPI (CAN FD)", "enabled": true,
  "gpio": { "sck": 12, "mosi": 11, "miso": 13 } },
{ "type": "mcp2518fd", "name": "CAN FD Battery 1", "enabled": true, "interface": 1,
  "bus": "spi_can", "gpio": { "cs": 14, "int": 10 } }
```

An I2C device's `address` takes a number or a string such as `"0x3C"`, since JSON has
no hex numbers. Without it the display is looked for at 0x3C, then 0x3D, as on the
other boards, and the precharge DAC is taken to be at 0x61, unless its A0 pin moves it.

An `i2c` port's `freq_hz` sets the clock for every device on the bus: 400 kHz unless
it says otherwise, and 800 kHz at most. Lower it for long wires, or for a bus that
relies on the chip's internal pull-ups, which are weak at about 45 kΩ; above 400 kHz
the parser warns, since that is as fast as the SSD1306, the MCP23017 at 3.3 V, and the
MCP4725 outside its high-speed mode, are specified to go. On the CAN controller ports
`freq_hz` is something else: the controller's crystal.

An id is unique among enabled ports, but disabled alternatives may share one, so a
file can describe two wirings of the same bus and the devices follow whichever is
enabled. Enable a bus port together with the devices on it.

Either chip has two SPI controllers and two I2C controllers for these, so two of each
kind of bus port at most. An `spi` port may name its controller in `spi_bus`, `fspi` or
`hspi` on the ESP32-S3 and `hspi` or `vspi` on the ESP32; without it, the firmware gives
it whichever is free. The firmware reserves a bus's lines once for all the devices on
it, and drives every SPI chip select high at boot, so no chip takes another's traffic
for its own.

What may share an SPI bus is up to the drivers. The CAN controllers' driver takes its
bus over entirely, so a bus with an `mcp2515` or `mcp2518fd` on it carries CAN
controllers only - one MCP2515 and both MCP2518FD interfaces at most. The SD card goes
through the Arduino SPI class and needs a bus without them. Devices can only share a bus
they are wired to: a bus port's pins are the bus, so a chip with its own SCK, MOSI and
MISO traces, like the T-2CAN's onboard controller next to its add-on header, needs a bus
port of its own.

## Validation

Findings are reported in the boot log and on the hardware page, with the port name and
the offending pin. Two severities:

- **error** - the port is not enabled and reads as invalid. The rest of the
  configuration still loads, so a single bad port does not push the board into
  minimal mode.
- **warning** - logged, and the port is enabled anyway.

Setting `"strict": true` at the top level promotes every warning to an error.

A file is refused as a whole when it is not valid JSON, or when its `config_version`,
`board.mcu` or `board.flash_mb` does not fit the firmware and the board it runs on.

A port that leaves out a pin its type requires - one the schema lists as required - is
rejected with an error such as `wup1 is required`.

### ESP32-S3 pin rules

Several rules depend on whether the firmware drives a pin or reads one that something
else drives, because a strapping pin is sampled at reset, when our own outputs are
still high impedance. A receive line - `rx`, `miso`, `sdo` - counts as externally
driven.

| Pins | Rule | Severity |
|---|---|---|
| 22-25 | Do not exist on this chip | error |
| 26-32 | SPI flash | error |
| 19, 20 | The USB port's D- and D+. USB-JTAG is disabled while an active port uses either | warning |
| 20 driven as an output | Held high by the USB pull-up from reset until the firmware starts | warning |
| Any pin used twice by enabled ports | Conflict | error |
| 0 read as an input, other than `longpress_reset` | Held low at reset it selects download mode, so the board would not boot | error |
| 0 driven as an output, or the boot button | Cannot move the strap; a status LED here is fine, and then a file without `longpress_reset` has no AP button, rather than one that fights the LED | none |
| `reset_hold` on a pin outside 0-21 | Not RTC-capable, so the latch is dropped and the port stays | warning |
| `chademo.ct` or `current_sensor_adc.pin` outside 1-10 | ADC2 is unusable while Wi-Fi is up | error |
| 45, 46 driven as an output | Strapping: VDD_SPI voltage and boot mode | warning |
| 45, 46 read as an input that external equipment drives | A signal held at reset changes how the chip boots | warning |
| 3 read as an input that external equipment drives | Straps the JTAG source, ignored unless EFUSE_STRAP_JTAG_SEL is burned | warning |
| 3 driven as an output | Sampled at reset, when our output is high impedance | none |
| 43, 44 | UART0, ROM bootloader output appears here after reset | warning |
| 33-37 | Free only because PSRAM is left uninitialised | none |

Strapping misuse warns rather than refusing, because shipping hardware does it: the
BECom drives precharge from IO45. That works because the module has the VDD_SPI
eFuse burned, but it is a module property the firmware cannot verify, so it says so
and carries on. IO0 is the exception and is a hard error, because a board that will
not leave download mode cannot be recovered through the web UI.

### ESP32 pin rules

What the ESP32-S3 section says about inputs, outputs and strapping pins goes for this
chip as well.

| Pins | Rule | Severity |
|---|---|---|
| 20, 24, 28-31 | Do not exist on this chip; 20 only does on the ESP32-PICO-V3 | error |
| 6-11 | SPI flash | error |
| 34-39 as anything but an input | Cannot be driven, so of a bus or a transceiver only `miso`, `int` and `rx` can sit here | error |
| 34-39 with `pull` at `up` or `down`, be it by default | No pull resistors in the chip: the board has to fit one, and the port to say `"pull": "none"` | error |
| Any pin used twice by enabled ports | Conflict | error |
| 0 read as an input, other than `longpress_reset` | Held low at reset it selects download mode, so the board would not boot | error |
| `reset_hold` on a pin other than 0, 2, 4, 12-15, 25-27, 32 and 33 | Not RTC-capable, so the latch is dropped and the port stays | warning |
| `chademo.ct` or `current_sensor_adc.pin` outside 32-39 | ADC2 is unusable while Wi-Fi is up | error |
| 12 | Straps the flash voltage: held high at reset it selects 1.8 V, and a board with 3.3 V flash does not boot | warning |
| 2 read as an input that external equipment drives | Straps the boot mode: held high at reset it rules out download mode, so the board boots but cannot be flashed over serial | warning |
| 2 driven as an output | Sampled at reset, when our output is high impedance | none |
| 5, 15 | Strapping pins too, but only for the ROM's boot log and the timing of an SDIO slave | none |
| 0, 1, 3, 5, 14, 15 driven by a port that switches something | Pulled up from reset until the firmware starts, so a contactor on it can close at every reset, unless the output is `active_low` | warning |
| 1, 3 | UART0, which boards wire to their USB serial port: ROM bootloader output appears here after reset, and USB logging ends once the port is set up | warning |
| 16, 17 | Wired to the PSRAM on ESP32-WROVER series modules, where they cannot be used for anything else. On the Stark CMR v2 only 16 is | warning |

The firmware cannot tell which module it runs on, so 16 and 17 get their warning on boards
where they are free as well. All the ESP32 files here get it, for pins that are free on their
boards.

The ports that switch something are the contactor ports, `bms_power`,
`precharge_control`, `battery_wakeup` and `chademo`.

### GPIO expander rules

| Rule | Severity |
|---|---|
| `mcp23017_io` without `mcp23017_id` or without pins, or `mcp23017_id` anywhere else | error |
| An `mcp23017_id` that is not the id of an enabled and valid `mcp23017` port | error |
| A pin that may not be on that type of expander, or one given both there and in `gpio` | error |
| Any pin of an expander used twice | error |
| `A7` or `B7` read as an input | error |
| `pull` at `down`, by itself or by default | error |
| Two expanders with the same `id`, or the same `address` on one bus, or more than eight | error |
| Expanders sharing an `interrupt_pin` without `open_drain_interrupt`, which is then used all the same | warning |
| On the ESP32-S3, `reset_hold` on an expander whose `reset_pin` is outside 0-21, so the latch is dropped | warning |
| `mcp2515.int` on an expander | warning |

### IO19 and IO20 of the ESP32-S3

These two start out on the chip's USB Serial/JTAG controller. When an active port uses
either of them, the firmware takes both off USB before it sets up any port, and does not
start USB serial. The board then no longer shows up on a computer, the USB logging options
do nothing, and flashing over USB needs BOOT held while the board resets or powers up, with
whatever is wired to the two pins disconnected. The web UI and OTA updates are unaffected,
and USB is back once a file that leaves both pins alone is loaded.

On a board whose USB connector is wired to these pins, leave the connector empty while a
port uses them: a computer drives both lines, and many chargers tie them together.

Prefer IO19 for an output. USB holds IO20 high from reset until the firmware starts, so a
contactor on it would close at every reset, unless the output is `active_low`.

## Files

| File | Board | Pin layout |
|---|---|---|
| `waveshare-esp32s3-rs485-can.json` | Waveshare ESP32-S3-RS485-CAN | `Default (Status LED)` |
| `waveshare-esp32s3-rs485-can_i2c-display.json` | Waveshare ESP32-S3-RS485-CAN | `Default (I2C Display)` |
| `waveshare-esp32s3-rs485-can_triple.json` | The same board wired for three packs and two CAN FD interfaces | `Triple battery` |
| `waveshare-esp32s3-can-2ch.json` | Waveshare ESP32-S3-CAN-2CH | `Default` |
| `becom.json` | BECom | `Default` |
| `lilygo-t2can-mcp2515.json` | LilyGo T-2CAN with an MCP2515 | `Default (WUP1 / WUP2)` |
| `lilygo-t2can-mcp2515_i2c-display.json` | LilyGo T-2CAN with an MCP2515 | `Default (I2C Display)` |
| `lilygo-t2can-mcp2515_estop-bms-power.json` | LilyGo T-2CAN with an MCP2515 | `Default (E-Stop / BMS Power)` |
| `lilygo-t2can-mcp2518fd.json` | LilyGo T-2CAN with an MCP2518FD | `Default (WUP1 / WUP2)` |
| `lilygo-t2can-mcp2518fd_i2c-display.json` | LilyGo T-2CAN with an MCP2518FD | `Default (I2C Display)` |
| `lilygo-t2can-mcp2518fd_estop-bms-power.json` | LilyGo T-2CAN with an MCP2518FD | `Default (E-Stop / BMS Power)` |
| `stark-cmr.json` | Stark CMR v2 | `Default (BMS Power pin 23)` |
| `stark-cmr_bms-power-25.json` | Stark CMR v2 | `Default (BMS Power pin 25)` |
| `dfrobot-edge101.json` | DFRobot Edge101 | `Default` |
| `3lb.json` | 3LB v0.1 | `Default` |

A file whose pin layout starts with `Default` describes its board as the board-specific
firmware does: the same pins, CAN controllers and interfaces. Where that firmware has an
IO option setting - *Configurable port* on the T-2CAN, *GPIO 1/2 function* on the
Waveshare ESP32-S3-RS485-CAN, *BMS Power pin* on the Stark CMR - there is a file for
each choice, named after it in brackets. A board moving over from that firmware by OTA
works as before once the file matching its setting is uploaded, with the settings it
already had. Where the board-specific firmware let two functions share a pin, as long as
only one was used, the file enables one of them and keeps the other as a disabled port;
the notes in the file say which. The Waveshare ESP32-S3-CAN-2CH has no board-specific
firmware to match.

The 3LB is not among the releases either, only in the source, and its file differs from
the HAL there: it has the pins confirmed on a board v0.1, with negative on RL8 and
precharge on RL6 instead of RL2 and RL3. Board v0.2 has CAN, CAN FD, RS485 and the relays
on other pins.

The T-2CAN and T-2CAN FD files are different hardware, not a user choice. Pick from the ones
that match the controller fitted to the board. With the wrong one the CAN driver fails to
start, and the Events page reports a CAN-MCP addon or CAN-FD initialization failure.
