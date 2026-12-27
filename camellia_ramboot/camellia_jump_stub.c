/*
 * Self-contained RAM-only EL1 -> bare-metal MMU-off jump helper for uefi_jump.ko
 * on Redmi Note 10T 5G (camellia, MT6833, Linux 4.14.357-openela-rc1-flyme).
 *
 * Replaces stanveyjiang's exported camellia_jump_to() kernel patch so we never
 * have to flash boot_a or modify the running Android kernel.
 */
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/mm.h>

#define JUMP_STUB_PA  0xA4001000UL
#define JUMP_PGD_PA   0xA4002000UL
#define JUMP_PUD_PA   0xA4003000UL
#define JUMP_PUD2_PA  0xA4004000UL

/*
 * Position-independent 13-instruction AArch64 MMU-off stub placed at JUMP_STUB_PA
 * (identity-mapped 1:1 in TTBR0_EL1 as Normal WB RAM).
 * x0 = target bare-metal physical entry address (e.g. 0xA0000000).
 */
static const u32 mmu_off_stub[] = {
	0xd5034fdf, /* msr  daifset, #0xf          */
	0xaa0003e4, /* mov  x4, x0                 */
	0xd5381001, /* mrs  x1, sctlr_el1          */
	0xd28200a2, /* movz x2, #0x1005  (I|C|M)   */
	0xf2a00102, /* movk x2, #0x0008, lsl #16 (WXN) */
	0x8a220021, /* bic  x1, x1, x2             */
	0xd5181001, /* msr  sctlr_el1, x1          */
	0xd5033fdf, /* isb                         */
	0xd508871f, /* tlbi vmalle1                */
	0xd5033f9f, /* dsb  sy                     */
	0xd5033fdf, /* isb                         */
	0xd508751f, /* ic   iallu                  */
	0xd5033f9f, /* dsb  sy                     */
	0xd5033fdf, /* isb                         */
	0xd2800000, /* mov  x0, #0                 */
	0xd2800001, /* mov  x1, #0                 */
	0xd2800002, /* mov  x2, #0                 */
	0xd2800003, /* mov  x3, #0                 */
	0xd61f0080, /* br   x4                     */
};

void camellia_jump_to(unsigned long entry)
{
	u64 el, mair, tcr, t0sz, norm_idx = 4;
	u64 *pgd, *pud, *pud2;
	void *stub_va;
	unsigned int i;
	void (*flush_dcache)(void *, size_t);
	void (*stub_fn)(unsigned long);

	asm volatile("mrs %0, CurrentEL" : "=r"(el));
	el >>= 2;
	if (el != 1) {
		pr_err("uefi_jump: expected EL1, got EL%llu - aborting jump\n", el);
		return;
	}

	flush_dcache = (void (*)(void *, size_t))
		kallsyms_lookup_name("__flush_dcache_area");
	if (!flush_dcache) {
		pr_err("uefi_jump: cannot resolve __flush_dcache_area\n");
		return;
	}

	asm volatile("mrs %0, mair_el1" : "=r"(mair));
	for (i = 0; i < 8; i++) {
		if (((mair >> (i * 8)) & 0xffULL) == 0xffULL) {
			norm_idx = i;
			break;
		}
	}

	asm volatile("mrs %0, tcr_el1" : "=r"(tcr));
	t0sz = tcr & 0x3fULL;
	pr_info("uefi_jump: self-jump EL1 entry=0x%lx t0sz=%llu mair_norm=%llu\n",
		entry, t0sz, norm_idx);

	stub_va = memremap(JUMP_STUB_PA, PAGE_SIZE, MEMREMAP_WB);
	pgd = memremap(JUMP_PGD_PA, PAGE_SIZE, MEMREMAP_WB);
	pud = memremap(JUMP_PUD_PA, PAGE_SIZE, MEMREMAP_WB);
	pud2 = memremap(JUMP_PUD2_PA, PAGE_SIZE, MEMREMAP_WB);
	if (!stub_va || !pgd || !pud || !pud2) {
		pr_err("uefi_jump: failed to map jump trampoline pages\n");
		return;
	}

	memcpy(stub_va, mmu_off_stub, sizeof(mmu_off_stub));
	memset(pgd, 0, PAGE_SIZE);
	memset(pud, 0, PAGE_SIZE);
	memset(pud2, 0, PAGE_SIZE);

	/* 1 GiB Normal WB block mapping 0x80000000..0xBFFFFFFF 1:1 (covers FD + stub) */
	{
		u64 block = 0x80000000ULL | (1ULL << 10) /* AF */ |
			    (3ULL << 8) /* SH=IS */ | (norm_idx << 2) | 1ULL;
		if (t0sz == 25) {
			/* 39-bit VA, 4K pages: L1 (PGD) index bits [38:30] -> 1 GiB/entry! */
			/* 0x80000000..0xBFFFFFFF is index 2 directly in PGD! */
			pgd[2] = block;
		} else if (t0sz == 16) {
			/* 48-bit VA, 4K pages: L0 index [47:39]=0, L1 index [38:30]=2 */
			pgd[0] = JUMP_PUD_PA | 3ULL;
			pud[2] = block;
		} else {
			pgd[2] = block;
		}
	}

	flush_dcache(stub_va, PAGE_SIZE);
	flush_dcache(pgd, PAGE_SIZE);
	flush_dcache(pud, PAGE_SIZE);
	flush_dcache(pud2, PAGE_SIZE);

	asm volatile("dsb sy; isb" ::: "memory");
	asm volatile("msr daifset, #0xf" ::: "memory");
	/* Ensure TTBR0 walks are enabled (EPD0=0) and switch TTBR0_EL1 to our 1:1 table */
	tcr &= ~(1ULL << 7);  /* clear EPD0 */
	tcr &= ~(1ULL << 22); /* clear A1 (ASID from TTBR0) */
	asm volatile(
		"msr tcr_el1, %1\n"
		"msr ttbr0_el1, %0\n"
		"isb\n"
		"tlbi vmalle1\n"
		"dsb sy\n"
		"isb\n"
		"ic iallu\n"
		"dsb sy\n"
		"isb\n"
		: : "r"((u64)JUMP_PGD_PA), "r"(tcr) : "memory");

	stub_fn = (void (*)(unsigned long))JUMP_STUB_PA;
	stub_fn(entry);
	for (;;)
		asm volatile("wfe");
}
