/*
 * MT6833 (camellia): Novatek NT36672C SPI4 touch controller ("novatek,NVT-ts-spi")
 * as a MappleHIDTouch service, driven over bit-banged SPI4 GPIOs (mode 0, MSB first).
 *
 * Verified from live M2103K19C DT & camellia kernel DTS:
 *   GPIO base:  0x10005000 (DIR=0x000, DOUT=0x100, DIN=0x200, MODE=0x300)
 *   SPI4_MI:    GPIO 12 (MISO)
 *   SPI4_MO:    GPIO 13 (MOSI)
 *   SPI4_CLK:   GPIO 97 (CLK)
 *   SPI4_CSB:   GPIO 98 (CS, active low)
 *   IRQ / EINT: GPIO 14 / EINT 14 (active low)
 *   RST:        GPIO 15 (LEFT ALONE — Android already loaded SRAM firmware!)
 *   EVENT_BUF:  0x21C00 (NT36672A/C standard 65-byte point report)
 *
 * Boot-args:
 *   mp_touch=0      off (default)
 *   mp_touch=1      enable (EINT 14 interrupt-driven + 150 ms stale lift)
 *   mp_touch=2      enable (10 ms polled mode — bypasses EINT if needed)
 *   mp_touch_log=1  log raw packets and finger down/up events
 */
#include <pexpert/arm64/board_config.h>

#if defined(ARM64_BOARD_CONFIG_MT6833)
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>

#include "MappleHIDTouch.h"

#define GPIO_PA             0x10005000ULL
#define GPIO_SPAN           0x1000ULL
#define SPI4_PA             0x11018000ULL
#define SPI4_SPAN           0x1000ULL
#define INFRA_PA            0x10001000ULL
#define INFRA_SPAN          0x1000ULL
#define INFRA_SW_CG_2_CLR   0x0A8u
#define INFRA_SW_CG_2_STA   0x0ACu
#define CLK_IFRAO_SPI4_BIT  (1u << 9)

#define SPI_CFG0            0x00u
#define SPI_CFG1            0x04u
#define SPI_TX_DATA         0x10u
#define SPI_RX_DATA         0x14u
#define SPI_CMD             0x18u
#define SPI_STATUS0         0x1Cu
#define SPI_PAD_SEL         0x24u
#define SPI_CFG2            0x28u
#define SPI_CMD_ACT         (1u << 0)
#define SPI_CMD_RST         (1u << 2)
#define SPI_CMD_SAMPLE_SEL  (1u << 6)
#define SPI_CMD_TXMSBF      (1u << 12)
#define SPI_CMD_RXMSBF      (1u << 13)
#define SPI_STATUS0_DONE    (1u << 0)
#define SPI_FIFO_BYTES      32u
#define SPI_TICKS           6u /* 109.2 MHz / 12 = 9.1 MHz (<= 9.6 MHz DT max), 26 MHz / 12 = 2.17 MHz */
#define GPIO_DIR_SET        0x004u
#define GPIO_DIR_CLR        0x008u
#define GPIO_DOUT_SET       0x104u
#define GPIO_DOUT_CLR       0x108u
#define GPIO_DIN            0x200u
#define GPIO_MODE           0x300u   /* 4 bits per pin, 8 pins per 0x10 stride */

#define NVT_MAX_FINGERS     10
#define NVT_POINT_BYTES     65
#define NVT_STALE_MS        150
#define NVT_POLL_MS         2
#define NVT_DEFAULT_BUF     0x22D00u
#define NVT_FW_PATH         "/private/var/root/nt36672c_tm_01_ts_fw.bin"
#define NVT_FW_MAX_BYTES    (192u * 1024u)
#define NVT_FW_CHUNK        4096u

/* NT36672C / NT36675_memory_map Phase-2 host-download registers (verified from live DT) */
#define NVT_SWRST_N8_ADDR       0x3F0FEu
#define NVT_SPI_RD_FAST_ADDR    0x3F310u
#define NVT_BOOT_RDY_ADDR       0x3F10Du
#define NVT_ILM_DES_ADDR        0x3F128u
#define NVT_DLM_DES_ADDR        0x3F12Cu
#define NVT_ILM_LEN_ADDR        0x3F118u
#define NVT_DLM_LEN_ADDR        0x3F130u
#define NVT_G_ILM_CRC_ADDR      0x3F100u
#define NVT_G_DLM_CRC_ADDR      0x3F104u
#define NVT_R_ILM_CRC_ADDR      0x3F120u
#define NVT_R_DLM_CRC_ADDR      0x3F124u
#define NVT_BLD_CRC_EN_ADDR     0x3F30Eu
#define NVT_BLD_ILM_DLM_CRC     0x3F133u

extern "C" int mt6833_nvt_read_fw(const char *path, uint8_t *buf, uint32_t max_len, uint32_t *out_len);

class NVTTS : public MappleHIDTouch {
	OSDeclareDefaultStructors(NVTTS);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOWorkLoop *getWorkLoop(void) const APPLE_KEXT_OVERRIDE;

protected:
	virtual OSString *getProduct() APPLE_KEXT_OVERRIDE { return OSString::withCString("NVT-ts-spi"); }
	virtual UInt32 getVendorID() APPLE_KEXT_OVERRIDE { return 0x0603; } /* Novatek */
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 0x3667; } /* NT36672C */

