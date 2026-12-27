/*
 * Zero-risk, read-only RAM-only probe module for Redmi Note 10T 5G (camellia, MT6833).
 * Loads from tmpfs (/dev/) via insmod, logs live CPU/GIC/OVL0/UFS state to dmesg,
 * does NOT reboot and does NOT write to any hardware register or flash partition.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("camellia-port");
MODULE_DESCRIPTION("Read-only MT6833 hardware probe (16K granule, EL, GIC, OVL0, UFS)");
MODULE_VERSION("0.1");

#define RD_SYS(reg) ({ u64 _v; asm volatile("mrs %0, " reg : "=r"(_v)); _v; })

static void dump_mmio32(const char *name, unsigned long base, unsigned long off)
{
	void __iomem *p = ioremap(base, 0x1000);
	if (!p) {
		pr_info("[camellia-ko] %s @0x%lx: ioremap failed\n", name, base + off);
		return;
	}
	pr_info("[camellia-ko] %s @0x%lx = 0x%08x\n", name, base + off, readl(p + off));
	iounmap(p);
}

static int __init camellia_probe_init(void)
{
	u64 mmfr0 = RD_SYS("id_aa64mmfr0_el1");
	u64 tg16 = (mmfr0 >> 20) & 0xf;
	u64 el = RD_SYS("CurrentEL") >> 2;

	pr_info("[camellia-ko] === MT6833 Read-Only RAM Probe ===\n");
	pr_info("[camellia-ko] CurrentEL = %llu\n", el);
	pr_info("[camellia-ko] MIDR_EL1 = 0x%016llx\n", RD_SYS("midr_el1"));
	pr_info("[camellia-ko] MPIDR_EL1 = 0x%016llx\n", RD_SYS("mpidr_el1"));
	pr_info("[camellia-ko] CNTFRQ_EL0 = %llu Hz\n", RD_SYS("cntfrq_el0"));
	pr_info("[camellia-ko] ID_AA64MMFR0_EL1 = 0x%016llx (TGran16=%llu -> %s)\n",
		mmfr0, tg16, tg16 == 1 ? "SUPPORTED (XNU OK!)" : "UNSUPPORTED");
	pr_info("[camellia-ko] ID_AA64PFR0_EL1 = 0x%016llx\n", RD_SYS("id_aa64pfr0_el1"));
	pr_info("[camellia-ko] TCR_EL1 = 0x%016llx  MAIR_EL1 = 0x%016llx\n",
		RD_SYS("tcr_el1"), RD_SYS("mair_el1"));

	dump_mmio32("GICD_TYPER", 0x0c000000UL, 0x0004);
	dump_mmio32("OVL0_SRC_CON", 0x14005000UL, 0x002c);
	dump_mmio32("OVL0_L0_ADDR", 0x14005000UL, 0x0f40);
	dump_mmio32("OVL0_L0_PITCH", 0x14005000UL, 0x0044);
	dump_mmio32("OVL0_2L_SRC_CON", 0x14006000UL, 0x002c);
	dump_mmio32("OVL0_2L_L0_ADDR", 0x14006000UL, 0x0f40);
	dump_mmio32("RDMA0_MEM_START", 0x14007000UL, 0x0f00);
	dump_mmio32("UFS_CAP", 0x11270000UL, 0x0000);
	dump_mmio32("UFS_VER", 0x11270000UL, 0x0008);
	dump_mmio32("UFS_HCE", 0x11270000UL, 0x0034);
	dump_mmio32("UFS_HCS", 0x11270000UL, 0x0030);
	return 0;
}

static void __exit camellia_probe_exit(void)
{
	pr_info("[camellia-ko] unloaded\n");
}

module_init(camellia_probe_init);
module_exit(camellia_probe_exit);
