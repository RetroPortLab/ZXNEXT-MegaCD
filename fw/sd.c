// SNESNext: SD card over SPI, plus the FatFs disk I/O glue
#include "hw.h"
#include "lib.h"
#include "fatfs/ff.h"
#include "fatfs/diskio.h"

// two cards on one SPI bus with their own selects: SD0 (the Next's boot
// card) and SD1; SPI_CTRL bit 1 picks which one CS drives
static int card;          // the card this transfer is for
static int hc[2];         // 1 = SDHC/SDXC (block addressing)
static int ok_[2];
static uint32_t spi_ctrl_div = 67, div_[2] = {67, 67};
static uint32_t fast_div[2] = {1, 1};   // after start-up: 1 = full speed, 3 = half, 7 = a quarter (fussy cards)
#define sd_hc hc[card]

static inline uint8_t xfer(uint8_t b)
{
	while (SPI_DATA & 0x100) ;
	SPI_DATA = b;
	while (SPI_DATA & 0x100) ;
	return (uint8_t)SPI_DATA;
}

// deselecting clocks one more byte so the card lets go of MISO (both cards share it)
static void cs(int sel) { SPI_CTRL = (spi_ctrl_div << 8) | ((uint32_t)card << 1) | (sel ? 0 : 1); if (!sel) xfer(0xFF); }
static void use(int c) { card = c; spi_ctrl_div = div_[c]; }

// a card still busy (finishing a write) holds MISO low: wait for 0xFF
static int wait_ready(uint32_t ms)
{
	uint32_t t = millis();
	do { if (xfer(0xFF) == 0xFF) return 1; } while (millis() - t < ms);
	return 0;
}

static uint8_t cmd(uint8_t c, uint32_t arg)
{
	uint8_t crc = (c == 0) ? 0x95 : (c == 8) ? 0x87 : 0x01, r;
	if (c == 0) xfer(0xFF);
	else if (!wait_ready(500)) return 0xFF;
	xfer(0x40 | c);
	xfer(arg >> 24); xfer(arg >> 16); xfer(arg >> 8); xfer(arg);
	xfer(crc);
	for (int i = 0; i < 10; i++) if (!((r = xfer(0xFF)) & 0x80)) return r;
	return 0xFF;
}

static uint8_t acmd(uint8_t c, uint32_t arg) { cmd(55, 0); return cmd(c, arg); }

static int sd_init(int c)
{
	use(c);
	ok_[c] = 0;
	spi_ctrl_div = 67;                 // 53.8 MHz / 136 = ~400 kHz
	cs(0);
	delay_ms(10);                      // some cards want time after power-up / a mode change
	for (int i = 0; i < 20; i++) xfer(0xFF);
	cs(1);
	uint8_t r = 0xFF;
	for (int i = 0; i < 20 && r != 1; i++) { r = cmd(0, 0); if (r != 1) { cs(0); delay_ms(2); cs(1); } }
	if (r != 1) { cs(0); div_[c] = 67; return 0; }

	int v2 = 0;
	if (cmd(8, 0x1AA) == 1) {
		uint8_t b[4]; for (int i = 0; i < 4; i++) b[i] = xfer(0xFF);
		v2 = (b[2] == 1 && b[3] == 0xAA);
	}
	uint32_t t = millis();
	do { r = acmd(41, v2 ? 0x40000000 : 0); } while (r != 0 && millis() - t < 2000);   // slow cards take over 1 s
	if (r != 0) { cs(0); div_[c] = 67; return 0; }

	sd_hc = 0;
	if (v2 && cmd(58, 0) == 0) {
		uint8_t ocr = xfer(0xFF); xfer(0xFF); xfer(0xFF); xfer(0xFF);
		sd_hc = (ocr & 0x40) != 0;
	}
	if (!sd_hc) cmd(16, 512);
	cs(0);
	spi_ctrl_div = div_[c] = fast_div[c];   // 53.8 / 4 = 13.5 MHz, slower for fussy cards
	ok_[c] = 1;
	return 1;
}

static int wait_token(void)
{
	uint32_t t = millis(); uint8_t r;
	do { r = xfer(0xFF); } while (r == 0xFF && millis() - t < 200);
	return r == 0xFE;
}