private:
	static void interruptOccurred(OSObject *owner, IOInterruptEventSource *src, int count);
	static void timerFired(OSObject *owner, IOTimerEventSource *src);

	inline void gpioSetMode(uint32_t pin, uint32_t func) {
		uint32_t off = GPIO_MODE + (pin / 8u) * 0x10u;
		uint32_t sh  = (pin % 8u) * 4u;
		volatile uint32_t *r = (volatile uint32_t *)(fGPIO + off);
		*r = (*r & ~(0xFu << sh)) | ((func & 0xFu) << sh);
	}
	inline void gpioMode0(uint32_t pin) {
		gpioSetMode(pin, 0u);
	}
	inline uint32_t spiRd(uint32_t off) { return *(volatile uint32_t *)(fSPI + off); }
	inline void spiWr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(fSPI + off) = v; }
	bool hwSpiXferChunk(const uint8_t *tx, uint8_t *rx, uint32_t len) {
		if (len == 0 || len > SPI_FIFO_BYTES) {
			return false;
		}
		uint32_t words = (len + 3u) / 4u;
		spiWr(SPI_CMD, SPI_CMD_RST);
		spiWr(SPI_CMD, 0);
		spiWr(SPI_CFG2, ((SPI_TICKS - 1u) << 0) | ((SPI_TICKS - 1u) << 16));
		spiWr(SPI_CFG0, ((SPI_TICKS - 1u) << 0) | ((SPI_TICKS - 1u) << 16));
		spiWr(SPI_PAD_SEL, fSpiPad);
		uint32_t cmd = SPI_CMD_TXMSBF | SPI_CMD_RXMSBF | (fSpiSmp ? SPI_CMD_SAMPLE_SEL : 0u);
		spiWr(SPI_CMD, cmd);
		spiWr(SPI_CFG1, ((len - 1u) << 16) | ((SPI_TICKS - 1u) << 0));
		for (uint32_t w = 0; w < words; w++) {
			uint32_t v = 0;
			for (uint32_t b = 0; b < 4u; b++) {
				uint32_t i = w * 4u + b;
				v |= (uint32_t)((tx && i < len) ? tx[i] : 0x00u) << (8u * b);
			}
			spiWr(SPI_TX_DATA, v);
		}
		spiWr(SPI_CMD, cmd | SPI_CMD_ACT);
		uint32_t spin = 0;
		for (; spin < 200000u; spin++) {
			if (spiRd(SPI_STATUS0) & SPI_STATUS0_DONE) {
				break;
			}
		}
		if (spin >= 200000u) {
			return false;
		}
		for (uint32_t w = 0; w < words; w++) {
			uint32_t v = spiRd(SPI_RX_DATA);
			for (uint32_t b = 0; b < 4u; b++) {
				uint32_t i = w * 4u + b;
				if (rx && i < len) {
					rx[i] = (uint8_t)(v >> (8u * b));
				}
			}
		}
		return true;
	}
	bool hwSpiXfer(const uint8_t *tx, uint8_t *rx, uint32_t len) {
		uint32_t off = 0;
		while (off < len) {
			uint32_t chunk = len - off;
			if (chunk > SPI_FIFO_BYTES) {
				chunk = SPI_FIFO_BYTES;
			}
			if (!hwSpiXferChunk(tx ? (tx + off) : NULL, rx ? (rx + off) : NULL, chunk)) {
				return false;
			}
			off += chunk;
		}
		return true;
	}
	bool tryHwSpi4(void);
	inline void gpioOut(uint32_t pin, bool high) {
		uint32_t bank = (pin / 32u) * 0x10u;
		uint32_t bit  = 1u << (pin % 32u);
		*(volatile uint32_t *)(fGPIO + (high ? GPIO_DOUT_SET : GPIO_DOUT_CLR) + bank) = bit;
		*(volatile uint32_t *)(fGPIO + GPIO_DIR_SET + bank) = bit;
	}
	inline void gpioIn(uint32_t pin) {
		uint32_t bank = (pin / 32u) * 0x10u;
		uint32_t bit  = 1u << (pin % 32u);
		*(volatile uint32_t *)(fGPIO + GPIO_DIR_CLR + bank) = bit;
	}
	inline void gpioSet(uint32_t pin, bool high) {
		uint32_t bank = (pin / 32u) * 0x10u;
		uint32_t bit  = 1u << (pin % 32u);
		*(volatile uint32_t *)(fGPIO + (high ? GPIO_DOUT_SET : GPIO_DOUT_CLR) + bank) = bit;
	}
	inline bool gpioGet(uint32_t pin) {
		uint32_t bank = (pin / 32u) * 0x10u;
		uint32_t bit  = 1u << (pin % 32u);
		return (*(volatile uint32_t *)(fGPIO + GPIO_DIN + bank) & bit) != 0;
	}
	inline void spiDelay(uint32_t us = 0) {
		IODelay(us ? us : fDelayUs);
	}
	uint8_t spiXferByte(uint8_t tx, uint32_t us = 0) {
		uint8_t rx = 0;
		bool fast = (us == 0 && fDelayUs == 0);
		for (int i = 7; i >= 0; i--) {
			gpioSet(fMO, (tx >> i) & 1);
			if (fast) { (void)gpioGet(fMI); } else { spiDelay(us); }
			gpioSet(fCLK, true);
			if (fast) { (void)gpioGet(fMI); } else { spiDelay(us); }
			rx = (uint8_t)((rx << 1) | (gpioGet(fMI) ? 1 : 0));
			gpioSet(fCLK, false);
			if (fast) { (void)gpioGet(fMI); } else { spiDelay(us); }
		}
		return rx;
	}
	void nvtSetPage(uint32_t addr, uint32_t us = 0) {
		uint8_t cmd[3] = { 0xFF, (uint8_t)((addr >> 15) & 0xFF), (uint8_t)((addr >> 7) & 0xFF) };
		gpioSet(fCS, false);
		if (fHwSpi && us == 0) {
			hwSpiXfer(cmd, NULL, 3);
		} else {
			spiDelay(us);
			for (int i = 0; i < 3; i++) {
				spiXferByte(cmd[i], us);
			}
			spiDelay(us);
		}
		gpioSet(fCS, true);
		IODelay(15);
	}
	void nvtReadRaw(uint8_t cmd, uint8_t *out, uint32_t len, uint32_t us = 0) {
		gpioSet(fCS, false);
		if (fHwSpi && us == 0 && len <= 68u) {
			uint8_t tx[70], rx[70];
			memset(tx, 0, len + 2u);
			tx[0] = (uint8_t)(cmd & 0x7Fu);
			if (hwSpiXfer(tx, rx, len + 2u)) {
				memcpy(out, rx + 2u, len);
			} else {
				memset(out, 0xFF, len);
			}
		} else {
			spiDelay(us);
			spiXferByte((uint8_t)(cmd & 0x7F), us);
			spiXferByte(0x00, us); /* Novatek SPI read dummy byte */
			for (uint32_t i = 0; i < len; i++) {
				out[i] = spiXferByte(0x00, us);
			}
			spiDelay(us);
		}
		gpioSet(fCS, true);
		IODelay(15);
	}
	void nvtRead(uint32_t addr, uint8_t *out, uint32_t len, uint32_t us = 0) {
		nvtSetPage(addr, us);
		nvtReadRaw((uint8_t)(addr & 0x7F), out, len, us);
	}
	void nvtWriteRaw(uint8_t cmd, const uint8_t *data, uint32_t len, uint32_t us = 0) {
		gpioSet(fCS, false);
		spiDelay(us);
		spiXferByte((uint8_t)(cmd | 0x80u), us);
		for (uint32_t i = 0; i < len; i++) {
			spiXferByte(data[i], us);
		}
		spiDelay(us);
		gpioSet(fCS, true);
		IODelay(15);
	}
	void nvtWriteAddr(uint32_t addr, uint8_t val, uint32_t us = 0) {
		nvtSetPage(addr, us);
		nvtWriteRaw((uint8_t)(addr & 0x7F), &val, 1, us);
	}
	static uint32_t rdU32LE(const uint8_t *p) {
		return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	}
	inline void nvtFastWriteByte(uint8_t tx) {
		for (int i = 7; i >= 0; i--) {
			gpioSet(fMO, (tx >> i) & 1);
			gpioSet(fCLK, true);
			(void)gpioGet(fMI); /* MMIO read settles pad (~100-200 ns half-period) */
			gpioSet(fCLK, false);
			(void)gpioGet(fMI);
		}
	}
	void nvtWriteSram(const uint8_t *src, uint32_t sram, uint32_t size);
	void nvtSetBldCrcBank(uint32_t desAddr, uint32_t sram, uint32_t lenAddr, uint32_t size, uint32_t gCrcAddr, uint32_t crc);
	void nvtLogBldHwCrc(uint32_t ilmCrc, uint32_t dlmCrc);
	bool nvtCheckResetState(uint8_t minState, uint32_t maxTries);
	bool nvtDownloadFW(const uint8_t *fw, uint32_t fwLen);
	void tryLoadFirmware(void);
	static uint8_t nvtCalcChecksum(const uint8_t *b) {
		uint8_t s = 0;
		for (int i = 0; i < 64; i++) {
			s = (uint8_t)(s + b[i]);
		}
		return (uint8_t)(~s + 1);
	}
	static bool nvtChecksumOK(const uint8_t *b) {
		return b[64] == nvtCalcChecksum(b);
	}
	uint32_t parseReport(const uint8_t *buf, uint32_t *xs, uint32_t *ys);
	void liftAll(const char *why);
	void readReport(void);

	IOWorkLoop             *fWorkLoop;
	IOInterruptEventSource *fInterrupt;
	IOTimerEventSource     *fTimer;
	IOMemoryDescriptor     *fGPIODesc, *fSPIDesc, *fInfraDesc;
	IOMemoryMap            *fGPIOMap, *fSPIMap, *fInfraMap;
	vm_offset_t             fGPIO, fSPI, fInfra;
	bool                    fHwSpi, fPrevInt;
	uint32_t                fSpiPad, fSpiSmp, fWantHwSpi, fRiseGate;
	uint32_t                fMO, fMI, fCLK, fCS, fINT;
	uint32_t                fEventBuf;
	uint32_t                fPanelW, fPanelH;
	uint32_t                fMode, fLog, fDelayUs, fNoPage, fNoCsum, fIntGate, fPollMs;
	uint32_t                fFwMode, fFwAttempts, fFwTicks;
	bool                    fFwDone, fFwNeeded;
	uint32_t                fDownMap;
	uint32_t                fLastX[NVT_MAX_FINGERS];
	uint32_t                fLastY[NVT_MAX_FINGERS];
	uint32_t                fReports, fBadLogs, fIdleStreak;
	uint64_t                fLastGoodAt, fLastReadAt;
	uint32_t                fIntLowCnt, fChangeLogs, fDumpLogs, fHbTicks, fRiseCnt;
	uint32_t                fOkInt0, fOkInt1;
	uint8_t                 fPrevHdr[6];
	uint8_t                 fPrevCsum;
};

