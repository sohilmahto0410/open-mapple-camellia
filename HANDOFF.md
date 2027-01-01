# HANDOFF.md — Current State & Immediate Next Steps (`camellia` / MT6833)

Self-contained snapshot for resuming Open Mapple bring-up on Xiaomi Redmi Note 10T 5G (`M2103K19C`, MT6833, Mali-G57 MC2 `0x90930010`, 4 GiB RAM) with zero lost context.

> **Legal & privacy note:** Zero Apple proprietary code, firmware blobs, raw dumps, serial numbers, or credentials/PATs are included here.

---

## 1. Exact Live State (Right Now)

- **Phone:** Running **`b26`** (`edee309`) with `mt6833_shim_b26_direct_4g.fd` (GCE halt + `larb0`/`larb1` M4U bypass + `OVL0_2L L0_ADDR=0x9C000000`).
  - `disp scanout off` was applied live because `mp_fb_scanout=1` glitched (`display pages: contiguous 0, sparse 4`!).
  - **`double buffer (K0d)` is ON** (`1,691` frame-end switches, `0` missed, `0` unsure, `copies avg 1.6 ms`, `SwapEnd -> GPU done` `9.7 ms`).
  - **Clocks verified live:** `A76 BL=2203 MHz @ 775 mV`, `GPU MFG=939 MHz @ 700 mV` (`0` faults), `CCI=2100 MHz`, `A55 LL=1280 MHz` (being boosted in `b27`!).
  - **Touch (`NT36672C`):** ~100+ Hz bit-exact multi-touch (`mp_touch_nopage=1 mp_touch_pollms=4 mp_touch_hwspi=0 mp_touch_rise=0`).
  - **Hardware refresh caught:** `double buffer` measured real panel `frame = 19,670 us` (**`50.8 Hz`**) because Android's adaptive refresh idled the panel down to `50 Hz` before jumping! Fix: lock `peak_refresh_rate=90.0` + `min_refresh_rate=90.0` in Android before `insmod`.
- **Apps staged on phone (`iOSRoot` `sdc61`):**
  - `/private/var/mobile/Documents/SystemCheck-1.11.ipa` (`7,336,190` B, `fnv1a 0xb630636d`, `ok`).
  - `/Applications/SystemCheck.app/` — **21/21 files** pushed and FNV-1a verified (executables `0755`, including `Flutter.framework/Flutter` `9,408,016` B `fnv1a 0x5d9336ca`, `ok`). Ready for SpringBoard/LaunchServices scan on next boot.
  - Note: `App.framework/App` has no `LC_CODE_SIGNATURE`; check launch behavior after reboot.
- **OneiOS `iKernel` evaluation:** Decided **NO** for `camellia` — `4 GiB` RAM + `4.14` Linux kernel + Mali-G57 make native Open Mapple XNU 11215 far better suited than running Android + iOS guest simultaneously.

---

## 2. In-Flight CI Build (`b27`)

- **Commit:** `9e803d4` on `main`
- **GitHub Actions run:** `53107931201` (`build-xnu-camellia.yml`, `workflow_dispatch`)
- **Change:** Safe **A55 little-core boost `1280 -> 2000 MHz @ 825 mV`** (+56% on 6 of 8 cores):
  - `MT6359Keys.cpp`: allowlisted `VPROC2_ELR0` (`0x17b2 <= 0x44` / `825 mV`) and `VSRAM_PROC2_ELR` (`0x1b46 <= 0x34` / `825 mV`).
  - `build-xnu-camellia.yml`: checks `VSRAM_PROC2_VOSEL1` (`0x1eb0` high byte `>= 0x34`), steps `VPROC2_ELR0` (`0x34 -> 0x3c -> 0x44`), verifies `VPROC2_DA_VOSEL` (`0x17a6 >= 0x44`), then steps `ARMPLL_LL` (`0x20c`): `1500 -> 1700 -> 1812 -> 1000 (pd=2) -> 2000 (pd=1, 0x80133b14)`.
  - Boot-arg opt-out: `mp_ll_boost=0` (default `1`).

---

## 3. Exact Next Steps (In Order)

