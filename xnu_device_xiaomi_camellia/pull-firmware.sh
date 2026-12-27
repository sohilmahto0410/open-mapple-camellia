#!/bin/bash
# Pull MT6631 Wi-Fi/BT firmware off your OWN camellia phone over adb (never commit firmware!).
set -euo pipefail
OUT="${1:-./fw-camellia}"
mkdir -p "$OUT"
FILES=(
  WIFI_RAM_CODE_soc2_2_1_1.bin
  WMT_SOC.cfg
  BT_FW.cfg
  mt6631_fm_v1_patch.bin
  soc2_2_ram_bt_1_1_hdr.bin
  soc2_2_ram_mcu_1_1_hdr.bin
  soc2_2_ram_wifi_1_1_hdr.bin
  txpowerctrl.cfg
  wifi.cfg
)
for f in "${FILES[@]}"; do
  echo "Pulling $f..."
  adb exec-out "su -c 'cat /vendor/firmware/$f'" > "$OUT/$f"
done
ls -lh "$OUT"
