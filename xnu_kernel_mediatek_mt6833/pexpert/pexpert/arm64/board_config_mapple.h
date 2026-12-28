#ifdef ARM64_BOARD_CONFIG_MT6833
#include <pexpert/arm64/MT6833.h>

#define MAX_L2_CLINE                   6
#define MAX_CPUS                       8
#define MAX_CPU_CLUSTERS               1
#define CORE_NCTRS                     8

/*
 * Safe initial bring-up boot-args for camellia (MT6833):
 * - No storage writes (mp_ufsrw=0 mp_rootrw=0)
 * - No PMIC/DVFS/thermal/GPU/Wi-Fi/BT/audio actions until each block is verified
 * - Console & USB link enabled for live early-boot diagnostics
 */
#define MAPPLE_BOARD_BOOT_ARGS \
	"serial=3 debug=0x14e keepsyms=1 -v cpus=1 mp_conlog=1 mp_fb_noconsole=0 " \
	"mp_ufslun=2 mp_ufsrw=0 mp_rootrw=0 mp_cpufreq=0 mp_therm=0 mp_gpu=0 " \
	"mp_wifi=0 mp_bt_steps=0 mp_audio_steps=0 mp_touch=0 mp_keys=0 " \
	"mp_usblink=3 mp_usblink_std=0 mp_usblink_park=1"

#endif /* ARM64_BOARD_CONFIG_MT6833 */
