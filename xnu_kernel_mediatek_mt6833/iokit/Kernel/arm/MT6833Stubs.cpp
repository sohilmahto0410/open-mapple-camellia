/*
 * Minimal MT6833 (camellia) bring-up stubs for symbols normally provided by
 * MT6781-specific drivers (pwrap/PMIC/RTC/UFS/SCP) and the console mute flag.
 * Keeping mapple_console_muted = 0 enables XNU's early fbcon text output on
 * our linear uncompressed framebuffer (0x9C000000, stride 4352).
 * All stubs are marked weak so real MT6833 drivers replace them seamlessly.
 */
#include <stddef.h>
#include <stdint.h>

#define WEAK __attribute__((weak))

extern "C" {

WEAK int mapple_console_muted = 0;

WEAK int
mapple_rtc_read(uint64_t *secs)
{
	if (secs) {
		*secs = 0;
	}
	return -1;
}

WEAK void
mapple_ufs_flush_last(void)
{
}

WEAK void
mapple_ufs_safe_clear(void)
{
}

WEAK void
mtk_pmic_poweroff(void)
{
}

WEAK int
mtk_pwrap_read(uint32_t addr, uint32_t *value)
{
	(void)addr;
	if (value) {
		*value = 0;
	}
	return -1;
}

WEAK int
mtk_pwrap_write_gauge(uint32_t addr, uint32_t mask, uint32_t value)
{
	(void)addr;
	(void)mask;
	(void)value;
	return -1;
}

WEAK void
mtk_scp_sensor_set(uint8_t type, uint32_t period_us, uint32_t latency_us)
{
	(void)type;
	(void)period_us;
	(void)latency_us;
}

static void
mt6833_reply_absent(char *out, size_t len)
{
	const char *msg = "not in this kernel\n";
	size_t i = 0;
	if (!out || len == 0) {
		return;
	}
	while (msg[i] && i + 1 < len) {
		out[i] = msg[i];
		i++;
	}
	out[i] = '\0';
}

WEAK void
mapple_touch_link(char *out, size_t len)
{
	mt6833_reply_absent(out, len);
}

WEAK void
mapple_disp_link(const char *args, char *out, size_t len)
{
	(void)args;
	mt6833_reply_absent(out, len);
}

WEAK int
mapple_i2c_xfer_bus(uint32_t bus, uint8_t addr, const uint8_t *wbuf,
    uint32_t wlen, uint8_t *rbuf, uint32_t rlen)
{
	(void)bus; (void)addr; (void)wbuf; (void)wlen; (void)rbuf; (void)rlen;
	return -1;
}

WEAK int
mapple_i2c_xfer(uint8_t addr, const uint8_t *wbuf, uint32_t wlen,
    uint8_t *rbuf, uint32_t rlen)
{
	return mapple_i2c_xfer_bus(0, addr, wbuf, wlen, rbuf, rlen);
}

WEAK int
mapple_ufs_read_part(const char *name, uint64_t off, void *buf, uint32_t len,
    uint64_t *sizep)
{
	(void)name; (void)off; (void)buf; (void)len;
	if (sizep) {
		*sizep = 0;
	}
	return -1;
}

/*
 * Lockless 128 KiB RAM console ring buffer so usb_link.c streams live boot logs
 * over USB on MT6833 even without MAPPLE_UFS_ROOT (strictly RAM-only).
 */
#define MT6833_LOG_SIZE (128u * 1024u)
static char g_mt6833_log_ring[MT6833_LOG_SIZE];
static uint64_t g_mt6833_log_total = 0;

WEAK void
mapple_log_append(const char *c, int size)
{
	if (!c || size <= 0) {
		return;
	}
	uint64_t at = __atomic_fetch_add(&g_mt6833_log_total, (uint64_t)size, __ATOMIC_RELAXED);
	for (int i = 0; i < size; i++) {
		g_mt6833_log_ring[(at + (uint64_t)i) % MT6833_LOG_SIZE] = c[i];
	}
}

WEAK uint32_t
mapple_log_copy(uint64_t *pos, char *out, uint32_t max)
{
	if (!pos || !out || max == 0) {
		return 0;
	}
	uint64_t total = __atomic_load_n(&g_mt6833_log_total, __ATOMIC_RELAXED);
	if (total - *pos > MT6833_LOG_SIZE) {
		*pos = total - MT6833_LOG_SIZE;
	}
	uint64_t avail = total - *pos;
	uint32_t n = (avail < max) ? (uint32_t)avail : max;
	for (uint32_t i = 0; i < n; i++) {
		out[i] = g_mt6833_log_ring[(*pos + i) % MT6833_LOG_SIZE];
	}
	*pos += n;
	return n;
}

WEAK uint64_t
mapple_log_position(void)
{
	return __atomic_load_n(&g_mt6833_log_total, __ATOMIC_RELAXED);
}

WEAK void
mt6781_cpufreq_boost_stats(int *on, uint64_t *starts, uint64_t *ms, uint64_t *signals)
{
	if (on) *on = 0;
	if (starts) *starts = 0;
	if (ms) *ms = 0;
	if (signals) *signals = 0;
}

WEAK unsigned
mt6781_fmeter_mhz(int ckgen, unsigned id)
{
	(void)ckgen; (void)id;
	return 0;
}

WEAK void
mt6781_cpufreq_gpu_signal(int src)
{
	(void)src;
}

WEAK void
mtk_gpu_probe_link(const char *args, char *out, size_t len)
{
	(void)args;
	mt6833_reply_absent(out, len);
}

WEAK int
mt6359_read_pmic(uint16_t addr, uint16_t *out)
{
	(void)addr;
	if (out) *out = 0;
	return -1;
}

} /* extern "C" */
