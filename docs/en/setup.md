# Install the firmware and connect to Wi-Fi

[Project home](../../README.md) | [Русский](../ru/setup.md) | [Wiring](hardware.md) | [Using the monitor](usage.md)

- Blank board | [First install over USB, mode 2](#prepare-a-windows-pc)
- **Firmware update** available in Settings | [Update over Wi-Fi](#update-over-wi-fi)
- Older Nitroid Air without that menu | [One-time USB migration](#migrate-an-older-monitor)

## Prepare a Windows PC

My setup uses an ESP32-C3 Dual USB with 4 MB of flash and an ST7796 display. I [check the wiring](hardware.md), especially the backlight connection to GPIO19.

1. I install [Python 3.10 or later](https://www.python.org/downloads/windows/) with pip and the Python launcher, then extract the entire [Windows kit](../../installer/air-inspector-windows.zip) to a writable folder. The first run needs internet access.
2. I **disconnect the UPS output from 5V IN** before plugging a USB data cable into **COM** on the C3. I leave the second USB socket empty.
3. I check **Ports (COM & LPT)** in Device Manager. If the port is missing, I check the cable and install the [CH340 driver](https://www.wch-ic.com/downloads/CH341SER_EXE.html) if necessary. I close other programs using the port.

## Choose a flash mode

I run **FLASH.cmd**. The prompts are in Russian. I enter the mode at `Режим`, then the row number or port name at `Введите номер строки или COM-порт`. Mode 5 asks for the backup path first.

| Mode | When I use it | Effect |
| --- | --- | --- |
| **1** | USB update on an OTA-capable monitor | Writes the inactive slot and keeps settings and history |
| **2** | First install on a blank C3 | Proceeds only if all 4 MB are blank |
| **3** | Replacing a factory demo or a different project | **Erases the entire board** after verifying a backup |
| **4** | [Switching to OTA](#migrate-an-older-monitor) | Backs up the board and transfers settings and history |
| **5** | [Recovering from an interrupted mode 4 migration](#recover-an-interrupted-migration) | Restores the old firmware and data to the same board |

For modes 3, 4 and 5 I type the exact confirmation shown. On COM12 the examples are `СТЕРЕТЬ COM12`, `МИГРАЦИЯ COM12` and `ВОССТАНОВИТЬ COM12` respectively. An empty line cancels the operation. I keep USB connected through verification and restart.

## Check the sensors

I run **TEST.cmd** on the same port and wait about 35 seconds. `OK` confirms communication. For `ПРОВЕРИТЬ` I check the indicated sensor's wiring. The SGP41 needs time to warm up before the VOC and NOx indices appear. I hold a hand over the VL53L0X to give it a target. The test leaves calibration and settings intact.

To check the kit without a board, I run `RUN.cmd verify`.

If the bootloader fails to connect, I hold BOOT, tap RESET and release BOOT. For a mode 1 update I let the monitor start normally first.

## Connect a phone

1. I scan the QR code on the display or enter the Wi-Fi name and password shown there. I stay connected even if the phone reports no internet.
2. If setup doesn't open automatically, I visit [192.168.4.1](http://192.168.4.1/). I select **EN** or **RU** for both the browser and the display.
3. I select my **2.4 GHz** home network, save its password and note the monitor's address. A new monitor uses `nitroid-air-xxxxxx.local` with a unique six-character suffix.
4. Back on my home Wi-Fi, I open that address and [check the controls and history](usage.md). **I unplug USB from the C3 before reconnecting the UPS.**

To shorten the address I enter `air-desk` without `.local` in **Home network address**. After reconnection I open `http://air-desk.local/`. I give each monitor a unique name of 1 to 31 characters using Latin letters, digits and internal hyphens, with at least one letter.

If `.local` fails, I use the IP shown during setup or in the router's client list. For a fixed IP I set a DHCP reservation on the router. The dashboard uses HTTP, so I keep it on a trusted network and never forward its port to the internet.

To display the QR code again for five minutes I select **Settings → Wi-Fi → Set up with phone**. Over USB I can also run **USBWIFI.cmd**, select the port and enter the network name and password. Password input is hidden.

## Update over Wi-Fi

1. I download the signed [nitroid-air-ota.bin](../../installer/nitroid-air-ota.bin). The ZIP's `firmware/app.bin` is for USB.
2. I keep power stable, join the same trusted network as the monitor, save any changes and wait for QR setup to end.
3. Under **Settings → Firmware update → Choose file**, I select `nitroid-air-ota.bin`. I click **Show code on monitor** and enter the six digits from the display within two minutes. If I mistype the code or it expires, I request another.
4. I select **Install update** and keep the page open and power connected until restart. I reload Settings and check **Installed version**. Settings and saved readings stay on the monitor.

## Migrate an older monitor

I use mode 4 to migrate a supported pre-OTA installation. I export CSV before disconnecting power. The backup captures only readings already written to flash.

1. To migrate history, I install **esp32 by Espressif Systems 3.3.12** in Arduino IDE's Boards Manager. The two files I need are `mklittlefs.exe` and `libwinpthread-1.dll` in `%LOCALAPPDATA%\Arduino15\packages\esp32\tools\mklittlefs\4.0.2-db0513a`. For a custom location I set `NITROID_MKLITTLEFS` to the full executable path. A fully erased history partition needs neither file.
2. I [connect USB](#prepare-a-windows-pc), wait for the old firmware to start, select **4** in **FLASH.cmd** and confirm the port. I keep the PC awake throughout. Migration can take tens of minutes.
3. I store `flash.bin` and `backup.json` together under `%LOCALAPPDATA%\Nitroid-Air\private-backups`. **Backups may contain Wi-Fi and MQTT passwords, so I never share them.**
4. After restart I check the version and active slot with **TEST.cmd**, then review the history in the browser. For future updates I use Wi-Fi or USB mode 1.

If the layout is unsupported, verification fails or the history exceeds 768 KiB, I resolve the issue before retrying. **Mode 3 erases the data.**

## Recover an interrupted migration

If the cable or power failed while mode 4 was writing, I reconnect the same board through COM. In **FLASH.cmd** I select **5**, enter the full path to the original `flash.bin`, select the port and confirm. I keep USB connected through verification and restart. If verification fails, I stop and preserve the original backup.
