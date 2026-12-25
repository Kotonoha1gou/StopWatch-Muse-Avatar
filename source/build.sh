#!/bin/bash
# Run in a fresh, activated ESP-IDF 6.0.3 environment. Build only.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
cd "$1"
sdk="$PWD"
test -f "$sdk/main/identity.c"
python3 "$here/install_source.py" "$sdk"
idf.py -B build-koto -DPROJECT_VER="1.0.0+gc1e974ef.robot10" -DIDF_TARGET=esp32s3 -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-m5stack-stopwatch;devices/sdkconfig.muse-cjk;devices/sdkconfig.stopwatch-chibi" build