OSDefineMetaClassAndStructors(NVTTS, MappleHIDTouch);

IOWorkLoop *
NVTTS::getWorkLoop(void) const
{
	return fWorkLoop;
}

bool
NVTTS::start(IOService *provider)
{
	fMode = 0;
	PE_parse_boot_argn("mp_touch", &fMode, sizeof(fMode));
	if (fMode == 0) {
		IOLog("NVT: off (mp_touch=1 IRQ or mp_touch=2 polled turns it on)\n");
		return false;
	}
	fLog = 0;
	PE_parse_boot_argn("mp_touch_log", &fLog, sizeof(fLog));
	fDelayUs = 0; /* 0 = MMIO-paced (~1 MHz, 8x faster read, avoids mid-report tearing) */
	PE_parse_boot_argn("mp_touch_delay", &fDelayUs, sizeof(fDelayUs));
	if (fDelayUs > 20) {
		fDelayUs = 0;
	}
	fNoPage = 1; /* Android makes 0 nvtSetPage calls during touch reads (33x touch rate win!) */
	PE_parse_boot_argn("mp_touch_nopage", &fNoPage, sizeof(fNoPage));
	fNoCsum = 0; /* b20 proved strict buf[64] checksum matches bit-exact (da/da, 56/56, 15/15) */
	PE_parse_boot_argn("mp_touch_nocsum", &fNoCsum, sizeof(fNoCsum));
	fIntGate = 0; /* b22 proved reading during INT==0 returns a1 08 (reps=0) */
	PE_parse_boot_argn("mp_touch_intgate", &fIntGate, sizeof(fIntGate));
	fPollMs = 4; /* 250 Hz poll (zero log spam when mp_touch_log=0) */
	PE_parse_boot_argn("mp_touch_pollms", &fPollMs, sizeof(fPollMs));
	if (fPollMs < 1 || fPollMs > 50) {
		fPollMs = 4;
	}
	fWantHwSpi = 0; /* opt-in; MMIO bit-bang + nopage=1 already runs ~100+ Hz cleanly */
	PE_parse_boot_argn("mp_touch_hwspi", &fWantHwSpi, sizeof(fWantHwSpi));
	fRiseGate = 0; /* opt-in; 4ms nopage polling delivers 100+ Hz smoothly */
	PE_parse_boot_argn("mp_touch_rise", &fRiseGate, sizeof(fRiseGate));
	fPrevInt = true;
	fFwMode = 0; /* 0=off (safe default; never clobber live SRAM), 1=auto when FWINFO broken, 2=force */
	PE_parse_boot_argn("mp_touch_fw", &fFwMode, sizeof(fFwMode));

	fMO = 13; fMI = 12; fCLK = 97; fCS = 98; fINT = 14;
	fEventBuf = NVT_DEFAULT_BUF;
	fPanelW = 1080; fPanelH = 2400;

	OSData *pins = OSDynamicCast(OSData, provider->getProperty("spi-gpios"));
	if (pins && pins->getLength() >= 16) {
		const uint32_t *p = (const uint32_t *)pins->getBytesNoCopy();
		fMO = p[0]; fMI = p[1]; fCLK = p[2]; fCS = p[3];
	}
	OSData *psz = OSDynamicCast(OSData, provider->getProperty("panel-size"));
	if (psz && psz->getLength() >= 8) {
		const uint32_t *p = (const uint32_t *)psz->getBytesNoCopy();
		fPanelW = p[0]; fPanelH = p[1];
	}
	OSNumber *eb = OSDynamicCast(OSNumber, provider->getProperty("event-buf"));
	if (eb) {
		fEventBuf = eb->unsigned32BitValue();
	} else {
		OSData *ebd = OSDynamicCast(OSData, provider->getProperty("event-buf"));
		if (ebd && ebd->getLength() >= 4) {
			fEventBuf = *(const uint32_t *)ebd->getBytesNoCopy();
		}
	}

	fWorkLoop = IOWorkLoop::workLoop();
	if (fWorkLoop == NULL || !MappleHIDTouch::start(provider)) {
		return false;
	}
	fGPIODesc = IOMemoryDescriptor::withPhysicalAddress(GPIO_PA, GPIO_SPAN, kIODirectionInOut);
	fGPIOMap = fGPIODesc ? fGPIODesc->map(kIOMapInhibitCache) : NULL;
	if (fGPIOMap == NULL) {
		IOLog("NVT: cannot map GPIO 0x%llx\n", GPIO_PA);
		return false;
	}
	fGPIO = (vm_offset_t)fGPIOMap->getVirtualAddress();

	/* Switch SPI4 pins to GPIO mode 0 for safe bit-banged transfers. Never reset! */
	gpioMode0(fMO);
	gpioMode0(fMI);
	gpioMode0(fCLK);
	gpioMode0(fCS);
	gpioIn(fMI);
	gpioOut(fMO, false);
	gpioOut(fCLK, false);
	gpioOut(fCS, true);

	fTimer = IOTimerEventSource::timerEventSource(this, &NVTTS::timerFired);
	if (fTimer == NULL || fWorkLoop->addEventSource(fTimer) != kIOReturnSuccess) {
		IOLog("NVT: no timer\n");
		return false;
	}

	if (fMode == 1) {
		fInterrupt = IOInterruptEventSource::interruptEventSource(this, &NVTTS::interruptOccurred, provider, 0);
		if (fInterrupt != NULL && fWorkLoop->addEventSource(fInterrupt) == kIOReturnSuccess) {
			fInterrupt->enable();
		} else {
			IOLog("NVT: EINT attach failed, falling back to 10 ms polling\n");
			fMode = 2;
		}
	}

	uint8_t p00[65], p00d5[8], np00[8], p50[2], p51[2], p60[6], p78[12], p9a[3], trim[6], p21c[6];
	memset(p00, 0, sizeof(p00));
	memset(p00d5, 0, sizeof(p00d5));
	memset(np00, 0, sizeof(np00));
	memset(p50, 0, sizeof(p50));
	memset(p51, 0, sizeof(p51));
	memset(p60, 0, sizeof(p60));
	memset(p78, 0, sizeof(p78));
	memset(p9a, 0, sizeof(p9a));
	memset(trim, 0, sizeof(trim));
	memset(p21c, 0, sizeof(p21c));

	nvtRead(fEventBuf, p00, sizeof(p00));
	nvtReadRaw((uint8_t)(fEventBuf & 0x7F), np00, sizeof(np00));
	nvtRead(fEventBuf, p00d5, sizeof(p00d5), 5);
	nvtRead(fEventBuf | 0x50u, p50, sizeof(p50));
	nvtRead(fEventBuf | 0x51u, p51, sizeof(p51));
	nvtRead(fEventBuf | 0x60u, p60, sizeof(p60));
	nvtRead(fEventBuf | 0x78u, p78, sizeof(p78));
	nvtRead(fEventBuf | 0x9Au, p9a, sizeof(p9a));
	nvtRead(0x1F64Eu, trim, sizeof(trim));
	nvtRead(0x21C00u, p21c, sizeof(p21c));
	/* Pad loopback sanity check: verify MO/CLK/CS actually toggle on the physical pins. */
	gpioSet(fMO, true);  spiDelay(2); bool mo1 = gpioGet(fMO);
	gpioSet(fMO, false); spiDelay(2); bool mo0 = gpioGet(fMO);
	gpioSet(fCLK, true); spiDelay(2); bool ck1 = gpioGet(fCLK);
	gpioSet(fCLK, false);spiDelay(2); bool ck0 = gpioGet(fCLK);
	gpioSet(fCS, false); spiDelay(2); bool cs0 = gpioGet(fCS);
	gpioSet(fCS, true);  spiDelay(2); bool cs1 = gpioGet(fCS);
	IOLog("NVT: pads mo=%d/%d clk=%d/%d cs=%d/%d int=%d\n", mo0 ? 1 : 0, mo1 ? 1 : 0, ck0 ? 1 : 0, ck1 ? 1 : 0, cs0 ? 1 : 0, cs1 ? 1 : 0, gpioGet(fINT) ? 1 : 0);

	/* Test SPI read framing variants on page 0x22D00:
	 *  - normal (CS high between setpage and read, dummy=1)
	 *  - continuous CS (hold CS low across setpage + read)
	 *  - dummy=0 and dummy=2
	 *  - offset sweep 0x00 vs 0x01 vs 0x10 vs 0x40 vs 0x78
	 *  - SPI read with CPHA=1 (sample on falling edge) */
	uint8_t vc[6] = { 0 }, vd0[6] = { 0 }, vd2[6] = { 0 }, v01[6] = { 0 }, v10[6] = { 0 }, v40[6] = { 0 }, vcp[6] = { 0 };
	{
		gpioSet(fCS, false); spiDelay(2);
		spiXferByte(0xFFu, 2); spiXferByte(0x04u, 2); spiXferByte(0x5Au, 2);
		spiXferByte(0x00u, 2); spiXferByte(0x00u, 2);
		for (int i = 0; i < 6; i++) vc[i] = spiXferByte(0x00u, 2);
		spiDelay(2); gpioSet(fCS, true); IODelay(15);
	}
	{
		nvtSetPage(fEventBuf, 2);
		gpioSet(fCS, false); spiDelay(2);
		spiXferByte(0x00u, 2);
		for (int i = 0; i < 6; i++) vd0[i] = spiXferByte(0x00u, 2);
		spiDelay(2); gpioSet(fCS, true); IODelay(15);
	}
	{
		nvtSetPage(fEventBuf, 2);
		gpioSet(fCS, false); spiDelay(2);
		spiXferByte(0x00u, 2); spiXferByte(0x00u, 2); spiXferByte(0x00u, 2);
		for (int i = 0; i < 6; i++) vd2[i] = spiXferByte(0x00u, 2);
		spiDelay(2); gpioSet(fCS, true); IODelay(15);
	}
	nvtRead(fEventBuf | 0x01u, v01, 6, 2);
	nvtRead(fEventBuf | 0x10u, v10, 6, 2);
	nvtRead(fEventBuf | 0x40u, v40, 6, 2);
	{
		nvtSetPage(fEventBuf, 2);
		gpioSet(fCS, false); spiDelay(2);
		spiXferByte(0x00u, 2); spiXferByte(0x00u, 2);
		for (int i = 0; i < 6; i++) {
			uint8_t rx = 0;
			for (int b = 7; b >= 0; b--) {
				gpioSet(fCLK, true); spiDelay(2);
				gpioSet(fMO, false); spiDelay(2);
				gpioSet(fCLK, false); spiDelay(2);
				rx = (uint8_t)((rx << 1) | (gpioGet(fMI) ? 1 : 0));
			}
			vcp[i] = rx;
		}
		spiDelay(2); gpioSet(fCS, true); IODelay(15);
	}
	IOLog("NVT: fram cont=%02x%02x%02x%02x d0=%02x%02x%02x%02x d2=%02x%02x%02x%02x cpha1=%02x%02x%02x%02x\n",
	    vc[0], vc[1], vc[2], vc[3], vd0[0], vd0[1], vd0[2], vd0[3],
	    vd2[0], vd2[1], vd2[2], vd2[3], vcp[0], vcp[1], vcp[2], vcp[3]);
	IOLog("NVT: offs 01=%02x%02x%02x%02x 10=%02x%02x%02x%02x 40=%02x%02x%02x%02x\n",
	    v01[0], v01[1], v01[2], v01[3], v10[0], v10[1], v10[2], v10[3], v40[0], v40[1], v40[2], v40[3]);

	/* Leave page on EVENT_BUF_ADDR for fast/no-page reads. */
	nvtSetPage(fEventBuf);
	if (fWantHwSpi) {
		tryHwSpi4();
	}
	fPrevInt = gpioGet(fINT);
	memcpy(fPrevHdr, p00, sizeof(fPrevHdr));
	fPrevCsum = p00[64];
	bool fwInfoOK = ((uint8_t)(p78[0] + p78[1]) == 0xFFu) && p60[0] >= 0xA1u && p60[0] <= 0xAFu;
	fFwNeeded = (fFwMode == 2u) || (fFwMode == 1u && !fwInfoOK);
	fFwDone = !fFwNeeded;
	fFwAttempts = 0;
	fFwTicks = 0;

	IOLog("NVT: live mode=%u buf=0x%x d=%u nopg=%u pins(mo=%u mi=%u clk=%u cs=%u int=%u) int=%d\n",
	    fMode, fEventBuf, fDelayUs, fNoPage, fMO, fMI, fCLK, fCS, fINT, gpioGet(fINT) ? 1 : 0);
	IOLog("NVT: p00=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x c=%02x/%02x np=%02x %02x %02x %02x %02x %02x\n",
	    p00[0], p00[1], p00[2], p00[3], p00[4], p00[5], p00[6], p00[7], p00[8], p00[9], p00[10], p00[11],
	    p00[64], nvtCalcChecksum(p00), np00[0], np00[1], np00[2], np00[3], np00[4], np00[5]);
	IOLog("NVT: p00d5=%02x %02x %02x %02x %02x %02x p50=%02x %02x p51=%02x %02x p60=%02x %02x %02x %02x %02x %02x\n",
	    p00d5[0], p00d5[1], p00d5[2], p00d5[3], p00d5[4], p00d5[5],
	    p50[0], p50[1], p51[0], p51[1],
	    p60[0], p60[1], p60[2], p60[3], p60[4], p60[5]);
	IOLog("NVT: p78=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x p9a=%02x %02x %02x trim=%02x %02x %02x %02x %02x %02x p21c=%02x %02x %02x %02x %02x %02x\n",
	    p78[0], p78[1], p78[2], p78[3], p78[4], p78[5], p78[6], p78[7], p78[8], p78[9], p78[10], p78[11],
	    p9a[0], p9a[1], p9a[2],
	    trim[0], trim[1], trim[2], trim[3], trim[4], trim[5],
	    p21c[0], p21c[1], p21c[2], p21c[3], p21c[4], p21c[5]);

	if (fMode == 2) {
		fTimer->setTimeoutMS(fRiseGate ? 1u : fPollMs);
	}
	registerService();
	return true;
}

