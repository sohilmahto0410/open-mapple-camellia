/*
 * Entry for mt6833_shim (loaded at 0xA0000000 by uefi_jump.ko, MMU & D-cache off).
 * Sets up stack at 0xA0200000, masks IRQs, logs breadcrumb "SHIM" to ramoops
 * console (0x4811F000), and calls shim_main().
 */
	.section .text.head, "ax"
	.globl _head
_head:
	b	_start
	.long	0
	.quad	0
	.quad	_end
	.quad	0xa
	.quad	0
	.quad	0
	.quad	0
	.ascii	"ARM\x64"
	.long	0

	.text
	.globl _start
_start:
	msr	daifset, #0xf
	/* Immediate breadcrumb "SHIM_OK\n" in ramoops console (0x4811F000) */
	movz	x2, #0xf000
	movk	x2, #0x4811, lsl #16
	movz	w3, #0x4244		/* "DBGC" */
	movk	w3, #0x4347, lsl #16
	str	w3, [x2, #0]
	movz	w3, #8
	str	w3, [x2, #4]
	str	w3, [x2, #8]
	movz	w3, #0x4853		/* "SHIM" */
	movk	w3, #0x4d49, lsl #16
	str	w3, [x2, #12]
	movz	w3, #0x4f5f		/* "_OK\n" */
	movk	w3, #0x0a4b, lsl #16
	str	w3, [x2, #16]
	dsb	sy

	/* Use dedicated clean stack at 0xA0204000 (grows down into 0xA0200000).
	 * Switch SPSel to SP_EL1 BEFORE loading sp! */
	msr	spsel, #1
	movz	x1, #0x4000
	movk	x1, #0xa020, lsl #16
	mov	sp, x1

	adr	x1, vectors
	msr	vbar_el1, x1
	isb

	adr	x1, _bss_start
	adr	x2, _bss_end
1:	cmp	x1, x2
	b.hs	2f
	str	xzr, [x1], #8
	b	1b
2:	bl	shim_main
3:	wfe
	b	3b

.macro vent slot
	.balign	0x80
	mov	x0, #\slot
	b	exc_entry
.endm

	.balign	0x800
	.globl vectors
vectors:
	vent 0
	vent 1
	vent 2
	vent 3
	vent 4
	vent 5
	vent 6
	vent 7
	vent 8
	vent 9
	vent 10
	vent 11
	vent 12
	vent 13
	vent 14
	vent 15

exc_entry:
	bl	shim_exc
4:	wfe
	b	4b
