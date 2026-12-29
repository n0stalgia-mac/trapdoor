#!/bin/bash
# Prepare a writable copy of a Snow System 7 master disk image that launches a
# MacBinary application at boot, with no Finder clicks.
# The app is placed in "<System Folder>:Startup Items:" with hfsutils.
# The master image is only read.
#
# Usage: snow-startup-image.sh MASTER_IMG APP_MACBINARY OUT_IMG [APP_NAME] [SYSTEM_FOLDER]
#   SYSTEM_FOLDER defaults to "System 7.5.5 (min)".
# hfsutils paths that start with ":" are relative to the current HFS directory,
# so this script does "hcd :" before absolute paths, and copies from inside
# Startup Items so the file keeps its name.
# Requires hfsutils (hmount, hcd, hls, hmkdir, hdel, hcopy, humount) on PATH.
set -euo pipefail
if [ $# -lt 3 ]; then
  sed -n '2,12p' "$0"
  exit 2
fi
MASTER=$1
APP=$2
OUT=$3
NAME=${4:-}
SF=${5:-System 7.5.5 (min)}
if [ -z "$NAME" ]; then
  NAME=$(python3 -c 'import sys; d=open(sys.argv[1],"rb").read(); print(d[2:2+d[1]].decode("mac_roman"))' "$APP")
fi
rm -f "$OUT"
cp "$MASTER" "$OUT"
chmod u+w "$OUT"
humount >/dev/null 2>&1 || true
hmount "$OUT" 1 >/dev/null
hcd :
if ! hls ":$SF:" | grep -qx "Startup Items"; then
  hmkdir ":$SF:Startup Items"
fi
hcd ":$SF:Startup Items"
hdel ":$NAME" >/dev/null 2>&1 || true
hcopy -m "$APP" ":$NAME"
hls -la
hcd :
humount
echo "prepared $OUT: $NAME in $SF:Startup Items"
