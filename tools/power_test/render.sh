#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
sh sim/build.sh
case "$(uname -s)" in
  Darwin) strip="-Wl,-dead_strip" ;;
  *) strip="-Wl,--gc-sections" ;;
esac
c++ -std=c++17 -O1 -DOTP_SIM=1 -I sim/shim -I sim/host -I src \
  -I "${OTP_VENDOR:-vendor}/T5S3-4.7-e-paper-PRO/lib/epdiy/src" -I tools/preview/shim \
  tools/power_test/test_render.cpp sim/build/obj/src_epd_compat.o \
  sim/build/obj/src_ui_render.o $strip -o sim/build/test-render
sim/build/test-render
