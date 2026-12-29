/*
 * mt6833_shim: bare-metal Open Mapple XNU 11215 loader for Redmi Note 10T 5G (camellia).
 * Loaded at 0xA0000000 by uefi_jump.ko (MMU off, D-cache off, secondary CPUs stopped).
 * Reads MAPPLEPL payload at 0x98000000, copies flat XNU segments into the verified
 * clean, 32 MiB-aligned contiguous DRAM window 0xC0000000..0xFDF00000 (991 MiB;
 * /pram panic log sits at 0xFDF00000..0xFE000000, matching camellia's adt.py),
 * wakes GICv3 redistributor, seeds /chosen/random-seed from cntpct_el0, builds
 * XNU boot_args pointing Video.v_baseAddr at our linear uncompressed 1088x2400
 * BGRX framebuffer (0x9C000000), sets memSizeActual=0 (xnu-11215 requirement),
 * logs every step to ramoops (0x4811F000), and jumps to XNU entry_pa!
 */
#include <stdint.h>

#define PAYLOAD_PA       0x98000000UL
#define PAYLOAD_MAX      0x04000000UL  /* 64 MiB window [0x98000000..0x9C000000) */
#define XNU_PHYS_BASE    0xC0000000UL  /* 32 MiB aligned, matches live /proc/iomem */
#define XNU_MEM_SIZE     0x7E000000UL  /* 2016 MiB [0xC0000000..0x13E000000); /pram & DPM carved out via MPHOLES1 */
#define MAPPLE_HOLES_OFF 0x2000UL      /* boot_args page offset read by XNU arm_vm_init.c */

struct mapple_holes {
	char     magic[8];             /* "MPHOLES1" */
	uint32_t count, pad;
	uint64_t range[4][2];          /* [base, end), sorted, 16 KiB aligned */
};

#define FB_BASE          0x9C000000UL
#define FB_WIDTH         1080U
#define FB_HEIGHT        2400U
#define FB_STRIDE        4352U         /* 1088 * 4 bytes, linear BGRX8888 */

#define TOPRGU_MODE      0x10007000UL
#define WDT_MODE_KEY     0x22000000U
#define GICR_BASE        0x0C040000UL
#define GICR_WAKER       0x0014UL
#define GICR_SGI         0x10000UL

#define RAMOOPS_CONSOLE  0x4811F000UL
#define RAMOOPS_SIG      0x43474244U
#define RAMOOPS_MAX      (0x40000U - 12U)
#define PAGE_16K         0x4000UL

#define rsr(r) ({ uint64_t _v; __asm__ volatile("mrs %0, " r : "=r"(_v)); _v; })
#define dsb()  __asm__ volatile("dsb sy" ::: "memory")
#define isb()  __asm__ volatile("isb" ::: "memory")
static inline uint32_t rd32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

struct payload_seg {
	uint64_t vmaddr, vmsize, file_off, file_size;
};

struct payload_hdr {
	char magic[8];
	uint32_t version, nsegs;
	uint64_t virt_base, entry_va, adt_off, adt_size, kernel_end;
	uint64_t phys_base, mem_size;
};

struct ba_video {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};

struct boot_args_head {
	uint16_t Revision, Version;
	uint64_t virtBase, physBase, memSize, topOfKernelData;
	struct ba_video Video;
	uint32_t machineType;
	uint64_t deviceTreeP;
	uint32_t deviceTreeLength;
};

_Static_assert(__builtin_offsetof(struct payload_hdr, mem_size) + 8 == 0x48, "payload header layout");
_Static_assert(__builtin_offsetof(struct boot_args_head, Video) == 40, "boot_args Video offset");
_Static_assert(__builtin_offsetof(struct boot_args_head, deviceTreeLength) + 4 == 108, "boot_args cmdline offset");