void
NVTTS::free(void)
{
	OSSafeReleaseNULL(fInterrupt);
	OSSafeReleaseNULL(fTimer);
	OSSafeReleaseNULL(fSPIMap);
	OSSafeReleaseNULL(fSPIDesc);
	OSSafeReleaseNULL(fInfraMap);
	OSSafeReleaseNULL(fInfraDesc);
	OSSafeReleaseNULL(fGPIOMap);
	OSSafeReleaseNULL(fGPIODesc);
	OSSafeReleaseNULL(fWorkLoop);
	MappleHIDTouch::free();
}

void
NVTTS::interruptOccurred(OSObject *owner, IOInterruptEventSource *, int)
{
	NVTTS *self = OSDynamicCast(NVTTS, owner);
	if (self) {
		self->readReport();
	}
}

void
NVTTS::timerFired(OSObject *owner, IOTimerEventSource *)
{
	NVTTS *self = OSDynamicCast(NVTTS, owner);
	if (!self) {
		return;
	}
	if (self->fMode == 2) {
		if (!self->fFwDone && (++self->fFwTicks % 500u) == 0u) {
			self->tryLoadFirmware();
		}
		if (self->fRiseGate) {
			/* Exact match to live.dtb novatek,irq-gpio = <gpio 14 0x2001> (RISING edge 0->1!). */
			bool intNow = self->gpioGet(self->fINT);
			uint64_t now = mach_absolute_time();
			if (!intNow) {
				self->fIntLowCnt++;
			}
			bool rising = (!self->fPrevInt && intNow);
			self->fPrevInt = intNow;
			if (rising) {
				self->fRiseCnt++;
				self->fLastReadAt = now;
				self->readReport();
			} else if (self->fDownMap != 0 && self->fLastGoodAt != 0) {
				uint64_t sinceGoodNs = 0, sinceReadNs = 0;
				absolutetime_to_nanoseconds(now - self->fLastGoodAt, &sinceGoodNs);
				if (self->fLastReadAt != 0) {
					absolutetime_to_nanoseconds(now - self->fLastReadAt, &sinceReadNs);
				}
				if (sinceGoodNs / NSEC_PER_MSEC >= NVT_STALE_MS) {
					self->liftAll(" (stale)");
				} else if (intNow && sinceReadNs / NSEC_PER_MSEC >= 8u) {
					self->fLastReadAt = now;
					self->readReport();
				}
			}
			if (self->fLog && (++self->fHbTicks % 1000u) == 0u) {
				IOLog("NVT: hb int=%d lo=%u rise=%u hw=%d pad=%u/%u down=%x reps=%u r0=%u r1=%u\n",
				    intNow ? 1 : 0, self->fIntLowCnt, self->fRiseCnt,
				    self->fHwSpi ? 1 : 0, self->fSpiPad, self->fSpiSmp,
				    self->fDownMap, self->fReports, self->fOkInt0, self->fOkInt1);
				self->fIntLowCnt = 0;
				self->fRiseCnt = 0;
			}
			self->fTimer->setTimeoutMS(1u);
		} else if (self->fIntGate) {
			bool intLow = !self->gpioGet(self->fINT);
			uint64_t now = mach_absolute_time();
			if (intLow) {
				self->fIntLowCnt++;
				uint64_t sinceReadNs = 0;
				if (self->fLastReadAt != 0) {
					absolutetime_to_nanoseconds(now - self->fLastReadAt, &sinceReadNs);
				}
				if (self->fLastReadAt == 0 || sinceReadNs / NSEC_PER_MSEC >= 6u) {
					self->fLastReadAt = now;
					self->readReport();
				}
			} else if (self->fDownMap != 0 && self->fLastGoodAt != 0) {
				uint64_t ns = 0;
				absolutetime_to_nanoseconds(now - self->fLastGoodAt, &ns);
				if (ns / NSEC_PER_MSEC >= NVT_STALE_MS) {
					self->liftAll(" (stale)");
				}
			}
			if (self->fLog && (++self->fHbTicks % 500u) == 0u) {
				IOLog("NVT: hb int=%d lo=%u down=%x reps=%u gate=1\n",
				    intLow ? 0 : 1, self->fIntLowCnt, self->fDownMap, self->fReports);
				self->fIntLowCnt = 0;
			}
		} else {
			self->readReport();
		}
		self->fTimer->setTimeoutMS(self->fPollMs);
	} else if (self->fDownMap) {
		self->liftAll(" (timeout)");
	}
}

