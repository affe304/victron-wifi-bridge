#!/bin/sh
# Run by Venus OS after venus-data.tar.gz has been unpacked to /data
[ "$1" = "success" ] && sh /data/victron-wifi/install.sh