static uint32_t rpos;
static void rlog_init(void)
{
	volatile uint32_t *h = (volatile uint32_t *)RAMOOPS_CONSOLE;
	h[0] = RAMOOPS_SIG; h[1] = 0; h[2] = 0; rpos = 0; dsb();
}
static void rlog_putc(char c)
{
	if (rpos < RAMOOPS_MAX)
		((volatile uint8_t *)(RAMOOPS_CONSOLE + 12UL))[rpos++] = (uint8_t)c;
}
static void rlog_flush(void)
{
	volatile uint32_t *h = (volatile uint32_t *)RAMOOPS_CONSOLE;
	h[1] = rpos; h[2] = rpos; dsb();
}
static void rlog_str(const char *s) { while (*s) rlog_putc(*s++); }
static void rlog_hex(uint64_t v)
{
	static const char h[] = "0123456789abcdef";
	rlog_str("0x");
	for (int i = 60; i >= 0; i -= 4) rlog_putc(h[(v >> i) & 0xf]);
}
static void rlog_kv(const char *k, uint64_t v)
{
	rlog_str("[mt6833-shim] "); rlog_str(k); rlog_str("="); rlog_hex(v); rlog_putc('\n'); rlog_flush();
}
static void rlog_msg(const char *s)
{
	rlog_str("[mt6833-shim] "); rlog_str(s); rlog_putc('\n'); rlog_flush();
}

static void fb_bar(uint32_t y0, uint32_t h, uint32_t color)
{
	volatile uint32_t *p = (volatile uint32_t *)FB_BASE;
	for (uint32_t y = y0; y < y0 + h && y < FB_HEIGHT; y++) {
		volatile uint32_t *row = p + y * (FB_STRIDE / 4);
		for (uint32_t x = 0; x < FB_WIDTH; x++)
			row[x] = color;
	}
	dsb();
}

/* MMU off: Device memory requires aligned accesses. */
static void copy64(uintptr_t dst, uintptr_t src, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	volatile const uint64_t *s = (volatile const uint64_t *)src;
	for (uint64_t i = 0; i < (n + 7) / 8; i++)
		d[i] = s[i];
}

static void zero64(uintptr_t dst, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	for (uint64_t i = 0; i < (n + 7) / 8; i++)
		d[i] = 0;
}

static uint64_t cntpct(void)
{
	uint64_t v;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
	return v;
}

static int eq_str(const volatile uint8_t *a, const char *b)
{
	for (unsigned i = 0; ; i++) {
		if (a[i] != (uint8_t)b[i])
			return 0;
		if (b[i] == 0)
			return 1;
	}
}

/* Swap cpu0.reg with whichever cpuN matches our live MPIDR_EL1 (Aff1:Aff0) so
 * XNU's boot CPU (state="running", cpu0) always matches the real running core! */
