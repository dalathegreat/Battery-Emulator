# Board configuration

A board config file describes the GPIO wiring of one physical board. It lets a single
firmware image run on any board of the same CPU architecture, so there is one
ESP32-S3 build rather than one build per board.

Files here are plain JSON, validated against `board-config-schema-1.json`. Point your
editor at that schema (the `$schema` key at the top of each file already does this in
VS Code) to get completion and typo checking while editing.

## Loading

The active configuration lives on the filesystem partition as `/board.json`. The
partition is the one labelled `spiffs` in the existing 16 MB partition table, so
nothing about the flash layout changes, but LittleFS is what is put in it.

There is no configuration compiled into the firmware. A freshly flashed board comes up
in **minimal mode**: Wi-Fi, the web server and the BOOT button on GPIO0, and nothing
else. The main page shows one card and a short row of buttons, and the settings page
offers only the network and web interface sections. Uploading a configuration and
rebooting unlocks the rest.

The upload path never destroys a working configuration:

1. the uploaded file is parsed and validated entirely in RAM;
2. on success it is written as `/board.json.new`, the previous file is kept as
   `/board.json.bak`, and the new one is renamed into place;
3. on failure nothing is written and the findings are shown on the upload page.

If a file that was valid at upload time fails to load at boot - a corrupted
filesystem, or a firmware upgrade that tightened validation - it is moved to
`/board.invalid.json`, the device falls back to minimal mode, and the file stays
downloadable so the problem can be seen rather than guessed at.

A factory reset formats the partition, since the configuration does not live in NVS
and clearing settings alone would leave the board configured.

## The hardware page

`/hardware` lists every port the file describes, in file order, with the pins each one
claims and what became of it:

- **active** - enabled and applied;
- **not enabled** - described in the file but not claimed, so its pins stay free;
- **invalid** - enabled but rejected, so nothing was applied. The reason is in the
  findings below the table.

Below that come the validation findings, each prefixed `Error:` or `Warning:`, and a
**Backup hardware configuration** card listing every file on the partition with a
download link. The quickest way to support a new board is to download the closest
existing file, change the pins and upload it back. `GET /board.json` also serves the
active file directly.

## Ports

`ports` is an array, not an object, because the same port type may appear several
times to describe alternative wiring of the same board. Each entry needs a `type`,
which the firmware matches on, and an `enabled` flag.

| Type | Pins | Extra fields |
|---|---|---|
| `statusled` | `pin` | `led_count`, `max_brightness`, `color_order` |
| `i2c` | `sda`, `scl` | |
| `display_ssd1306` | `sda`, `scl`, or none to sit on `i2c` | `rotate_180` |
| `precharge_dac` | `sda`, `scl`, or none to sit on `i2c` | `address` |
| `contactor_control` | `positive`, `negative`, `precharge` | `active_low` |
| `contactor_second_battery` | `pin` | `active_low` |
| `contactor_third_battery` | `pin` | `active_low` |
| `bms_power` | `pin` | `active_low`, `always_on`, `reset_hold` |
| `precharge_control` | `hia4v1`, `inverter_disconnect` | |
| `sma_enable` | `pin`, `led` | `pull`, `active_low` |
| `nativecan` | `tx`, `rx`, `se` | `active_low` |
| `mcp2515` | `sck`, `mosi`, `miso`, `cs`, `int`, `rst` | `spi_bus`, `freq_hz` |
| `mcp2518fd` | `sck`, `sdi`, `sdo`, `cs`, `int` | `interface`, `spi_bus`, `freq_hz`, `clkodiv` |
| `rs485` | `tx`, `rx`, `de_re`, `en`, `se`, `pin_5v_en` | `de_active_high`, `active_low` |
| `e_stop` | `pin` | `pull` |
| `longpress_reset` | `pin` | `pull` |
| `battery_wakeup` | `wup1`, `wup2` | |
| `chademo` | `pin2`, `pin4`, `pin7`, `pin10`, `lock`, `ct` | |
| `current_sensor_adc` | `pin` | |
| `sdcard` | `miso`, `mosi`, `sclk`, `cs` | `spi_bus` |

`pull` picks the chip's own pull resistor for an input: `up`, `down` or `none`, for a
board that fits its own. It defaults to `none` for `e_stop` and `sma_enable`, whose
inputs have an external resistor on main's boards, and to `up` for `longpress_reset`.
`active_low` on `sma_enable` means the inverter allows the contactors to close by
pulling the input low.

`active_low` on an output port flips the level the firmware drives, for outputs the
board's hardware inverts: a transistor stage, an optocoupler, a relay module with
active-low inputs. `true` covers every output of the port, a list such as `["en"]`
only the ones it names. On `rs485` that is `en`, `se` and `pin_5v_en`; the direction
pin keeps `de_active_high`. Contactors running the PWM economizer get the signal
inverted in hardware, so the duty still means the same. This is about the board, and
separate from the NC contactor setting in the web UI, which describes the contactors.

