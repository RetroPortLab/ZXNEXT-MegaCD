// AmigaNext control processor: hardware registers (see next/host_soc.v)
#ifndef HW_H
#define HW_H

#include <stdint.h>

#define REG(n) (*(volatile uint32_t *)(0x10000000u + ((n) << 2)))

#define HOST_CTRL   REG(0x00)   // bit0 UIO, bit1 FPGA (floppy), bit2 OSD
#define HOST_DATA   REG(0x01)   // write: send 16-bit word, read: reply
#define SPI_DATA    REG(0x02)   // write: send byte; read: [8] busy, [7:0] rx
#define SPI_CTRL    REG(0x03)   // [0] SD CS (1 = deselect), [15:8] divider
#define PS2_KBD     REG(0x04)   // read: [8] valid, [7:0] byte (pops)
#define PS2_MOUSE   REG(0x05)
#define KEYB_LO     REG(0x06)   // Next membrane matrix bits 0..31
#define KEYB_HI     REG(0x07)   // bits 32..55
#define AMIGA_KBD   REG(0x08)   // [9:8] type (0 mouse x, 1 mouse y, 2 key, 3 osd key), [7:0] data
#define AMIGA_MBTN  REG(0x09)   // mouse buttons
#define PS2_LINES   REG(0x0A)   // write [3:2] data low, [1:0] clk low; read [3:2] data, [1:0] clk
#define UART        REG(0x0B)   // write byte / read [0] busy
#define MISC        REG(0x0C)   // [1] 15 kHz RGB on VGA, [2] DVI, [3] 1 MB ROM, [4] CD32, [6] hide status bar, [7] reboot to Next
#define INPUTS      REG(0x0D)   // [5:0] joy L, [13:8] joy R, [18:16] buttons, [19] fdd led, [20] AGA build
#define MS_TIMER    REG(0x0E)   // milliseconds since power-on
#define TST_ADDR    REG(0x0F)   // SRAM test port (A500 build): byte address, [24] fast block
#define TST_DATA    REG(0x10)   // write: start write; read: last read data
#define TST_CTRL    REG(0x11)   // write: start read; read: [0] busy
#define POST        REG(0x12)   // status bar code shown by hardware at the top left
#define AK_CS       REG(0x13)   // CD32 Akiko bridge transfer select (AKCS_*), 0 = end
#define AK_DATA     REG(0x14)   // write: push word; read: current byte/word, then pop
#define AK_STATUS   REG(0x15)   // [6:5] guest resets, [4] cmd, [3] sector req, [2] rx busy, [1] cdda req, [0] nvram dirty
#define CDDA_DATA   REG(0x16)   // CD audio sample (left, then right)
#define CDDA_FLUSH  REG(0x17)
#define RING_STAT   REG(0x35)   // (0.51) [31:25] the word RAMs' most waiting, [24:18] the PCM's most SRAM use (/128 of ~20 ms; read clears), [16:0] words in the CD ring
#define JOY_MASK    REG(0x19)   // [21:11] right port, [10:0] left port: hidden from the Amiga
#define JOY_RAW     REG(0x1A)   // same layout, 1 = pressed (Minimig _joy bit order)
#define VIDEO       REG(0x1B)   // [1:0] scanlines, [2] HDMI fit, [8:3] HDMI crop start, [9] status boxes
#define SPI_BURST   REG(0x18)   // write: receive N bytes (0xFF out); read: next 32-bit word, first byte in [7:0]
#define SPI_CRC     REG(0x1F)   // read: [0] the last burst (data + its 2 CRC bytes) failed CRC16

#define AKCS_CMD 0x1
#define AKCS_SEC 0x3
#define AKCS_NVR 0x5
#define AKCS_SUB 0x9
#define AK_CS       REG(0x13)   // CD32 Akiko host bridge: [0] transfer, [1] sector, [2] NVRAM, [3] subcode; 0 ends it
#define AK_DATA     REG(0x14)   // write: push word/byte; read: current byte/word, then advance
#define AK_STATUS   REG(0x15)   // [6:5] guest resets, [4] command pending, [3] sector wanted, [2] result busy, [1] CD audio wants data, [0] NVRAM dirty
#define CDDA_DATA   REG(0x16)   // CD audio FIFO: left, right, left, ... (signed 16-bit)
#define CDDA_FLUSH  REG(0x17)
#define JOY_MASK    REG(0x19)   // [21:11] right port, [10:0] left port: hidden from the Amiga
#define JOY_RAW     REG(0x1A)   // same layout, 1 = pressed (Minimig _joy bit order)
#define VIDEO       REG(0x1B)   // [1:0] scanlines, [2] HDMI fit, [8:3] HDMI crop start, [9] status boxes
#define SPI_BURST   REG(0x18)   // write: receive N bytes (0xFF out); read: next 32-bit word, first byte in [7:0]
#define SPI_CRC     REG(0x1F)   // read: [0] the last burst (data + its 2 CRC bytes) failed CRC16

#define HOST_UIO  1
#define HOST_FPGA 2
#define HOST_OSD  4

#define BTN_DRIVE  (1u << 16)   // "Drive" / DivMMC button
#define BTN_NMI    (1u << 17)   // NMI / Multiface button
#define BTN_RESET  (1u << 18)

static inline uint32_t millis(void) { return MS_TIMER; }
void delay_ms(uint32_t ms);

#endif
