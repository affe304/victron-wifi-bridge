#!/bin/sh
# Builds the packages that Venus OS installs from a USB stick.
#   build.sh <folder> [dcdc-only]
# venus-runtime.tar.gz is installed as soon as the stick is inserted (Venus OS 3.70 and
# later), venus-data.tar.gz at the next start.
cd "$(dirname "$0")" || exit 1
OUT=${1:-.}; mkdir -p "$OUT"
chmod 755 victron-wifi/*.sh victron-wifi/dbus-victron-wifi.py usb/rc/post-hook.sh
T=$(mktemp -d)
cp -R victron-wifi usb/rc "$T/"
[ "$2" = "dcdc-only" ] && echo "Only DC/DC converters are shown. Delete this file to show all devices." > "$T/victron-wifi/dcdc-only"
tar --owner=0 --group=0 --exclude=state.json --exclude=__pycache__ -czf "$OUT/venus-data.tar.gz" -C "$T" victron-wifi rc
cp "$OUT/venus-data.tar.gz" "$OUT/venus-runtime.tar.gz"
