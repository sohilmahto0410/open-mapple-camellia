# xnu_device_xiaomi_camellia

Experimental Open Mapple device configuration for the **Xiaomi Redmi Note 10T 5G / Note 10 5G** (`camellia`, `M2103K19C`, MediaTek **MT6833** / Dimensity 700).

**Status:** Bring-up scaffold (not yet booting iOS). No firmware, Apple binaries, serial numbers, or unmasked phone dumps are stored here.

## Verified live hardware facts (`M2103K19C`)
- CPU: 6× Cortex-A55 (`0xd05` r2p0) + 2× Cortex-A76 (`0xd0b` r4p0)
- RAM: 4 GiB LPDDR4X at `0x40000000` (21 merged 16 KiB-aligned holes -> `3718.02 MiB` free)
- Virtual timer IRQ: **`27`** (PPI 11 + 16; differs from MT6781's `19`)
- Display: `dsi_panel_K19_36_02_0a_vdo` (`nt36672c` 1080×2400, **stride 1088 px / 4352 B** BGRX, FB `0x7BA10000`)
- Storage: UFS 2.2 LUN 2 (`sdc`, `ufshci@11270000`, PHY `0x11FA0000`)
- GPU: Mali-G57 MC2 (`0x13000000`, `mfgcfg@13FBF000`, OPP 493–955 MHz)
- Wi-Fi/BT: **`MT6631`** (`consys@18002000`, `wifi@18000000`, `btif@1100C000`) — same combo chip family as `spaced`
- Touch: `novatek,NVT-ts-spi` on `spi4@11018000` (EINT 14)
- PMIC: `pwrap@10026000` + `MT6359P` (EINT 118) + `MT6360` subpmic on `i2c5@11E01000`
- `ramoops`: `0x48090000` (console zone `0x4811F000`, 256 KiB)

## Boot path constraint on `camellia`
Confirmed both on our phone and independently by [`stanveyjiang/uefi-camellia`](https://github.com/stanveyjiang/uefi-camellia):
- `fastboot boot` fails/crashes in Xiaomi's `lk_a` (`usb_read failed`) even for modified stock images.
- Cold-booting a bare-metal BootShim directly from LK resets after ~30 s.
- Verified RAM-only entry path: **Linux hot-jump module** (`uefi_jump.ko`) loaded from `tmpfs` (unsigned modules are allowed in `4.14.357-openela-rc1-flyme`), jumping to bare-metal code at `0xA0000000` (stack `0xA0200000`) with a GICv3 redistributor wake/reset fix.
