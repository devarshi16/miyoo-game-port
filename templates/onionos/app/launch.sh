#!/bin/sh
# Entry script for an app in /mnt/SDCARD/App/<Name>/ (Onion's Apps menu, no Ports launcher around it).
# Whatever Ports would do for you (clock, audio service, data check) is this script's job.
APP_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"
cd "$APP_DIR" || exit 1
export HOME="$APP_DIR"
export LD_LIBRARY_PATH="$APP_DIR/lib:/config/lib:/customer/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
# Optional and measured first: "$SYSTEM_DIR/bin/cpuclock" <MHz>. Record and restore governor and limits in a trap.
./game_executable > "$APP_DIR/game.log" 2>&1
