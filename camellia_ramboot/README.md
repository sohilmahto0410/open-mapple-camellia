# camellia_ramboot

Strict **RAM-only** bring-up kit for Redmi Note 10T 5G (`camellia`, `M2103K19C`, MT6833), combining:
- Verified live memory holes ([camellia_holes.h](camellia_holes.h)) from `/sys/firmware/fdt`
- Cloud build workflow ([build-cloud.yml](build-cloud.yml)) to compile [`stanveyjiang/uefi-camellia`](https://github.com/stanveyjiang/uefi-camellia)'s `SILICIUM_UEFI-hotjump.fd` on **GitHub Actions Ubuntu 24.04** (since this Mac runs macOS 12.7.6)
- **Zero-flash RAM test path:** copy the FD + compiled `uefi_jump.ko` into `tmpfs` (e.g., `/dev/`), run `insmod`, and jump to `0xA0000000` (stack `0xA0200000`). Rebooting restores untouched Android.

## Next build steps to actually run bare-metal UEFI on this phone
1. Run `build-cloud.yml` on GitHub Actions to get `SILICIUM_UEFI-hotjump.fd` (2 MiB, linked at `0xA0000000`, stack `0xA0200000`).
2. Build `uefi_jump.ko` against the running kernel's source (`cristidclxvi/android_kernel_xiaomi_camellia` / `4.14.357-openela-rc1-flyme`, `clang` + `CONFIG_MODVERSIONS=y`). Note: in `uefi_jump.c`, adjust `FD_BASE` / `PAYLOAD_BASE` if needed to avoid colliding with `camellia_holes.h` (verified free gap: `0x97710000..0xA7BD0000` = **260 MiB completely free**, so `0x98000000` payload + `0xA0000000` FD are **100% clean**!).
3. Test `insmod /dev/uefi_jump.ko fd_path=/dev/SILICIUM_UEFI-hotjump.fd jump=0` first (copy + CRC check only, stays in Android!).
4. Once `crc OK`, run with `jump=1` (pure RAM hot-jump straight into bare-metal UEFI menu on your phone screen!).
5. Next milestone after UEFI menu: port XNU early-boot past `UniXNU-camellia`'s bootstrap page-table stall using `xnu_device_xiaomi_camellia` + `xnu_kernel_mediatek_mt6833` on a **macOS 14+** runner (GitHub Actions `macos-14` with Xcode 15.4).
