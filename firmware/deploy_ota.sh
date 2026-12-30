#!/bin/sh
# Legt die gebaute Firmware auf den Server. Geräte, die sich mit einer anderen Version
# melden, laden sie beim nächsten Verbinden im Ruhezustand.
#
#   ./deploy_ota.sh <ssh-ziel> [board] [serververzeichnis]
#   z. B. ./deploy_ota.sh root@assistent.local ws154 /opt/sprachassistent/server
#
# Board: lafvin (Standard) oder ws154. Vorher: ./build_board.sh <board>, und alles
# eingecheckt (sonst endet die Version auf -dirty).
set -eu
TARGET=${1:?ssh-Ziel fehlt}
BOARD=${2:-lafvin}
DIR=${3:-/opt/sprachassistent/server}
case "$BOARD" in
lafvin) BUILD=build ;;
ws154) BUILD=build-ws154 ;;
*) echo "Unbekanntes Board: $BOARD"; exit 1 ;;
esac
BIN="$(dirname "$0")/$BUILD/sprachassistent.bin"
test -f "$BIN" || { echo "$BIN fehlt, erst ./build_board.sh $BOARD"; exit 1; }
ssh "$TARGET" "mkdir -p '$DIR/firmware'"
scp -q "$BIN" "$TARGET:$DIR/firmware/$BOARD.bin.neu"
# erst vollständig hochladen, dann umbenennen: der Server liefert nie ein halbes Image aus
ssh "$TARGET" "mv '$DIR/firmware/$BOARD.bin.neu' '$DIR/firmware/$BOARD.bin' && \
  chown -R \$(stat -c %U '$DIR') '$DIR/firmware'"
echo "Firmware liegt auf dem Server. Geräte holen sie beim nächsten Verbinden."
