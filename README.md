# Open Mapple — Xiaomi Redmi Note 10T 5G (`camellia` / MT6833) Bring-up

Experimental port of Open Mapple (XNU 11215) for the **Redmi Note 10T 5G / Note 10 5G** (`M2103K19C`, MediaTek MT6833 / Dimensity 700, 4 GiB RAM).

**Strict legal & privacy guarantee:** No Apple binaries, IPSWs, proprietary code, private frameworks, vendor firmware blobs, serial numbers, GUIDs, tokens, or raw phone dumps are included. Users must supply their own firmware extracted from their own device.

## Quick Links
- **[`CLAUDE.md`](CLAUDE.md)** — AI-assistant & contributor guide to replicate this port cleanly (hardware map, safety rules, build/repack/jump workflow, solved debugging playbook)
- **[`PROGRESS.md`](PROGRESS.md)** — Full milestone log from `b16` through `b25` + GCE-halt fix

## Live Screenshot (`b25`, `M2103K19C`)
<img src="docs/camellia-ios-b25.png" alt="Open Mapple iOS 18.7.10 About screen on Redmi Note 10T 5G (M2103K19C)" width="280">

## Current Status (`b25` + GCE-halt shim)
- **Boot & Storage:** Boots Open Mapple XNU 11215 read-write from internal UFS 2.2 (`xnusys` `p61`, `/dev/block/sdc61`) via RAM-only Linux hot-jump (`uefi_jump_nopaint.ko`). Rebooting always returns to untouched Android.
- **CPU:** 8 cores online (`6× A55 + 2× A76`); A76 boosted to **`2203 MHz @ 775 mV`** (`fast_cpus=0xc0`).
- **GPU:** Mali-G57 MC2 (`0x90930010`) boosted to **`939 MHz @ 700 mV`** (`vproc1=0x30`, **`117 µs` avg job**, `0` faults/timeouts/resets).
- **Display:** `1080×2400` linear stride `4352` B (`0x1100`), locked at `IOVA 0x80000000` by halting MediaTek GCE (`cmdq`) `0x10228000` and clearing stale `OVL0` layers in the shim; brightness locked at `2047`.
- **Touch:** `NT36672C` working at ~100+ Hz with bit-exact checksums, multi-touch (`f0–f3`), and `0` stale lifts (`mp_touch_nopage=1`, `mp_touch_pollms=4`).
- **Next:** Validate `b25` interactively, enable `OVL0_2L` double-buffer/zero-copy scanout, then port **`MT6631` Wi-Fi**, **`MT6631` Bluetooth**, and **audio** (reusing Open Mapple's `mediatek-common` drivers, same combo chip as `spaced`). Dual-boot menu is deferred until core hardware works.

## Contents
- `xnu_device_xiaomi_camellia/` — Open Mapple device config & `tools/adt.py`
- `xnu_kernel_mediatek_mt6833/` — MT6833 SoC kernel layer (derived from `mt6781`)
- `camellia_ramboot/` — verified live memory holes (`camellia_holes.h`) & RAM-only hot-jump shim
- `.github/workflows/build-xnu-camellia.yml` — `workflow_dispatch` CI workflow building XNU 11215 + `MAPPLEPL` v2 payload
- `.github/workflows/check-port.yml` — validates `adt.py`, headers, and memory ranges on push

## Disclaimer
This project is independent hardware bring-up documentation and open-source SoC glue. It is not affiliated with or endorsed by Apple Inc., Xiaomi, or MediaTek.