bool
NVTTS::tryHwSpi4(void)
{
	fSPIDesc = IOMemoryDescriptor::withPhysicalAddress(SPI4_PA, SPI4_SPAN, kIODirectionInOut);
	fSPIMap = fSPIDesc ? fSPIDesc->map(kIOMapInhibitCache) : NULL;
	fInfraDesc = IOMemoryDescriptor::withPhysicalAddress(INFRA_PA, INFRA_SPAN, kIODirectionInOut);
	fInfraMap = fInfraDesc ? fInfraDesc->map(kIOMapInhibitCache) : NULL;
	if (!fSPIMap || !fInfraMap) {
		IOLog("NVT: hwspi4 map failed (spi=%p infra=%p)\n", fSPIMap, fInfraMap);
		return false;
	}
	fSPI = (vm_offset_t)fSPIMap->getVirtualAddress();
	fInfra = (vm_offset_t)fInfraMap->getVirtualAddress();

	uint32_t cgPre = *(volatile uint32_t *)(fInfra + INFRA_SW_CG_2_STA);
	*(volatile uint32_t *)(fInfra + INFRA_SW_CG_2_CLR) = CLK_IFRAO_SPI4_BIT;
	IODelay(20);
	uint32_t cgPost = *(volatile uint32_t *)(fInfra + INFRA_SW_CG_2_STA);

	/* Route MI(12)/MO(13)/CLK(97) to FUNC=2 (SPI4); keep CS(98) as GPIO for seamless 67B transfers. */
	gpioSetMode(fMI, 2u);
	gpioSetMode(fMO, 2u);
	gpioSetMode(fCLK, 2u);
	gpioOut(fCS, true);
	fHwSpi = true;

	for (uint32_t pad = 0; pad < 2u; pad++) {
		for (uint32_t smp = 0; smp < 2u; smp++) {
			fSpiPad = pad;
			fSpiSmp = smp;
			uint8_t pid[3] = { 0 }, trim[6] = { 0 };
			nvtRead(fEventBuf | 0x9Au, pid, sizeof(pid));
			nvtRead(0x1F64Eu, trim, sizeof(trim));
			bool okPid = (pid[0] == 0x5Au && pid[1] == 0x62u);
			bool okTrim = (trim[3] == 0x72u && trim[4] == 0x66u && trim[5] == 0x03u);
			IOLog("NVT: hwspi4 probe pad=%u smp=%u cg=%08x->%08x pid=%02x%02x%02x trim=%02x%02x%02x%02x%02x%02x\n",
			    pad, smp, cgPre, cgPost, pid[0], pid[1], pid[2],
			    trim[0], trim[1], trim[2], trim[3], trim[4], trim[5]);
			if (okPid && okTrim) {
				nvtSetPage(fEventBuf);
				IOLog("NVT: hwspi4 LOCKED pad=%u smp=%u ticks=%u!\n", pad, smp, SPI_TICKS);
				return true;
			}
		}
	}

	/* Auto-fallback to bit-bang so touch can never regress. */
	fHwSpi = false;
	gpioMode0(fMO);
	gpioMode0(fMI);
	gpioMode0(fCLK);
	gpioIn(fMI);
	gpioOut(fMO, false);
	gpioOut(fCLK, false);
	gpioOut(fCS, true);
	nvtSetPage(fEventBuf);
	IOLog("NVT: hwspi4 probe miss, reverted to bit-bang\n");
	return false;
}