static void adt_match_boot_cpu(volatile uint8_t *adt, uint32_t adt_size)
{
	uint32_t boot_aff = (uint32_t)(rsr("mpidr_el1") & 0xffffULL);
	if (boot_aff == 0 || adt_size < 16)
		return;
	/* Recursive-free walk over direct children of root to find "cpus". */
	uint32_t off = 0;
	uint32_t rprops = *(volatile uint32_t *)(adt + off); off += 4;
	uint32_t rkids  = *(volatile uint32_t *)(adt + off); off += 4;
	for (uint32_t i = 0; i < rprops && off + 36 <= adt_size; i++) {
		uint32_t len = *(volatile uint32_t *)(adt + off + 32);
		off += 36 + ((len + 3U) & ~3U);
	}
	for (uint32_t k = 0; k < rkids && off + 8 <= adt_size; k++) {
		uint32_t np = *(volatile uint32_t *)(adt + off); off += 4;
		uint32_t nc = *(volatile uint32_t *)(adt + off); off += 4;
		int is_cpus = 0;
		for (uint32_t i = 0; i < np && off + 36 <= adt_size; i++) {
			const volatile uint8_t *key = adt + off;
			uint32_t len = *(volatile uint32_t *)(adt + off + 32);
			const volatile uint8_t *val = adt + off + 36;
			if (eq_str(key, "name") && eq_str(val, "cpus"))
				is_cpus = 1;
			off += 36 + ((len + 3U) & ~3U);
		}
		if (is_cpus) {
			volatile uint32_t *cpu0_reg = 0;
			volatile uint32_t *match_reg = 0;
			for (uint32_t c = 0; c < nc && off + 8 <= adt_size; c++) {
				uint32_t cnp = *(volatile uint32_t *)(adt + off); off += 4;
				uint32_t cnc = *(volatile uint32_t *)(adt + off); off += 4;
				(void)cnc;
				volatile uint32_t *regp = 0;
				for (uint32_t j = 0; j < cnp && off + 36 <= adt_size; j++) {
					const volatile uint8_t *key = adt + off;
					uint32_t len = *(volatile uint32_t *)(adt + off + 32);
					volatile uint8_t *val = adt + off + 36;
					if (eq_str(key, "reg") && len == 4)
						regp = (volatile uint32_t *)val;
					off += 36 + ((len + 3U) & ~3U);
				}
				if (regp) {
					if (c == 0) cpu0_reg = regp;
					if (*regp == boot_aff) match_reg = regp;
				}
			}
			if (cpu0_reg && match_reg && cpu0_reg != match_reg) {
				uint32_t tmp = *cpu0_reg;
				*cpu0_reg = *match_reg;
				*match_reg = tmp;
				rlog_kv("boot_cpu_aff_patched", boot_aff);
			}
			return;
		}
		/* Skip subtree of non-"cpus" root child. */
		uint32_t pending = nc;
		while (pending > 0 && off + 8 <= adt_size) {
			pending--;
			uint32_t snp = *(volatile uint32_t *)(adt + off); off += 4;
			uint32_t snc = *(volatile uint32_t *)(adt + off); off += 4;
			pending += snc;
			for (uint32_t j = 0; j < snp && off + 36 <= adt_size; j++) {
				uint32_t len = *(volatile uint32_t *)(adt + off + 32);
				off += 36 + ((len + 3U) & ~3U);
			}
		}
	}
}

/* Locate /chosen/random-seed in serialized ADT and mix in fresh cntpct_el0 entropy. */
static void adt_seed_random(volatile uint8_t *adt, uint32_t adt_size, uint64_t t0, uint64_t t1)
{
	if (adt_size < 16)
		return;
	uint32_t off = 0;
	uint32_t root_props = *(volatile uint32_t *)(adt + off); off += 4;
	uint32_t root_kids  = *(volatile uint32_t *)(adt + off); off += 4;
	for (uint32_t i = 0; i < root_props && off + 36 <= adt_size; i++) {
		uint32_t len = *(volatile uint32_t *)(adt + off + 32);
		off += 36 + ((len + 3U) & ~3U);
	}
	if (root_kids == 0 || off + 8 > adt_size)
		return;
	uint32_t c_props = *(volatile uint32_t *)(adt + off); off += 4;
	off += 4; /* nChildren */
	int is_chosen = 0;
	for (uint32_t i = 0; i < c_props && off + 36 <= adt_size; i++) {
		const volatile uint8_t *k = adt + off;
		uint32_t len = *(volatile uint32_t *)(adt + off + 32);
		volatile uint8_t *val = adt + off + 36;
		if (off + 36 + len > adt_size)
			return;
		if (eq_str(k, "name") && eq_str(val, "chosen"))
			is_chosen = 1;
		else if (is_chosen && eq_str(k, "random-seed") && len >= 16) {
			uint64_t state = t0 ^ (t1 << 13) ^ 0x9E3779B97F4A7C15ULL;
			for (uint32_t j = 0; j < len; j++) {
				state ^= state >> 12;
				state ^= state << 25;
				state ^= state >> 27;
				val[j] = (uint8_t)((state * 0x2545F4914F6CDD1DULL) >> 56);
			}
			rlog_kv("random_seed_len", len);
			return;
		}
		off += 36 + ((len + 3U) & ~3U);
	}
}

