# Open Mapple — Xiaomi Redmi Note 10T 5G (`camellia` / MT6833) Bring-up

Experimental port workspace for the **Redmi Note 10T 5G / Note 10 5G** (`M2103K19C`, MediaTek MT6833 / Dimensity 700).

**Strict privacy guarantee:** No Apple binaries, vendor firmware, serial numbers, GUIDs, or raw phone dumps are included.

## Contents
- `xnu_device_xiaomi_camellia/` — Open Mapple device config scaffold & `tools/adt.py`
- `xnu_kernel_mediatek_mt6833/` — MT6833 SoC kernel layer scaffold (derived from `mt6781`)
- `camellia_ramboot/` — verified live memory holes (`camellia_holes.h`) & RAM-only hot-jump guide
- `.github/workflows/build-uefi-hotjump.yml` — builds `SILICIUM_UEFI-hotjump.fd` on Ubuntu 24.04 (`clang/lld 18`)
- `.github/workflows/check-port.yml` — checks `adt.py`, headers, and memory ranges on every push

## Current status
- Confirmed live `M2103K19C` hardware facts (4 GiB RAM, 21 holes / 3718 MiB free, `vtimer_intid=27`, FB `0x7BA10000` stride `4352`, `MT6631` Wi-Fi/BT, Mali-G57 MC2, UFS LUN 2, `MT6359P`/`MT6360`, `NVT-ts-spi` touch).
- Confirmed `fastboot boot` fails on Xiaomi `camellia` `lk_a` (also confirmed by `stanveyjiang/uefi-camellia`); strict RAM-only path uses `uefi_jump.ko` loaded from `tmpfs` (`0xA0000000`, stack `0xA0200000`).
- **Next milestone:** Build `SILICIUM_UEFI-hotjump.fd` via GitHub Actions, then build a matching RAM-only hot-jump `.ko` for `4.14.357-openela-rc1-flyme`.
