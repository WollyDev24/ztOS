#!/bin/sh
# Save what the Galaxy S8+'s display shows right now as a PNG.
#
#   scripts/s8p-grab.sh <output.png> [phone address, default root@172.16.42.1]
#
# ffmpeg's kmsgrab reads the frame the display engine is scanning out (DRM
# card1, exynosdrm), so it shows exactly what is on the glass. Runs as root on
# the phone (kmsgrab needs CAP_SYS_ADMIN); needs ssh to it (USB, see the
# device README).
set -eu
OUT=${1:?output.png}
PHONE=${2:-root@172.16.42.1}
ssh "$PHONE" 'ffmpeg -hide_banner -loglevel error -y -device /dev/dri/card1 -f kmsgrab -i - \
	-frames:v 1 -vf "hwdownload,format=bgr0" -f image2 -c:v png -' > "$OUT"
echo "$OUT"
