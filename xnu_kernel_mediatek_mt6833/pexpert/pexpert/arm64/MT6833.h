/*
 * Board config for the Redmi Note 10T 5G / Note 10 5G ("camellia", MediaTek MT6833 /
 * Dimensity 700): 6x Cortex-A55 (0xd05 r2p0) + 2x Cortex-A76 (0xd0b r4p0), ARMv8.2,
 * no PAC, 16K pages, GICv3.
 *
 * Key verified differences vs MT6781.h:
 *  - MAPPLE_VTIMER_INTID = 27 (PPI 11 + 16, read from live /timer; NOT 19!)
 *  - PWRAP base = 0x10026000 (MT6359P PMIC, NOT 0x1000d000 MT6358/MT6366!)
 *  - ramoops console zone = 0x4811f000 (pstore 0x48090000..0x48170000)
 *  - LK framebuffer = 0x7ba10000, stride 4352 (1088px BGRX, NOT 4320!)
 *  - Hot-jump entry from Linux requires waking GICR_WAKER and clearing the
 *    private SGI/PPI frame before touching GICR_ISENABLER0 (from uefi-camellia).
 */

#ifndef _PEXPERT_ARM64_MT6833_H
#define _PEXPERT_ARM64_MT6833_H

#define NO_MONITOR                1
#define NO_ECORE                  1

#define MT6833                    1
#define MAPPLE_SMP_MAX_CPUS       8

#define ARM_ARCH_TIMER
#define __ARM_ARCH__              8
#define __ARM_VMSA__              8
#define __ARM_VFP__               4
#define __ARM_COHERENT_CACHE__    1
#define __ARM_DEBUG__             7
#define __ARM_ENABLE_SWAP__       1
#define __ARM_V8_CRYPTO_EXTENSIONS__ 1
#define __ARM_PAN_AVAILABLE__     1
#define __ARM_16K_PG__            1

#define HAS_GIC_V3                1

#define MPIDR_CORETYPE_SHIFT      (16)
#define MPIDR_CORETYPE_WIDTH      (3)
#define MPIDR_CORETYPE_MASK       ((1ULL << MPIDR_CORETYPE_WIDTH) - 1)
#define MPIDR_CORETYPE_ACC_E      (0ULL)
#define MPIDR_CORETYPE_ACC_P      (1ULL)

#ifndef ASSEMBLER
#define PLATFORM_PANIC_LOG_DISABLED
#endif /* ! ASSEMBLER */

/* Verified live from /timer interrupts = <1 13 4  1 14 4  1 11 4  1 10 4> */
#define MAPPLE_VTIMER_INTID       27
#define MAPPLE_PTIMER_INTID       30
#define MAPPLE_IPI_SGI            1
#define GIC_SPURIOUS_IRQ          1023

#define MT6833_GICD_BASE          0x0C000000ULL
#define MT6833_GICR_BASE          0x0C040000ULL
#define GICR_PE_SIZE              0x20000

/* Verified live MMIO blocks */
#define MT6833_TOPCKGEN_BASE      0x10000000ULL
#define MT6833_INFRACFG_AO_BASE   0x10001000ULL
#define MT6833_GPIO_BASE          0x10005000ULL
#define MT6833_TOPRGU_BASE        0x10007000ULL
#define MT6833_APMIXED_BASE       0x1000C000ULL
#define MT6833_KEYPAD_BASE        0x10010000ULL
#define MT6833_PWRAP_BASE         0x10026000ULL
#define MT6833_UART0_BASE         0x11002000ULL
#define MT6833_THERM_CTRL_BASE    0x1100B000ULL
#define MT6833_BTIF_BASE          0x1100C000ULL
#define MT6833_SPI4_BASE          0x11018000ULL
#define MT6833_UFSHCI_BASE        0x11270000ULL
#define MT6833_UFS_PHY_BASE       0x11FA0000ULL
#define MT6833_I2C5_BASE          0x11E01000ULL
#define MT6833_I2C6_BASE          0x11F00000ULL
#define MT6833_MALI_BASE          0x13000000ULL
#define MT6833_MFGCFG_BASE        0x13FBF000ULL
#define MT6833_DISP_OVL0_BASE     0x14005000ULL
#define MT6833_DISP_RDMA0_BASE    0x14007000ULL
#define MT6833_DSI0_BASE          0x14013000ULL
#define MT6833_WIFI_BASE          0x18000000ULL
#define MT6833_CONSYS_BASE        0x18002000ULL

/* RAM & persistent log addresses (live verified on M2103K19C) */
#define MT6833_DRAM_BASE          0x40000000ULL
#define MT6833_RAMOOPS_BASE       0x48090000ULL
#define MT6833_RAMOOPS_CONSOLE    0x4811F000ULL
#define MT6833_RAMOOPS_SIZE       0x00040000U
#define MT6833_FB_BASE            0x7BA10000ULL
#define MT6833_FB_WIDTH           1080U
#define MT6833_FB_HEIGHT          2400U
#define MT6833_FB_STRIDE          4352U  /* 1088 * 4 (BGRX32, uefi-camellia verified) */

/* GICv3 register definitions (Arm IHI 0069G) */
#define GICD_CTLR                 0x0
#define GICD_CTLR_ENABLEGRP1      0x1
#define GICD_CTLR_ENABLEGRP1A     0x2
#define GICD_CTLR_ARE_NS          0x10
#define GICD_CTLR_RWP             0x80000000

#define GICR_TYPER                0x08
#define GICR_WAKER                0x14
#define GICR_IGROUPR0             0x10080
#define GICR_ISENABLER0           0x10100
#define GICR_ICENABLER0           0x10180
#define GICR_ICPENDR0             0x10280
#define GICR_ICACTIVER0           0x10380
#define GICR_IPRIORITYR0          0x10400

#define GICR_TYPER_AFFINITY_VALUE_SHIFT 32
#define GICR_TYPER_LAST           0x10
#define GICR_WAKER_PROCESSORSLEEP 0x2
#define GICR_WAKER_CHILDRENASLEEP 0x4
#define ICC_CTLR_EOIMODE          0x2
#define ICC_SRE_SRE               0x1

#endif /* ! _PEXPERT_ARM64_MT6833_H */
