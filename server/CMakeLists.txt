# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.28.0)

if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/private.conf)
  set(EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/private.conf)
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(print_server)

zephyr_include_directories(${ZEPHYR_BASE}/subsys/usb/host)
target_sources(app PRIVATE src/main.c src/printer.c src/airprint.c src/ipp.c src/job.c src/usb_bulk.c src/scanner.c src/scan_image.c src/jpeg_merge.c src/escl.c)
