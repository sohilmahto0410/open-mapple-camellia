#!/usr/bin/env python3
"""camellia (Redmi Note 10T 5G / MT6833) Apple Device Tree (ADT) generator.

All addresses and IRQs were read directly from /sys/firmware/fdt on M2103K19C.
Reuses Open Mapple's ADT binary format (compatible with mapple_build/tools/mkadt.py).
Usage: python3 adt.py out.adt
"""
import struct
import sys

# Live verified values for camellia (M2103K19C, 4 GiB LPDDR4X, MT6833)
SOC_BASE = 0x00000000
DRAM_BASE = 0x40000000
DRAM_SIZE = 0x100000000  # 4 GiB
# Framebuffer from LK /chosen/atag,videolfb & uefi-camellia verified 1088px stride (BGRX32)
FB_BASE = 0x7BA10000
FB_WIDTH = 1080
FB_HEIGHT = 2400
FB_STRIDE = 1088 * 4  # 4352 bytes (NOT 4320!) — verified by uefi-camellia pitch test
FB_DEPTH = 32

# Live virtual timer INTID from /timer: PPI 11 -> 16 + 11 = 27 (NOT MT6781's 19!)
VTIMER_INTID = 27
GICD_BASE = 0x0C000000
GICD_SIZE = 0x00040000
GICR_BASE = 0x0C040000
GICR_SIZE = 0x00200000
TIMEBASE_HZ = 13000000

# Synthetic ECID ('MT6833' + 1)
CAMELLIA_ECID = 0x4D54363833330001

# 21 merged 16 KiB-aligned reserved-memory holes from live M2103K19C FDT
MEM_HOLES = [
    (0x048080000, 0x048180000),  # aee_debug_kinfo, pstore/ramoops, minirdump
    (0x048C00000, 0x048E00000),  # atf-reserved (DO NOT TOUCH!)
    (0x070000000, 0x075000000),  # tee-reserved
    (0x077FF0000, 0x078000000),  # SPM-reserved
    (0x07BA10000, 0x07E844000),  # framebuffer, tee_ree, tee-secmem, gz-log
    (0x07E900000, 0x07FE00000),  # MCUPM, gz
    (0x07FEB0000, 0x07FFB0000),  # SSPM
    (0x07FFBC000, 0x080000000),  # log_store, emi_mbist_buf
    (0x086000000, 0x088960000),  # ap_md_c_smem
    (0x08A000000, 0x08A1B0000),  # ap_md_nc_smem
    (0x08C000000, 0x08E0D0000),  # md_mem_usage, drdi
    (0x08F000000, 0x08F150000),  # md_mem_usage
    (0x090000000, 0x097710000),  # md_mem_usage
    (0x0A7BD0000, 0x0A9300000),  # md_mem_usage
    (0x0B9400000, 0x0B9800000),  # SCP-reserved
    (0x0BFC00000, 0x0BFC20000),  # tee_log_reserved
    (0x0BFD00000, 0x0BFD80000),  # PICACHU
    (0x0BFE00000, 0x0BFE40000),  # atf-log-reserved
    (0x0BFF70000, 0x0C0000000),  # ccci_tag_mem, atf-ramdump
    (0x0FFE60000, 0x0FFFF0000),  # DPM-reserved
    (0x13FFFC000, 0x140000000),  # dramc-rk0
]


def u32(*xs):
    return struct.pack(f"<{len(xs)}I", *xs)


def u64(*xs):
    return struct.pack(f"<{len(xs)}Q", *xs)


def cstr(s: str) -> bytes:
    return s.encode("ascii") + b"\x00"


def pad4(b: bytes) -> bytes:
    r = len(b) % 4
    return b if r == 0 else b + b"\x00" * (4 - r)


def pack_node(name: str, props: list, children: list = ()) -> bytes:
    all_props = [("name", cstr(name))] + list(props)
    out = struct.pack("<II", len(all_props), len(children))
    for k, v in all_props:
        kb = k.encode("ascii")[:31].ljust(32, b"\x00")
        out += kb + struct.pack("<I", len(v)) + pad4(v)
    for ch in children:
        out += ch
    return out


