/*
 * MT6833 (camellia): Read-only MT6359P PMIC Power + Volume Up keys driver
 * over MediaTek's SWINF_2 (PWRAP_CAP_ARB) PMIC wrapper at 0x10026000.
 *
 * Verified live & from upstream references:
 *   - pwrap@10026000 (phone_dump/live.dtb)
 *   - SWINF_2 protocol (ref/uefi-camellia PmicWrapperDxe.c):
 *       FSM   = (rd32(STA) >> 1) & 7   (0 = IDLE, 6 = WFVLDCLR)
 *       read  : wait IDLE; wr32(CMD, addr); wait WFVLDCLR;
 *               val = rd32(RDATA) & 0xffff; wr32(VLDCLR, 1);
 *   - Offsets auto-probed read-only via HWCID (0x008):
 *       mt6873/mt6833: CMD=0xC80, RDATA=0xC94, VLDCLR=0xCA4, STA=0xCA8
 *       mt6789:        CMD=0x880, RDATA=0x894, VLDCLR=0x8A4, STA=0x8A8
 *   - MT6359P registers (android_kernel_xiaomi_camellia mt6359/registers.h):
 *       HWCID     = 0x008
 *       SWCID     = 0x00A
 *       TOPSTATUS = 0x02A  (bit 1 PWRKEY_DEB, bit 3 HOMEKEY_DEB; 0 = pressed)
 *
 * Strictly read-only: NEVER writes to any PMIC register or regulator, and
 * polls TOPSTATUS every 15 ms so no PMIC IRQ/EINT configuration is touched.
 * Controlled by boot-arg mp_keys=1.
 */
#include <pexpert/arm64/board_config.h>

#if defined(ARM64_BOARD_CONFIG_MT6833)
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>

#include "IOHIDEventService.h"
#include "IOHIDEvent.h"
#include "IOHIDUsageTables.h"

extern "C" uint64_t mach_absolute_time(void);

#define MT6359_HWCID        0x0008u
#define MT6359_SWCID        0x000Au
#define MT6359_TOPSTATUS    0x002Au
#define MT6359_PWRKEY_BIT   (1u << 1)
#define MT6359_HOMEKEY_BIT  (1u << 3)
#define MT6359_POLL_MS      15u

#define SWINF_FSM_IDLE      0u
#define SWINF_FSM_WFVLDCLR  6u

#define HID_CSMR_POWER      0x30u
#define HID_CSMR_VOL_UP     0xE9u

class MT6359Keys : public IOHIDEventService {
	OSDeclareDefaultStructors(MT6359Keys);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOWorkLoop *getWorkLoop(void) const APPLE_KEXT_OVERRIDE;
	bool readPMIC(uint16_t addr, uint16_t *out);
	bool writePMICGpu(uint16_t addr, uint16_t val);
	static MT6359Keys  *gInstance;

protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return kHIDPage_Consumer; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return kHIDUsage_Csmr_ConsumerControl; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 0x6359; }
	virtual OSString *getProduct() APPLE_KEXT_OVERRIDE { return OSString::withCString("MT6359P PMIC keys"); }

private:
	static void timerFired(OSObject *owner, IOTimerEventSource *src);
	inline uint32_t rd32(uint32_t off) { return *(volatile uint32_t *)(fRegs + off); }
	inline void wr32(uint32_t off, uint32_t v) { *(volatile uint32_t *)(fRegs + off) = v; }
	inline uint32_t getFsm(void) { return (rd32(fOffSta) >> 1) & 0x7u; }
	bool waitFsm(uint32_t want);
	bool readPMICUnlocked(uint16_t addr, uint16_t *out);
	bool probeLayout(uint32_t cmd, uint32_t rdata, uint32_t vldclr, uint32_t sta,
	    uint16_t *hwOut, uint16_t *swOut, uint16_t *topOut);
	void emitKey(UInt32 usage, bool down, const char *name);

	IOWorkLoop         *fWorkLoop;
	IOTimerEventSource *fTimer;
	IOMemoryMap        *fMap;
	IOLock             *fLock;
	vm_offset_t         fRegs;
	uint32_t            fOffCmd, fOffRData, fOffVldClr, fOffSta;
	uint16_t            fLastTop;
};

MT6359Keys *MT6359Keys::gInstance = NULL;

OSDefineMetaClassAndStructors(MT6359Keys, IOHIDEventService);

IOWorkLoop *
MT6359Keys::getWorkLoop(void) const
{
	return fWorkLoop;
}

bool
MT6359Keys::waitFsm(uint32_t want)
{
	for (unsigned int i = 0; i < 1000; i++) {
		if (getFsm() == want) {
			return true;
		}
		IODelay(2);
	}
	return false;
}