`color_order` replaces the three GRB LED modes of the T-2CAN build: set it to `grb`
for an LED that shows red when all is well, and the usual LED modes then apply.

`sdcard` adds an SD card for the SD logging options. The SD library and the CAN
controllers' SPI driver each take a bus's peripheral over entirely, so the card needs
an SPI bus of its own: without `spi_bus` it gets whichever bus the CAN controllers
leave free, and with both taken - two MCP2518FD on separate buses, say - it is
refused. Without an `sdcard` port the SD settings stay hidden.

### Enabled and disabled ports

A disabled port is still parsed and validated, but its pins are not allocated. Pin
conflicts are only checked between *enabled* ports, which is what lets one file carry
several wiring options for the same pins.

- At most one enabled port per type, or per `(type, interface)` pair for `mcp2518fd`.
- Two enabled ports of the same type is an error.
- No enabled port of a type simply means the feature is absent on this board.

`enabled` describes what the board has, not what the installation uses. Whether a
second battery is actually connected, what kind of switch is wired to the equipment
stop input, and which inverter protocol is running all stay user settings in the web
UI. The file only says which pins exist and where they go.

### Port names

`name` is free text and is what the web UI shows. For the ports that carry a
communication interface - `nativecan`, `mcp2515`, `mcp2518fd` and `rs485` - it is also
the name that appears in the battery, inverter and shunt interface selectors on the
settings page, so a file naming its ports `CAN`, `CAN FD 1`, `CAN FD 2` and `RS485`
produces exactly those four entries. Only configured interfaces are listed and
initialised; an interface with no port behind it never appears.

### Sharing an SPI bus

The two `mcp2518fd` interfaces share a bus when they name the same `spi_bus` and exactly
one of them lists `sck`, `sdi` and `sdo`, whichever comes first in the file. The other
carries just its own `cs` and `int`, and is given the shared lines, so it also comes up
when it is the only one in use. Two ports on one bus that both list those lines are
refused: the bus would run on whichever opened it first. An `mcp2515` needs a bus of
its own.

`precharge_dac` is the MCP4725 that sets the vehicle-side precharge voltage for the
Chargebyte CCS battery, at I2C `address` 97 (0x61) unless its A0 pin moves it. Main
puts it on GPIO13 and GPIO19, the Stark CMR's pins; on the ESP32-S3 GPIO19 is the USB
port, so the unified image only drives the DAC where this port says, and without one
the battery runs with the precharge voltage uncontrolled.

### Sharing an I2C bus

An `i2c` port describes an I2C header that several devices share. A
`display_ssd1306` or `precharge_dac` port that leaves its `gpio` out sits on that bus,
so both can be enabled on the same two pins; enable the `i2c` port with them. A device
port that lists `sda` and `scl` gets a bus of its own on those pins instead, as files
written before the `i2c` port did.

## Validation

Findings are reported in the boot log and on the hardware page, with the port name and
the offending pin. Two severities:

- **error** - the port is not enabled and reads as invalid. The rest of the
  configuration still loads, so a single bad port does not push the board into
  minimal mode.
- **warning** - logged, and the port is enabled anyway.

Setting `"strict": true` at the top level promotes every warning to an error.

### ESP32-S3 pin rules

Several rules depend on whether the firmware drives a pin or reads one that something
else drives, because a strapping pin is sampled at reset, when our own outputs are
still high impedance. A receive line - `rx`, `miso`, `sdo` - counts as externally
driven.

| Pins | Rule | Severity |
|---|---|---|
| 22-25 | Do not exist on this chip | error |
| 26-32 | SPI flash | error |
| 19, 20 | USB Serial/JTAG, in use because USB CDC is enabled | error |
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
BECom drives precharge from GPIO45. That works because the module has the VDD_SPI
eFuse burned, but it is a module property the firmware cannot verify, so it says so
and carries on. GPIO0 is the exception and is a hard error, because a board that will
not leave download mode cannot be recovered through the web UI.

## Files

| File | Board |
|---|---|
| `waveshare-esp32s3-rs485-can.json` | Waveshare ESP32-S3-RS485-CAN |
| `waveshare-esp32s3-rs485-can_triple.json` | The same board wired for three packs and two CAN FD interfaces |
| `waveshare-esp32s3-can-2ch.json` | Waveshare ESP32-S3-CAN-2CH |
| `becom.json` | BECom |
| `lilygo-t2can-mcp2515.json` | LilyGo T-2CAN with an MCP2515 |
| `lilygo-t2can-mcp2518fd.json` | LilyGo T-2CAN with an MCP2518FD |

The two T-2CAN files are different hardware, not a user choice. Pick the one that
matches the controller fitted to the board. With the wrong one the CAN driver fails to
start, and the Events page reports a CAN-MCP addon or CAN-FD initialization failure.
