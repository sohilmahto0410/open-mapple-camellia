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
#define GPIO_DIR_SET        0x004u
#define GPIO_DIR_CLR        0x008u
#define GPIO_DOUT_SET       0x104u
#define GPIO_DOUT_CLR       0x108u
#define GPIO_DIN            0x200u
#define GPIO_MODE           0x300u   /* 4 bits per pin, 8 pins per 0x10 stride */

#define NVT_MAX_FINGERS     10
#define NVT_POINT_BYTES     65
#define NVT_STALE_MS        500
#define NVT_POLL_MS         8
#define NVT_DEFAULT_BUF     0x22D00u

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

	inline void gpioMode0(uint32_t pin) {
		uint32_t off = GPIO_MODE + (pin / 8u) * 0x10u;
		uint32_t sh  = (pin % 8u) * 4u;
		volatile uint32_t *r = (volatile uint32_t *)(fGPIO + off);
		*r = (*r & ~(0xFu << sh));
	}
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
		for (int i = 7; i >= 0; i--) {
			gpioSet(fMO, (tx >> i) & 1);
			spiDelay(us);
			gpioSet(fCLK, true);
			spiDelay(us);
			rx = (uint8_t)((rx << 1) | (gpioGet(fMI) ? 1 : 0));
			gpioSet(fCLK, false);
			spiDelay(us);
		}
		return rx;
	}
	void nvtSetPage(uint32_t addr, uint32_t us = 0) {
		uint8_t cmd[3] = { 0xFF, (uint8_t)((addr >> 15) & 0xFF), (uint8_t)((addr >> 7) & 0xFF) };
		gpioSet(fCS, false);
		spiDelay(us);
		for (int i = 0; i < 3; i++) {
			spiXferByte(cmd[i], us);
		}
		spiDelay(us);
		gpioSet(fCS, true);
		IODelay(15);
	}
	void nvtReadRaw(uint8_t cmd, uint8_t *out, uint32_t len, uint32_t us = 0) {
		gpioSet(fCS, false);
		spiDelay(us);
		spiXferByte((uint8_t)(cmd & 0x7F), us);
		spiXferByte(0x00, us); /* Novatek SPI read dummy byte */
		for (uint32_t i = 0; i < len; i++) {
			out[i] = spiXferByte(0x00, us);
		}
		spiDelay(us);
		gpioSet(fCS, true);
		IODelay(15);
	}
	void nvtRead(uint32_t addr, uint8_t *out, uint32_t len, uint32_t us = 0) {
		nvtSetPage(addr, us);
		nvtReadRaw((uint8_t)(addr & 0x7F), out, len, us);
	}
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
	IOMemoryDescriptor     *fGPIODesc;
	IOMemoryMap            *fGPIOMap;
	vm_offset_t             fGPIO;
	uint32_t                fMO, fMI, fCLK, fCS, fINT;
	uint32_t                fEventBuf;
	uint32_t                fPanelW, fPanelH;
	uint32_t                fMode, fLog, fDelayUs, fNoPage;
	uint32_t                fDownMap;
	uint32_t                fLastX[NVT_MAX_FINGERS];
	uint32_t                fLastY[NVT_MAX_FINGERS];
	uint32_t                fReports, fBadLogs, fIdleStreak;
	uint32_t                fIntLowCnt, fChangeLogs;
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
	fDelayUs = 2;
	PE_parse_boot_argn("mp_touch_delay", &fDelayUs, sizeof(fDelayUs));
	if (fDelayUs == 0 || fDelayUs > 20) {
		fDelayUs = 2;
	}
	fNoPage = 0;
	PE_parse_boot_argn("mp_touch_nopage", &fNoPage, sizeof(fNoPage));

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
	/* Leave page on EVENT_BUF_ADDR for fast/no-page reads. */
	nvtSetPage(fEventBuf);
	memcpy(fPrevHdr, p00, sizeof(fPrevHdr));
	fPrevCsum = p00[64];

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
		fTimer->setTimeoutMS(NVT_POLL_MS);
	}
	registerService();
	return true;
}

void
NVTTS::free(void)
{
	OSSafeReleaseNULL(fInterrupt);
	OSSafeReleaseNULL(fTimer);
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
		/* INT is a short pulse and may return high before the sample: poll unconditionally. */
		self->readReport();
		self->fTimer->setTimeoutMS(NVT_POLL_MS);
	} else if (self->fDownMap) {
		self->liftAll(" (timeout)");
	}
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
	if (!anyNonZero || !nvtChecksumOK(buf)) {
		return 0xFFFFFFFFu;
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
	static uint32_t sTicks = 0;
	if (fLog && (sTicks++ % 250u) == 0u) {
		IOLog("NVT: hb int=%d lo=%u hdr=%02x %02x %02x %02x %02x %02x %02x %02x c=%02x/%02x down=%x reps=%u\n",
		    intVal ? 1 : 0, fIntLowCnt,
		    buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7],
		    buf[64], calc, fDownMap, fReports);
		fIntLowCnt = 0;
	}
	uint32_t seen = parseReport(buf, xs, ys);
	if (seen == 0xFFFFFFFFu) {
		if (fLog && fBadLogs++ < 6) {
			IOLog("NVT: bad/csum hdr %02x %02x %02x %02x c=%02x/%02x\n",
			    buf[0], buf[1], buf[2], buf[3], buf[64], calc);
		}
		if (fDownMap != 0 && ++fIdleStreak >= 5) {
			liftAll(" (bad streak)");
			fIdleStreak = 0;
		}
		return;
	}
	fIdleStreak = 0;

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