void
NVTTS::nvtWriteSram(const uint8_t *src, uint32_t sram, uint32_t size)
{
	uint32_t off = 0;
	while (off < size) {
		uint32_t chunk = size - off;
		if (chunk > NVT_FW_CHUNK) {
			chunk = NVT_FW_CHUNK;
		}
		uint32_t addr = sram + off;
		nvtSetPage(addr, 1);
		gpioSet(fCS, false);
		nvtFastWriteByte((uint8_t)((addr & 0x7Fu) | 0x80u));
		for (uint32_t i = 0; i < chunk; i++) {
			nvtFastWriteByte(src[off + i]);
		}
		gpioSet(fCS, true);
		IODelay(15);
		off += chunk;
	}
}

void
NVTTS::nvtSetBldCrcBank(uint32_t desAddr, uint32_t sram, uint32_t lenAddr, uint32_t size, uint32_t gCrcAddr, uint32_t crc)
{
	uint8_t b3[3] = { (uint8_t)(sram & 0xFFu), (uint8_t)((sram >> 8) & 0xFFu), (uint8_t)((sram >> 16) & 0xFFu) };
	nvtSetPage(desAddr, 1);
	nvtWriteRaw((uint8_t)(desAddr & 0x7Fu), b3, 3, 1);
	uint8_t l3[3] = { (uint8_t)(size & 0xFFu), (uint8_t)((size >> 8) & 0xFFu), (uint8_t)((size >> 16) & 0x01u) };
	nvtSetPage(lenAddr, 1);
	nvtWriteRaw((uint8_t)(lenAddr & 0x7Fu), l3, 3, 1);
	uint8_t c4[4] = {
		(uint8_t)(crc & 0xFFu), (uint8_t)((crc >> 8) & 0xFFu),
		(uint8_t)((crc >> 16) & 0xFFu), (uint8_t)((crc >> 24) & 0xFFu)
	};
	nvtSetPage(gCrcAddr, 1);
	nvtWriteRaw((uint8_t)(gCrcAddr & 0x7Fu), c4, 4, 1);
}

void
NVTTS::nvtLogBldHwCrc(uint32_t ilmCrc, uint32_t dlmCrc)
{
	uint8_t st = 0, gb[4] = { 0 }, rb[4] = { 0 };
	nvtRead(NVT_BLD_ILM_DLM_CRC, &st, 1, 1);
	nvtRead(NVT_G_ILM_CRC_ADDR, gb, 4, 1);
	nvtRead(NVT_R_ILM_CRC_ADDR, rb, 4, 1);
	uint32_t ig = rdU32LE(gb), ir = rdU32LE(rb);
	nvtRead(NVT_G_DLM_CRC_ADDR, gb, 4, 1);
	nvtRead(NVT_R_DLM_CRC_ADDR, rb, 4, 1);
	uint32_t dg = rdU32LE(gb), dr = rdU32LE(rb);
	IOLog("NVT: fw crc done=%u ilm_f=%u dlm_f=%u ilm=%08x/%08x/%08x dlm=%08x/%08x/%08x\n",
	    (st >> 2) & 1u, st & 1u, (st >> 1) & 1u, ilmCrc, ig, ir, dlmCrc, dg, dr);
}

bool
NVTTS::nvtCheckResetState(uint8_t minState, uint32_t maxTries)
{
	uint8_t b[6] = { 0 };
	for (uint32_t i = 0; i < maxTries; i++) {
		nvtRead(fEventBuf | 0x60u, b, sizeof(b), 1);
		if (b[0] >= minState && b[0] <= 0xAFu) {
			IOLog("NVT: fw rst ok state=0x%02x (%02x %02x %02x %02x %02x) try=%u\n",
			    b[0], b[1], b[2], b[3], b[4], b[5], i);
			return true;
		}
		IOSleep(10);
	}
	IOLog("NVT: fw rst timeout last=%02x %02x %02x %02x %02x %02x\n",
	    b[0], b[1], b[2], b[3], b[4], b[5]);
	return false;
}

