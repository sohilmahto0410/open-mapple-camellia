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
#define NVT_POLL_MS         10
#define NVT_DEFAULT_BUF     0x21C00u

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
	inline void spiDelay(void) {
		IODelay(1); /* ~1 us half-period (~500 kHz Mode 0) prevents NT36672C MISO 0xFF bit-leaks */
	}
	uint8_t spiXferByte(uint8_t tx) {
		uint8_t rx = 0;
		for (int i = 7; i >= 0; i--) {
			gpioSet(fMO, (tx >> i) & 1);
			spiDelay();
			gpioSet(fCLK, true);
			spiDelay();
			rx = (uint8_t)((rx << 1) | (gpioGet(fMI) ? 1 : 0));
			gpioSet(fCLK, false);
		}
		return rx;
	}
	void nvtSetPage(uint32_t addr) {
		uint8_t cmd[3] = { 0xFF, (uint8_t)((addr >> 15) & 0xFF), (uint8_t)((addr >> 7) & 0xFF) };
		gpioSet(fCS, false);
		spiDelay();
		for (int i = 0; i < 3; i++) {
			spiXferByte(cmd[i]);
		}
		spiDelay();
		gpioSet(fCS, true);
		spiDelay();
	}
	void nvtRead(uint32_t addr, uint8_t *out, uint32_t len) {
		nvtSetPage(addr);
		gpioSet(fCS, false);
		spiDelay();
		spiXferByte((uint8_t)(addr & 0x7F));
		spiXferByte(0x00); /* Novatek SPI read dummy byte */
		for (uint32_t i = 0; i < len; i++) {
			out[i] = spiXferByte(0x00);
		}
		spiDelay();
		gpioSet(fCS, true);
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
	uint32_t                fMode, fLog;
	uint32_t                fDownMap;
	uint32_t                fLastX[NVT_MAX_FINGERS];
	uint32_t                fLastY[NVT_MAX_FINGERS];
	uint32_t                fReports, fBadLogs, fIdleStreak;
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

	uint8_t probe[16];
	memset(probe, 0, sizeof(probe));
	nvtRead(fEventBuf, probe, sizeof(probe));
	IOLog("NVT: live mode=%u buf=0x%x pins(mo=%u mi=%u clk=%u cs=%u int=%u) probe=%02x %02x %02x %02x %02x %02x\n",
	    fMode, fEventBuf, fMO, fMI, fCLK, fCS, fINT,
	    probe[0], probe[1], probe[2], probe[3], probe[4], probe[5]);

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
		/* INT is an edge-falling pulse (returns high between packets while a finger stays down). */
		if (!self->gpioGet(self->fINT) || self->fDownMap != 0) {
			self->readReport();
		}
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
	/* All 0x00 or 0xFF means bus idle / no firmware response. */
	bool anyNonZero = false, anyNonFF = false;
	for (uint32_t i = 0; i < 8; i++) {
		if (buf[i] != 0x00) anyNonZero = true;
		if (buf[i] != 0xFF) anyNonFF = true;
	}
	if (!anyNonZero || !anyNonFF) {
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
		if (st == 1 || st == 2 || st == 3) {
			uint8_t w = buf[off + 4];
			uint8_t p = buf[off + 5];
			/* Reject floating/noisy SPI reads where width/pressure are both 0xFF. */
			if (w == 0xFF && p == 0xFF) {
				continue;
			}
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
	nvtRead(fEventBuf, buf, sizeof(buf));
	uint32_t seen = parseReport(buf, xs, ys);
	if (seen == 0xFFFFFFFFu) {
		if (fDownMap != 0 && ++fIdleStreak <= 3) {
			/* Keep finger state across brief SPI idle glitches during fast drags. */
			if (fMode == 1) {
				fTimer->setTimeoutMS(NVT_STALE_MS);
			}
			return;
		}
		if (fLog && fBadLogs++ < 10) {
			IOLog("NVT: idle/bad hdr %02x %02x %02x %02x\n", buf[0], buf[1], buf[2], buf[3]);
		}
		return;
	}
	fIdleStreak = 0;

	/* Double-read verify any newly appearing finger or huge single-frame jump (>300 px)
	 * to kill transient SPI ghost touches (e.g. f3/f6/f7 at y=31,97) and bogus lift jumps. */
	bool suspect = (seen & ~fDownMap) != 0;
	for (uint32_t f = 0; !suspect && f < NVT_MAX_FINGERS; f++) {
		if ((seen & fDownMap & (1u << f))) {
			int dx = (int)xs[f] - (int)fLastX[f];
			int dy = (int)ys[f] - (int)fLastY[f];
			if (dx < -300 || dx > 300 || dy < -300 || dy > 300) {
				suspect = true;
			}
		}
	}
	if (suspect) {
		uint8_t buf2[NVT_POINT_BYTES];
		uint32_t xs2[NVT_MAX_FINGERS] = { 0 }, ys2[NVT_MAX_FINGERS] = { 0 };
		IODelay(150);
		nvtRead(fEventBuf, buf2, sizeof(buf2));
		uint32_t seen2 = parseReport(buf2, xs2, ys2);
		if (seen2 == 0xFFFFFFFFu) {
			return;
		}
		uint32_t confirmed = 0;
		for (uint32_t f = 0; f < NVT_MAX_FINGERS; f++) {
			if ((seen & seen2) & (1u << f)) {
				int dx = (int)xs[f] - (int)xs2[f];
				int dy = (int)ys[f] - (int)ys2[f];
				if (dx >= -48 && dx <= 48 && dy >= -48 && dy <= 48) {
					xs[f] = xs2[f];
					ys[f] = ys2[f];
					confirmed |= (1u << f);
				}
			}
		}
		seen = confirmed;
	}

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
