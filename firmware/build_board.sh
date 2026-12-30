#!/bin/sh
# Baut die Firmware für ein Board in einem eigenen Build-Ordner.
#
#   ./build_board.sh lafvin           -> build/
#   ./build_board.sh ws154            -> build-ws154/
#   ./build_board.sh ws154 flash monitor -p /dev/ttyACM0
#
# Weitere Argumente gehen an idf.py. ESP-IDF-Umgebung vorher aktivieren.
set -eu
cd "$(dirname "$0")"
BOARD=${1:?Board fehlt: lafvin oder ws154}
shift
case "$BOARD" in
lafvin) exec idf.py "${@:-build}" ;;
ws154)
    exec idf.py -B build-ws154 -D SDKCONFIG=sdkconfig.ws154 \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.ws154" "${@:-build}" ;;
*) echo "Unbekanntes Board: $BOARD"; exit 1 ;;
esac