def build_adt() -> bytes:
    ph = iter(range(1, 1000))
    gic_ph = next(ph)
    chosen = pack_node("chosen", [
        ("AAPL,phandle", u32(next(ph))),
        ("dram-base", u64(DRAM_BASE)),
        ("dram-size", u64(DRAM_SIZE)),
        ("nvram-proxy-data", b"\x00" * 0x40),
        ("boot-args", cstr("cpus=8 mp_conlog=1 mp_ufsrw=0 mp_rootrw=0")),
        ("unique-chip-id", u64(CAMELLIA_ECID)),
        ("debug-enabled", u32(1)),
    ])
    cpus = [
        pack_node(f"cpu{i}", [
            ("AAPL,phandle", u32(next(ph))),
            ("device_type", cstr("cpu")),
            ("reg", u32(i << 8)),  # MT6833 MPIDR Aff1=cpu_id, Aff0=0
            ("cpu-type", cstr("cortex-a76" if i >= 6 else "cortex-a55")),
            ("timebase-frequency", u32(TIMEBASE_HZ)),
            ("clock-frequency", u32(2200000000 if i >= 6 else 2000000000)),
            ("state", cstr("running" if i == 0 else "stopped")),
        ])
        for i in range(8)
    ]
    cpu_node = pack_node("cpus", [
        ("AAPL,phandle", u32(next(ph))),
        ("#address-cells", u32(1)),
        ("#size-cells", u32(0)),
    ], cpus)
    arm_io = pack_node("arm-io", [
        ("AAPL,phandle", u32(next(ph))),
        ("device_type", cstr("arm-io")),
        ("#address-cells", u32(2)),
        ("#size-cells", u32(2)),
        ("ranges", u64(0, SOC_BASE, 0x20000000)),
    ], [
        pack_node("gic", [
            ("AAPL,phandle", u32(gic_ph)),
            ("compatible", cstr("arm,gic-v3")),
            ("interrupt-controller", b""),
            ("#interrupt-cells", u32(3)),
            ("reg", u64(GICD_BASE, GICD_SIZE, GICR_BASE, GICR_SIZE)),
        ]),
        pack_node("timer", [
            ("AAPL,phandle", u32(next(ph))),
            ("compatible", cstr("arm,armv8-timer")),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(1, VTIMER_INTID - 16, 4)),
            ("clock-frequency", u32(TIMEBASE_HZ)),
        ]),
        pack_node("uart0", [
            ("AAPL,phandle", u32(next(ph))),
            ("compatible", cstr("mediatek,mt6577-uart")),
            ("reg", u64(0x11002000, 0x1000)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(0, 109, 4)),
        ]),
        pack_node("keypad", [
            ("AAPL,phandle", u32(next(ph))),
            ("compatible", cstr("mediatek,mt6833-keypad")),
            ("reg", u64(0x10010000, 0x1000)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(0, 74, 1)),
        ]),
        pack_node("pwrap", [
            ("AAPL,phandle", u32(next(ph))),
            ("compatible", cstr("mediatek,mt6833-pwrap")),
            ("reg", u64(0x10026000, 0x1000, 0x10028000, 0x1000)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(0, 220, 4)),
        ]),
        pack_node("ufshci", [
            ("AAPL,phandle", u32(next(ph))),
            ("compatible", cstr("mediatek,mt6833-ufshci")),
            ("reg", u64(0x11270000, 0x2300, 0x11FA0000, 0x1000)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(0, 105, 4)),
        ]),
        pack_node("mali", [
            ("AAPL,phandle", u32(next(ph))),
            ("compatible", cstr("mediatek,mt6833-mali")),
            ("reg", u64(0x13000000, 0x4000, 0x13FBF000, 0x1000)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(0, 364, 4, 0, 365, 4, 0, 366, 4, 0, 367, 4)),
        ]),
        pack_node("wlan", [
            ("AAPL,phandle", u32(next(ph))),
            ("compatible", cstr("mediatek,mt6833-wlan")),
            ("reg", u64(0x18000000, 0x100000, 0x18002000, 0x1000)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(0, 377, 4, 0, 378, 4)),
        ]),
    ])
    holes_blob = b"".join(u64(a, b - a) for a, b in MEM_HOLES)
    mem_map = pack_node("memory-map", [
        ("AAPL,phandle", u32(next(ph))),
        ("reserved-holes", holes_blob),
    ])
    display = pack_node("display", [
        ("AAPL,phandle", u32(next(ph))),
        ("compatible", cstr("mapple,simplefb")),
        ("reg", u64(FB_BASE, FB_STRIDE * FB_HEIGHT)),
        ("width", u32(FB_WIDTH)),
        ("height", u32(FB_HEIGHT)),
        ("stride", u32(FB_STRIDE)),
        ("depth", u32(FB_DEPTH)),
    ])
    return pack_node("device-tree", [
        ("AAPL,phandle", u32(next(ph))),
        ("#address-cells", u32(2)),
        ("#size-cells", u32(2)),
        ("model", cstr("Redmi Note 10T 5G (camellia)")),
        ("compatible", cstr("xiaomi,camellia\x00mediatek,mt6833")),
        ("target-type", cstr("camellia")),
    ], [chosen, cpu_node, arm_io, mem_map, display])


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "camellia.adt"
    blob = build_adt()
    open(out, "wb").write(blob)
    free_mib = (DRAM_SIZE - sum(b - a for a, b in MEM_HOLES)) / (1024 * 1024)
    print(f"Wrote {out}: {len(blob)} bytes ({len(MEM_HOLES)} holes, {free_mib:.2f} MiB free DRAM)")
