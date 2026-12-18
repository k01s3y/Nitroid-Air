# Nitroid Air | DIY indoor air monitor

**English** | [Русский](README.ru.md)

I built Nitroid Air around an ESP32-C3 to see when to air out the room and whether I have enough light at my desk. The 3.5-inch display shows CO₂, temperature, humidity, pressure, light levels and the VOC and NOx indices.

[Parts and wiring](docs/en/hardware.md) | [First setup](docs/en/setup.md#prepare-a-windows-pc) | [User guide](docs/en/usage.md) | [Download firmware and STL files](https://github.com/k01s3y/Nitroid-Air/releases/latest) | [Licenses](#licenses)

<p align="center">
  <img src="images/09-case.png" width="76%" alt="Nitroid Air with a 3.5-inch display">
  <img src="images/phone-en.png" width="22%" alt="Readings on a phone">
</p>

## Display and controls

- At 800 ppm the CO₂ reading turns from green to red. I can set the onboard LED to match or use it as a night light.
- I wave a hand within 15 cm to turn the screen on or off. Brightness adjusts automatically by default. In manual mode I raise or lower my hand or use the slider on my phone.
- I set a light threshold in lux and write a reminder to turn on my desk lamp. The light sensor sits on top of the case.
- I can switch both the dashboard and the display between English and Russian from my browser.

## Charts on my phone

I open the monitor's page on my home network. After airing out the room, I can see how quickly CO₂ dropped and how much the room cooled down.

The ESP32-C3 keeps a week of readings. I log one-minute averages for six readings and a 30-minute average for light. I download a CSV for longer periods and use [MQTT over TLS](docs/en/usage.md#remote-readings-over-mqtt) for live readings away from home.

[Dashboard and charts](images/dashboard-en.png) | [Display](images/screen-en.png)

## Parts

I used an **ESP32-C3 Dual USB** board with 4 MB of flash, a CH340K bridge and separate 5V IN and 5V OUT pins. I connected the 480 × 320 ST7796 display over SPI.

| Sensor | What I measure |
| --- | --- |
| Senseair S8 | CO₂ in ppm |
| SHT30 | Temperature and relative humidity |
| BMP280 | Air pressure and the change over three hours |
| GY-SGP41 | VOC and NOx indices on a scale of 1 to 500 |
| VEML7700 | Light level in lux |
| VL53L0X | Distance to my hand |

For battery power I use an HW-465ABC V0.0.4 UPS, two 18650 cells and a T120 switch.

[Full parts list](docs/en/hardware.md#parts) | [Wiring diagram](images/01-wiring-all-en.png) | [Module placement](images/06-placement.png) | [Printable case](enclosure/)

## First setup on Windows

1. I check the [pin assignments](docs/en/hardware.md), install Python 3.10 or later with pip and extract the [Windows kit](https://github.com/k01s3y/Nitroid-Air/releases/latest/download/air-inspector-windows.zip).
2. I disconnect the UPS output from **5V IN**, plug a USB data cable into **COM** and leave the second USB socket empty.
3. For a **blank board**, I select mode **2** in `FLASH.cmd`. After the board restarts, I run `TEST.cmd` to check the sensors.
4. I [scan the QR code](docs/en/setup.md#connect-a-phone), select my 2.4 GHz home network and bookmark the address shown during setup.
5. I disconnect USB before connecting the UPS and [fit the boards into the case](docs/en/hardware.md#fit-the-enclosure).

## Update over Wi-Fi

In **Settings → Firmware update**, I select the [signed OTA file](https://github.com/k01s3y/Nitroid-Air/releases/latest/download/nitroid-air-ota.bin) and enter the six digits on the display. [Updating over Wi-Fi](docs/en/setup.md#update-over-wi-fi) preserves my settings and history.

For older firmware without the update menu I [migrate once over USB](docs/en/setup.md#migrate-an-older-monitor).

[Build from source](software/README.md#english) | [Firmware](firmware/HT501_Standalone/) | [Web interface](web/) | [MQTT server](mqtt-server/)

## Licenses

I allow noncommercial use and modifications under two licenses.

- My code, including the firmware and web interface, uses [PolyForm Noncommercial 1.0.0](LICENSES/PolyForm-Noncommercial-1.0.0.txt).
- My models, diagrams, documentation and images use [CC BY-NC 4.0](LICENSES/CC-BY-NC-4.0.txt).

[Attribution, third-party components and commercial permissions](LICENSE.md#english).
