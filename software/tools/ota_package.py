"""Build or verify Nitroid Air OTA files. Requires Python cryptography.

Private keys always stay outside the source tree. On Windows the signing key is
encrypted for the current Windows user using DPAPI (pywin32). On other systems
an encrypted PKCS#8 key is used. Back up the key separately before distribution.
"""
import argparse
from getpass import getpass
from hashlib import sha256
import os
from pathlib import Path
import re
import struct
from cryptography.hazmat.primitives import hashes, serialization as ser
from cryptography.hazmat.primitives.asymmetric import ec, utils

MAGIC = b'NITROTA1'
HEADER = struct.Struct('<8sII16s32s')
LIMIT = 0x190000
ROOT = Path(__file__).resolve().parents[2]
SKETCH = ROOT/'firmware/HT501_Standalone' if (ROOT/'firmware/HT501_Standalone').is_dir() else ROOT
PUBLIC = SKETCH/'OtaKey.h'
PRIVATE = Path(os.environ.get('LOCALAPPDATA', str(Path.home()/'.local/share')))/'NitroidAir/ota-signing.key'


def require(ok, message):
    if not ok:
        raise ValueError(message)


def public_header(key):
    point = key.public_bytes(ser.Encoding.X962, ser.PublicFormat.UncompressedPoint)
    return ('#pragma once\n// Public release key, ECDSA P-256. No private material on the device.\n'
            'static const unsigned char nitroidOtaPublicKey[] = {\n  '+
            ','.join('0x%02x'%x for x in point)+'\n};\n')


def read_public(path):
    raw = bytes.fromhex(''.join(re.findall('0x([0-9a-f]{2})',path.read_text('ascii'))))
    return ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(),raw)


def init_key(path, public):
    require(not path.exists(), 'Key already exists. Never rotate by accident.')
    require(not path.resolve().is_relative_to(ROOT), 'Choose a key path outside the project.')
    private = ec.generate_private_key(ec.SECP256R1())
    if os.name == 'nt':
        import win32crypt
        raw = private.private_bytes(ser.Encoding.DER,ser.PrivateFormat.PKCS8,ser.NoEncryption())
        payload = b'DPAPI1' + win32crypt.CryptProtectData(raw,'Nitroid Air OTA',None,None,None,1)
    else:
        password = getpass('New key passphrase: ').encode()
        require(len(password) >= 12 and password == getpass('Repeat: ').encode(), 'Passphrase too short or mismatched')
        payload = private.private_bytes(ser.Encoding.PEM,ser.PrivateFormat.PKCS8,ser.BestAvailableEncryption(password))
    path.parent.mkdir(parents=True,exist_ok=True)
    with os.fdopen(os.open(path, os.O_CREAT|os.O_EXCL|os.O_WRONLY|os.O_BINARY if os.name=='nt' else os.O_CREAT|os.O_EXCL|os.O_WRONLY, 0o600),'wb') as f:
        f.write(payload)
    public.write_text(public_header(private.public_key()),encoding='ascii')


def get_key(path):
    blob = path.read_bytes()
    if blob.startswith(b'DPAPI1'):
        import win32crypt
        raw = win32crypt.CryptUnprotectData(blob[6:],None,None,None,1)[1]
        return ser.load_der_private_key(raw,password=None)
    return ser.load_pem_private_key(blob,getpass('Signing key passphrase: ').encode())


def check_image(app, version, build):
    require(0x10000 <= len(app) <= LIMIT and app[0]==0xe9 and app[12:14]==b'\x05\x00','Expected an ESP32-C3 app image')
    require(app[23]==1 and sha256(app[:-32]).digest()==app[-32:], 'Invalid ESP image digest')
    require(re.fullmatch(r'tft35-[a-z0-9-]{1,9}',version) and 1 <= build <= 0xffffffff, 'Invalid version or generation')
    tag = ('NitroidAir/C3/4M/ST7796/AB1/'+str(build)+'/'+version).encode('ascii')
    require(tag+b'\0' in app, 'Wrong hardware, version or release generation')


def package(app,key,version,build):
    check_image(app,version,build)
    header = HEADER.pack(MAGIC,len(app),build,version.encode('ascii'),sha256(app).digest())
    r,s = utils.decode_dss_signature(key.sign(header,ec.ECDSA(hashes.SHA256())))
    return header+r.to_bytes(32,'big')+s.to_bytes(32,'big')+app


def verify(data,key,minimum=1):
    require(128 < len(data) <= LIMIT+128,'Invalid size')
    magic,size,build,ver,digest = HEADER.unpack_from(data)
    require(magic==MAGIC and size==len(data)-128 and build>=minimum,'Invalid OTA header')
    r,s = int.from_bytes(data[64:96],'big'),int.from_bytes(data[96:128],'big')
    key.verify(utils.encode_dss_signature(r,s),data[:64],ec.ECDSA(hashes.SHA256()))
    require(sha256(data[128:]).digest()==digest, 'Firmware digest mismatch')
    version=ver.rstrip(b'\0').decode('ascii')
    check_image(data[128:],version,build)
    return version,build


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action',choices=['init','sign','verify'])
    parser.add_argument('--key',type=Path,default=PRIVATE)
    parser.add_argument('--public',type=Path,default=PUBLIC)
    parser.add_argument('--replace-public',action='store_true')
    parser.add_argument('--app',type=Path)
    parser.add_argument('--file',type=Path,default=Path('nitroid-air-ota.bin'))
    parser.add_argument('--version',default='tft35-ota')
    parser.add_argument('--build',type=int,default=1)
    args=parser.parse_args()
    if args.action=='init':
        require(not args.public.exists() or args.replace_public,'Use --replace-public only when creating your own distribution')
        init_key(args.key,args.public)
        require(get_key(args.key).public_key()==read_public(args.public),'Key verification failed')
        print('Signing key created outside the source tree. Public header verified.')
        return
    pub = read_public(args.public)
    if args.action=='sign':
        require(args.app and args.app.resolve()!=args.file.resolve(),'Choose a separate input application and output file')
        key=get_key(args.key)
        require(key.public_key()==pub,'Signing key does not match public key')
        data=package(args.app.read_bytes(),key,args.version,args.build)
        verify(data,pub,args.build)
        args.file.write_bytes(data)
    data=args.file.read_bytes()
    print('Verified',*verify(data,pub,args.build),len(data),sha256(data).hexdigest())


if __name__=='__main__':
    main()
