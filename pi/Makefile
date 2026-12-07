# mcdpi: the Pi's half of NEXTMegaCD's CHD discs (see mcdpi.c), for NextPi
# on the Next's Raspberry Pi Zero (ARMv6, hard float): one static program,
# built with zig's C compiler (pip install ziglang) and libchdr (libchdr/:
# libchdr's own sources, from its "Play" integration branch, b287631d, with
# the parts of the LZMA SDK 19.00 and zlib 1.2.13 it uses).
# make -> ../sdcard/machines/megacd/mcdpi.gz, which the core sends to the Pi.
ZIG    ?= python3 -m ziglang
L      := libchdr
CFLAGS := -target arm-linux-musleabihf -mcpu=arm1176jzf_s -Os -s -static \
          -ffunction-sections -fdata-sections -Wl,--gc-sections -w \
          -I$(L)/include -I$(L)/deps/zlib-1.2.13 -I$(L)/deps/lzma-19.00/include -D_7ZIP_ST
SRCS   := mcdpi.c $(L)/src/libchdr_bitstream.c $(L)/src/libchdr_cdrom.c $(L)/src/libchdr_chd.c \
          $(L)/src/libchdr_flac.c $(L)/src/libchdr_huffman.c \
          $(addprefix $(L)/deps/lzma-19.00/src/,LzmaDec.c LzmaEnc.c LzFind.c Alloc.c CpuArch.c) \
          $(addprefix $(L)/deps/zlib-1.2.13/,inflate.c inftrees.c inffast.c zutil.c crc32.c adler32.c)
OUT    := ../sdcard/machines/megacd/mcdpi.gz

all: $(OUT)

build/mcdpi: $(SRCS)
	@mkdir -p build
	$(ZIG) cc $(CFLAGS) -o $@ $(SRCS) -lpthread

$(OUT): build/mcdpi
	gzip -9 -n -c $< > $@
	@echo "mcdpi: $$(stat -c %s $<) bytes, $$(stat -c %s $@) gzipped"

clean:
	rm -f build/mcdpi
