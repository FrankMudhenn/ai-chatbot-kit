#!/bin/sh
# Legt die gebaute Firmware auf den Server. Geräte, die sich mit einer anderen Version
# melden, laden sie beim nächsten Verbinden im Ruhezustand.
#
#   ./deploy_ota.sh <ssh-ziel> [serververzeichnis]
#   z. B. ./deploy_ota.sh root@assistent.local /opt/sprachassistent/server
#
# Vorher: idf.py build, und alles eingecheckt (sonst endet die Version auf -dirty).
set -eu
TARGET=${1:?ssh-Ziel fehlt}
DIR=${2:-/opt/sprachassistent/server}
BIN="$(dirname "$0")/build/sprachassistent.bin"
test -f "$BIN" || { echo "$BIN fehlt, erst idf.py build"; exit 1; }
ssh "$TARGET" "mkdir -p '$DIR/firmware'"
scp -q "$BIN" "$TARGET:$DIR/firmware/sprachassistent.bin.neu"
# erst vollständig hochladen, dann umbenennen: der Server liefert nie ein halbes Image aus
ssh "$TARGET" "mv '$DIR/firmware/sprachassistent.bin.neu' '$DIR/firmware/sprachassistent.bin' && \
  chown -R \$(stat -c %U '$DIR') '$DIR/firmware'"
echo "Firmware liegt auf dem Server. Geräte holen sie beim nächsten Verbinden."
