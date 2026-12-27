/*
 * 21 merged 16 KiB-aligned reserved-memory holes verified from live /sys/firmware/fdt
 * on Xiaomi Redmi Note 10T 5G (camellia, M2103K19C, 4 GiB LPDDR4X at 0x40000000).
 * Total reserved: 377.98 MiB. Remaining free DRAM: 3718.02 MiB.
 *
 * CRITICAL: Never map or touch 0x48C00000..0x48E00000 (ATF reserved, EMI MPU guarded).
 */
#ifndef CAMELLIA_HOLES_H
#define CAMELLIA_HOLES_H

#include <stdint.h>

#define CAMELLIA_DRAM_BASE 0x40000000ULL
#define CAMELLIA_DRAM_END  0x140000000ULL
#define CAMELLIA_NUM_HOLES 21

static const uint64_t camellia_holes[CAMELLIA_NUM_HOLES][2] = {
	{ 0x048080000ULL, 0x048180000ULL }, /* aee_debug_kinfo, pstore/ramoops, minirdump */
	{ 0x048C00000ULL, 0x048E00000ULL }, /* atf-reserved */
	{ 0x070000000ULL, 0x075000000ULL }, /* tee-reserved */
	{ 0x077FF0000ULL, 0x078000000ULL }, /* SPM-reserved */
	{ 0x07BA10000ULL, 0x07E844000ULL }, /* framebuffer, tee_ree, tee-secmem, gz-log */
	{ 0x07E900000ULL, 0x07FE00000ULL }, /* MCUPM-reserved, gz */
	{ 0x07FEB0000ULL, 0x07FFB0000ULL }, /* SSPM-reserved */
	{ 0x07FFBC000ULL, 0x080000000ULL }, /* log_store, emi_mbist_buf */
	{ 0x086000000ULL, 0x088960000ULL }, /* ap_md_c_smem */
	{ 0x08A000000ULL, 0x08A1B0000ULL }, /* ap_md_nc_smem */
	{ 0x08C000000ULL, 0x08E0D0000ULL }, /* md_mem_usage, drdi_memory */
	{ 0x08F000000ULL, 0x08F150000ULL }, /* md_mem_usage */
	{ 0x090000000ULL, 0x097710000ULL }, /* md_mem_usage */
	{ 0x0A7BD0000ULL, 0x0A9300000ULL }, /* md_mem_usage */
	{ 0x0B9400000ULL, 0x0B9800000ULL }, /* SCP-reserved */
	{ 0x0BFC00000ULL, 0x0BFC20000ULL }, /* tee_log_reserved */
	{ 0x0BFD00000ULL, 0x0BFD80000ULL }, /* PICACHU */
	{ 0x0BFE00000ULL, 0x0BFE40000ULL }, /* atf-log-reserved */
	{ 0x0BFF70000ULL, 0x0C0000000ULL }, /* ccci_tag_mem, atf-ramdump-reserved */
	{ 0x0FFE60000ULL, 0x0FFFF0000ULL }, /* DPM-reserved */
	{ 0x13FFFC000ULL, 0x140000000ULL }, /* dramc-rk0 */
};

#endif /* CAMELLIA_HOLES_H */
