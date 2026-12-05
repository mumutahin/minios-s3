cmake_minimum_required(VERSION 3.22)

# Firmware version shown by `info`, `uname` and stored in the app descriptor.
set(PROJECT_VER "1.0.0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(s3os)
