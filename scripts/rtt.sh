#!/bin/sh
# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0
#
# Show the RTT log of the flashed build. Flash with "flash.sh debug" first.
set -eu

app=$(cd "$(dirname "$0")/.." && pwd)
build=$app/build
elf=$build/zephyr/zephyr.elf

[ -f "$elf" ] || { echo "No build, run flash.sh debug first" >&2; exit 1; }

nm=$(sed -n 's/^CMAKE_NM:FILEPATH=//p' "$build/CMakeCache.txt")
addr=$("$nm" "$elf" | awk '$3 == "_SEGGER_RTT" { print $1 }')
log=$build/rtt.log
: > "$log"

JLinkRTTLogger -Device STM32H747XI_M7 -If SWD -Speed 4000 -RTTAddress "0x$addr" \
	-RTTChannel 0 "$log" > "$build/rtt_logger.log" 2>&1 < /dev/null &
logger=$!
trap 'kill $logger 2>/dev/null || true' EXIT
trap exit INT TERM

echo "RTT at 0x$addr, logger messages in $build/rtt_logger.log"
tail -f "$log"