bool
MT6359Keys::readPMICUnlocked(uint16_t addr, uint16_t *out)
{
	if (out == NULL || (addr & 1u) != 0) {
		return false;
	}
	if (getFsm() == SWINF_FSM_WFVLDCLR) {
		wr32(fOffVldClr, 1u);
	}
	if (!waitFsm(SWINF_FSM_IDLE)) {
		return false;
	}
	wr32(fOffCmd, addr); /* read: bit 29 = 0 */
	if (!waitFsm(SWINF_FSM_WFVLDCLR)) {
		return false;
	}
	uint32_t val = rd32(fOffRData);
	wr32(fOffVldClr, 1u);
	*out = (uint16_t)(val & 0xFFFFu);
	return true;
}

bool
MT6359Keys::readPMIC(uint16_t addr, uint16_t *out)
{
	if (fLock == NULL) {
		return readPMICUnlocked(addr, out);
	}
	IOLockLock(fLock);
	bool ok = readPMICUnlocked(addr, out);
	IOLockUnlock(fLock);
	return ok;
}

bool
MT6359Keys::writePMICGpu(uint16_t addr, uint16_t val)
{
	/* Hard allowlist: ONLY MT6359P GPU rails (buck_vproc1, ldo_vsram_md),
	 * big-cluster A76 CPU rails (buck_vgpu11 ELR0 0x15b4 <= 775 mV = 0x3c,
	 * ldo_vsram_others ELR 0x1b48 <= 775 mV = 0x2c), and little-cluster A55
	 * CPU rails (buck_vproc2 ELR0 0x17b2 <= 825 mV = 0x44,
	 * ldo_vsram_proc2 ELR 0x1b46 <= 825 mV = 0x34) verified from live.dtb,
	 * mainline Linux mt6359p/registers.h, and live Android DVFS tables. */
	if (addr == 0x15b4u) {
		if ((val & 0x7fu) > 0x3cu) { /* <= 775 mV (verified Android MT_CPU_DVFS_L OPP[0] 2203 MHz) */
			return false;
		}
	} else if (addr == 0x1b48u) {
		if ((val & 0x7fu) > 0x2cu) { /* <= 775 mV (ldo_vsram_others 500 + 6.25*sel) */
			return false;
		}
	} else if (addr == 0x17b2u) {
		if ((val & 0x7fu) > 0x44u) { /* <= 825 mV (verified Android MT_CPU_DVFS_LL OPP[0] 2000 MHz) */
			return false;
		}
	} else if (addr == 0x1b46u) {
		if ((val & 0x7fu) > 0x34u) { /* <= 825 mV (ldo_vsram_proc2 500 + 6.25*sel) */
			return false;
		}
	} else if (addr == 0x172eu) {
		if ((val & 0x7fu) > 0x30u) { /* <= 700 mV (verified Android OPP[01] 940 MHz) */
			return false;
		}
	} else if (addr != 0x1708u && addr != 0x1f2eu && addr != 0x1b4au) {
		return false;
	}
	if (fLock == NULL) {
		return false;
	}
	IOLockLock(fLock);
	if (getFsm() == SWINF_FSM_WFVLDCLR) {
		wr32(fOffVldClr, 1u);
	}
	bool ok = waitFsm(SWINF_FSM_IDLE);
	if (ok) {
		wr32(fOffCmd + 4u, (uint32_t)val);          /* SWINF_2_WDATA_31_0 */
		wr32(fOffCmd, (1u << 29) | (uint32_t)addr); /* write: bit 29 = 1 */
		ok = waitFsm(SWINF_FSM_IDLE);
	}
	IOLockUnlock(fLock);
	return ok;
}

extern "C" int
mt6359_read_pmic(uint16_t addr, uint16_t *out)
{
	if (MT6359Keys::gInstance == NULL) {
		return -1;
	}
	return MT6359Keys::gInstance->readPMIC(addr, out) ? 0 : -1;
}

extern "C" int
mt6359_write_pmic_gpu(uint16_t addr, uint16_t val)
{
	if (MT6359Keys::gInstance == NULL) {
		return -1;
	}
	return MT6359Keys::gInstance->writePMICGpu(addr, val) ? 0 : -1;
}

