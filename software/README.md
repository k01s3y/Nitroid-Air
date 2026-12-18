# Nitroid Air | Firmware

[English](#english) | [Русский](#русский) | [Project home](../README.md)

## English

I use Python 3.10 or later and Arduino CLI. For a prebuilt image I use the [Windows kit](../docs/en/setup.md#prepare-a-windows-pc).

### Build

From the repository root I install the libraries and build for an ESP32-C3 with 4 MB of flash.

```sh
arduino-cli lib install "Adafruit BusIO@1.17.4" "Adafruit GFX Library@1.13.0" "Adafruit ST7735 and ST7789 Library@1.12.0" "Adafruit seesaw Library@1.7.9" "U8g2@2.36.19" "U8g2_for_Adafruit_GFX@1.8.0"
python software/build.py
```

The build embeds [web/index.html](../web/index.html) in the [firmware](../firmware/HT501_Standalone/) and writes the result to `build/compile/`. I can set custom paths with `--libraries`, `--cli` and `--config`.

### Verify a release

I check the [signed OTA file](../installer/nitroid-air-ota.bin) against the original public key before changing it.

```sh
python -m pip install cryptography
python software/tools/ota_package.py verify --file installer/nitroid-air-ota.bin
```

### Signing updates for a fork

In a separate checkout I generate a key **once**. On Windows I first run `python -m pip install pywin32`. The command below replaces the public key in `OtaKey.h`.

```sh
python software/tools/ota_package.py init --key ../my-air-signing.key --replace-public
```

I keep the private key out of Git and test recovery from a backup. Windows DPAPI binds the key to my user profile. On other systems I use a passphrase of at least 12 characters.

I install the first build with my public key over USB using the [OTA partition layout](partitions-ota.csv) and a bootloader with rollback support. I keep the same key for later updates. For each new build I increment `Build` in `AirOta.h` and match the version, target and signing options to the firmware. These commands use the values in this checkout.

```sh
python software/build.py
python software/tools/ota_package.py sign --key ../my-air-signing.key --app build/compile/HT501_Standalone.ino.bin --file build/nitroid-air-ota.bin --version tft35-ota --build 1
python software/tools/ota_package.py verify --file build/nitroid-air-ota.bin --build 1
```

For Wi-Fi updates I select `build/nitroid-air-ota.bin` on a monitor running my fork.

## Русский

Для сборки использую Python 3.10 или новее и Arduino CLI. Готовую прошивку ставлю через [комплект для Windows](../docs/ru/setup.md#подготовка-windows).

### Сборка

Из корня проекта устанавливаю библиотеки и собираю прошивку для ESP32-C3 с 4 МБ флеш-памяти.

```sh
arduino-cli lib install "Adafruit BusIO@1.17.4" "Adafruit GFX Library@1.13.0" "Adafruit ST7735 and ST7789 Library@1.12.0" "Adafruit seesaw Library@1.7.9" "U8g2@2.36.19" "U8g2_for_Adafruit_GFX@1.8.0"
python software/build.py
```

При сборке [страница прибора](../web/index.html) встраивается в [прошивку](../firmware/HT501_Standalone/). Результат беру из `build/compile/`. Свои пути к библиотекам, Arduino CLI и конфигурации задаю через `--libraries`, `--cli` и `--config`.

### Проверка файла обновления

До замены открытого ключа проверяю [подписанный файл OTA](../installer/nitroid-air-ota.bin).

```sh
python -m pip install cryptography
python software/tools/ota_package.py verify --file installer/nitroid-air-ota.bin
```

### Подпись обновлений своего форка

В отдельной копии проекта **один раз** создаю ключ. В Windows предварительно выполняю `python -m pip install pywin32`. Команда ниже заменяет открытый ключ в `OtaKey.h`.

```sh
python software/tools/ota_package.py init --key ../my-air-signing.key --replace-public
```

Закрытый ключ храню вне Git и проверяю восстановление из резервной копии. В Windows DPAPI привязывает ключ к профилю пользователя. На других системах задаю пароль от 12 символов.

Первую сборку со своим открытым ключом ставлю по USB с [разметкой OTA](partitions-ota.csv) и загрузчиком с поддержкой отката. Дальше использую тот же ключ. Для каждой новой сборки увеличиваю `Build` в `AirOta.h`, сверяю версию и `Target` с параметрами подписи. В примере указаны значения из репозитория.

```sh
python software/build.py
python software/tools/ota_package.py sign --key ../my-air-signing.key --app build/compile/HT501_Standalone.ino.bin --file build/nitroid-air-ota.bin --version tft35-ota --build 1
python software/tools/ota_package.py verify --file build/nitroid-air-ota.bin --build 1
```

Для обновления своей версии по Wi-Fi выбираю `build/nitroid-air-ota.bin`.
