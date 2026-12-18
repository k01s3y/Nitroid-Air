"""Build the 3.5-inch ESP32-C3 firmware without opening a serial port."""
import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from portable_paths import prefix_flags

ROOT = Path(__file__).resolve().parents[1]
SKETCH = ROOT / 'firmware' / 'HT501_Standalone'
LIBRARIES = {
    'Adafruit BusIO': '1.17.4', 'Adafruit GFX Library': '1.13.0',
    'Adafruit ST7735 and ST7789 Library': '1.12.0', 'Adafruit seesaw Library': '1.7.9',
    'U8g2': '2.36.19', 'U8g2_for_Adafruit_GFX': '1.8.0',
}


def profile(libraries):
    installed = {}
    for path in libraries.glob('*/library.properties'):
        info = dict(line.split('=', 1) for line in path.read_text(encoding='utf-8-sig').splitlines() if '=' in line)
        if info.get('name') in LIBRARIES and info.get('version') == LIBRARIES[info['name']]:
            installed[info['name']] = path.parent.resolve()
    missing = [f'{name}@{v}' for name, v in LIBRARIES.items() if name not in installed]
    if missing:
        raise SystemExit('Install these libraries or specify --libraries: ' + ', '.join(missing))
    out = """profiles:
  ht501:
    fqbn: esp32:esp32:esp32c3:CDCOnBoot=default,UploadSpeed=115200,FlashSize=4M
    platforms:
      - platform: esp32:esp32 (3.3.12)
        platform_index_url: https://espressif.github.io/arduino-esp32/package_esp32_index.json
    libraries:
"""
    for name in LIBRARIES:
        out += '      - dir: ' + json.dumps(installed[name].as_posix(), ensure_ascii=False) + '\n'
    return out


def build():
    default_cli = shutil.which('arduino-cli')
    if not default_cli and os.name == 'nt':
        bundled = Path(os.environ.get('ProgramFiles', 'C:/Program Files')) / 'Arduino IDE/resources/app/lib/backend/resources/arduino-cli.exe'
        if bundled.is_file():
            default_cli = str(bundled)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli', default=default_cli, help='Path to Arduino CLI')
    parser.add_argument('--libraries', type=Path, default=Path.home() / 'Documents/Arduino/libraries')
    parser.add_argument('--config', type=Path, help='Optional Arduino CLI configuration file')
    parser.add_argument('--output', type=Path, default=ROOT / 'build')
    args = parser.parse_args()
    if not args.cli:
        parser.error('Arduino CLI missing. Install it or supply --cli.')
    config = profile(args.libraries)
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    html = (ROOT / 'web/index.html').read_bytes()
    packed = gzip.compress(html, compresslevel=9, mtime=0)
    chunks = ['  ' + ','.join(f'0x{x:02x}' for x in packed[i:i+24]) + ',' for i in range(0, len(packed), 24)]
    header = '#pragma once\n#include <Arduino.h>\nstatic const uint8_t WEB_INDEX_GZ[] PROGMEM = {\n'
    header += '\n'.join(chunks) + '\n};\nstatic const size_t WEB_INDEX_GZ_LEN = sizeof(WEB_INDEX_GZ);\n'
    with tempfile.TemporaryDirectory(dir=out, prefix='stage-') as tmp:
        stage = Path(tmp) / SKETCH.name
        shutil.copytree(SKETCH, stage)
        (stage / 'WebAsset.h').write_text(header, encoding='ascii')
        (stage / 'sketch.yaml').write_text(config, encoding='utf-8')
        shutil.copyfile(ROOT / 'software/partitions-ota.csv', stage / 'partitions.csv')
        maps = prefix_flags(tmp)
        cmd = [args.cli, 'compile']
        if args.config:
            cmd.extend(['--config-file', str(args.config.resolve())])
        cmd.extend(['--profile', 'ht501', '--build-path', str(out / 'compile'), '--no-color'])
        for flag in ['compiler.c.extra_flags=-flto ' + maps,
                     'compiler.cpp.extra_flags=-DHT501_USE_TFT=1 -DHT501_TFT_35=1 -DTFT_BL_PIN=19 -DNITROID_OTA=1 -flto ' + maps,
                     'compiler.c.elf.extra_flags=-flto', 'upload.maximum_size=1638400']:
            cmd.extend(['--build-property', flag])
        subprocess.run(cmd + [str(stage)], check=True)
    app = out / 'compile/HT501_Standalone.ino.bin'
    data = app.read_bytes()
    if len(data) > 0x190000 or not data.startswith(b'\xe9'):
        raise SystemExit('Unexpected application image')
    if packed not in data:
        raise SystemExit('Compiled dashboard does not match web/index.html')
    table = (out / 'compile/HT501_Standalone.ino.partitions.bin').read_bytes()
    if hashlib.sha256(table).hexdigest() != '823aa45f3f79a0ada744b323fdb92c2cbd1f76e89926c850ad30bbab1a7aac83':
        raise SystemExit('Unexpected partition layout')
    print(f'{app.name}: {len(data)} bytes, SHA-256 {hashlib.sha256(data).hexdigest()}')


if __name__ == '__main__':
    build()
