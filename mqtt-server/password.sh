#!/bin/sh
# Interactive tool: passwords never enter argv, environment or shell history.
set -eu
umask 077
cd -- "$(dirname -- "$0")"
[ "$(id -u)" = 0 ] || { echo 'Run with sudo on the VPS.' >&2; exit 1; }
[ "$#" = 1 ] || { echo 'Usage: sudo sh password.sh device-ABC123 (or viewer-ABC123)' >&2; exit 1; }
account=$1
case "$account" in *[!A-Za-z0-9_-]*|'') echo 'Invalid account.' >&2; exit 1;; esac
[ -f runtime/auth/acl ] && [ -f runtime/auth/passwords ] || { echo 'Run prepare.py first.' >&2; exit 1; }
grep -Fxq -- "user $account" runtime/auth/acl || { echo 'Account is not present in the generated ACL.' >&2; exit 1; }
docker run --rm -it --network none --user 1883:1883 --cap-drop ALL \
  --security-opt no-new-privileges:true --entrypoint mosquitto_passwd \
  -v "$(pwd)/runtime/auth:/auth" eclipse-mosquitto:2.0.23 /auth/passwords "$account"
chown 1883:1883 runtime/auth/passwords
chmod 600 runtime/auth/passwords
echo 'Password hash saved. The plaintext password was not stored in this project.'
echo 'If the broker is running: sudo docker compose kill -s HUP broker'