static void dcache_civac_range(uintptr_t start, uint64_t size)
{
	uint64_t ctr = rsr("ctr_el0");
	uint64_t step = 4ULL << ((ctr >> 16) & 0xfULL);
	if (step < 16 || step > 256)
		step = 64;
	uintptr_t end = start + size;
	uintptr_t addr = start & ~(step - 1);
	for (; addr < end; addr += step)
		__asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
	dsb();
	isb();
}

static void gicr_wake_and_clear(void)
{
	/* Disable, clear-pending, and clear-active ALL leftover Android SPIs on GICD,
	 * then wake and clear ALL GICv3 redistributors (CPU 0..7) so stale Linux IRQs
	 * cannot storm CPU 0 or secondary cores when XNU enables interrupts (DAIFClr). */
	const uintptr_t gicd = 0x0C000000UL;
	uint32_t dtyper = rd32(gicd + 0x0004);
	unsigned nregs = (dtyper & 0x1fU) + 1U;
	if (nregs > 32U) nregs = 32U;
	for (unsigned r = 1; r < nregs; r++) {
		wr32(gicd + 0x0180 + 4U * r, 0xffffffffU); /* ICENABLERn */
		wr32(gicd + 0x0280 + 4U * r, 0xffffffffU); /* ICPENDRn */
		wr32(gicd + 0x0380 + 4U * r, 0xffffffffU); /* ICACTIVERn */
	}
	for (unsigned t = 0; t < 1000000; t++) {
		if (!(rd32(gicd + 0x0000) & (1U << 31)))
			break;
	}
	dsb();
	rlog_kv("gicd_cleared_regs", nregs);

	for (unsigned i = 0; i < 8; i++) {
		uintptr_t rd = GICR_BASE + i * 0x20000UL;
		uint64_t typer = ((uint64_t)rd32(rd + 0x0c) << 32) | rd32(rd + 0x08);
		uint32_t w = rd32(rd + GICR_WAKER);
		wr32(rd + GICR_WAKER, w & ~(1U << 1));
		for (unsigned t = 0; t < 1000000; t++) {
			if (!(rd32(rd + GICR_WAKER) & (1U << 2)))
				break;
		}
		wr32(rd + GICR_SGI + 0x180, 0xffffffffU); /* ICENABLER0 */
		wr32(rd + GICR_SGI + 0x280, 0xffffffffU); /* ICPENDR0 */
		wr32(rd + GICR_SGI + 0x380, 0xffffffffU); /* ICACTIVER0 */
		if (i == 0)
			rlog_kv("gicr_woken", rd);
		if (typer & 0x10)
			break;
	}
	dsb();
}

void shim_exc(uint64_t slot)
{
	fb_bar(0, FB_HEIGHT, 0xFFCC0000U); /* red = shim exception */
	rlog_msg("SHIM EXCEPTION!");
	rlog_kv("slot", slot);
	rlog_kv("esr_el1", rsr("esr_el1"));
	rlog_kv("elr_el1", rsr("elr_el1"));
	rlog_kv("far_el1", rsr("far_el1"));
	for (;;) __asm__ volatile("wfe");
}

typedef void (*xnu_entry_t)(uint64_t boot_args_pa);

