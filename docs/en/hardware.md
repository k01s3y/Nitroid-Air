# Parts, wiring and enclosure

[Project home](../../README.md) | [Русский](../ru/hardware.md) | [Firmware installation](setup.md)

## Parts

Before printing, I check the connector positions and mounting hole spacing on each board.

| Qty | Part | What to check |
| ---: | --- | --- |
| 1 | ESP32-C3 Dual USB, 4 MB, CH340K | Separate COM and native USB sockets, separate 5V IN and 5V OUT pins |
| 1 | 3.5-inch ST7796 TFT, 480 × 320 landscape | Four-wire SPI, nine-pin header, BL control input |
| 1 | Senseair S8 | CO₂ over UART, with two rows of soldered pins |
| 1 | SHT30 | Temperature and humidity, ribbon cable and soft holder |
| 1 | BMP280 | Six-pin pressure board with CSB and SDO |
| 1 | VEML7700 | Ambient light and automatic brightness |
| 1 | VL53L0X | Black distance board with mounting holes 20 mm apart |
| 1 | GY-SGP41 | VOC and NOx indices |
| 1 | HW-465ABC V0.0.4 UPS | 5 V output, USB-C charging input, two parallel cell slots |
| 2 | 18650 cells | For the UPS holder |
| 1 | T120 switch | Round 20.5 mm panel opening |

In the [board photo](../../images/05-donor-board.png), I marked the S8 at the lower left and the SHT30 in its white holder at the lower right. The SHT30 chip sits on the back of the ribbon cable.

I use M3 fasteners, insulated wire and a USB data cable. I join the wires with connectors or solder.

## Power and ground

[Complete wiring diagram](../../images/01-wiring-all-en.png) | [Power diagram](../../images/02-power.png)

**I disconnect USB and UPS power before changing any wiring.** I check the ribbon cable pinout against the board labels. The diagram colours are illustrative.

| Source | Destination |
| --- | --- |
| UPS+ (5 V output) | T120 switch, then C3 5V IN |
| UPS− | C3 GND |
| C3 5V OUT | S8 G+ |
| C3 3.3V | Display VCC and the five I²C boards below |
| C3 GND | S8 G0 and all module grounds |

I charge the cells through the USB-C socket on the UPS, even with the monitor switched off. The 5V+ and 5V− pads are charging inputs.

**Before flashing or testing over USB, I disconnect the UPS output from 5V IN and plug the cable into COM on the C3.** I leave the second USB socket empty because the display uses GPIO18 and GPIO19.

## Five I²C modules

[Bus diagram](../../images/03-i2c.png)

I wire the five modules in parallel, with all SDA lines going to **GPIO6** and all SCL lines to **GPIO7**. I insulate each joint separately.

| Sensor | Address | To 3.3V | To GND | Leave open |
| --- | --- | --- | --- | --- |
| SHT30 | `0x44` | VCC | GND | None |
| BMP280 | `0x76` | VCC and CSB | GND and SDO | None |
| VEML7700 | `0x10` | VIN | GND | 3Vo |
| VL53L0X | `0x29` | VIN | GND | XSHUT and GPIO1 on the module |
| GY-SGP41 | `0x59` | VIN | GND | None |

On the BMP280, SDA carries data and SDO sets the address. The VEML7700's 3Vo pin is an output. I use GPIO1 on the C3 for the S8.

## Display and CO₂ sensor

[SPI and UART diagram](../../images/04-display-s8.png)

I connect the **display's** SCL and SDA pins to SPI, separate from the I²C sensor bus.

| Module pin | C3 connection |
| --- | --- |
| TFT SCL / SCK | GPIO4 |
| TFT SDA / MOSI | GPIO5 |
| TFT RST / RES | GPIO18 |
| TFT DC | GPIO0 |
| TFT CS | GPIO3 |
| TFT BL | GPIO19 for PWM brightness control |
| TFT SDA-O | Leave open |
| S8 TX | GPIO1 (RX) |
| S8 RX | GPIO10 (TX) |

On other TFT boards, I check that BL is a backlight control input before connecting it to a GPIO. [Power and ground](#power-and-ground).

## Fit the enclosure

I print one of each part in PETG-CF at 100% scale with units set to millimetres.

[Body](../../enclosure/body.stl) | [Bottom](../../enclosure/bottom.stl) | [Rear cover](../../enclosure/rear.stl) | [C3 clamp](../../enclosure/c3-clamp.stl)

[Placement overview](../../images/06-placement.png) | [Roof sensors](../../images/07-roof.png) | [Bottom and rear panel](../../images/08-floor.png)

I work **from the back** of the case. The numbers match the placement drawing.

1. I mount the display (1) on the angled front panel with the header on my right. My bezel measures about 86 × 56.5 mm and stands 3 mm above the PCB. The viewing area is offset. The case mounting holes are 91 × 48.5 mm centre to centre.
2. Under the top panel, I fit the VL53L0X (2) near the centre and the VEML7700 (3) to its right. Both sensors face up through their openings.
3. I slide the S8 pins (4) into the upper left slots without squeezing the sensor housing. The slots are 0.8 mm wide and 29.5 mm apart centre to centre. I secure the soft SHT30 holder (5) by the lower left vent.
4. On the right wall near the rear edge, I mount the BMP280 (6) with the GY-SGP41 (7) above it, keeping the vents clear.
5. On the removable bottom, I clamp the C3 (8) on the left and mount the UPS (9) on the right, with both USB connections facing back. I fit the switch (10) in the rear cover.
6. I leave enough slack to remove the bottom, then [flash the board and test the sensors](setup.md). I unplug USB before reconnecting the UPS. Before closing the case, I check that the plug fits through the COM opening and the cover clears the wires.
