# NEXTMegaCD control CPU firmware (RV32IMC, PicoRV32)
# Needs clang + ld.lld (any recent LLVM) or set CC/LD to a riscv32 GCC.
CC      := clang
LD      := ld.lld
OBJCOPY := llvm-objcopy
TARGET  := --target=riscv32-unknown-elf -march=rv32ic -mabi=ilp32
CFLAGS  := $(TARGET) -Oz -ffreestanding -fno-common -fno-strict-aliasing -ffunction-sections -fdata-sections -fstack-usage \
           $(EXTRA) -Wall -Wno-unused-function -Wno-initializer-overrides -Wno-empty-body -I. -Ifatfs -Iinclude
SRCS    := main.c mcd.c pi.c lib.c sd.c osd.c input.c fatfs/ff.c fatfs/ffunicode.c
B       ?= build
# 52 KB in 13 block RAMs of 1K x 32 (fw_a.hex ... fw_m.hex; 0.20: was 48 KB)
FWWORDS := 13312
LDS     := link.ld
OBJS    := $(patsubst %.c,$(B)/%.o,$(SRCS)) $(B)/start.o

all: $(B)/fw.hex check-nomul

# (0.23: every object is rebuilt when this file changes: 0.21 changed -march
# and kept older objects with multiply instructions, which the CPU without
# a multiplier runs as something else, and the SD card was not read)
$(OBJS): Makefile

$(B)/%.o: %.c $(wildcard *.h fatfs/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# (lib.c at -Os: -Oz calls libgcc helpers for its 64-bit shifts; input.c
# has none since 0.18 and builds at -Oz with the rest)
$(B)/lib.o: $(B)/%.o: %.c $(wildcard *.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Os -c $< -o $@

$(B)/start.o: start.S
	@mkdir -p $(B)
	$(CC) $(TARGET) -c $< -o $@

$(B)/fw.elf: $(OBJS) $(LDS)
	$(LD) -T $(LDS) --gc-sections --relax-gp -o $@ $(OBJS)
# (0.67: --relax-gp: gp-relative small data, link.ld/start.S; ~3 KB smaller)
	@e=$$(llvm-nm $@ | sed -n 's/ [A-Za-z] __bss_end$$//p'); t=$$(llvm-nm $@ | sed -n 's/ [A-Za-z] __stack_top$$//p'); \
	python3 tools/stack_peak.py $@ $(B) $$((0x$$t - 0x$$e)) || { echo "firmware too big for its stack"; rm -f $@; exit 1; }
# (0.65: the stack's deepest chain measured, with 64 bytes to spare, in place
# of a fixed 1408 bytes free, which 0.63 and 0.64 passed and still overran)

$(B)/fw.bin: $(B)/fw.elf
	$(OBJCOPY) -O binary $< $@

# one 32-bit little-endian word per line for $readmemh, padded to the RAM
# size, then split into the 1K-word banks
$(B)/fw.hex: $(B)/fw.bin
	python3 tools/bin2hex.py $< $@ $(FWWORDS)
	python3 -c "import sys; w=open('$@').read().split(); [open('$(B)/fw_%c.hex' % (97+i),'w').write('\\n'.join(w[i*1024:(i+1)*1024])+'\\n') for i in range(len(w)//1024)]"
	@echo "firmware: $$(stat -c %s $<) bytes of $$(($(FWWORDS) * 4))"

clean:
	rm -rf build build_sim

# 0.23: the CPU has no multiplier, so no M instruction may be in the code
check-nomul: $(B)/fw.elf
	@n=$$(llvm-objdump -d --mattr=+m $< | grep -cP '\t(mul|div|rem)[a-z]*\t'); if [ $$n -ne 0 ]; then echo "firmware has $$n M instructions"; exit 1; fi
