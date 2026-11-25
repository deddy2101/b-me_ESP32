cmake_minimum_required(VERSION 3.16)
# PlatformIO passa già src/ in EXTRA_COMPONENT_DIRS: se servono altri componenti usare
# list(APPEND EXTRA_COMPONENT_DIRS ...), mai set(...).
# Versione fissa: niente "git describe" (fallisce su un repo senza commit)
set(PROJECT_VER "0.2.0")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(bme-esp32)
