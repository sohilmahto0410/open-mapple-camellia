# Bring-up Progress — Redmi Note 10T 5G (`camellia` / MT6833)

Chronological milestone log of verified hardware results on `M2103K19C` (4 GiB RAM, MT6833, Mali-G57 MC2 `0x90930010`). No proprietary binaries, firmware blobs, or device-private data are stored in this repository.

## Current Status Summary (at `b25` + GCE-halt shim)

| Subsystem | Status | Verified Details |
|---|---|---|
| Kernel boot | **Working** | Open Mapple XNU 11215, RAM-only hot-jump via `uefi_jump_nopaint.ko`, `Mapple link` USB up in ~36–38 s |
| Root storage (UFS 2.2) | **Working** | 24 GiB HFSX root on `xnusys` (`p61`, `/dev/block/sdc61`), read-write, 16 GiB + tail 4K double-SHA-256 verified |
| CPU (8 cores) | **Working** | 6× A55 + 2× A76 (`fast_cpus=0xc0`); A76 boosted to **`2203 MHz @ 775 mV`** (`armpll_bb con0=0x00152ec5`) |
| GPU (Mali-G57 MC2) | **Working** | Panfrost/Metal at **`939 MHz @ 700 mV`** (`mfgpll con1=0x82242762`, `vproc1=0x30`), **`117 µs` avg job**, `0` faults/timeouts/resets |
| Display (`OVL0_2L`) | **Working** | `1080×2400`, linear stride `4352` B (`0x1100`), locked at `IOVA 0x80000000` via GCE-halt shim; brightness locked at `2047` (100%); flip/scanout zero-copy still pending |
| Touch (`NT36672C`) | **Working** | ~100+ Hz bit-exact checksums, multi-touch (`f0–f3`), `0` stale lifts (`mp_touch_nopage=1`, `mp_touch_pollms=4`, strict checksum, `150 ms` lift) |
| Wi-Fi (`MT6631`) | Planned | Next milestone after `b25` interactive validation (`mediatek-common` driver already exists; needs MT6833 CONNSYS + EMI hole) |
| Bluetooth (`MT6631`) | Planned | Follows Wi-Fi CONNSYS bring-up (`btif@1100C000`) |
| Audio (`MT6359P` + `AW87559`) | Planned | Follows BT |
| Cellular / VoLTE | Out of scope | Long-term (also marked missing on reference `spaced` port) |
| Dual-boot menu | Deferred | After core hardware works |

---

## Key Milestones (`b16` → `b25`)

- **`b16`–`b18` (`21f3ece` → `40205d2`):** NT36672C host-download experiments & 100× faster MMIO-paced SPI helper unblocking `IOWorkLoop`.
- **`b19` (`d2438c4`):** Switched to safe `fFwMode=0` default, proved pad loopback (`mo/clk/cs`), SPI Mode 0 (`cpha1`), `dummy=1`, and captured first live finger coordinates. Identified slow `d=2` bit-bang tearing packets mid-transfer.
- **`b20` (`90383b9`):** Switched to MMIO-paced fast SPI (`mp_touch_delay=0`). Achieved **bit-exact checksums** (`da/da`, `56/56`, `15/15`), accurate Home Bar coordinates, and multi-touch (`f0`, `f1`). Confirmed EINT 14 falling-edge mode caused IRQ storm.
- **`b21` (`7e258f1`):** Enforced strict `buf[64]` checksum, `4 ms` poll, `150 ms` stale lift. **Unlocked Lock Screen via live swipe.**
- **`b22` (`fec4b96`):** Safe A76 big-core boost verified (**`1650 MHz @ 675 mV`**, `vgpu11_da=0x3a2c`, `soth=0x283c`, `fast_cpus=0xc0`). Confirmed `INT==0` gate yielded 0 valid packets; disabling gate restored bit-exact touch.
- **`b23` (`2c3c9ac`):** Safe GPU boost **`390 → 801 MHz @ 637.5 mV`** (`OPP[12]`, `0x821ecec5`, `177 µs` avg job, `0` faults). Proved 100% of valid touch packets arrive when `INT == 1`. Identified `railsEnable` resetting `VPROC1` from `0x26` back to `0x1c`.
- **Live Android ROM audit:** Confirmed `ifrao_spi4` at `109.2 MHz`, 1:1 `mt-eint 14` vs `64–127B` SPI transfer histogram, and **zero `nvtSetPage` calls during normal touch reads**. Confirmed `a1 08` firmware-info log also occurs harmlessly on Android.
- **`b24` (`ce986df`) + `nopage` + `smooth`:** Fixed `VPROC1` staying at `0x26` at `801 MHz`. Tested `hwspi4` probe (returned `pid=ffffff`, cleanly auto-fell back to bit-bang). Setting `mp_touch_nopage=1` gave a **33× touch jump** (`reps 43 → 222 → 399`, multi-touch `f0–f3`, zero stale lifts). Raised pre-jump backlight to `2047` (100%). **User confirmed touch & UI working.**
- **`b25` (`9acdf65`):**
  - Allowlisted `0x1b48` (`LDO_VSRAM_OTHERS_ELR <= 0x2c` / `775 mV`) and raised `0x15b4` (`VGPU11_ELR0 <= 0x3c` / `775 mV`).
  - Boosted A76 **`1650 → 2203 MHz @ 775 mV`** (`fast_cpus=0xc0`) and GPU **`801 → 940 MHz @ 700 mV`** (exact live Android `gpufreq_opp_dump[01]`, `mfgpll=939 MHz`, `vproc1=0x30`, `117 µs` avg job, `0` faults).
  - Baked touch defaults (`fNoPage=1`, `fPollMs=4`, `fWantHwSpi=0`, `fRiseGate=0`).
- **`b25` + GCE-halt shim fix:**
  - Caught and fixed the root cause of intermittent blank/glitchy boots: Android's **GCE (`cmdq`) DMA engine at `0x10228000`** kept running after Linux CPUs stopped and overwrote `OVL0`/`OVL0_2L` back to stale AFBC buffers (`0xf996d000` / `0xfa09cc00`, `pitch=0x8800`, `AFBC=1`), while the shim only matched `adr == 0x9C000000` instead of IOVA `0x80000000`.
  - Halting GCE threads `0..15`, clearing `OVL0 src_con=0`, and matching `0x80000000` locked `OVL0_2L` cleanly at `1080×2400`, linear, opaque, `pitch=0x1100`, `addr=0x80000000` (`OVL0 src_con=0`).
  - Also fixed backlight fade-out race by disabling Android auto-brightness and locking brightness at `2047` before jump.

---

## Storage Flash Fix (Earlier)

- Replaced stalled `adb push` and async-racing piped `exec-in gunzip | dd` with synchronous gzip-1 64 MiB chunks staged to `/data/local/tmp/`, `.gz` SHA-256 verification, synchronous `gunzip -c | dd` to `/dev/block/sdc61`, and raw 64 MiB readback SHA-256 verification.
- Verified 16 GiB + tail 4K bit-exact with zero retries; permanently resolved out-of-space boot loops (`~8.5 GiB` free, 0 `SpringBoard` crashes across `b19–b25`).
