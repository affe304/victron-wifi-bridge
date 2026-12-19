#!/bin/sh
# Stops the driver and removes it from the boot. The folder itself can then be deleted.
DIR=$(dirname "$(readlink -f "$0")")
RCS=/data/rcS.local
if [ -f $RCS ]; then
	grep -vF "$DIR/boot.sh" $RCS | grep -vF "# Victron WiFi-brygga" > $RCS.new
	cat $RCS.new > $RCS && rm $RCS.new
fi
if [ -e /service/dbus-victron-wifi ]; then
	rm /service/dbus-victron-wifi
	svc -dx /run/service/dbus-victron-wifi /run/service/dbus-victron-wifi/log
fi
echo "dbus-victron-wifi removed. Delete the rest with: rm -r $DIR"
