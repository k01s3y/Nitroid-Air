"""Package only reviewed deployment sources; never runtime, passwords, TLS keys or data."""
from pathlib import Path
import argparse
import hashlib
import json
import zipfile

ROOT = Path(__file__).resolve().parent
PUBLIC_FILES = (
    '.gitignore', 'README-RU.txt', 'compose.yaml', 'mosquitto.conf', 'prepare.py',
    'password.sh', 'cert-install.sh', 'viewer.py', 'requirements-viewer.txt',
    'package_public.py', 'test_offline.py',
)


def build_archive(root=ROOT, destination=None):
    destination = destination or root / 'dist/nitroid-air-mqtt-server.zip'
    files = {}
    for name in PUBLIC_FILES:
        path = root / name
        if path.resolve().parent != root.resolve():
            raise ValueError('Public file is a symlink outside the package')
        files[name] = path.read_bytes()
    manifest = {name: {'sha256': hashlib.sha256(data).hexdigest(), 'bytes': len(data)}
                for name, data in files.items()}
    files['public-manifest.json'] = (json.dumps(manifest, indent=2) + '\n').encode()
    destination.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(destination, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
        for name, data in files.items():
            archive.writestr('nitroid-air-mqtt-server/' + name, data)
    with zipfile.ZipFile(destination) as archive:
        if set(archive.namelist()) != {'nitroid-air-mqtt-server/' + name for name in files}:
            raise ValueError('Unexpected public ZIP member')
        if archive.testzip() is not None:
            raise ValueError('ZIP CRC check failed')
        for name, data in files.items():
            if archive.read('nitroid-air-mqtt-server/' + name) != data:
                raise ValueError('Public ZIP verification failed')
    return destination


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.parse_args()
    print(build_archive())
