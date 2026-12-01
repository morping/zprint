# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.28.0)
# USB-A host wiring, shared with the server
set(DTC_OVERLAY_FILE
  ${CMAKE_CURRENT_LIST_DIR}/../server/boards/arduino_giga_r1_stm32h747xx_m7.overlay)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(usb_host_test)

zephyr_include_directories(${ZEPHYR_BASE}/subsys/usb/host)
target_sources(app PRIVATE src/main.c src/urf_gen.c)
