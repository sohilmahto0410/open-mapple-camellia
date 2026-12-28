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

WEAK void
mapple_touch_link(char *out, size_t len)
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

} /* extern "C" */