### Step A — Finish & boot `b27` (when run `53107931201` succeeds)
1. Download artifact `camellia-xnu-mt6833` to `artifacts/xnu-mt6833-b27/`.
2. Repack `artifacts/xnu-camellia-b27-90hz-flip-ufs-rw.bin` using `artifacts/camellia-b13-22d.adt` and cmdline:
   - Keep `mp_panel_hz=90 mp_fb_duty=100`
   - Set **`mp_fb_scanout=0 mp_fb_flip=1`** (clean zero-glitch double-buffer; do **NOT** use `mp_fb_scanout=1` while pool pages are sparse!)
   - Keep `mp_conlog=0 mp_touch=2 mp_touch_hwspi=0 mp_touch_rise=0 mp_touch_nopage=1 mp_touch_pollms=4 mp_touch_log=0 mp_ufsrw=1 mp_rootrw=1 mp_gpu=2 mp_gpu_lkrails=1 mp_keys=1 mp_dataprotect=1 mp_sbx_sentinel=1 mp_usblink=3 rd=ufsroot0 mp_ufsroot=xnusys`
3. Build `artifacts/mt6833_shim_b27_direct_4g.fd` from `probe/shim_build/mt6833_shim_b26_direct_4g.c` with updated 10 FNV-64 hashes (64-bit LE words!). Verify all 10 hashes inside FD.
4. Reboot phone to Android, push payload + FD + `artifacts/uefi_jump_nopaint.ko`, verify `sha256sum`.
5. **Pre-jump Android checklist (add 90 Hz lock!):**
   ```bash
   svc power stayon usb
   settings put system screen_brightness_mode 0
   settings put system screen_off_timeout 600000
   settings put system screen_brightness 255
   settings put system peak_refresh_rate 90.0
   settings put system min_refresh_rate 90.0
   input keyevent 224
   wm dismiss-keyguard || true
   echo 2047 > /sys/class/leds/lcd-backlight/brightness
   sync && echo 3 > /proc/sys/vm/drop_caches && sleep 2
   echo always_on > /sys/devices/platform/13000000.mali/power_policy
   echo performance > /sys/devices/system/cpu/cpufreq/policy0/scaling_governor
   echo 0 > /sys/devices/platform/bootdevice/clkgate_enable
   echo 0 > /sys/devices/platform/bootdevice/rpm_lvl
   echo on > /sys/devices/platform/bootdevice/power/control
   dd if=/dev/block/sdc of=/dev/null bs=1M count=4 2>/dev/null || true
   dd if=/dev/block/by-name/xnusys of=/dev/null bs=1M count=4 2>/dev/null || true
   # offline CPUs 1..7, assert online == "0"
   echo 2047 > /sys/class/leds/lcd-backlight/brightness
   insmod /data/local/tmp/uefi_jump_nopaint.ko \
     fd_path=/data/local/tmp/mt6833_shim.fd \
     payload_path=/data/local/tmp/xnu-camellia.bin \
     fb_pitch=4352 contig_fb=1 jump=1 hb=1
   ```
6. Verify over `mapple-link.py` (NEVER run `procs`!):
   - `disp`: `double buffer (K0d) on`, **`frame ~11111 us` (`90 Hz` hardware!)**, `scanout off`, `copies avg ~1.6 ms`, `0` missed.
   - `disp regs`: `OVL0 src_con 0x0`, `OVL0_2L L0 addr 0x9c000000` (or buffer 1), `larb0/larb1` bit 0 cleared.
   - `gpu clocks` / `gpu mfg` / `gpu status`: `LL=2000 MHz`, `BL=2203 MHz`, `GPU=939 MHz`, `0` faults.
   - Check `/Applications/SystemCheck.app/` on Home Screen / user test!

### Step B — `b28`: `MT6631` Wi-Fi bring-up (all device data already gathered!)
- **Firmware already pulled** to local gitignored `fw-connsys/` (8 files):
  - `soc2_2_ram_mcu_1_1_hdr.bin` (`182K`), `soc2_2_ram_wifi_1_1_hdr.bin` (`236K`), `soc2_2_ram_bt_1_1_hdr.bin` (`672K`)
  - `WIFI_RAM_CODE_soc2_2_1_1.bin` (`722K`), `WMT_SOC.cfg`, `BT_FW.cfg`, `wifi.cfg`, `WIFI` (NVRAM `2050 B`)
