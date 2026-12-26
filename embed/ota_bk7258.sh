#!/bin/sh
set -eu
exec python3 -u "$(dirname -- "$0")/atomcam_usb.py" "$@"