// a 512-byte data block plus CRC through the hardware burst receiver, which
// also checks the CRC: 0 = the data arrived damaged (a card or wiring that
// can't keep up with the clock), so the caller retries and slows down
// MSU-1 streaming (0.22): a "buffer" at 0xF0000000 or above is not memory: the
// block goes straight into the SRAM by hardware (host_soc.v's stream), to
// the data ring or ([27]) the audio ring at position [14:0].  The burst is
// clocked at twice the usual rate (21 MHz) until a block arrives damaged.
uint8_t sd_stream_slow;        // (shown in the menu)
static int rx_block(uint8_t *buf)
{
	uint32_t b = (uint32_t)buf;
	if (b >= 0xF0000000u) {
		uint32_t ctl = ((uint32_t)card << 1);
		REG(0x2D) = (1u << 24) | ((b & 0x08000000u) ? 0x3D8000u | (b & 0x7FFE) : (b & 0x04000000u) ? 0x380000u | (b & 0x3FFFE) : 0x3D0000u | (b & 0x7FFE));
		if (!sd_stream_slow) SPI_CTRL = ctl;                  // divider 0, CS still low
		SPI_BURST = 514;
		while (REG(0x2D) & 1) ;
		REG(0x2D) = 0;
		SPI_CTRL = (spi_ctrl_div << 8) | ctl;
		if (!(SPI_CRC & 1)) return 1;
		sd_stream_slow = 1;
		return 0;
	}
	SPI_BURST = 514;
	if (((uint32_t)buf & 3) == 0) {
		uint32_t *w = (uint32_t *)buf;
		for (int i = 0; i < 128; i++) w[i] = SPI_BURST;
	}
	else for (int i = 0; i < 512; i += 4) {
		uint32_t v = SPI_BURST;
		buf[i] = v; buf[i + 1] = v >> 8; buf[i + 2] = v >> 16; buf[i + 3] = v >> 24;
	}
	(void)SPI_BURST;                  // CRC
	return !(SPI_CRC & 1);
}

static int sd_read(uint32_t lba, uint8_t *buf)
{
	cs(1);
	if (cmd(17, sd_hc ? lba : lba << 9) != 0 || !wait_token()) { cs(0); return 0; }
	int ok = rx_block(buf);
	cs(0);
	return ok;
}

// consecutive blocks: one CMD18 stream, ended with CMD12
static int sd_read_multi(uint32_t lba, uint8_t *buf, uint32_t count)
{
	cs(1);
	if (cmd(18, sd_hc ? lba : lba << 9) != 0) { cs(0); return 0; }
	int ok = 1;
	for (; count; count--, buf += 512) {
		if (!wait_token() || !rx_block(buf)) { ok = 0; break; }
	}
	xfer(0xFF);
	xfer(0x4C); xfer(0); xfer(0); xfer(0); xfer(0); xfer(0x61);   // CMD12
	xfer(0xFF);                                                    // stuff byte
	// A real card keeps streaming the next block for a byte or two after CMD12,
	// so the first non-FF byte is often data, not R1.  The blocks we asked for
	// already arrived intact; like ChaN's driver, don't fail on the R1 value
	// (the sim card answered cleanly, hardware made multi-sector reads fail).
	for (int i = 0; i < 16 && (xfer(0xFF) & 0x80); i++) ;
	uint32_t t = millis();
	while (xfer(0xFF) != 0xFF && millis() - t < 200) ;            // busy
	cs(0);
	return ok;
}

static int sd_write(uint32_t lba, const uint8_t *buf)
{
	cs(1);
	if (cmd(24, sd_hc ? lba : lba << 9) != 0) { cs(0); return 0; }
	xfer(0xFF); xfer(0xFE);
	for (int i = 0; i < 512; i++) xfer(buf[i]);
	xfer(0xFF); xfer(0xFF);
	int ok = (xfer(0xFF) & 0x1F) == 0x05;
	uint32_t t = millis();
	while (xfer(0xFF) == 0 && millis() - t < 500) ;
	cs(0);
	return ok;
}

// ------------------------------------------------------------ FatFs glue
DSTATUS disk_status(BYTE pdrv)     { return pdrv < 2 && ok_[pdrv] ? 0 : STA_NOINIT; }
DSTATUS disk_initialize(BYTE pdrv)
{
	int r = pdrv < 2 && sd_init(pdrv);
	return r ? 0 : STA_NOINIT;
}

// fussy cards: after two failed tries, start the card again at a slower clock
// (full speed -> half -> a quarter); it stays there until the next power-up
static int slow_down(void)
{
	int c = card;
	if (fast_div[c] >= 7) return 0;
	fast_div[c] = fast_div[c] == 1 ? 3 : 7;
	printf_("sd: SD%d slowed to 1/%d speed\n", c, fast_div[c] == 3 ? 2 : 4);
	return sd_init(c);
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
	if (pdrv > 1) return RES_PARERR;
	use(pdrv);
	for (int tries = 1; ; tries++) {
		if (count > 1 ? sd_read_multi(sector, buff, count) : sd_read(sector, buff)) return RES_OK;
		if (tries == 6 || ((tries & 1) == 0 && !slow_down())) return RES_ERROR;
	}
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
	if (pdrv > 1) return RES_PARERR;
	use(pdrv);
	for (; count; count--, sector++, buff += 512)
		for (int tries = 1; !sd_write(sector, buff); tries++)
			if (tries == 6 || ((tries & 1) == 0 && !slow_down())) return RES_ERROR;
	return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd_, void *buff)
{
	(void)pdrv; (void)buff;
	return cmd_ == CTRL_SYNC ? RES_OK : RES_PARERR;
}