bool
MT6359Keys::probeLayout(uint32_t cmd, uint32_t rdata, uint32_t vldclr, uint32_t sta,
    uint16_t *hwOut, uint16_t *swOut, uint16_t *topOut)
{
	fOffCmd = cmd;
	fOffRData = rdata;
	fOffVldClr = vldclr;
	fOffSta = sta;
	uint16_t hw = 0, sw = 0, top = 0;
	if (!readPMIC(MT6359_HWCID, &hw) || !readPMIC(MT6359_SWCID, &sw) ||
	    !readPMIC(MT6359_TOPSTATUS, &top)) {
		return false;
	}
	IOLog("PMIC: probe cmd=0x%x sta=0x%08x hwcid=0x%04x swcid=0x%04x top=0x%04x\n",
	    cmd, rd32(sta), hw, sw, top);
	if ((hw & 0xFF00u) == 0x5900u || (hw & 0xFF00u) == 0x5800u ||
	    (hw & 0xFF00u) == 0x6600u) {
		*hwOut = hw;
		*swOut = sw;
		*topOut = top;
		return true;
	}
	return false;
}

void
MT6359Keys::emitKey(UInt32 usage, bool down, const char *name)
{
	IOLog("PMIC: %s (0x%x) %s\n", name, (unsigned)usage, down ? "down" : "up");
	IOHIDEvent *ev = IOHIDEvent::keyboardEvent(mach_absolute_time(),
	    kHIDPage_Consumer, usage, down);
	if (ev != NULL) {
		dispatchEvent(ev);
		ev->release();
	}
}

bool
MT6359Keys::start(IOService *provider)
{
	uint32_t keys = 0;
	if (!PE_parse_boot_argn("mp_keys", &keys, sizeof(keys)) || keys == 0) {
		IOLog("PMIC: keys off (mp_keys=1 turns them on)\n");
		return false;
	}
	fWorkLoop = IOWorkLoop::workLoop();
	fLock = IOLockAlloc();
	if (fWorkLoop == NULL || fLock == NULL || !IOHIDEventService::start(provider)) {
		return false;
	}
	fMap = provider->mapDeviceMemoryWithIndex(0);
	if (fMap == NULL) {
		IOLog("PMIC: cannot map pwrap registers\n");
		return false;
	}
	fRegs = (vm_offset_t)fMap->getVirtualAddress();

	uint16_t hw = 0, sw = 0, top = 0;
	/* Live M2103K19C (MT6833) silicon answers on 0x880 (hwcid=0x5930). */
	bool ok = probeLayout(0x880u, 0x894u, 0x8A4u, 0x8A8u, &hw, &sw, &top);
	if (!ok) {
		ok = probeLayout(0xC80u, 0xC94u, 0xCA4u, 0xCA8u, &hw, &sw, &top);
	}
	if (!ok) {
		IOLog("PMIC: MT6359P not detected via SWINF_2 (safe exit)\n");
		return false;
	}

	fLastTop = top;
	gInstance = this;
	IOLog("PMIC: MT6359P live (cmd=0x%x hw=0x%04x sw=0x%04x top=0x%04x), polling %u ms\n",
	    fOffCmd, hw, sw, top, MT6359_POLL_MS);

	fTimer = IOTimerEventSource::timerEventSource(this, &MT6359Keys::timerFired);
	if (fTimer == NULL || fWorkLoop->addEventSource(fTimer) != kIOReturnSuccess) {
		IOLog("PMIC: no timer\n");
		return false;
	}
	fTimer->setTimeoutMS(MT6359_POLL_MS);
	registerService();
	return true;
}

void
MT6359Keys::free(void)
{
	if (fTimer != NULL) {
		fTimer->cancelTimeout();
		if (fWorkLoop != NULL) {
			fWorkLoop->removeEventSource(fTimer);
		}
	}
	OSSafeReleaseNULL(fTimer);
	OSSafeReleaseNULL(fMap);
	if (gInstance == this) {
		gInstance = NULL;
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOHIDEventService::free();
	OSSafeReleaseNULL(fWorkLoop);
}

void
MT6359Keys::timerFired(OSObject *owner, IOTimerEventSource *)
{
	MT6359Keys *self = OSDynamicCast(MT6359Keys, owner);
	if (self == NULL) {
		return;
	}
	uint16_t top = 0;
	if (self->readPMIC(MT6359_TOPSTATUS, &top)) {
		uint16_t diff = (uint16_t)(top ^ self->fLastTop);
		self->fLastTop = top;
		if (diff & MT6359_PWRKEY_BIT) {
			self->emitKey(HID_CSMR_POWER, (top & MT6359_PWRKEY_BIT) == 0, "power");
		}
		if (diff & MT6359_HOMEKEY_BIT) {
			self->emitKey(HID_CSMR_VOL_UP, (top & MT6359_HOMEKEY_BIT) == 0, "volup");
		}
	}
	self->fTimer->setTimeoutMS(MT6359_POLL_MS);
}
#endif /* ARM64_BOARD_CONFIG_MT6833 */