void shim_main(void)
{
	uint64_t t0 = cntpct();
	/* Disable watchdog during bring-up so we can read XNU output on screen. */
	wr32(TOPRGU_MODE, (rd32(TOPRGU_MODE) & ~1U & 0x00ffffffU) | WDT_MODE_KEY);
	rlog_init();
	rlog_msg("=== Open Mapple mt6833_shim (RAM-only XNU 11215 loader) ===");
	fb_bar(0, FB_HEIGHT, 0xFF002244U); /* dark navy = shim entered */
	fb_bar(0, 80, 0xFF00CC44U);        /* green top bar = alive */

	/* Clean leftover Android OVL overlay/extended layers (notifications, lock icon,
	 * gesture pill) and force AFBC off + linear stride 4352 on the 0x9C000000 OVL. */
	{
		static const uintptr_t ovls[2] = { 0x14005000UL, 0x14006000UL };
		for (int i = 0; i < 2; i++) {
			uintptr_t b = ovls[i];
			uint32_t en = rd32(b + 0x00c);
			if (!(en & 1u)) continue;
			uint32_t src = rd32(b + 0x02c);
			uint32_t ext = rd32(b + 0x324);
			uint32_t dp  = rd32(b + 0x024);
			uint32_t con = rd32(b + 0x030);
			uint32_t adr = rd32(b + 0xf40);
			rlog_kv(i ? "ovl2l_src" : "ovl0_src", src);
			rlog_kv(i ? "ovl2l_ext" : "ovl0_ext", ext);
			rlog_kv(i ? "ovl2l_dp"  : "ovl0_dp",  dp);
			rlog_kv(i ? "ovl2l_adr" : "ovl0_adr", adr);
			if (ext) wr32(b + 0x324, 0u);          /* drop extended overlay layers */
			if (adr == FB_BASE) {
				wr32(b + 0x02c, 1u);               /* layer 0 only */
				wr32(b + 0x024, dp & ~(1u << 4));  /* AFBC off (linear!) */
				wr32(b + 0x030, con & ~(1u << 8)); /* opaque (alpha off) */
				wr32(b + 0x038, (FB_HEIGHT << 16) | FB_WIDTH);
				wr32(b + 0x03c, 0u);
				wr32(b + 0x040, 0u);
				wr32(b + 0x044, FB_STRIDE);
			} else if (src & ~1u) {
				wr32(b + 0x02c, src & 1u);         /* drop extra overlay layers 1..3 */
			}
		}
		/* Kick DISP_MUTEX0 only if already enabled? Leave VSYNC shadow commit safe. */
		rlog_kv("m4u_pt", rd32(0x14016000UL + 0x000));
		rlog_kv("larb0_p0", rd32(0x14003000UL + 0x380));
		rlog_kv("larb1_p0", rd32(0x14004000UL + 0x380));
		dsb();
	}

	gicr_wake_and_clear();

	const struct payload_hdr *p = (const struct payload_hdr *)PAYLOAD_PA;
	static const char want[8] = {'M','A','P','P','L','E','P','L'};
	for (int i = 0; i < 8; i++) {
		if (p->magic[i] != want[i]) {
			fb_bar(100, 120, 0xFFFF6600U); /* orange = no payload */
			rlog_msg("ERROR: no MAPPLEPL payload at 0x98000000!");
			for (;;) __asm__ volatile("wfe");
		}
	}
	uint32_t line_len = (p->version == 2) ? 1024U : (p->version == 1) ? 608U : 0U;
	rlog_kv("payload_ver", p->version);
	rlog_kv("nsegs", p->nsegs);
	rlog_kv("virt_base", p->virt_base);
	rlog_kv("entry_va", p->entry_va);
	rlog_kv("kernel_end", p->kernel_end);
	rlog_kv("hdr_phys_base", p->phys_base);
	rlog_kv("hdr_mem_size", p->mem_size);
	if (!line_len || (p->adt_off & 7) || p->adt_off + p->adt_size > PAYLOAD_MAX || p->nsegs > 64) {
		fb_bar(100, 120, 0xFFFF00FFU); /* magenta = bad payload header */
		rlog_msg("ERROR: bad payload header or bounds");
		for (;;) __asm__ volatile("wfe");
	}

	uint64_t phys_base = XNU_PHYS_BASE;
	uint64_t mem_size  = XNU_MEM_SIZE;
	/* Always expose full 2016 MiB [0xC0000000..0x13E000000) with /pram and DPM-reserved
	 * carved out via MPHOLES1 (verified against live phone_dump/iomem.txt). */
	if (p->phys_base == XNU_PHYS_BASE && p->mem_size > XNU_MEM_SIZE && p->mem_size <= 0x7E000000UL)
		mem_size = p->mem_size;
	/* CRITICAL FIX (caught by 10/10 green squares + instr=0 at mov w11,#0!):
	 * Android's other 7 cores were halted by smp_send_stop() with dirty L1/L2/L3
	 * cache lines for XNU RAM. Evict ALL clean System RAM windows to PoC BEFORE
	 * copying XNU so turning SCTLR_EL1.C=1 on never sees stale Android zeros!
	 * Skip 0xFFE60000..0xFFFF0000 (DPM-reserved). */
	fb_bar(200, 30, 0xFFFFFF00U); /* thin yellow stripe = evicting stale caches */
	dcache_civac_range(PAYLOAD_PA, 0x02000000UL);    /* payload 32 MiB */
	dcache_civac_range(0xC0000000UL, 0x3FE60000UL);  /* 0xC0000000..0xFFE60000 */
	dcache_civac_range(0x100000000UL, 0x3E000000UL); /* 0x100000000..0x13E000000 */
	fb_bar(200, 30, 0xFF00CC44U); /* turns green once cache eviction finishes */

	uint64_t pa_of_va_base = phys_base - p->virt_base;

	const struct payload_seg *segs = (const struct payload_seg *)(PAYLOAD_PA + 0x48UL + line_len);
	for (uint32_t i = 0; i < p->nsegs; i++) {
		if (segs[i].file_off + segs[i].file_size > PAYLOAD_MAX) {
			rlog_msg("ERROR: segment exceeds payload window");
			for (;;) __asm__ volatile("wfe");
		}
		uintptr_t dst = segs[i].vmaddr + pa_of_va_base;
		if (dst < phys_base || dst + segs[i].vmsize > phys_base + mem_size) {
			rlog_kv("bad_seg_dst", dst);
			for (;;) __asm__ volatile("wfe");
		}
		copy64(dst, PAYLOAD_PA + segs[i].file_off, segs[i].file_size);
		if (segs[i].vmsize > segs[i].file_size) {
			uint64_t fsz = (segs[i].file_size + 7ULL) & ~7ULL;
			zero64(dst + fsz, segs[i].vmsize - fsz);
		}
	}
	fb_bar(100, 80, 0xFF00AAFFU); /* cyan bar = segments copied */
	rlog_msg("XNU segments copied cleanly!");

	/* Verify ALL 10 XNU segments against their build-time FNV-64 hashes!
	 * Draws 10 squares at y=300: GREEN = bit-exact, RED = corrupted! */
	{
		static const uint64_t want_fnv[10] = {
			0xf6add020c3328276ULL, 0x76e4984ec0f5c143ULL,
			0xb22cc1afd208db52ULL, 0x936999c44934fa3fULL,
			0x638c5aa8b67112a1ULL, 0xbb620292f77483a3ULL,
			0x86ba41f6d831aa03ULL, 0x9e78562731d8ed22ULL,
			0xccb64b05cf60b2b0ULL, 0x6eac6127a796969fULL,
		};
		int any_bad = 0;
		for (uint32_t i = 0; i < p->nsegs && i < 10; i++) {
			uintptr_t dst = segs[i].vmaddr + pa_of_va_base;
			const volatile uint64_t *sp = (const volatile uint64_t *)dst;
			uint64_t h = 0xcbf29ce484222325ULL;
			for (uint32_t wi = 0; wi < (segs[i].file_size / 8U); wi++)
				h = (h ^ sp[wi]) * 0x100000001b3ULL;
			int ok = (h == want_fnv[i]);
			if (!ok) {
				any_bad = 1;
				rlog_kv("BAD_SEG", i);
				rlog_kv("GOT_FNV", h);
			}
			volatile uint32_t *fb = (volatile uint32_t *)FB_BASE;
			uint32_t col = ok ? 0xFF00FF66U : 0xFFFF0000U;
			for (uint32_t y = 1000; y < 1080; y++) {
				for (uint32_t x = 20 + i * 100; x < 100 + i * 100; x++)
					fb[y * (FB_STRIDE / 4) + x] = col;
			}
		}
		dsb();
		if (any_bad) {
			for (;;) __asm__ volatile("wfe");
		}
	}

	uintptr_t adt_pa = p->kernel_end + pa_of_va_base;
	uintptr_t ba_pa  = (adt_pa + p->adt_size + PAGE_16K - 1) & ~(PAGE_16K - 1);
	uintptr_t top    = ba_pa + PAGE_16K;
	if (adt_pa < phys_base || top > phys_base + mem_size) {
		rlog_kv("bad_top", top);
		for (;;) __asm__ volatile("wfe");
	}
	copy64(adt_pa, PAYLOAD_PA + p->adt_off, p->adt_size);
	adt_seed_random((volatile uint8_t *)adt_pa, (uint32_t)p->adt_size, t0, cntpct());
	adt_match_boot_cpu((volatile uint8_t *)adt_pa, (uint32_t)p->adt_size);

	zero64(ba_pa, PAGE_16K);
	volatile struct boot_args_head *ba = (volatile struct boot_args_head *)ba_pa;
	ba->Revision = 2;
	ba->Version = 2;
	ba->virtBase = p->virt_base;
	ba->physBase = phys_base;
	ba->memSize = mem_size;
	ba->topOfKernelData = top;
	ba->Video.v_baseAddr = FB_BASE;
	ba->Video.v_display = 1;
	ba->Video.v_rowBytes = FB_STRIDE;
	ba->Video.v_width = FB_WIDTH;
	ba->Video.v_height = FB_HEIGHT;
	ba->Video.v_depth = 32;
	ba->machineType = 0;
	ba->deviceTreeP = adt_pa - pa_of_va_base; /* virtual addr inside XNU! */
	ba->deviceTreeLength = (uint32_t)p->adt_size;

	const volatile char *src_line = (const volatile char *)(PAYLOAD_PA + 0x48UL);
	volatile char *dst_line = (volatile char *)(ba_pa + 108UL);
	for (uint32_t i = 0; i < line_len - 1 && src_line[i]; i++)
		dst_line[i] = src_line[i];

	/* xnu-11215 derives memSizeActual itself when passed 0 (see mapple_loader/shim/loader.c). */
	uint32_t flags_off = (108U + line_len + 7U) & ~7U;
	volatile uint64_t *tail = (volatile uint64_t *)(ba_pa + flags_off);
	tail[0] = 0;                                         /* bootFlags */
	tail[1] = (p->version == 2) ? 0UL : mem_size;        /* memSizeActual */

	/* Carve out /pram (0xFDF00000..0xFE000000) and live DPM-reserved (0xFFE60000..0xFFFF0000)
	 * so XNU safely uses ~2013 MiB of RAM across [0xC0000000..0x13E000000)! */
	volatile struct mapple_holes *mh = (volatile struct mapple_holes *)(ba_pa + MAPPLE_HOLES_OFF);
	for (int i = 0; i < 8; i++)
		mh->magic[i] = "MPHOLES1"[i];
	mh->count = 2U;
	mh->pad = 0U;
	mh->range[0][0] = 0x0FDF00000ULL; mh->range[0][1] = 0x0FE000000ULL; /* /pram */
	mh->range[1][0] = 0x0FFE60000ULL; mh->range[1][1] = 0x0FFFF0000ULL; /* DPM-reserved */

	uintptr_t entry_pa = p->entry_va + pa_of_va_base;
	rlog_kv("phys_base", phys_base);
	rlog_kv("mem_size", mem_size);
	rlog_kv("adt_pa", adt_pa);
	rlog_kv("ba_pa", ba_pa);
	rlog_kv("top", top);
	rlog_kv("entry_pa", entry_pa);
	rlog_msg("JUMPING TO OPEN MAPPLE XNU 11215...");
	fb_bar(200, 80, 0xFFFFFFFFU); /* white bar = jumping to XNU! */

	dsb();
	dcache_civac_range(XNU_PHYS_BASE, (top - XNU_PHYS_BASE + 0xfffUL) & ~0xfffUL);
	__asm__ volatile("tlbi vmalle1; dsb sy; isb; ic iallu; dsb sy; isb" ::: "memory");
	((xnu_entry_t)entry_pa)(ba_pa);
	for (;;) __asm__ volatile("wfe");
}
