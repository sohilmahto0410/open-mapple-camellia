# CLAUDE.md — Open Mapple on Xiaomi Redmi Note 10T 5G (`camellia` / MT6833)

Guidance for AI coding assistants (Claude Code, Cursor, Antigravity, etc.) and contributors replicating or extending this Open Mapple bring-up on MediaTek **MT6833** (`camellia` / `M2103K19C`, Dimensity 700, 4 GiB RAM).

> **Legal & privacy rules (strictly enforced):**
> - Never commit, paste, or distribute Apple proprietary binaries, IPSWs, extracted rootfs files, private frameworks, plists, dylibs, vendor firmware blobs (`WIFI_RAM_CODE_*`, `nt36672c_*.bin`, etc.), raw phone dumps (`live.dtb`, `iomem.txt`), device serial numbers, or credentials/GitHub PATs.
> - Users must source their own device firmware from their own Android device and follow Open Mapple's documented build process for their own system image.
> - This repository only contains open-source bring-up configuration, MT6833 SoC glue/drivers, CI build workflows, and documentation.

---

## 1. Repository Layout

| Path | Purpose |
|---|---|
| `xnu_device_xiaomi_camellia/` | Device config (`device.conf`) and ADT generator (`tools/adt.py`) |
| `xnu_kernel_mediatek_mt6833/` | MT6833 SoC layer merged on top of Open Mapple's `xnu_kernel_mediatek-common` |
| `camellia_ramboot/` | Verified live memory holes (`camellia_holes.h`) and bare-metal hot-jump shim (`mt6833_shim.c`) |
| `.github/workflows/build-xnu-camellia.yml` | **`workflow_dispatch`** CI workflow that merges upstream Open Mapple XNU 11215 + `mediatek-common` + MT6833 layer, builds the kernel, generates ADT, and packs `MAPPLEPL` v2 payload |
| `.github/workflows/check-port.yml` | Validation workflow run on push (does **not** run the full XNU build) |
| `PROGRESS.md` | Milestone log from initial boot through `b25` |

Upstream open-source references used alongside this repo (checked out in CI):
- Open Mapple `xnu_kernel_mediatek-common` (shared MediaTek drivers including `MT6631` Wi-Fi/BT, `mtk_audio.c`, `MappleFramebuffer.cpp`, Panfrost/Mali glue)
- Open Mapple `xnu_device_realme_spaced` (MT6781 reference device — same `MT6631` combo chip, different SoC/PMIC/touch/amp)
- Open Mapple `mapple_build` (host tools including `mapple-link.py`, root manifests, installer)
- `stanveyjiang/uefi-camellia` (`uefi_jump` Linux hot-jump module approach; `fastboot boot` is broken in Xiaomi `camellia` `lk_a`)

---

## 2. Verified Hardware Facts (`M2103K19C` / MT6833)

