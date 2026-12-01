#!/bin/sh
# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0
#
# Build the server and flash it. "flash.sh debug" adds server/debug.conf.
# RUNNER selects the west flash runner, default jlink.
set -eu

: "${ZEPHYR_BASE:?set it to the zephyr folder of your west workspace}"
app=$(cd "$(dirname "$0")/.." && pwd)
conf=$app/server/prj.conf

[ -f "$app/server/private.conf" ] || {
	echo "Copy server/private.conf.example to server/private.conf first" >&2
	exit 1
}

case "${1:-}" in
"") ;;
debug) conf="$conf;$app/server/debug.conf" ;;
*) echo "usage: $0 [debug]" >&2; exit 1 ;;
esac

cd "$ZEPHYR_BASE"
west build -p -b arduino_giga_r1/stm32h747xx/m7 -d "$app/build" "$app/server" -- \
	-DCONF_FILE="$conf"
west flash -d "$app/build" -r "${RUNNER:-jlink}"
