#!/bin/sh
# Copy an already issued certificate/key into the isolated broker runtime.
set -eu
umask 077
cd -- "$(dirname -- "$0")"
[ "$(id -u)" = 0 ] || { echo 'Run with sudo on the VPS.' >&2; exit 1; }
[ "$#" = 3 ] || { echo 'Usage: sudo sh cert-install.sh mqtt.example.org /path/fullchain.pem /path/privkey.pem' >&2; exit 1; }
hostname=$1
certificate=$2
private_key=$3
case "$hostname" in *[!A-Za-z0-9.-]*|'') echo 'Invalid DNS name.' >&2; exit 1;; esac
[ -d runtime/tls ] || { echo 'Run prepare.py first.' >&2; exit 1; }
openssl x509 -in "$certificate" -noout -checkhost "$hostname"
openssl x509 -in "$certificate" -noout -checkend 86400
certificate_public=$(openssl x509 -in "$certificate" -noout -pubkey | openssl pkey -pubin -outform DER | openssl dgst -sha256)
key_public=$(openssl pkey -in "$private_key" -pubout -outform DER | openssl dgst -sha256)
[ "$certificate_public" = "$key_public" ] || { echo 'Certificate and private key do not match.' >&2; exit 1; }
install -m 640 -o 0 -g 1883 "$certificate" runtime/tls/fullchain.pem.new
install -m 640 -o 0 -g 1883 "$private_key" runtime/tls/privkey.pem.new
mv -f runtime/tls/fullchain.pem.new runtime/tls/fullchain.pem
mv -f runtime/tls/privkey.pem.new runtime/tls/privkey.pem
echo 'TLS files copied; configure certificate renewal to run this command again.'
echo 'If the broker is running: sudo docker compose kill -s HUP broker'
