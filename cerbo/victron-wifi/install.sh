#!/bin/sh
# Adds the driver in this folder (/data/victron-wifi) to the boot and starts it.
# Running it again after an update restarts it. Names and counters are kept.
DIR=$(dirname "$(readlink -f "$0")")
RCS=/data/rcS.local

chmod 755 "$DIR"/*.sh "$DIR/dbus-victron-wifi.py"
rm -rf "$DIR/__pycache__" "$DIR/ext/velib_python/__pycache__"
[ -f $RCS ] || printf '#!/bin/sh\n' > $RCS
chmod 755 $RCS
grep -qF "$DIR/boot.sh" $RCS || printf '\n# Victron WiFi-brygga\n%s\n' "$DIR/boot.sh" >> $RCS

if [ -e /service/dbus-victron-wifi ]; then
	svc -t /service/dbus-victron-wifi
else
	"$DIR/boot.sh"
fi
echo "dbus-victron-wifi installed"
