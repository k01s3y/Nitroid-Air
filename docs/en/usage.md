# Using Nitroid Air

[Project home](../../README.md) | [Русский](../ru/usage.md) | [Wi-Fi setup](setup.md#connect-a-phone)

## Change the language

On the monitor's page I choose **EN** or **RU** for both the browser and the display. The setting survives a power cycle.

## Read the display

| Reading | How I read it |
| --- | --- |
| CO₂ | Green below 800 ppm. Red at 800 ppm or above reminds me to air out the room. |
| Temperature and humidity | The SHT30 by the vent measures temperature and relative humidity. The SGP41 uses both for compensation. |
| Pressure | I choose hPa or mmHg for the display and leave the monitor in one place to track the three-hour change. |
| Illuminance | The VEML7700 measures light in lux at the top of the case. Light levels on the desk can differ. |
| VOC and NOx | After warm-up, the SGP41 reports two relative indices from 1 to 500. They track changes in volatile organic compounds and nitrogen oxides. |

To compare pressure with a sea-level reference, I enable altitude correction in settings and enter the sensor's elevation. When calculating it by floor, I include the ground elevation at the building. History, CSV and the three-hour change always use local pressure.

## Control the screen

I choose a mode under **Settings → Display and time**.

| Mode | Hand control | Brightness |
| --- | --- | --- |
| 1 | Distance sensor off | Automatic |
| 2 | Distance only | Automatic |
| 3 (default) | A wave within 15 cm turns the screen on or off | Automatic |
| 4 | Same wave | Hand movement or browser slider |

In mode 4, with the screen on, I hold my hand above the VL53L0X at a displayed distance of 25–30 cm. Once the brightness percentage appears, I lower my hand to 20 cm to dim the screen to 1% or raise it to 40 cm for 100%. I move my hand to the side and pause before waving again.

- **Minimum auto brightness** sets the level in the dark. I cover the light sensor to check it.
- In **Lighting alerts** I set the threshold in lux and write my own message.
- In **Underlighting** I choose a night light colour or match the CO₂ indicator. The LED has its own brightness setting and works with the screen off.

## History and CSV

On the **Dashboard** I select CO₂ or illuminance to open its chart and tap a point to see the value. With a keyboard I use Tab to select a chart and the arrow keys to move between points. I check sensor status under **Device**.

![Dashboard with sample readings](../../images/dashboard-en.png)

The monitor keeps 10,080 one-minute rows, about a week. I select **Download CSV** before new readings overwrite the oldest ones. The CSV keeps each minute even when the chart groups points.

| Readings | Recorded value |
| --- | --- |
| CO₂, temperature, humidity, pressure, VOC and NOx | One-minute average for each reading with at least 45 fresh samples |
| Illuminance | Half-hour average with at least 23 valid minutes, timestamped at the end of the interval |

Missing readings and warm-up periods leave blank cells. A measured zero stays zero. Flash writes run every five minutes. A sudden power loss can cost up to four completed minutes.

If I plan to go back to firmware that only reads version 1 of the history, I keep a full backup before updating.

## Firmware updates

Under **Settings → Firmware update** I check the version and [install a signed update over Wi-Fi](setup.md#update-over-wi-fi). If the menu is missing, I [migrate once over USB](setup.md#migrate-an-older-monitor).

## Remote readings over MQTT

MQTT is off by default. On my trusted home network I open **Settings → MQTT**, enable publishing and enter the broker hostname, TLS port, device credentials and topic prefix. I use port 8883 with the [Mosquitto kit](../../mqtt-server/README-RU.txt) (guide in Russian). I sync the monitor's clock for certificate checks and keep the dashboard private to my home network.

With a separate viewer account, I subscribe to the two topics shown in settings.

| Default topic | Contents |
| --- | --- |
| `nitroid-air/<ID>/state` | Latest readings in JSON with the timestamp in `epoch` |
| `nitroid-air/<ID>/availability` | `online` or `offline` |

The default interval is 30 seconds. I check the timestamp because the broker keeps the last message even when the monitor is offline. For earlier readings I use local history or CSV.