bool
NVTTS::nvtDownloadFW(const uint8_t *fw, uint32_t fwLen)
{
	if (fwLen < 0x100u) {
		IOLog("NVT: fw too small (%u)\n", fwLen);
		return false;
	}
	struct Part { uint32_t bin, sram, size, crc; };
	Part parts[24];
	uint32_t nparts = 0;

	/* [0] ILM, [1] DLM */
	uint32_t end = rdU32LE(fw + 0);
	uint32_t infoNum = (end > 0x30u) ? ((end - 0x30u) / 0x10u) : 0u;
	uint32_t ovlyInfo = (fw[0x28] & 0x10u) >> 4;
	uint32_t ovlyNum = ovlyInfo ? (fw[0x28] & 0x0Fu) : 0u;
	if (2u + infoNum + ovlyNum > 24u) {
		IOLog("NVT: fw too many parts (info=%u ovly=%u)\n", infoNum, ovlyNum);
		return false;
	}
	parts[nparts++] = { rdU32LE(fw + 0), rdU32LE(fw + 4), rdU32LE(fw + 8), rdU32LE(fw + 0x18) };
	parts[nparts++] = { rdU32LE(fw + 12), rdU32LE(fw + 16), rdU32LE(fw + 20), rdU32LE(fw + 0x1C) };
	for (uint32_t i = 0; i < infoNum; i++) {
		uint32_t pos = 0x30u + 0x10u * i;
		if (pos + 16u > fwLen) {
			return false;
		}
		parts[nparts++] = { rdU32LE(fw + pos + 8), rdU32LE(fw + pos), rdU32LE(fw + pos + 4), rdU32LE(fw + pos + 12) };
	}
	uint32_t dlmBin = parts[1].bin;
	for (uint32_t i = 0; i < ovlyNum; i++) {
		uint32_t pos = dlmBin + 0x10u * i;
		if (pos + 16u > fwLen) {
			return false;
		}
		parts[nparts++] = { rdU32LE(fw + pos + 8), rdU32LE(fw + pos), rdU32LE(fw + pos + 4), rdU32LE(fw + pos + 12) };
	}

	IOLog("NVT: fw dl start len=%u parts=%u ilm=0x%x+0x%x dlm=0x%x+0x%x\n",
	    fwLen, nparts, parts[0].sram, parts[0].size, parts[1].sram, parts[1].size);

	for (uint32_t attempt = 0; attempt < 1; attempt++) {
		/* nvt_bootloader_reset() */
		nvtWriteAddr(NVT_SWRST_N8_ADDR, 0x69u, 1);
		IOSleep(5);
		nvtWriteAddr(NVT_SPI_RD_FAST_ADDR, 0x00u, 1);

		/* Fast 1 ms write/readback sanity test on BLD + SRAM before uploading 97 KiB. */
		uint8_t pat[4] = { 0x11u, 0x22u, 0x33u, 0x44u }, rb[4] = { 0 };
		uint8_t s0 = 0x5Au, rs0 = 0, rdFast = 0, enPre = 0;
		nvtRead(NVT_SPI_RD_FAST_ADDR, &rdFast, 1, 1);
		nvtRead(NVT_BLD_CRC_EN_ADDR, &enPre, 1, 1);
		nvtSetPage(NVT_G_ILM_CRC_ADDR, 1);
		nvtWriteRaw((uint8_t)(NVT_G_ILM_CRC_ADDR & 0x7Fu), pat, 4, 1);
		nvtRead(NVT_G_ILM_CRC_ADDR, rb, 4, 1);
		nvtWriteAddr(0x00000u, s0, 1);
		nvtRead(0x00000u, &rs0, 1, 1);
		IOLog("NVT: fw wtest g=%02x%02x%02x%02x(exp 11223344) s0=%02x(exp 5a) fast=%02x en=%02x\n",
		    rb[0], rb[1], rb[2], rb[3], rs0, rdFast, enPre);

		/* Write all non-zero partitions (size + 1 bytes each, per nt36xxx_fw_update.c). */
		bool bad = false;
		for (uint32_t i = 0; i < nparts; i++) {
			if (parts[i].size == 0) {
				continue;
			}
			uint32_t txLen = parts[i].size + 1u;
			if (parts[i].bin + txLen > fwLen) {
				IOLog("NVT: fw part %u OOB (0x%x+%u > %u)\n", i, parts[i].bin, txLen, fwLen);
				bad = true;
				break;
			}
			nvtWriteSram(fw + parts[i].bin, parts[i].sram, txLen);
		}
		if (bad) {
			return false;
		}

		/* nvt_set_bld_hw_crc() */
		nvtSetBldCrcBank(NVT_ILM_DES_ADDR, parts[0].sram, NVT_ILM_LEN_ADDR, parts[0].size, NVT_G_ILM_CRC_ADDR, parts[0].crc);
		nvtSetBldCrcBank(NVT_DLM_DES_ADDR, parts[1].sram, NVT_DLM_LEN_ADDR, parts[1].size, NVT_G_DLM_CRC_ADDR, parts[1].crc);

		/* Verify SRAM + BLD CRC registers read back cleanly BEFORE BOOT_RDY. */
		if (attempt == 0) {
			uint8_t iv[8] = { 0 }, dv[8] = { 0 }, gc[4] = { 0 }, dc[4] = { 0 }, en0 = 0;
			nvtRead(parts[0].sram, iv, 8, 1);
			nvtRead(parts[1].sram, dv, 8, 1);
			nvtRead(NVT_G_ILM_CRC_ADDR, gc, 4, 1);
			nvtRead(NVT_G_DLM_CRC_ADDR, dc, 4, 1);
			nvtRead(NVT_BLD_CRC_EN_ADDR, &en0, 1, 1);
			IOLog("NVT: fw vrf ilm=%02x%02x%02x%02x(exp %02x%02x%02x%02x) dlm=%02x%02x%02x%02x(exp %02x%02x%02x%02x) g=%08x/%08x en0=%02x\n",
			    iv[0], iv[1], iv[2], iv[3], fw[parts[0].bin], fw[parts[0].bin + 1], fw[parts[0].bin + 2], fw[parts[0].bin + 3],
			    dv[0], dv[1], dv[2], dv[3], fw[parts[1].bin], fw[parts[1].bin + 1], fw[parts[1].bin + 2], fw[parts[1].bin + 3],
			    rdU32LE(gc), rdU32LE(dc), en0);
		}

		/* nvt_bld_crc_enable() */
		uint8_t en = 0;
		nvtRead(NVT_BLD_CRC_EN_ADDR, &en, 1, 1);
		nvtWriteAddr(NVT_BLD_CRC_EN_ADDR, (uint8_t)(en | 0x80u), 1);

		/* nvt_fw_crc_enable() — set page before EACH write! */
		nvtWriteAddr(fEventBuf | 0x60u, 0x00u, 1);
		nvtWriteAddr(fEventBuf | 0x50u, 0xAEu, 1);

		/* nvt_boot_ready() */
		nvtWriteAddr(NVT_BOOT_RDY_ADDR, 0x01u, 1);
		IOSleep(5);

		if (nvtCheckResetState(0xA1u, 30)) {
			nvtLogBldHwCrc(parts[0].crc, parts[1].crc);
			uint8_t fwinfo[12] = { 0 }, pid[3] = { 0 }, p00[8] = { 0 };
			nvtRead(fEventBuf | 0x78u, fwinfo, sizeof(fwinfo), 1);
			nvtRead(fEventBuf | 0x9Au, pid, sizeof(pid), 1);
			nvtRead(fEventBuf, p00, sizeof(p00), 1);
			IOLog("NVT: fw live p78=%02x %02x %02x %02x %02x %02x %02x %02x p9a=%02x %02x p00=%02x %02x %02x %02x %02x %02x\n",
			    fwinfo[0], fwinfo[1], fwinfo[2], fwinfo[3], fwinfo[4], fwinfo[5], fwinfo[6], fwinfo[7],
			    pid[0], pid[1], p00[0], p00[1], p00[2], p00[3], p00[4], p00[5]);
			nvtSetPage(fEventBuf, 1);
			return true;
		}
		nvtLogBldHwCrc(parts[0].crc, parts[1].crc);
		IOLog("NVT: fw dl attempt %u failed\n", attempt + 1);
	}
	return false;
}

void
NVTTS::tryLoadFirmware(void)
{
	if (fFwAttempts >= 15u) {
		fFwDone = true;
		return;
	}
	fFwAttempts++;
	uint8_t *fwBuf = (uint8_t *)IOMalloc(NVT_FW_MAX_BYTES);
	if (!fwBuf) {
		IOLog("NVT: fw IOMalloc failed\n");
		fFwDone = true;
		return;
	}
	uint32_t fwLen = 0;
	int err = mt6833_nvt_read_fw(NVT_FW_PATH, fwBuf, NVT_FW_MAX_BYTES, &fwLen);
	if (err != 0) {
		IOFree(fwBuf, NVT_FW_MAX_BYTES);
		if (fFwAttempts == 1 || fFwAttempts == 5 || fFwAttempts == 10) {
			IOLog("NVT: fw read %s err=%d try=%u\n", NVT_FW_PATH, err, fFwAttempts);
		}
		return;
	}
	bool ok = nvtDownloadFW(fwBuf, fwLen);
	IOFree(fwBuf, NVT_FW_MAX_BYTES);
	fFwDone = true;
	fChangeLogs = 0;
	fBadLogs = 0;
	IOLog("NVT: fw download %s\n", ok ? "SUCCESS" : "FAILED");
}

