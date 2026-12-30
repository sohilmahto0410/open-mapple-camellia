#!/usr/bin/env python3
"""camellia (Redmi Note 10T 5G / MT6833) Apple Device Tree (ADT) generator.

All addresses and IRQs were read directly from /sys/firmware/fdt and /proc/iomem
on M2103K19C. Layout matches Open Mapple's mapple_build/tools/mkadt.py for
xnu-11215 (32 MiB-aligned contiguous DRAM at 0xC0000000, /pram panic log at top,
non-zero SOC_BASE, /defaults, /buttons, /mapple-fbcon on linear 0x9C000000,
/arm-io/gic with virtual-timer-intid=27, and mapple,platform root compatible).

Usage: python3 adt.py out.adt
"""
import hashlib
import os
import struct
import sys

# Live verified values for camellia (M2103K19C, 4 GiB LPDDR4X, MT6833)
# /arm-io children are relative to SOC_BASE; must NOT be 0 (serial_init bails).
SOC_BASE = 0x01000000

# Live /proc/iomem shows 0xC0000000..0xFFE5FFFF is pure contiguous System RAM
# (zero reserved holes!). We use 992 MiB at 0xC0000000 (32 MiB aligned for
# start.s's 16K-granule L2 block mapping) and carve 1 MiB at top for /pram.
# This matches MT6781 (viva/spaced) and stays far away from ATF (0x48C00000),
# ramoops (0x48090000), payload (0x98000000), linear FB (0x9C000000),
# shim (0xA0000000), and FB handoff (0xA4000000).
DRAM_BASE = 0xC0000000
DRAM_SPAN = 0x3E000000         # 992 MiB [0xC0000000..0xFE000000)
PANIC_LOG_SIZE = 0x00100000    # 1 MiB at [0xFDF00000..0xFE000000)
PANIC_BASE = DRAM_BASE + DRAM_SPAN - PANIC_LOG_SIZE
DRAM_SIZE = DRAM_SPAN - PANIC_LOG_SIZE  # 991 MiB (0x3DF00000)

# Total physical RAM & 21 live 16 KiB-aligned reserved-memory holes (reference)
PHYS_DRAM_BASE = 0x40000000
PHYS_DRAM_SIZE = 0x100000000

# Our verified linear uncompressed BGRX8888 framebuffer set up by uefi_jump.ko
# (contig_fb=1 fb_pitch=4352): 1080x2400 visible, 1088px (4352 B) pitch.
FB_BASE = 0x9C000000
FB_WIDTH = 1080
FB_HEIGHT = 2400
FB_STRIDE = 1088 * 4  # 4352 bytes (NOT 4320!)
FB_SIZE = (FB_STRIDE * FB_HEIGHT + 0x3FFF) & ~0x3FFF  # 0x009F8000

# Live virtual timer INTID from /timer: PPI 11 -> 16 + 11 = 27
VTIMER_INTID = 27
GICD_BASE = 0x0C000000
GICD_SIZE = 0x00040000
GICR_BASE = 0x0C040000
GICR_SIZE = 0x00200000
TIMEBASE_HZ = 13000000

# Synthetic ECID ('MT6833' + 1) and placeholder manifest hash
CAMELLIA_ECID = 0x4D54363833330001
BOOT_MANIFEST_HASH = hashlib.sha384(b"camellia open-mapple boot manifest").digest()