| Subsystem | Value / Address |
|---|---|
| SoC / CPUs | MT6833: 6× Cortex-A55 (`0xd05`) + 2× Cortex-A76 (`0xd0b`, `fast_cpus=0xc0`) |
| RAM | 4 GiB LPDDR4X at `0x40000000` (payload window `0x98000000`, FD at `0xA0000000`, FB at `0x9C000000`) |
| Virtual Timer IRQ | **`27`** (PPI 11 + 16; differs from MT6781's `19`) |
| GICv3 | Needs `GICR_WAKER` wake + pending SGI/PPI clear on hot-jump |
| Display / OVL | `nt36672c` 1080×2400, stride **`4352` B (`0x1100`)** BGRX; `OVL0` `0x14005000`, `OVL0_2L` `0x14006000`, `M4U` `0x14016000`, `LARB0/1` `0x14003000/0x14004000` |
| Display DMA Engine | **GCE (`cmdq`) `0x10228000`** (`mediatek,mt6833-gce`, thread base `0x100`, stride `0x80`, enable `+0x04`, suspend `+0x08`) |
| Backlight | KTD3137 (`/sys/class/leds/lcd-backlight/max_brightness` = **`2047`**) |
| Touch | `NT36672C` (`NVT-ts-spi`) on `spi4@11018000`, EINT `14` (GPIO 14, Mode 0, dummy=1) |
| GPU | Mali-G57 MC2 (`0x13000000`, ID `0x90930010`, `mfgcfg@13FBF000`) |
| PMIC | `pwrap@10026000` + **`MT6359P`** + `MT6360` sub-PMIC on `i2c5@11E01000` |
| Storage | UFS 2.2 LUN 2 (`ufshci@11270000`, PHY `0x11FA0000`, partition `xnusys` `p61` `/dev/block/sdc61`) |
| Wi-Fi / BT | **`MT6631`** (`consys@18002000`, `wifi@18000000`, `btif@1100C000`, reserved holes `5 MiB` + `6 MiB`) |
| `ramoops` | `0x48090000` (console zone `0x4811F000`) |

### Verified MT6359P Rail Registers (from live DTB + `mt6359p/registers.h`)
- `BUCK_VGPU11` (big A76): `CON0=0x1588`, `DA_VOSEL=0x15a6`, `DA_EN=0x15a8`, `ELR0=0x15b4` (`400 + 6.25*sel` mV)
- `BUCK_VPROC1` (GPU): `CON0=0x1708`, `DA_VOSEL=0x1726`, `DA_EN=0x1728`, `ELR0=0x172e` (`400 + 6.25*sel` mV)
- `BUCK_VPROC2` (little A55): `CON0=0x1788`, `ELR0=0x17b2` (`400 + 6.25*sel` mV)
- `LDO_VSRAM_OTHERS`: `ELR=0x1b48`, `CON0=0x1f08`, `MON=0x1f0c`, `VOSEL1=0x1f10` (`500 + 6.25*sel` mV, high byte)
- `LDO_VSRAM_MD`: `ELR=0x1b4a`, `CON0=0x1f2e`, `MON=0x1f32`, `VOSEL1=0x1f36` (`500 + 6.25*sel` mV, high byte)

### Verified Live Android GPU OPPs (`gpufreq_opp_dump`)
- `[33]` `390 MHz`: `vgpu=575 mV (0x1c)`, `vsram=750 mV (0x28)`, `posdiv=4`
- `[12]` `801 MHz`: `vgpu=637.5 mV (0x26)`, `vsram=750 mV (0x28)`, `posdiv=4` (`0x821ecec5`)
- `[01]` `940 MHz`: `vgpu=700 mV (0x30)`, `vsram=750 mV (0x28)`, `posdiv=4` (`0x82242762`)
- `[00]` `955 MHz`: `vgpu=706.25 mV (0x31)`, `vsram=750 mV (0x28)`, `posdiv=2`

---

## 3. Hard Safety Rules (NEVER Violate)

1. **Never modify Android partitions** (`super`, `userdata`, `flashinfo`, `boot_a/b`, `vendor_boot_a/b`, `lk_a/b`). Never run `sgdisk` on MediaTek's 4K GPT.
2. **RAM-only kernel execution**: Always load the shim FD and payload via `uefi_jump_nopaint.ko` from `/data/local/tmp/`. Rebooting always returns cleanly to untouched Android.
3. **PMIC safety invariants**:
   - Keep `MT6359Keys::writePMICGpu()` strictly allowlisted and clamped:
     - `0x15b4` (`VGPU11_ELR0`) `<= 0x3c` (`775 mV`)
     - `0x1b48` (`VSRAM_OTH_ELR`) `<= 0x2c` (`775 mV`)
     - `0x172e` (`VPROC1_ELR0`) `<= 0x30` (`700 mV`)
   - Always verify SRAM rail readback (`VSRAM_OTH_VOSEL1` / `VSRAM_MD_VOSEL1`) before raising buck voltage.
   - Always verify buck `DA_VOSEL` readback before stepping PLL frequency.
   - Step PLL frequencies gradually (`500 -> 1000 -> 1650 -> 1900 -> 1101.5(pd=2) -> 2203(pd=1)` for `ARMPLL_BL0`; `600 -> 733 -> 801 -> 880 -> 940` for `MFGPLL`).
4. **Never run `mapple-link.py cmd "procs"`** — triggers a known null-deref kernel panic (`_mapple_task_kthreads + 0x1cc`, `far=0x8`).
5. **Never commit, log, write to disk, or echo any GitHub token/PAT.**

---

## 4. Build, Repack, and Hot-Jump Workflow

1. **Build kernel in CI:**
   - Pushing to `main` only triggers `check-port.yml`.
   - Manually trigger **`build-xnu-camellia.yml`** via `workflow_dispatch` (runs on macOS Intel runner with Xcode 16 + KDK 15.3).
   - Output artifact: `camellia-xnu-mt6833` containing `kernel.development.mt6833`, `camellia.adt`, and `xnu-camellia.bin` (`MAPPLEPL` v2).
2. **Repack payload with smooth boot-args (zero rebuild needed to tweak boot-args):**
   - Header `MAPPLEPL` v2 is `0x48` bytes (`<8sIIQQQQQQQ`), followed by a `1024`-byte null-padded cmdline, followed by `nsegs` (10) 32-byte segment entries (`<QQQQ`: `vmaddr, vmsize, file_off, file_size`).
   - Current smooth cmdline highlights:
     ```
     cpus=8 mp_conlog=0 mp_fb_noconsole=1 mp_fb_scanout=0 mp_ufsrw=1 mp_rootrw=1
     mp_gpu=2 mp_gpu_lkrails=1 mp_touch=2 mp_touch_hwspi=0 mp_touch_rise=0
     mp_touch_nopage=1 mp_touch_pollms=4 mp_touch_log=0 mp_keys=1
     mp_dataprotect=1 mp_sbx_sentinel=1 mp_usblink=3 rd=ufsroot0 mp_ufsroot=xnusys
     ```
3. **Rebuild the bare-metal shim FD with matching segment FNV-64 hashes:**
   - Compute FNV-1a 64-bit hash over **64-bit little-endian words** (`uint64_t`) for each of the 10 segments (`offset=0xcbf29ce484222325`, `prime=0x100000001b3`).
   - Update `want_fnv[10]` in `mt6833_shim.c`.
   - Compile & link:
     ```bash
     clang -target aarch64-none-elf -ffreestanding -fno-stack-protector \
       -fno-pic -fno-pie -O2 -mgeneral-regs-only -mstrict-align \
       -c mt6833_shim.c -o shim.o
     python3 link_arm64.py shim.bin start.o shim.o
     ```
   - Overwrite the first `32768` bytes of the FD image with `shim.bin` padded to `32768` bytes. Verify all 10 hashes are present in the FD.
4. **Pre-jump Android checklist (do NOT skip — prevents blank/glitchy screen):**
   - Push payload, FD, and `uefi_jump_nopaint.ko` to `/data/local/tmp/` and verify `sha256sum`.
   - Lock Android display state so KTD3137 isn't fading mid-jump:
     ```bash
     svc power stayon usb
     settings put system screen_brightness_mode 0
     settings put system screen_off_timeout 600000
     settings put system screen_brightness 255
     input keyevent 224
     wm dismiss-keyguard || true
     echo 2047 > /sys/class/leds/lcd-backlight/brightness
     sync && echo 3 > /proc/sys/vm/drop_caches && sleep 2
     ```
   - Keep Mali/UFS/CPU0 awake: `always_on` Mali power policy, `performance` governor on `policy0`, `clkgate_enable=0`, `rpm_lvl=0`, `power/control=on`, warm-read `sdc` and `xnusys`.
   - Offline CPUs `1..7` and assert `/sys/devices/system/cpu/online` is `"0"`.
   - Write `2047 > /sys/class/leds/lcd-backlight/brightness` immediately before `insmod` (no sleep).
   - Jump:
     ```bash
     insmod /data/local/tmp/uefi_jump_nopaint.ko \
       fd_path=/data/local/tmp/mt6833_shim.fd \
       payload_path=/data/local/tmp/xnu-camellia.bin \
       fb_pitch=4352 contig_fb=1 jump=1 hb=1
     ```
   - Expect `Mapple link` (`1209:0002`) on USB within ~35–40 s.
5. **Verify on USB (`mapple-link.py`):**
   - `disp regs` — confirm `OVL0 src_con 0x0`, `OVL0_2L roi 0x09600438`, `pitch 0x1100/0x0`, `addr 0x80000000`.
   - `gpu mfg` & `gpu clocks` — confirm `vproc1=0x30`, `vgpu11=0x3c`, `mfgpll=939 MHz`, `armpll_bb con0=0x00152ec5`.
   - `gpu status` — confirm `0` faults, `0` timeouts, `0` resets.
   - **Do NOT run `procs`.**

---

## 5. Key Debugging Lessons (Root Causes Already Solved)

| Symptom | Root Cause | Exact Fix |
|---|---|---|
| Blank or glitchy screen after jump even though `console-ramoops-2` printed `ovl2l_adr=0x80000000` | Android's **GCE (`cmdq`) DMA engine at `0x10228000`** kept running after Linux CPUs stopped and overwrote `OVL0`/`OVL0_2L` back to stale AFBC buffers (`0xf996d000`, `pitch=0x8800`, `AFBC=1`). Also shim checked `adr == 0x9C000000` instead of IOVA `0x80000000`. | Halt active GCE threads `0..15` (`+0x08=1` suspend, `+0x04=0` disable) in the shim; clear `OVL0 src_con=0`; match `adr == 0x9C000000 \|\| adr == 0x80000000` and force `OVL0_2L` linear `1080×2400`, opaque, `pitch=0x1100`, AFBC off (`dp & ~0x30`). |
| Dim screen on boot | Android auto-dim / KTD3137 ramp-down during `insmod` (`led_level 678 -> 515`) | Disable auto-brightness, set manual `255`, long timeout, `wm dismiss-keyguard`, write `2047` right before `insmod`. |
| Touch reads returning garbage `a1 08` or tearing packets | Slow bit-bang (`d=2`) tore packets mid-transfer; calling `nvtSetPage` before touch reads disrupted live panel state (Android makes **0** `nvtSetPage` calls during reads!). Interrupt falling-edge/gate `INT==0` gave 0 valid packets. | Fast MMIO-paced SPI (`mp_touch_delay=0`), **`mp_touch_nopage=1`**, `mp_touch_pollms=4`, strict `buf[64]` checksum, `150 ms` stale lift. Jumped valid packets **33×** (`reps 43 -> 399`, multi-touch `f0–f3`). |
| GPU voltage dropped back down after boost | `railsEnable` reset `VPROC1` from boosted sel back to `0x1c` (`575 mV`) | Preserve boosted `VPROC1` sel (`0x26` in `b24`, `0x30` in `b25`) inside `railsEnable`. |
| `hwspi4` probe read `pid=ffffff` | `SPI4` regs read `0x0` even after clearing `INFRA_SW_CG_2` bit `9` | Kept `fWantHwSpi=0` default; MMIO bit-bang + `nopage=1` runs cleanly at ~100–250 Hz. |
| Large UFS image `adb push` stalled / async corruption | Raw `adb push` stalled around ~5 MB/s; piped `exec-in gunzip \| dd` raced asynchronously | Send gzip-1 64 MiB chunks via `adb exec-in` to a temp file, verify `.gz` SHA-256, `gunzip -c \| dd` synchronously, then verify raw 64 MiB readback SHA-256 off `/dev/block/sdc61`. |
| Kernel panic on `mapple-link.py cmd "procs"` | Null dereference in `_mapple_task_kthreads + 0x1cc` (`far=0x8`) | Avoid `procs` command completely. |
| `fastboot boot` fails | Xiaomi `camellia` `lk_a` rejects/crashes on `fastboot boot` | Always use Linux `uefi_jump_nopaint.ko` hot-jump path. |

---

## 6. Roadmap (Agreed Priority Order)

1. **Stability & Display smoothness**: Validate `b25` (`A76 2203 MHz` + `GPU 939 MHz` + GCE halt fix) interactively; investigate enabling `mp_fb_flip` (double-buffer) / `mp_fb_scanout=1` (zero-copy) on `OVL0_2L` (`IOVA 0x80000000`).
2. **Wi-Fi (`MT6631`)**: Adapt `mediatek-common`'s `MT6631WiFi.cpp` + `bsd/dev/mt6631_wifi.c` using MT6833 CONNSYS power/remap addresses and `5 MiB` `16 MiB`-aligned EMI reserved hole; users pull their own firmware from Android `/vendor/firmware/`.
3. **Bluetooth (`MT6631`)**: Adapt `bsd/dev/mtk_bt.c` + `MappleBluetooth.cpp` on top of working CONNSYS (`btif@1100C000`).
4. **Audio**: Adapt `mtk_audio.c` + `MT6359P` codec + `AW87559` speaker amp.
5. **Apps / Userland**: Review `mapple_build/root-manifest/spaced.txt` approach (with user-supplied IPSW/root build only).
6. **Cellular / VoLTE**: Long-term (out-of-scope for early bring-up; `spaced` also marks cellular missing).
7. **Dual-boot menu**: Deferred until core hardware works (model after `spaced`'s `-DSPLIT_MENU=1`).

---

## 7. Quick Checklist for Adapting to Another MediaTek SoC

1. Extract your own device's live DTB (`/sys/firmware/fdt`), `/proc/iomem`, `/proc/interrupts`, `/proc/clkdbg`, and GPU/CPU OPP dumps from Android.
2. Verify RAM holes (16 KiB-aligned), virtual timer INTID, `pwrap` base, PMIC register map, framebuffer PA/stride/OVL base, and GCE (`cmdq`) base.
3. Verify `Display` DMA halt in the hot-jump shim so Android's last frame never races your kernel.
4. Bring up step-by-step with one boot-arg per milestone: `cpus=1` → UFS root → `cpus=8` → GPU (`lkrails=1` first) → touch → CPU/GPU OPP boosts with strict PMIC readback clamps → Wi-Fi/BT (`MT6631`) → audio.
