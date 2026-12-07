/* NEXTMegaCD control CPU: 52 KB block RAM at 0 (0.20: was 48 KB) */
MEMORY { RAM (rwx) : ORIGIN = 0x00000000, LENGTH = 52K }
SECTIONS {
	.text : { *(.text.start) *(.text*) *(.rodata*) *(.srodata*) } > RAM
	.data : { *(.data*) *(.sdata*) } > RAM
	.bss (NOLOAD) : { . = ALIGN(4); __bss_start = .; *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > RAM
	__stack_top = ORIGIN(RAM) + LENGTH(RAM);
	/* the stack needs up to ~1 KB (a game loaded from the menu's list); 0.17 and
	   0.18 left less, and it ran into FatFs's data: never again.  (0.27: 1408,
	   was 1536; the deepest call chain by the compiler's own figures is 944
	   bytes and the bench has never seen more than 800 in use.) */
	/* (the stack's room, 1.4 KB at least, is checked by the Makefile after the
	   link: lld tests an ASSERT here before RISC-V relaxation has shrunk the
	   code, so it fails a firmware that fits) */
	/DISCARD/ : { *(.comment) *(.riscv.attributes) }
}