# 21 merged 16 KiB-aligned reserved-memory holes from live M2103K19C FDT
MEM_HOLES = [
    (0x048080000, 0x048180000),  # aee_debug_kinfo, pstore/ramoops, minirdump
    (0x048C00000, 0x048E00000),  # atf-reserved (DO NOT TOUCH!)
    (0x070000000, 0x075000000),  # tee-reserved
    (0x077FF0000, 0x078000000),  # SPM-reserved
    (0x07BA10000, 0x07E844000),  # LK framebuffer, tee_ree, tee-secmem, gz-log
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


def io(pa: int, size: int) -> bytes:
    return u64(pa - SOC_BASE, size)


def pack_node(name: str, props: list, children: list = ()) -> bytes:
    all_props = [("name", cstr(name))] + list(props)
    out = struct.pack("<II", len(all_props), len(children))
    for k, v in all_props:
        kb = k.encode("ascii")[:31].ljust(32, b"\x00")
        out += kb + struct.pack("<I", len(v)) + pad4(v)
    for ch in children:
        out += ch
    return out


def mac(ecid: int, last: int) -> bytes:
    return bytes([0x02]) + struct.pack(">Q", ecid)[3:7] + bytes([last])


def build_adt() -> bytes:
    # Verify our XNU RAM + /pram window does not touch any live reserved hole
    for a, b in MEM_HOLES:
        assert not (DRAM_BASE < b and a < DRAM_BASE + DRAM_SPAN), (
            f"XNU RAM overlaps hole {a:#x}..{b:#x}"
        )
    assert DRAM_BASE % 0x02000000 == 0, "DRAM_BASE must be 32 MiB aligned"

    ph = iter(range(1, 1000))
    next_ph = lambda: ("AAPL,phandle", u32(next(ph)))
    gic_ph = next(ph)
    eint_ph = next(ph)

    chosen = pack_node("chosen", [
        next_ph(),
        ("dram-base", u64(DRAM_BASE)),
        ("dram-size", u64(DRAM_SIZE)),
        ("random-seed", bytes(64)),  # shim overwrites with cntpct_el0 entropy
        ("debug-enabled", u32(1)),
        ("embedded-panic-log-size", u32(PANIC_LOG_SIZE)),
        ("firmware-version", cstr("mapple-camellia-shim")),
        ("system-firmware-version", cstr("mapple-camellia-shim")),
        ("boot-manifest-hash", BOOT_MANIFEST_HASH),
        ("crypto-hash-method", cstr("sha2-384")),
        ("display-scale", u32(3)),
        ("unique-chip-id", u64(CAMELLIA_ECID)),
        ("chip-id", u32(0x8015)),
        ("certificate-production-status", u32(0)),
        ("effective-production-status-ap", u32(0)),
        ("certificate-security-mode", u32(1)),
        ("effective-security-mode-sep", u32(1)),
        ("mac-address-wifi0", mac(CAMELLIA_ECID, 1)),
        ("mac-address-bluetooth0", mac(CAMELLIA_ECID, 2)),
        ("nvram-proxy-data", b"\x00" * 0x40),
    ], [
        pack_node("memory-map", [next_ph()]),
        pack_node("asmb", [
            next_ph(),
            ("lp-sip0", u64(0x6F)),
            ("lp-sip1", u32(1)),
        ]),
    ])

    defaults = pack_node("defaults", [
        next_ph(),
        ("no-effaceable-storage", u32(1)),
    ])

    cpus = [
        pack_node(f"cpu{i}", [
            next_ph(),
            ("device_type", cstr("cpu")),
            # KernelConfigTables.cpp matches MappleCPU on 'qcom,kryo470';
            # without it ml_set_max_cpus() is never called and kperf_init_early()
            # blocks forever in ml_wait_max_cpus() right before bsd_init()!
            ("compatible", cstr("qcom,kryo470") + cstr("arm,cortex-a76" if i >= 6 else "arm,cortex-a55") + cstr("ARM,v8")),
            ("reg", u32(i << 8)),  # MT6833 MPIDR Aff1=core, Aff0=0
            ("cpu-id", u32(i)),
            ("cluster-id", u32(0)),
            ("cluster-type", u32(0)),
            ("die-cluster-id", u32(0)),
            ("cluster-core-id", u32(i)),
            ("l2-cache-id", u32(i)),
            ("l3-cache-id", u32(0)),
            ("state", cstr("running" if i == 0 else "stopped")),
            ("timebase-frequency", u32(TIMEBASE_HZ)),
            ("clock-frequency", u32(2200000000 if i >= 6 else 2000000000)),
            ("bus-frequency", u32(100000000)),
            ("memory-frequency", u32(2133000000)),
            ("peripheral-frequency", u32(TIMEBASE_HZ)),
            ("fixed-frequency", u32(TIMEBASE_HZ)),
        ])
        for i in range(8)
    ]
    cpu_node = pack_node("cpus", [
        next_ph(),
        ("#address-cells", u32(1)),
        ("#size-cells", u32(0)),
    ], cpus)

    arm_io = pack_node("arm-io", [
        next_ph(),
        ("device_type", cstr("mapple-io")),
        ("compatible", cstr("mapple-io") + cstr("arm-io")),
        ("#address-cells", u32(2)),
        ("#size-cells", u32(2)),
        ("ranges", u64(0, SOC_BASE, 0x100000000 - SOC_BASE)),
    ], [
        pack_node("gic", [
            ("AAPL,phandle", u32(gic_ph)),
            ("compatible", cstr("arm,gic-v3")),
            ("interrupt-controller", b""),
            ("#interrupt-cells", u32(2)),
            ("virtual-timer-intid", u32(VTIMER_INTID)),
            ("reg", io(GICD_BASE, GICD_SIZE) + io(GICR_BASE, GICR_SIZE)),
        ]),
        pack_node("wdt", [
            next_ph(),
            ("no-pmu", u32(1)),
        ]),
        pack_node("disp0", [
            next_ph(),
            ("device_type", cstr("display-subsystem")),
            ("compatible", cstr("mapple,display")),
            # Must match what AppleCLCD presents (1125x2436 for D321AP iPhone XS).
            ("canvas-width", u32(1125)),
            ("canvas-height", u32(2436)),
        ]),
        # Verified live on M2103K19C (phone_dump/live.dtb):
        # kp@10010000 GIC_SPI 0x4a (74) -> INTID 32 + 74 = 106 (edge rising);
        # kpd-hw-init-map[0]=0x72 (Volume Down).
        pack_node("keypad", [
            next_ph(),
            ("compatible", cstr("mediatek,mt6781-keypad")),
            ("reg", io(0x10010000, 0x1000)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(32 + 0x4a, 1)),
            ("keymap", u32(0, 0xEA)),
        ]),
        # apirq@1000b000 GIC_SPI 0xd4 (212) -> INTID 32 + 212 = 244 (level high).
        pack_node("eint", [
            ("AAPL,phandle", u32(eint_ph)),
            ("compatible", cstr("mediatek,mt6781-eint")),
            ("reg", io(0x1000b000, 0x1000)),
            ("interrupt-controller", b""),
            ("#interrupt-cells", u32(2)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(32 + 0xd4, 4)),
        ]),
        # Novatek NT36672C SPI4 touch (cust_mt6833_touch_nt36xxx.dtsi + live.dtb).
        # Bit-banged SPI4 GPIOs (MO=13, MI=12, CLK=97, CS=98), EINT 14 Edge Falling.
        pack_node("touch", [
            next_ph(),
            ("compatible", cstr("novatek,NVT-ts-spi")),
            ("spi-gpios", u32(13, 12, 97, 98)),
            ("panel-size", u32(1080, 2400)),
            ("event-buf", u32(0x22D00)),
            ("interrupt-parent", u32(eint_ph)),
            ("interrupts", u32(14, 2)),  # IRQ_TYPE_EDGE_FALLING (live: mt-eint 14 Edge NVT-ts)
        ]),
        # Read-only MT6359P Power + Volume Up keys via pwrap@10026000 SWINF_2.
        pack_node("pmic-keys", [
            next_ph(),
            ("compatible", cstr("mediatek,mt6359-keys")),
            ("reg", io(0x10026000, 0x1000)),
        ]),
        # Mali-G57 MC2 (verified live: mali@13000000, GIC_SPI 364/365/366 ->
        # INTID 396/397/398 level high; mfgcfg/spm/topck/apmixed/infracfg_ao).
        # Started only with mp_gpu=1|2; MT6833 keeps PMIC strictly read-only.
        pack_node("gpu", [
            next_ph(),
            ("compatible", cstr("mediatek,mt6781-mali")),
            ("reg", io(0x13000000, 0x4000) + io(0x13fbf000, 0x1000)
                    + io(0x10006000, 0x1000) + io(0x10000000, 0x1000)
                    + io(0x1000c000, 0x1000) + io(0x10001000, 0x1000)),
            ("interrupt-parent", u32(gic_ph)),
            ("interrupts", u32(32 + 364, 4) + u32(32 + 365, 4) + u32(32 + 366, 4)),
        ]),
    ])

    fbcon = pack_node("mapple-fbcon", [
        next_ph(),
        ("reg", u64(FB_BASE, FB_SIZE)),
        ("width", u32(FB_WIDTH)),
        ("height", u32(FB_HEIGHT)),
        ("stride", u32(FB_STRIDE)),
    ])

    buttons = pack_node("buttons", [
        next_ph(),
        ("button-names", cstr("volup") + cstr("voldown") + cstr("hold")),
        ("home-button-type", u32(2)),
        ("opposed-power-vol-buttons", u32(1)),
    ])

    pram = pack_node("pram", [
        next_ph(),
        ("reg", u64(PANIC_BASE, PANIC_LOG_SIZE)),
    ])

    # bsd/dev/mapple_ufs.c: MT6833 ufshci@11270000 (size 0x2300, identical to MT6781).
    # Read-only by default unless boot-arg mp_ufsrw=1 is explicitly set.
    ufs = pack_node("mapple-ufs", [
        next_ph(),
        ("compatible", cstr("mediatek,mt8183-ufshci")),
        ("reg", u64(0x11270000, 0x2300)),
    ])

    children = [chosen, defaults, cpu_node, arm_io, fbcon, ufs, buttons, pram]

    # Merge real D321AP /product node (from dl/product.adt) so MobileGestalt
    # and SpringBoard get the genuine iPhone XS identity without storing the
    # Apple ADT inside git.
    prod_path = os.environ.get("PRODUCT_ADT", "")
    if prod_path and os.path.exists(prod_path):
        # Parse raw ADT node format and extract direct child named "product".
        buf = open(prod_path, "rb").read()
        def parse_node(off):
            nprops, nchildren = struct.unpack_from("<II", buf, off)
            off += 8
            props = []
            for _ in range(nprops):
                k = buf[off:off+32].split(b"\x00", 1)[0].decode("ascii")
                sz = struct.unpack_from("<I", buf, off + 32)[0]
                flags = (sz >> 31) & 1
                sz &= 0x7fffffff
                off += 36
                val = buf[off:off+sz]
                off += (sz + 3) & ~3
                props.append((k, flags, val))
            ch = []
            for _ in range(nchildren):
                c, off = parse_node(off)
                ch.append(c)
            return (props, ch), off
        (root_props, root_children), _ = parse_node(0)
        for cprops, _cch in root_children:
            pdict = {k: v for k, f, v in cprops}
            if pdict.get("name") == b"product\x00":
                caps = {
                    "app-macho-architecture": cstr("arm64"),
                    "artwork-display-gamut": cstr("sRGB"),
                    "graphics-featureset-class": cstr("APPLE3"),
                    "graphics-featureset-fallbacks": cstr("APPLE3v1:APPLE1:GLES2,0"),
                    "display-corner-radius": u32(38, 1),
                }
                drop = ("supports-on-device-siri", "nfc-express", "low-power-express")
                keep = [
                    (k, caps.get(k, v))
                    for k, f, v in cprops
                    if not f and k not in ("name", "AAPL,phandle") + drop
                ]
                children.append(pack_node("product", [next_ph()] + keep))
                print(f"Merged /product ({len(keep)} props) from {prod_path}", file=sys.stderr)
                break

    pad32 = lambda t: t.encode("ascii").ljust(32, b"\x00")
    return pack_node("device-tree", [
        next_ph(),
        ("compatible", cstr("D321AP") + cstr("iPhone11,2") + cstr("mapple,platform")
         + cstr("xiaomi,camellia") + cstr("mediatek,mt6833") + cstr("AppleARM")),
        ("model", cstr("iPhone11,2")),
        ("target-type", cstr("D321")),
        ("target-sub-type", cstr("D321AP")),
        ("manufacturer", cstr("Apple Inc.")),
        ("serial-number", pad32("CAMELLIA00000000")),
        ("model-number", pad32("M2103K19C")),
        ("region-info", pad32("")),
        ("regulatory-model-number", pad32("M2103K19C")),
        ("#address-cells", u32(2)),
        ("#size-cells", u32(2)),
    ], children)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "camellia.adt"
    blob = build_adt()
    open(out, "wb").write(blob)
    free_mib = (PHYS_DRAM_SIZE - sum(b - a for a, b in MEM_HOLES)) / (1024 * 1024)
    print(
        f"Wrote {out}: {len(blob)} bytes "
        f"(XNU RAM {DRAM_BASE:#x}+{DRAM_SIZE:#x}, /pram {PANIC_BASE:#x}+{PANIC_LOG_SIZE:#x}, "
        f"fbcon {FB_BASE:#x} {FB_WIDTH}x{FB_HEIGHT} stride {FB_STRIDE}, "
        f"{len(MEM_HOLES)} ref holes, {free_mib:.2f} MiB total free DRAM)"
    )