- **Verified live Android facts (`dmesg`):**
  - A-die chip ID: **`0x6631`** (exact same `MT6631` as `spaced`!)
  - `CONN_VERSION_VALUE`: **`0x100a0000`** (MT6781 is `0x100b0000`!)
  - `HW_VER = 0x8a00`, `FW_VER = 0x8a00`, `CFG_ID = 0x1`
  - `consys-reserve-memory`: **`0xbf000000`**, size **`0x500000`** (`5 MiB`), `CONSYS_EMI_MAPPING = 0xbf00` (`0x10001380`), `PERISYS_MAPPING = 0x1000`, `MD_MAPPING = 0x8600`
  - Notice filename flavor is **`_1_1`**, NOT `spaced`'s `_2_1`!
- **Verified mainline Linux `MT6359P` `VCN*` addresses:**
  - `VCN33_1_CON0 = 0x1be2`, `VCN33_1_ANA_CON0 = 0x1f98` (`vcn33_1_bt` enabled `3.3 V`, `vcn33_1_wifi` disabled `3.3 V`)
  - `VCN13_CON0 = 0x1c1c`, `VCN13_ANA_CON0 = 0x202e` (`1.3 V`, disabled)
  - `VCN18_CON0 = 0x1c2e`, `VCN18_ANA_CON0 = 0x2010` (`1.8 V`, enabled)
- **Driver files already in `ref/xnu_kernel_mediatek-common/`:**
  - `bsd/dev/mt6631_wifi.c`, `bsd/dev/mt6631_wlan.c`, `bsd/dev/mt6631_wpa.c`
  - `iokit/Kernel/arm/MT6631WiFi.cpp`, `iokit/Kernel/arm/MT6631WLAN.cpp`
  - Hooked from `bsd/dev/usb_link.c` (`#if defined(ARM64_BOARD_CONFIG_MT6781)`)

### Step C — Later roadmap (agreed priority)
1. `MT6631` Bluetooth (`bsd/dev/mtk_bt.c` + `MappleBluetooth.cpp` on `btif@1100C000`)
2. Audio (`mtk_audio.c` + `MT6359P` + `AW87559`)
3. Cellular / VoLTE (long-term; also missing on `spaced`)
4. Dual-boot menu last (`-DSPLIT_MENU=1`)

---

## 4. Critical Gotchas (Do NOT Repeat)

- **Never run `mapple-link.py cmd "procs"`** — panics kernel (`_mapple_task_kthreads + 0x1cc`, `far=0x8`).
- **Never run `sgdisk`** on MediaTek's 4K GPT or touch Android partitions.
- **Never commit/write/echo any GitHub PAT** (and remind user to revoke temporary PATs).
- **Never skip GCE halt (`0x10228000`)** in `mt6833_shim` — otherwise Android's last frame overwrites `OVL0_2L` back to stale AFBC buffers.
- **Never leave `mp_fb_scanout=1`** while `display pages` allocates sparse pages — causes heavy screen glitching and USB bulk drops. Keep `mp_fb_scanout=0 mp_fb_flip=1`.
- **`camellia_ramboot/mt6833_shim.c`** has an older unrelated local edit; leave untouched unless intentionally syncing.
- **`build-xnu-camellia.yml` is `workflow_dispatch` only** — pushing to `main` alone only runs `check-port.yml`.

---

## 5. Key Local Artifacts (Not in Git)

- `artifacts/xnu-camellia-b26-90hz-ufs-rw.bin` / `artifacts/xnu-camellia-b26-scanout.bin`
- `artifacts/mt6833_shim_b26_gcefix_4g.fd` / `artifacts/mt6833_shim_b26_direct_4g.fd`
- `artifacts/camellia-b13-22d.adt`, `artifacts/uefi_jump_nopaint.ko`
- `probe/shim_build/mt6833_shim_b26_direct_4g.c` (latest working shim source with GCE halt + M4U bypass + `0x9C000000` direct PA)
- `fw-connsys/` (8 gitignored `MT6631` firmware/config/NVRAM files pulled from this device)
- `tools/camellia-link.py`, `tools/platform-tools/adb`