void
NVTTS::liftAll(const char *why)
{
	for (uint32_t f = 0; f < NVT_MAX_FINGERS; f++) {
		if (fDownMap & (1u << f)) {
			if (fLog) {
				IOLog("NVT: f%u up %u,%u%s\n", f, fLastX[f], fLastY[f], why);
			}
			touch((int)f, false, (int)fLastX[f], (int)fLastY[f]);
		}
	}
	fDownMap = 0;
}

uint32_t
NVTTS::parseReport(const uint8_t *buf, uint32_t *xs, uint32_t *ys)
{
	/* Reject all-zero frames (they pass the checksum) and checksum failures. */
	bool anyNonZero = false;
	for (uint32_t i = 0; i < NVT_POINT_BYTES; i++) {
		if (buf[i] != 0x00) {
			anyNonZero = true;
			break;
		}
	}
	if (!anyNonZero) {
		return 0xFFFFFFFFu;
	}
	bool csumOK = nvtChecksumOK(buf);
	if (!csumOK) {
		if (!fNoCsum) {
			return 0xFFFFFFFFu;
		}
		/* Strict fallback observed on b19: real single-finger NT36672C frames start
		 * with valid id/state (rawId 1..10, st 1..2), in-bounds X/Y, and empty slots
		 * filled with 0xFF (buf[6..11] == 0xFF). Rejects idle a1 08 cc 8a 16 cc and all-FF. */
		uint8_t b0 = buf[0];
		uint8_t rawId = b0 >> 3;
		uint8_t st = b0 & 0x07u;
		if (rawId == 0 || rawId > NVT_MAX_FINGERS || (st != 1 && st != 2)) {
			return 0xFFFFFFFFu;
		}
		bool emptyRest = true;
		for (uint32_t k = 6; k < 12; k++) {
			if (buf[k] != 0xFFu) {
				emptyRest = false;
				break;
			}
		}
		if (!emptyRest) {
			return 0xFFFFFFFFu;
		}
	}
	uint32_t seen = 0;
	for (uint32_t i = 0; i < NVT_MAX_FINGERS; i++) {
		uint32_t off = i * 6u; /* nvtRead already skipped cmd+dummy bytes */
		uint8_t b0 = buf[off];
		if (b0 == 0xFF) {
			continue;
		}
		uint8_t rawId = b0 >> 3;
		uint8_t st = b0 & 0x07;
		if (rawId == 0 || rawId > NVT_MAX_FINGERS) {
			continue;
		}
		uint32_t f = rawId - 1u;
		if (st == 1 || st == 2) {
			uint32_t x = ((uint32_t)buf[off + 1] << 4) | (buf[off + 3] >> 4);
			uint32_t y = ((uint32_t)buf[off + 2] << 4) | (buf[off + 3] & 0x0Fu);
			if (x >= fPanelW || y >= fPanelH) {
				continue;
			}
			xs[f] = x;
			ys[f] = y;
			seen |= (1u << f);
		}
	}
	if (!csumOK && seen == 0) {
		return 0xFFFFFFFFu;
	}
	return seen;
}

void
NVTTS::readReport(void)
{
	uint8_t buf[NVT_POINT_BYTES];
	uint32_t xs[NVT_MAX_FINGERS] = { 0 }, ys[NVT_MAX_FINGERS] = { 0 };
	bool intVal = gpioGet(fINT);
	if (!intVal) {
		fIntLowCnt++;
	}
	if (fNoPage) {
		nvtReadRaw((uint8_t)(fEventBuf & 0x7F), buf, sizeof(buf));
	} else {
		nvtRead(fEventBuf, buf, sizeof(buf));
	}
	uint8_t calc = nvtCalcChecksum(buf);
	if (fLog && fChangeLogs < 16 && (memcmp(buf, fPrevHdr, sizeof(fPrevHdr)) != 0 || buf[64] != fPrevCsum)) {
		fChangeLogs++;
		memcpy(fPrevHdr, buf, sizeof(fPrevHdr));
		fPrevCsum = buf[64];
		IOLog("NVT: chg int=%d hdr=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x c=%02x/%02x\n",
		    intVal ? 1 : 0,
		    buf[0], buf[1], buf[2], buf[3], buf[4], buf[5],
		    buf[6], buf[7], buf[8], buf[9], buf[10], buf[11],
		    buf[64], calc);
	}
	if (fLog && fDumpLogs < 4 && buf[0] != 0xA1u && buf[0] != 0xFFu) {
		fDumpLogs++;
		IOLog("NVT: dmp%u a=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x c=%02x/%02x\n",
		    fDumpLogs,
		    buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7], buf[8], buf[9], buf[10], buf[11],
		    buf[64], calc);
	}
	static uint32_t sTicks = 0;
	if (fLog && (sTicks++ % 250u) == 0u) {
		IOLog("NVT: hb int=%d lo=%u hdr=%02x %02x %02x %02x %02x %02x %02x %02x c=%02x/%02x down=%x reps=%u r0=%u r1=%u\n",
		    intVal ? 1 : 0, fIntLowCnt,
		    buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7],
		    buf[64], calc, fDownMap, fReports, fOkInt0, fOkInt1);
		fIntLowCnt = 0;
	}
	uint32_t seen = parseReport(buf, xs, ys);
	if (seen == 0xFFFFFFFFu) {
		if (fLog && fBadLogs++ < 6) {
			IOLog("NVT: bad/csum hdr %02x %02x %02x %02x c=%02x/%02x\n",
			    buf[0], buf[1], buf[2], buf[3], buf[64], calc);
		}
		if (fDownMap != 0 && fLastGoodAt != 0) {
			uint64_t ns = 0;
			absolutetime_to_nanoseconds(mach_absolute_time() - fLastGoodAt, &ns);
			if (ns / NSEC_PER_MSEC >= NVT_STALE_MS) {
				liftAll(" (stale)");
				fIdleStreak = 0;
			}
		}
		return;
	}
	fIdleStreak = 0;
	fLastGoodAt = mach_absolute_time();
	if (intVal) { fOkInt1++; } else { fOkInt0++; }

	for (uint32_t f = 0; f < NVT_MAX_FINGERS; f++) {
		if (seen & (1u << f)) {
			fLastX[f] = xs[f];
			fLastY[f] = ys[f];
			if (fLog && !(fDownMap & (1u << f))) {
				IOLog("NVT: f%u down %u,%u\n", f, xs[f], ys[f]);
			}
			touch((int)f, true, (int)xs[f], (int)ys[f]);
		} else if (fDownMap & (1u << f)) {
			if (fLog) {
				IOLog("NVT: f%u up %u,%u\n", f, fLastX[f], fLastY[f]);
			}
			touch((int)f, false, (int)fLastX[f], (int)fLastY[f]);
		}
	}
	fDownMap = seen;
	fReports++;
	if (fMode == 1 && fDownMap != 0) {
		fTimer->setTimeoutMS(NVT_STALE_MS);
	}
}
#endif /* ARM64_BOARD_CONFIG_MT6833 */
