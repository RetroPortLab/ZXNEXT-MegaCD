// NEXTMegaCD control firmware: loads the Mega CD BIOS from the SD card into
// the SRAM, starts the console, plays the CD drive from a CUE/BIN image
// (mcd.c), keeps the backup RAM in a file, and runs the OSD menu and the
// keyboard pad.  (SNESNext's firmware, made over for the Mega CD.)
//
// GPL-3.0
#include "lib.h"
#include "hw.h"
#include "osd.h"
#include "icons.h"
#include "input.h"
#include "fatfs/ff.h"
#include "mcd.h"
#include "pi.h"

#define VERSION "NEXTMegaCD 0.69"
#define MACHINE "Mega CD"

#define CORE_CFG    REG(0x1C)
#define VID_DBG1    REG(0x1D)   // {console lines per frame [30:21], master clocks per frame [20:0]}
#define VID_DBG2    REG(0x1E)
#define KEY_PAD     REG(0x19)   // keyboard pad 1 (12 bits, Mega Drive order, 0.67)
#define FW_PADS     REG(0x2E)   // (0.67) both pads when remapped: [11:0] player 1, [23:12] player 2, [24] on
#define BRM_ADDR    REG(0x26)   // backup RAM: address
#define BRM_DATA    REG(0x27)   // backup RAM: a byte (both ways step the address)
#define BRM_DIRTY   REG(0x28)   // [0] the console wrote the backup RAM since the last read
// core_cfg bits (see next/megacdnext_core.v)
#define CC_RUN      (1u << 16)
#define CC_COLD     (1u << 17)
#define CC_PAL      (1u << 18)
#define CC_PADS_OFF (1u << 19)
#define CC_SWAP     (1u << 20)
#define CC_MDPAD    (1u << 21)
#define CC_EXPORT   (1u << 22)
#define CC_J3BUT    (1u << 23)
#define CC_SPRLIM   (1u << 24)
#define CC_YM3438   (1u << 25)
#define CC_CRAMDOT  (1u << 26)
#define CC_RAMCART  (1u << 27)
#define CC_AFILT(x) ((uint32_t)(x) << 28)   // audio low-pass: 0 off, 1 soft, 2 Model 1-like
#define CC_BOOST(x) ((uint32_t)(x) << 30)   // audio: x1, x2, x4

// SRAM (byte addresses)
#define BIOS_ADDR   0x000000u
#define BIOS_SIZE   0x20000u
#define PRG_ADDR    0x080000u
#define WORK_ADDR   0x020000u
#define CART_ADDR   0x100000u   // a Mega Drive cartridge's ROM
#define CART_MAX    0x300000u   // 3 MB
#define SRM_ADDR    0x0F0000u   // (0.60) a cartridge's save RAM: 64 KB, 200000 on as the 68000 sees it
#define CART_CFG    REG(0x29)   // [23] cartridge in, [8:0] address mask bits 21:13

static FATFS fs[2];
static int sd_mounted;
static int card_ok[2];
static int home_card;            // the card with /megacd: the default drive

// ------------------------------------------------------------ settings
static char disc_path[PATH_LEN] = "";
static char bios_path[PATH_LEN] = "";   // (0.18) the BIOS chosen in the menu, a .bin or .rom ("": boot.rom)
// (0.67) the pad button each Mega Drive button comes from (MiSTer's order:
// R L D U A B C Start Mode X Y Z; values 0-5 the stick's R L D U C B, 6-11
// Z Y X A Start Mode, 15 none): as wired, by default
static const uint8_t pad_default[12] = { 0, 1, 2, 3, 9, 5, 4, 10, 11, 8, 7, 6 };
static uint8_t padmap[12];
// (0.67) with any pad button remapped, the firmware makes both pads from
// JOY_RAW ([10:0] left {e[4:0], j}, [21:11] right, [22]/[23] the Modes);
// as wired, the core takes them straight (no delay)
static uint8_t pads_fw;
static uint8_t joyswap;          // (declared again below, with the settings)
static uint16_t pad_mapped(uint16_t ph)
{
	uint16_t o = 0;
	for (int i = 0; i < 12; i++) if (padmap[i] < 12 && (ph >> padmap[i] & 1)) o |= 1u << i;
	return o;
}
static __attribute__((noinline)) void btn_map_write(void)
{
	pads_fw = memcmp(padmap, pad_default, 12) != 0;
	if (!pads_fw) { FW_PADS = 0; return; }
	static uint32_t last = ~0u;
	uint32_t r = JOY_RAW;
	uint16_t l = (r & 0x7FF) | (r >> 22 & 1) << 11, rt = (r >> 11 & 0x7FF) | (r >> 23 & 1) << 11;
	uint32_t v = 1u << 24 | (uint32_t)pad_mapped(joyswap ? rt : l) << 12 | pad_mapped(joyswap ? l : rt);
	if (v != last) { last = v; FW_PADS = v; }
}
static uint8_t pads_hold;        // pads kept from the console: menu just closed, or Start + Z, until every button is up
static uint8_t mdpad = 1;        // scan Mega Drive pads
static uint8_t pad3;             // 3-button pads for the games
static uint8_t joyswap;          // player 1 on the Next's left port
static uint8_t region;           // 0 as the BIOS says, 1 USA, 2 Europe, 3 Japan
static uint8_t scanlines;
static uint8_t aspect43 = 1;     // 720p: 4:3 (896 wide) instead of wider (1024)
static uint8_t hdmi_audio = 1;
static uint8_t vga_mode;         // VGA connector: 0 as the Next is set up, 1 31 kHz, 2 15 kHz RGB
static int8_t  next_rgb = -1;    // /machines/next/config.ini scandoubler=0: RGB (SCART)
static uint8_t pal576;           // 0.34: 480p, but PAL games at 720x576p 50 Hz
static uint8_t hdmi720 = 1;      // (0.16: 720p on a new install) HDMI as 1280x720p 60 Hz instead of 720x480p (VGA then off)
static uint8_t autoload = 1;
static uint8_t sprlimit;         // more sprites a line than the real console (less flicker)
static uint8_t ym3438;           // FM chip: YM3438 (Mega Drive 2) instead of YM2612
static uint8_t cramdots;         // the real VDP's dots when the palette is written mid-line
static uint8_t ramcart;          // backup RAM cartridge (128 KB) fitted
static uint8_t border;           // the VDP's border shown
static uint8_t blend;            // composite blend: each pixel mixed with the one before
static uint8_t narrow;           // H32 games at H40's pixel width (as a TV), not stretched
static uint8_t sharp;            // 720p whole pixels
static uint8_t afilt;            // audio low-pass 0..2
static uint8_t aboost;           // audio boost 0..2

static uint32_t cfg_shadow;      // core_cfg
static int running;              // the BIOS is loaded and the console runs
static uint8_t bios_region;      // the BIOS's own: 1 USA, 2 Europe, 3 Japan
static uint8_t cart_in;          // a Mega Drive cartridge is loaded (disc_path is its file)
static uint8_t cart_region;      // its own: 1 USA, 2 Europe, 3 Japan, 0 unknown

static const char *cfg_name(void) { return "/megacd/nextmegacd.cfg"; }
// (0.67) the remapped buttons in the settings file: one hex digit a nibble
// (keys: 24, two a button; pads: 12)
static __attribute__((noinline)) char *hex_out(char *p, const uint8_t *b, int n, int two)
{
	for (int i = 0; i < n; i++) { if (two) *p++ = "0123456789ABCDEF"[b[i] >> 4]; *p++ = "0123456789ABCDEF"[b[i] & 15]; }
	*p++ = '\n';
	return p;
}
static __attribute__((noinline)) void hex_in(uint8_t *b, const char *v, int two)
{
	if (strlen(v) < (two ? 24u : 12u)) return;
	for (int i = 0; i < 12; i++) {
		uint8_t x = 0;
		for (int k = 0; k <= two; k++) { char c = *v++; x = x << 4 | (c >= 'A' ? (c & 7) + 9 : c - '0'); }
		b[i] = x;
	}
}
static int atoi_(const char *v) { int n = 0; while (*v >= '0' && *v <= '9') n = n * 10 + *v++ - '0'; return n; }
static const char *const region_cfg[4] = { "auto", "usa", "europe", "japan" };

// the plain number settings, saved and read by one table
static const struct { const char *key; uint8_t *v; uint8_t max; } cfg_num[] = {
	{ "mdpads", &mdpad, 1 }, { "pad3", &pad3, 1 }, { "joyswap", &joyswap, 1 }, { "scanlines", &scanlines, 3 },
	{ "hdmi_audio", &hdmi_audio, 1 }, { "autoload", &autoload, 1 }, { "cram_dots", &cramdots, 1 },
	{ "ram_cart", &ramcart, 1 }, { "border", &border, 1 }, { "blend", &blend, 1 }, { "h32_narrow", &narrow, 1 },
	{ "sharp", &sharp, 1 }, { "pal576", &pal576, 1 }, { "audio_filter", &afilt, 2 }, { "audio_boost", &aboost, 2 },
};
#define CFG_NUMS (sizeof(cfg_num) / sizeof(cfg_num[0]))

static void cfg_save(void)
{
	FIL f; UINT n; char *line = (char *)scratch;
	if (f_open(&f, cfg_name(), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
	snprintf_(line, 1000, "disc=%s\nbios=%s\nregion=%s\naspect=%s\nhdmi_video=%s\nvga=%s\nsprite_limit=%s\nfm_chip=%s\n",
	          disc_path, bios_path, region_cfg[region & 3], aspect43 ? "4:3" : "wide", hdmi720 ? "720p" : "480p",
	          vga_mode == 1 ? "31k" : vga_mode == 2 ? "15k" : "auto",
	          sprlimit ? "high" : "normal", ym3438 ? "ym3438" : "ym2612");
	for (unsigned i = 0; i < CFG_NUMS; i++) { int l = strlen(line); snprintf_(line + l, 1000 - l, "%s=%u\n", cfg_num[i].key, *cfg_num[i].v); }
	// (0.67) the remapped buttons: keys= two hex digits a button, pads= one
	char *p = line + strlen(line);
	memcpy(p, "keys=", 5); p = hex_out(p + 5, keymap, 12, 1);
	memcpy(p, "pads=", 5); p = hex_out(p + 5, padmap, 12, 0);
	*p = 0;
	f_write(&f, line, strlen(line), &n);
	f_close(&f);
}

// The Next's own video setting (NextZXOS keeps it): scandoubler=0 is 15 kHz
// RGB for SCART, 1 is 31 kHz VGA
static __attribute__((noinline)) void next_cfg_load(void)
{
	FIL f; UINT n;
	if (f_open(&f, "0:/machines/next/config.ini", FA_READ) != FR_OK &&
	    f_open(&f, "1:/machines/next/config.ini", FA_READ) != FR_OK) return;
	char *data = (char *)scratch;
	f_read(&f, data, sizeof(scratch) - 1, &n);
	data[n] = 0;
	f_close(&f);
	for (char *l = data; *l; ) {
		char *e = strchr(l, '\n'); if (e) *e = 0;
		char *c = strchr(l, ';'); if (c) *c = 0;
		while (*l == ' ' || *l == '\t') l++;
		if (!memcmp(l, "scandoubler", 11)) {
			char *v = strchr(l, '=');
			if (v) { v++; while (*v == ' ') v++; next_rgb = *v == '0'; }
		}
		if (!e) break;
		l = e + 1;
	}
}

static __attribute__((noinline)) void cfg_load(void)
{
	FIL f; UINT n;
	if (f_open(&f, cfg_name(), FA_READ) != FR_OK) return;
	char *data = (char *)scratch;
	f_read(&f, data, sizeof(scratch) - 1, &n);
	data[n] = 0;
	f_close(&f);
	for (char *l = data; *l; ) {
		char *e = strchr(l, '\n'); if (e) *e = 0;
		char *r = strchr(l, '\r'); if (r) *r = 0;
		char *v = strchr(l, '=');
		if (v) {
			*v++ = 0;
			if (!strcmp(l, "disc")) strlcpy_(disc_path, v, sizeof(disc_path));
			else if (!strcmp(l, "bios")) strlcpy_(bios_path, v, sizeof(bios_path));
			else if (!strcmp(l, "region")) { for (int i = 0; i < 4; i++) if (!strcmp(v, region_cfg[i])) region = i; }
			else if (!strcmp(l, "aspect")) aspect43 = v[0] == '4';
			else if (!strcmp(l, "hdmi_video")) hdmi720 = !strcmp(v, "720p");
			else if (!strcmp(l, "vga")) vga_mode = !strcmp(v, "31k") ? 1 : !strcmp(v, "15k") ? 2 : 0;
			else if (!strcmp(l, "sprite_limit")) sprlimit = v[0] == 'h';
			else if (!strcmp(l, "fm_chip")) ym3438 = !strcmp(v, "ym3438");
			else if (!strcmp(l, "keys")) hex_in(keymap, v, 1);
			else if (!strcmp(l, "pads")) hex_in(padmap, v, 0);
			else for (unsigned i = 0; i < CFG_NUMS; i++) if (!strcmp(l, cfg_num[i].key)) { int x = atoi_(v); *cfg_num[i].v = x > cfg_num[i].max ? cfg_num[i].max : x; }
		}
		if (!e) break;
		l = e + 1;
	}
}

// ------------------------------------------------------------ core control
static void set_video(void)
{
	VIDEO = (scanlines & 3) | (aspect43 << 3) | (sharp << 4) | (narrow << 5) | (blend << 6) | (border << 7) | ((uint32_t)pal576 << 8) | ((uint32_t)hdmi720 << 14);
	int rgb = vga_mode == 2 || (vga_mode == 0 && next_rgb == 1);
	MISC  = (hdmi_audio ? 0 : MISC_DVI) | (rgb ? MISC_RGB15K : 0);
}

static int eff_region(void) { return region ? region : cart_in && cart_region ? cart_region : bios_region ? bios_region : 1; }

static void core_write(void)
{
	uint32_t c = cfg_shadow & ~(CC_MDPAD | CC_SWAP | CC_PADS_OFF | CC_PAL | CC_EXPORT | CC_J3BUT | CC_SPRLIM | CC_YM3438 | CC_CRAMDOT | CC_RAMCART | CC_AFILT(3) | CC_BOOST(3));
	c |= CC_AFILT(afilt) | CC_BOOST(aboost);
	if (sprlimit) c |= CC_SPRLIM;
	if (ym3438)   c |= CC_YM3438;
	if (cramdots) c |= CC_CRAMDOT;
	if (ramcart)  c |= CC_RAMCART;
	int r = eff_region();
	if (mdpad)    c |= CC_MDPAD;
	if (joyswap)  c |= CC_SWAP;
	if (pad3)     c |= CC_J3BUT;
	if (r == 2)   c |= CC_PAL;
	if (r != 3)   c |= CC_EXPORT;
	if (osd_visible() || pads_hold) c |= CC_PADS_OFF;
	cfg_shadow = c;
	CORE_CFG = c;
	KEY_PAD = osd_visible() ? 0 : input_pad();
	btn_map_write();
}

// SRAM port: byte address, one 16-bit word at a time
static inline void tst_wait(void) { while (TST_CTRL & 1) ; }
static void tst_wr(uint32_t a, uint16_t d) { TST_ADDR = a; TST_DATA = d; tst_wait(); }
static uint16_t tst_rd(uint32_t a) { TST_ADDR = a; TST_CTRL = 1; tst_wait(); return TST_DATA; }

static char status_msg[34];

// ------------------------------------------------------------ backup RAM
// The Mega CD's own 8 KB backup RAM, written a while after a game stops
// changing it.  A new one is formatted as MiSTer's Main does it.
// 0.66: one per game, as MiSTer's saves: next to the disc, its name's ending
// .brm, " (Disc N)" left out so every disc of a game shares it ("Snatcher
// (USA) (Disc 2).cue" -> "Snatcher (USA).brm"); the backup RAM cartridge's
// likewise, .cart.brm.  With no disc in (the BIOS's own screen), and for a
// Mega Drive cartridge, the shared /megacd/backup.brm and ramcart.brm.
static char game_path[PATH_LEN];        // the disc or cartridge loaded ("": none)
static char tmp_a[128], tmp_b[PATH_LEN];   // (path buffers shared: see bios_file)
// its save's name, in tmp_b (free whenever a save is read or written)
static __attribute__((noinline)) const char *save_name(const char *ext, const char *shared)
{
	if (!game_path[0] || (cart_in && shared)) return shared;
	char *p = tmp_b;
	strlcpy_(p, game_path, PATH_LEN - 12);
	char *e = strrchr(p, '.'), *s = strrchr(p, '/');
	if (e && (!s || e > s)) *e = 0;
	for (char *d = s ? s : p; *d; d++)
		if (!memcmp(d, " (Disc ", 7)) { char *q = strchr(d + 1, ')'); if (q) memmove(d, q + 1, strlen(q + 1) + 1); break; }
	strlcat_(p, ext, PATH_LEN);
	return p;
}
static const char *brm_name(void) { return save_name(".brm", "/megacd/backup.brm"); }
static const uint8_t brm_tail[64] = {
	0x5F, 0x5F, 0x5F, 0x5F, 0x5F, 0x5F, 0x5F, 0x5F, 0x5F, 0x5F, 0x5F, 0x00, 0x00, 0x00, 0x00, 0x40,
	0x00, 0x7D, 0x00, 0x7D, 0x00, 0x7D, 0x00, 0x7D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x53, 0x45, 0x47, 0x41, 0x5F, 0x43, 0x44, 0x5F, 0x52, 0x4F, 0x4D, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x52, 0x41, 0x4D, 0x5F, 0x43, 0x41, 0x52, 0x54, 0x52, 0x49, 0x44, 0x47, 0x45, 0x5F, 0x5F, 0x5F,
};

static __attribute__((noinline)) void brm_load(void)
{
	FIL f; UINT n = 0;
	BRM_ADDR = 0;
	if (f_open(&f, brm_name(), FA_READ) == FR_OK) {
		for (uint32_t a = 0; a < 8192; a += 1024) {
			if (f_read(&f, scratch, 1024, &n) != FR_OK || n != 1024) break;
			for (int i = 0; i < 1024; i++) BRM_DATA = scratch[i];
		}
		f_close(&f);
		if (n == 1024) { (void)BRM_DIRTY; return; }
		BRM_ADDR = 0;
	}
	for (int i = 0; i < 8192 - 64; i++) BRM_DATA = 0;
	for (int i = 0; i < 64; i++) BRM_DATA = brm_tail[i];
	(void)BRM_DIRTY;
}

static void brm_save(void)
{
	FIL f; UINT n;
	if (f_open(&f, brm_name(), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
	BRM_ADDR = 0;
	for (uint32_t a = 0; a < 8192; a += 1024) {
		for (int i = 0; i < 1024; i++) scratch[i] = BRM_DATA;
		f_write(&f, scratch, 1024, &n);
	}
	f_close(&f);
}

// The backup RAM cartridge (0.12): 128 KB, kept in /megacd/ramcart.brm.  In
// the SRAM it is a byte in the low half of each word from CART_ADDR (the
// place a game cartridge's ROM takes: the two are never in together).
#define RCART_SIZE 0x20000u
static const char *rcart_name(void) { return save_name(".cart.brm", "/megacd/ramcart.brm"); }

static __attribute__((noinline)) void rcart_load(void)
{
	FIL f; UINT n = 0;
	uint32_t a = 0;
	if (f_open(&f, rcart_name(), FA_READ) == FR_OK) {
		while (a < RCART_SIZE) {
			if (f_read(&f, scratch, 2048, &n) != FR_OK || n != 2048) break;
			for (int i = 0; i < 2048; i++) tst_wr(CART_ADDR + (a + i) * 2, scratch[i]);
			a += 2048;
		}
		f_close(&f);
		if (a == RCART_SIZE) return;
	}
	// a new one, formatted (as MiSTer's Main: the directory's end, 2045 free blocks)
	for (a = 0; a < RCART_SIZE - 64; a++) tst_wr(CART_ADDR + a * 2, 0);
	for (int i = 0; i < 64; i++) {
		uint8_t b = brm_tail[i];
		if (i >= 16 && i < 24) b = (i & 1) ? 0xFD : 0x07;
		tst_wr(CART_ADDR + (RCART_SIZE - 64 + i) * 2, b);
	}
}

static void rcart_save(void)
{
	FIL f; UINT n;
	if (f_open(&f, rcart_name(), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
	for (uint32_t a = 0; a < RCART_SIZE; a += 1024) {
		mcd_poll();                        // (the disc goes on being read meanwhile)
		for (int i = 0; i < 1024; i++) scratch[i] = (uint8_t)tst_rd(CART_ADDR + (a + i) * 2);
		f_write(&f, scratch, 1024, &n);
	}
	f_close(&f);
}

static void srm_save(void);
static uint8_t pending, rpending;
// the saves written since the last look (0.66: also before another game)
static void brm_flush(void)
{
	if (BRM_DIRTY & 1) { if ((VID_DBG2 >> 31) & 1) rpending = 1; else pending = 1; }
	if (pending) brm_save();
	if (rpending && ramcart && !cart_in) rcart_save();
	if (rpending && cart_in) srm_save();   // (0.60) a cartridge's save RAM
	pending = rpending = 0;
}
static void brm_poll(void)
{
	static uint32_t next, last_write;
	uint32_t now = millis();
	if ((int32_t)(now - next) < 0) return;
	next = now + 250;
	int rc = (VID_DBG2 >> 31) & 1;         // the cartridge's part of the flag
	if (BRM_DIRTY & 1) { if (rc) rpending = 1; else pending = 1; last_write = now; }
	else if ((pending || rpending) && now - last_write > 1500) brm_flush();
}

// ------------------------------------------------------------ BIOS
// The BIOS chosen in the menu (0.18: any .bin or .rom file), else
// cd_bios.rom in the disc's folder, else /megacd/boot.rom (MiSTer's names);
// loaded big-endian into the SRAM as the 68000 reads it (a byte-swapped
// dump, "ESAG" at 0x100, is turned round).  Its header gives the region
// (0x1F0: J, U, E).
// (path buffers shared: disc_insert's two are free again by the time
// console_start and bios_file use them; tmp_a, tmp_b above)
static int bios_file(const char *dir, FIL *f)
{
	char *p = tmp_b;
	if (bios_path[0] && f_open(f, bios_path, FA_READ) == FR_OK) return 3;
	if (dir[0]) {
		snprintf_(p, PATH_LEN, "%s/cd_bios.rom", dir);
		if (f_open(f, p, FA_READ) == FR_OK) return 2;
	}
	return f_open(f, "/megacd/boot.rom", FA_READ) == FR_OK;
}

static int bios_load(const char *dir)
{
	FIL f; UINT n;
	int which = bios_file(dir, &f);
	if (!which) { strlcpy_(status_msg, "Choose a BIOS (.bin .rom)", sizeof(status_msg)); return 0; }
	uint32_t a = 0;
	int swap = 0;
	bios_region = 0;
	while (a < BIOS_SIZE) {
		if (f_read(&f, scratch, 2048, &n) != FR_OK || !n) break;
		if (a == 0 && n > 0x101) swap = scratch[0x100] == 'E' && scratch[0x101] == 'S';
		if (swap) for (UINT i = 0; i + 1 < n; i += 2) { uint8_t t = scratch[i]; scratch[i] = scratch[i + 1]; scratch[i + 1] = t; }
		if (a == 0 && n > 0x1F0) {
			uint8_t r = scratch[0x1F0];
			bios_region = r == 'J' ? 3 : r == 'E' ? 2 : r == 'U' ? 1 : 0;
		}
		for (UINT i = 0; i + 1 < n; i += 2) tst_wr(BIOS_ADDR + a + i, (scratch[i] << 8) | scratch[i + 1]);
		a += n;
	}
	f_close(&f);
	if (a < 0x10000) { strlcpy_(status_msg, "The BIOS file is too short", sizeof(status_msg)); return 0; }
	printf_("bios: %u KB, region %u\n", (unsigned)(a >> 10), bios_region);
	return 1;
}

// ------------------------------------------------------------ cartridge
// A Mega Drive cartridge file (.md, .gen: plain big-endian dumps) into the
// SRAM; up to 3 MB, no mappers.  0.60: its save RAM (the header's "RA" at
// 0x1B0, its start and end at 0x1B4 and 0x1B8) is kept next to it, the
// name's ending .srm, as the 68000 sees it from 200000 (a game's odd bytes
// only, or both), and written a while after the game stops changing it.
static uint32_t srm_size;               // bytes kept (0: no save RAM)

static __attribute__((noinline)) void srm_load(void)
{
	FIL f; UINT n = 0;
	uint32_t a = 0;
	if (f_open(&f, save_name(".srm", 0), FA_READ) == FR_OK) {
		while (a < srm_size && f_read(&f, scratch, 2048, &n) == FR_OK && n >= 2) {
			for (UINT i = 0; i + 1 < n && a + i < srm_size; i += 2) tst_wr(SRM_ADDR + a + i, (scratch[i] << 8) | scratch[i + 1]);
			a += n & ~1u;
		}
		f_close(&f);
	}
	for (; a < 0x10000; a += 2) tst_wr(SRM_ADDR + a, 0xFFFF);   // (the rest, or a new one: blank)
}

static void srm_save(void)
{
	FIL f; UINT n;
	if (!srm_size || f_open(&f, save_name(".srm", 0), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
	for (uint32_t a = 0; a < srm_size; a += 1024) {
		for (int i = 0; i < 1024; i += 2) { uint16_t w = tst_rd(SRM_ADDR + a + i); scratch[i] = w >> 8; scratch[i + 1] = w; }
		f_write(&f, scratch, srm_size - a < 1024 ? srm_size - a : 1024, &n);
	}
	f_close(&f);
}

// Its header says
// where it is from (0x1F0: the letters J U E, or a hex digit of bits
// 0 Japan, 2 USA, 3 Europe).
static int is_cart(const char *p)
{
	const char *e = strrchr(p, '.');
	return e && (!strcasecmp(e, ".md") || !strcasecmp(e, ".gen"));
}

static int cart_load(const char *path)
{
	FIL f; UINT n;
	if (f_open(&f, path, FA_READ) != FR_OK) { strlcpy_(status_msg, "Can't open the file", sizeof(status_msg)); return 0; }
	uint32_t size = f_size(&f), a = 0;
	if (size > CART_MAX) { f_close(&f); strlcpy_(status_msg, "ROM too big (3 MB max)", sizeof(status_msg)); return 0; }
	cart_region = 0;
	while (a < size) {
		if (f_read(&f, scratch, 2048, &n) != FR_OK || !n) break;
		if (a == 0 && n > 0x1F2) {
			uint8_t j = 0, u = 0, e = 0;
			for (int i = 0; i < 3; i++) {
				uint8_t c = scratch[0x1F0 + i];
				if (c == 'J') j = 1; else if (c == 'U') u = 1; else if (c == 'E') e = 1;
				else if (i == 0 && ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) {
					uint8_t v = c <= '9' ? c - '0' : c - 'A' + 10;
					if (c != 'E' ) { j = v & 1; u = (v >> 2) & 1; e = (v >> 3) & 1; }
				}
			}
			cart_region = u ? 1 : j ? 3 : e ? 2 : 0;
			// (0.60) its save RAM
			srm_size = 0;
			if (scratch[0x1B0] == 'R' && scratch[0x1B1] == 'A') {
				uint32_t s0 = (uint32_t)scratch[0x1B4] << 24 | scratch[0x1B5] << 16 | scratch[0x1B6] << 8 | scratch[0x1B7];
				uint32_t s1 = (uint32_t)scratch[0x1B8] << 24 | scratch[0x1B9] << 16 | scratch[0x1BA] << 8 | scratch[0x1BB];
				if (s0 >= 0x200000 && s0 < 0x400000 && s1 >= s0) {
					uint32_t top = (s1 - 0x200000) & 0x3FFFFF;
					srm_size = top >= 0xFFFF ? 0x10000 : ((top | 1) + 1);
				}
			}
		}
		if (n & 1) scratch[n++] = 0xFF;
		for (UINT i = 0; i < n; i += 2) tst_wr(CART_ADDR + a + i, (scratch[i] << 8) | scratch[i + 1]);
		a += n;
	}
	f_close(&f);
	if (a < size || size < 0x200) { strlcpy_(status_msg, "Read error", sizeof(status_msg)); return 0; }
	uint32_t m = 0x2000;
	while (m < size) m <<= 1;
	CART_CFG = (1u << 23) | (srm_size ? 1u << 22 : 0) | (size <= 0x200000 ? 1u << 21 : 0) | (((m - 1) >> 13) & 0x1FF);
	cart_in = 1;
	if (srm_size) {
		strlcpy_(game_path, path, sizeof(game_path));
		srm_load();
	}
	printf_("cart: %s, %u KB, region %u\n", path, (unsigned)(size >> 10), cart_region);
	return 1;
}

// ------------------------------------------------------------ starting
static void folder_of(const char *path, char *out, int n)
{
	strlcpy_(out, path, n);
	char *s = strrchr(out, '/');
	if (s) *s = 0; else out[0] = 0;
}

// hold the console, load the BIOS (for the disc's folder), the backup RAM
// and the disc, then let it run
static int console_start(const char *disc)
{
	char *dir = tmp_a;
	const char *why = 0;
	status_msg[0] = 0;
	if (running) { pending = 1; brm_flush(); }   // (0.66: the game's own saves, before its name goes)
	running = 0;
	cfg_shadow = (cfg_shadow & ~CC_RUN) | CC_COLD;
	core_write();
	folder_of(disc ? disc : "", dir, 128);
	cart_in = 0;
	CART_CFG = 0;
	int cart = disc && is_cart(disc);
	// (a cartridge runs without the Mega CD's BIOS too)
	if (!bios_load(disc ? dir : "") && !cart) return 0;
	strlcpy_(game_path, disc ? disc : "", sizeof(game_path));   // (0.66: whose saves)
	// the main CPU's work RAM and the PRG-RAM start clear
	for (uint32_t a = 0; a < 0x10000; a += 2) tst_wr(WORK_ADDR + a, 0);
	mcd_unload();
	if (cart) { status_msg[0] = 0; if (!cart_load(disc)) return 0; }
	else if (disc && !mcd_load(disc, &why)) { strlcpy_(status_msg, why, sizeof(status_msg)); game_path[0] = 0; }
	brm_load();                        // (0.66: after the disc, for its name)
	if (!cart && ramcart) rcart_load();
	(void)BRM_DIRTY;
	mcd_reset();
	core_write();
	delay_ms(10);                      // the video RAM is cleared meanwhile
	cfg_shadow &= ~CC_COLD;
	core_write();
	delay_ms(2);
	cfg_shadow |= CC_RUN;
	core_write();
	running = 1;
	return 1;
}

static void console_reset(void)
{
	if (!running) return;
	cfg_shadow &= ~CC_RUN;
	core_write();
	delay_ms(2);
	mcd_reset();
	cfg_shadow |= CC_RUN;
	core_write();
}

// a disc chosen in the menu: another disc of the same game (the same
// folder) goes in the running console, as a disc swap; anything else
// starts the console again with it
static int disc_insert(const char *path)
{
	char *a = tmp_a, *b = tmp_b;
	const char *why = 0;
	folder_of(path, a, 128);
	folder_of(disc_path, b, 128);
	if (running && !cart_in && !is_cart(path) && disc_path[0] && !strcmp(a, b)) {
		if (!mcd_load(path, &why)) { strlcpy_(status_msg, why, sizeof(status_msg)); return 0; }
		return 1;
	}
	return console_start(path);
}

// ------------------------------------------------------------ file list
// (SNESNext 0.24's: only the lines on the screen are held, a window of WIN
// entries in the scratch buffer, so a folder can hold any number of discs)
#define WIN  13
#define SLOT 130
#define SLOTP(i) ((char *)scratch + (i) * SLOT)
#define WKEY  SLOTP(WIN)
#define WCAND SLOTP(WIN + 1)
#define FNAME(n) (SLOTP((n) - menu_top) + 1)
#define ISDIR(n) (SLOTP((n) - menu_top)[0] < 2)
static int menu_mode, menu_sel, menu_top;
static int file_count, wn, wrank;
static uint8_t wmode, wkeyed;
static uint8_t pick_bios;        // (0.18) the list shows BIOS files (.bin .rom), not games
static char cur_dir[128] = "/megacd";

static const char *basename_(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }

static char *mk_entry(char *e, int cls, const char *name) { e[0] = cls; strlcpy_(e + 1, name, SLOT - 1); return e; }
static int ecmp(const char *a, const char *b) { return a[0] != b[0] ? a[0] - b[0] : strcasecmp(a + 1, b + 1); }

static void win_add(int cls, const char *name)
{
	char *c = mk_entry(WCAND, cls, name);
	int i;
	file_count++;
	if (wkeyed) {
		int d = ecmp(c, WKEY);
		if (wmode == 2 ? d >= 0 : wmode ? d < 0 : d <= 0) { if (wmode != 2) wrank++; return; }
	}
	if (wmode != 2) {
		for (i = wn; i > 0 && ecmp(c, SLOTP(i - 1)) < 0; i--) ;
		if (i >= WIN) return;
		if (wn < WIN) wn++;
		memmove(SLOTP(i + 1), SLOTP(i), (wn - 1 - i) * SLOT);
	}
	else {
		for (i = 0; i < wn && ecmp(c, SLOTP(i)) > 0; i++) ;
		if (wn < WIN) { memmove(SLOTP(i + 1), SLOTP(i), (wn - i) * SLOT); wn++; }
		else { if (!i) return; i--; memmove(SLOTP(0), SLOTP(1), i * SLOT); }
	}
	memcpy(SLOTP(i), c, SLOT);
}

static int at_root(const char *p)
{
	if (p[0] && p[1] == ':') p += 2;
	return !p[0] || !strcmp(p, "/");
}
static int is_card_name(const char *n) { return (n[0] == '0' || n[0] == '1') && n[1] == ':' && !n[2]; }

static void win_load(const char *key, int mode)
{
	DIR d; FILINFO fi;
	wkeyed = key != 0; wmode = mode;
	if (key) memmove(WKEY, key, SLOT);
	file_count = wn = wrank = 0;
	if (!at_root(cur_dir)) win_add(0, "..");
	else if (card_ok[0] && card_ok[1]) {
		int here = (cur_dir[0] && cur_dir[1] == ':') ? cur_dir[0] - '0' : home_card;
		win_add(0, here ? "0:" : "1:");
	}
	if (f_opendir(&d, cur_dir[0] ? cur_dir : "/") != FR_OK) return;
	while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
		if (fi.fattrib & (AM_HID | AM_SYS)) continue;
		int dir = (fi.fattrib & AM_DIR) != 0;
		const char *ext = strrchr(fi.fname, '.');
		// (a BIOS is 128 KB: the bigger .bin files are disc tracks)
		int match = !ext ? 0 : pick_bios ? (!strcasecmp(ext, ".bin") || !strcasecmp(ext, ".rom")) && fi.fsize <= 0x40000
		                               : !strcasecmp(ext, ".cue") || !strcasecmp(ext, ".chd") || !strcasecmp(ext, ".md") || !strcasecmp(ext, ".gen");
		if (!dir && !match) continue;
		win_add(dir ? 1 : 2, fi.fname);
	}
	f_closedir(&d);
}

static void win_start(const char *name)
{
	if (name) {
		win_load(mk_entry(WKEY, 2, name), 1);
		menu_top = wrank;
		if (wn) { menu_sel = menu_top; return; }
	}
	win_load(0, 0);
	menu_sel = menu_top = 0;
}

// ------------------------------------------------------------ menu
enum { M_MAIN, M_FILES, M_CTRL, M_OPTS, M_REMAP };
enum { OI_SPR, OI_FM, OI_DOTS, OI_RCART, OI_BORDER, OI_BLEND, OI_H32, OI_SHARP, OI_FILT, OI_BOOST, OI_BACK, OPT_ITEMS };
enum { MI_DISC, MI_EJECT, MI_RESET, MI_BIOS, MI_CTRL, MI_OPTS, MI_REGION, MI_ASPECT, MI_SCAN, MI_HDMI, MI_TIMING, MI_VGA, MI_AUTO, MI_EXIT, MAIN_ITEMS };
enum { CI_MDPAD, CI_PAD3, CI_SWAP, CI_REMAP, CI_BACK, CTRL_ITEMS };
// (0.67) Remap buttons: the 12 buttons in the pad's order, then Defaults, Back
#define REMAP_ITEMS 14
static const uint8_t remap_ord[12] = { 3, 2, 1, 0, 4, 5, 6, 9, 10, 11, 7, 8 };   // Up Down Left Right A B C X Y Z Start Mode
static const char btn_name[12][6] = { "Right", "Left", "Down", "Up", "A", "B", "C", "Start", "Mode", "X", "Y", "Z" };
static const uint8_t phys_btn[12] = { 0, 1, 2, 3, 6, 5, 11, 10, 9, 4, 7, 8 };   // a pad button's own name
static uint8_t remap_wait;          // listening for button remap_wait - 1's new key or pad button
static uint16_t remap_prev;         // the pad buttons held when listening began

static int scroll_t, scroll_on;
static const char *scrolled(const char *s, int room)
{
	int max = (int)strlen(s) - room;
	if (max <= 0) return s;
	scroll_on = 1;
	if (scroll_t > max + 10) scroll_t = 0;
	int pos = scroll_t < 5 ? 0 : scroll_t - 5;
	return s + (pos > max ? max : pos);
}

static void draw_title(const char *page)
{
	char line[40];
	snprintf_(line, sizeof(line), " %s", page ? page : VERSION);
	int n = strlen(line), at = OSD_COLS - (int)strlen(MACHINE) - 1;
	// (0.13: the machine's name right-aligned, with a space at least; 0.12's
	// fixed column ran the version into it)
	if (n < at) { while (n < at) line[n++] = ' '; line[n] = 0; strlcat_(line, MACHINE, sizeof(line)); }
	osd_print(0, line, 0);
	osd_style(0, ST_TITLE);
}

static void draw_footer(const char *text, int warn)
{
	char line[40];
	snprintf_(line, sizeof(line), " %s", text);
	osd_print(15, line, 0);
	osd_style(15, warn ? ST_WARN : ST_FOOT);
}

static const char *const scan_names[4] = { "off", "light (25%)", "medium (50%)", "dark (75%)" };
static const char *const region_names[4] = { "Auto", "USA (NTSC)", "Europe (PAL)", "Japan (NTSC)" };

static void draw_menu(void)
{
	char v[40];
	osd_clear();
	scroll_on = 0;
	if (menu_mode == M_MAIN) {
		draw_title(0);
		for (int i = 0; i < MAIN_ITEMS; i++) {
			int sel = i == menu_sel, l = 1 + i;
			switch (i) {
			case MI_DISC:     { const char *g = disc_path[0] && (mcd_loaded() || cart_in) ? basename_(disc_path) : "none";
			                    osd_item(l, cart_in ? IC_KICK : IC_CD, cart_in ? "Cartridge" : "Disc", sel ? scrolled(g, 23) : g, sel, 0); break; }
			case MI_EJECT:    osd_item(l, IC_EJECT, cart_in ? "Remove cartridge" : "Eject disc", 0, sel, 0); break;
			case MI_RESET:    osd_item(l, IC_RESET, "Reset console", 0, sel, 0); break;
			case MI_BIOS:     { const char *b = bios_path[0] ? basename_(bios_path) : "boot.rom";
			                    osd_item(l, IC_CHIPSET, "BIOS", sel ? scrolled(b, 23) : b, sel, 0); break; }
			case MI_CTRL:     osd_item(l, IC_JOYSTICK, "Controls", "pads", sel, 0); break;
			case MI_OPTS:     osd_item(l, IC_CHIPSET, "Console options", 0, sel, 0); break;
			case MI_REGION:   if (!region) { snprintf_(v, sizeof(v), "Auto: %s", region_names[eff_region()]); osd_item(l, IC_MACHINE, "Region", v, sel, 1); }
			                  else osd_item(l, IC_MACHINE, "Region", region_names[region], sel, 1);
			                  break;
			case MI_ASPECT:   if (!hdmi720) { osd_item(l, IC_VIDEO, "Aspect ratio", "4:3 (480p)", 0, 0); osd_style(l, ST_DIM); }
			                  else osd_item(l, IC_VIDEO, "Aspect ratio", aspect43 ? "4:3" : "wider", sel, 1);
			                  break;
			case MI_SCAN:     osd_item(l, IC_VIDEO, "Scanlines", scan_names[scanlines], sel, 1); break;
			case MI_HDMI:     osd_item(l, IC_AUDIO, "HDMI audio", hdmi_audio ? "on" : "off (DVI)", sel, 1); break;
			case MI_TIMING:   osd_item(l, IC_VIDEO, "HDMI video", hdmi720 ? "720p (VGA off)" : pal576 ? "480p, PAL 576p" : "480p", sel, 1); break;
			case MI_VGA:      { int rgb = vga_mode == 2 || (vga_mode == 0 && next_rgb == 1);
			                    osd_item(l, IC_VIDEO, "VGA", vga_mode == 1 ? "31 kHz" : vga_mode == 2 ? "15 kHz RGB" : rgb ? "as Next: RGB" : "as Next: 31 kHz", sel, 1); break; }
			case MI_AUTO:     osd_item(l, IC_CD, "Start last game", autoload ? "yes" : "no", sel, 1); break;
			case MI_EXIT:     osd_item(l, IC_EXIT, "Exit menu", 0, sel, 0); break;
			}
		}
		osd_rule(1 + MI_EJECT); osd_rule(1 + MI_BIOS); osd_rule(1 + MI_OPTS); osd_rule(1 + MI_VGA); osd_rule(1 + MI_AUTO);
		if (!sd_mounted) draw_footer("No SD card / FAT32", 1);
		else if (status_msg[0]) draw_footer(status_msg, 1);
		else if (!running) draw_footer("Choose a BIOS (.bin .rom)", 1);
		else if (menu_sel == MI_BIOS && bios_path[0]) draw_footer("Enter choose   \x1e boot.rom", 0);
		else if (!mcd_loaded() && !cart_in) draw_footer("Choose a disc or cartridge", 0);
		else if (menu_sel >= MI_REGION && menu_sel <= MI_AUTO) draw_footer("\x1e \x1f change   Esc close", 0);
		else draw_footer("Enter select   Esc close", 0);
	}
	else if (menu_mode == M_OPTS) {
		draw_title("Console options");
		osd_item(1 + OI_SPR,   IC_VIDEO,   "Sprite limit", sprlimit ? "high (less flicker)" : "normal", menu_sel == OI_SPR, 1);
		osd_item(1 + OI_FM,    IC_AUDIO,   "FM chip", ym3438 ? "YM3438 (MD 2)" : "YM2612 (MD 1)", menu_sel == OI_FM, 1);
		osd_item(1 + OI_DOTS,  IC_VIDEO,   "CRAM dots", cramdots ? "on" : "off", menu_sel == OI_DOTS, 1);
		osd_item(1 + OI_RCART, IC_RAM,     "Backup RAM cart", ramcart ? "128 KB" : "none", menu_sel == OI_RCART, 1);
		osd_item(1 + OI_BORDER, IC_VIDEO,  "Border", border ? "on" : "off", menu_sel == OI_BORDER, 1);
		osd_item(1 + OI_BLEND, IC_VIDEO,   "Composite blend", blend ? "on" : "off", menu_sel == OI_BLEND, 1);
		osd_item(1 + OI_H32,   IC_VIDEO,   "H32 width", narrow ? "narrow (as TV)" : "stretched", menu_sel == OI_H32, 1);
		if (!hdmi720) { osd_item(1 + OI_SHARP, IC_VIDEO, "720p scaling", "(720p only)", 0, 0); osd_style(1 + OI_SHARP, ST_DIM); }
		else osd_item(1 + OI_SHARP, IC_VIDEO, "720p scaling", sharp ? "sharp (whole)" : "smooth", menu_sel == OI_SHARP, 1);
		osd_item(1 + OI_FILT,  IC_AUDIO,   "Audio filter", afilt == 2 ? "Model 1 (3.6k)" : afilt ? "soft (5k)" : "off", menu_sel == OI_FILT, 1);
		osd_item(1 + OI_BOOST, IC_AUDIO,   "Audio boost", aboost == 2 ? "x4" : aboost ? "x2" : "off", menu_sel == OI_BOOST, 1);
		osd_item(1 + OI_BACK,  IC_EXIT,    "Back", 0, menu_sel == OI_BACK, 0);
		osd_rule(1 + OI_RCART); osd_rule(1 + OI_SHARP); osd_rule(1 + OI_BOOST);
		draw_footer(menu_sel == OI_RCART ? "Restarts the console" : menu_sel == OI_BACK ? "Enter select   Esc back" : "\x1e \x1f change   Esc back", 0);
	}
	else if (menu_mode == M_CTRL) {
		draw_title("Controls");
		for (int i = 0; i < CTRL_ITEMS; i++) {
			int sel = i == menu_sel, l = 1 + i;
			if (i == CI_MDPAD)      osd_item(l, IC_JOYSTICK, "Mega Drive pads", mdpad ? "on" : "off (sticks)", sel, 1);
			else if (i == CI_PAD3)  osd_item(l, IC_JOYSTICK, "Pads for games", pad3 ? "3 buttons" : "6 buttons", sel, 1);
			else if (i == CI_SWAP)  osd_item(l, IC_JOYSTICK, "Player 1", joyswap ? "left port" : "right port", sel, 1);
			else if (i == CI_REMAP) osd_item(l, IC_JOYSTICK, "Remap buttons", 0, sel, 0);
			else                    osd_item(l, IC_EXIT, "Back", 0, sel, 0);
		}
		osd_rule(1 + CI_REMAP);
		draw_footer(menu_sel >= CI_REMAP ? "Enter select   Esc back" : "\x1e \x1f change   Esc back", 0);
	}
	else if (menu_mode == M_REMAP) {
		draw_title("Remap buttons");
		for (int i = 0; i < REMAP_ITEMS; i++) {
			int sel = i == menu_sel, l = 1 + i;
			if (i < 12) {
				int b = remap_ord[i];
				if (remap_wait == i + 1) strcpy(v, "press...");
				else snprintf_(v, sizeof(v), "%s / pad %s", key_name(keymap[b]), padmap[b] < 12 ? btn_name[phys_btn[padmap[b]]] : "-");
				osd_item(l, IC_JOYSTICK, btn_name[b], v, sel, 0);
			}
			else osd_item(l, i == 12 ? IC_JOYSTICK : IC_EXIT, i == 12 ? "Defaults" : "Back", 0, sel, 0);
		}
		osd_rule(1 + 12);
		draw_footer(remap_wait ? "Press a key or pad button   Esc cancel" : "Enter remap   Esc back", 0);
		}
	else {
		draw_title(pick_bios ? "Choose a BIOS" : "Choose a game");
		for (int i = 0; i < 13; i++) {
			int n = menu_top + i;
			if (i >= wn) break;
			const char *ic = ISDIR(n) ? (strcmp(FNAME(n), "..") ? IC_FOLDER : IC_PARENT) : pick_bios ? IC_CHIPSET : IC_CD;
			const char *nm = !strcmp(FNAME(n), "..") ? "Parent folder" :
			                 is_card_name(FNAME(n)) ? (FNAME(n)[0] == '0' ? "SD card 0" : "SD card 1") : FNAME(n);
			if (n == menu_sel) {
				strlcpy_(v, scrolled(nm, 28), 29);
				nm = v;
			}
			osd_item(2 + i, ic, nm, 0, n == menu_sel, 0);
		}
		osd_scrollbar(2, 13, menu_top, 13, file_count);
		snprintf_(v, sizeof(v), " %s", cur_dir[0] ? cur_dir : "/");
		osd_print(1, v, 0);
		osd_style(1, ST_DIM);
		osd_rule(1);
		if (!file_count) osd_item(3, 0, pick_bios ? "No BIOS files here" : "No games here", 0, 0, 0);
		draw_footer(pick_bios ? ".bin .rom Mega CD BIOS files" : ".cue .chd discs, .md .gen carts", 0);
	}
	osd_update();
}

static void menu_open(void)
{
	input_release_all();
	menu_mode = M_MAIN; menu_sel = 0;
	osd_show(1);
	core_write();
	draw_menu();
}

static void menu_close(void) { remap_wait = 0; input_capture(0); osd_show(0); pads_hold = 1; core_write(); }   // (0.67: a remap's listening ends with the menu)

// the file list for a game, or (bios) for the BIOS, at the one chosen last
static void open_files(int bios)
{
	const char *p = bios ? bios_path : disc_path;
	menu_mode = M_FILES;
	pick_bios = bios;
	if (p[0]) {
		folder_of(p, cur_dir, sizeof(cur_dir));
		DIR d; if (f_opendir(&d, cur_dir[0] ? cur_dir : "/") != FR_OK) strcpy(cur_dir, "/megacd"); else f_closedir(&d);
	}
	else if (bios) strcpy(cur_dir, "/megacd");
	win_start(p[0] ? basename_(p) : 0);
}

// (0.67) Remap buttons: the pad buttons held on either port, 12 bits as
// padmap's values (JOY_RAW: [10:0] left {e[4:0], j}, [21:11] right, [22]
// left Mode, [23] right Mode)
static uint16_t pad_phys(void)
{
	uint32_t r = JOY_RAW;
	return (uint16_t)(((r | r >> 11) & 0x7FF) | ((r >> 22 | r >> 23) & 1) << 11);
}
static void remap_done(void)
{
	remap_wait = 0;
	input_capture(0);
	input_release_all();
	core_write();
	cfg_save();
	draw_menu();
}
// a pad button newly pressed while listening
static __attribute__((noinline)) void remap_poll(void)
{
	uint16_t p = pad_phys(), n = p & ~remap_prev;
	remap_prev = p;
	if (!n) return;
	int i = 0; while (!(n & 1)) { n >>= 1; i++; }
	padmap[remap_ord[remap_wait - 1]] = i;
	remap_done();
}

static __attribute__((noinline)) void menu_key(int k)
{
	scroll_t = 0;
	if (menu_mode == M_MAIN) {
		int d = k == MK_LEFT ? -1 : 1;
		switch (k) {
		case MK_UP:   menu_sel = (menu_sel + MAIN_ITEMS - 1) % MAIN_ITEMS;
		              if (menu_sel == MI_ASPECT && !hdmi720) menu_sel--; break;
		case MK_DOWN: menu_sel = (menu_sel + 1) % MAIN_ITEMS;
		              if (menu_sel == MI_ASPECT && !hdmi720) menu_sel++; break;
		case MK_ESC: case MK_BACK: menu_close(); return;
		case MK_LEFT: case MK_RIGHT: case MK_ENTER:
			switch (menu_sel) {
			case MI_DISC:   if (k == MK_ENTER || k == MK_RIGHT) open_files(0); break;
			case MI_BIOS:   if (k == MK_ENTER || k == MK_RIGHT) open_files(1);
			                else if (bios_path[0]) {                 // Left: back to boot.rom
			                    bios_path[0] = 0; cfg_save();
			                    status_msg[0] = 0;
			                    console_start(disc_path[0] ? disc_path : 0);
			                } break;
			case MI_EJECT:  if (k == MK_ENTER) {
			                    int was_cart = cart_in;
			                    mcd_unload(); disc_path[0] = 0; cfg_save();
			                    if (was_cart) console_start(0);        // back to the Mega CD's own screen
			                } break;
			case MI_RESET:  if (k == MK_ENTER) {
			                    if (running) { console_reset(); menu_close(); return; }
			                    console_start(disc_path[0] ? disc_path : 0);
			                } break;
			case MI_CTRL:   if (k == MK_ENTER || k == MK_RIGHT) { menu_mode = M_CTRL; menu_sel = 0; } break;
			case MI_OPTS:   if (k == MK_ENTER || k == MK_RIGHT) { menu_mode = M_OPTS; menu_sel = 0; } break;
			case MI_REGION: region = (region + (d < 0 ? 3 : 1)) & 3; cfg_save();
			                if (running) console_start(disc_path[0] ? disc_path : 0);
			                break;
			case MI_ASPECT: if (hdmi720) { aspect43 = !aspect43; set_video(); cfg_save(); } break;
			case MI_SCAN:   scanlines = (scanlines + d) & 3; set_video(); cfg_save(); break;
			case MI_HDMI:   hdmi_audio = !hdmi_audio; set_video(); cfg_save(); break;
			case MI_TIMING: if (hdmi720) hdmi720 = 0; else if (!pal576) pal576 = 1; else { pal576 = 0; hdmi720 = 1; }   // 480p, 480p + PAL 576p, 720p
			                set_video(); cfg_save(); break;
			case MI_VGA:    vga_mode = (vga_mode + (d < 0 ? 2 : 1)) % 3; set_video(); cfg_save(); break;
			case MI_AUTO:   autoload = !autoload; cfg_save(); break;
			case MI_EXIT:   if (k == MK_ENTER) { menu_close(); return; } break;
			}
			break;
		}
	}
	else if (menu_mode == M_OPTS) {
		switch (k) {
		case MK_UP:   menu_sel = (menu_sel + OPT_ITEMS - 1) % OPT_ITEMS; break;
		case MK_DOWN: menu_sel = (menu_sel + 1) % OPT_ITEMS; break;
		case MK_ESC: case MK_BACK: menu_mode = M_MAIN; menu_sel = MI_OPTS; break;
		case MK_LEFT: case MK_RIGHT: case MK_ENTER:
			if (menu_sel == OI_SPR)        { sprlimit = !sprlimit; core_write(); cfg_save(); }
			else if (menu_sel == OI_FM)    { ym3438 = !ym3438; core_write(); cfg_save(); }
			else if (menu_sel == OI_DOTS)  { cramdots = !cramdots; core_write(); cfg_save(); }
			else if (menu_sel == OI_BORDER) { border = !border; set_video(); cfg_save(); }
			else if (menu_sel == OI_BLEND) { blend = !blend; set_video(); cfg_save(); }
			else if (menu_sel == OI_H32)   { narrow = !narrow; set_video(); cfg_save(); }
			else if (menu_sel == OI_SHARP) { if (hdmi720) { sharp = !sharp; set_video(); cfg_save(); } }
			else if (menu_sel == OI_FILT)  { afilt = (afilt + (k == MK_LEFT ? 2 : 1)) % 3; core_write(); cfg_save(); }
			else if (menu_sel == OI_BOOST) { aboost = (aboost + (k == MK_LEFT ? 2 : 1)) % 3; core_write(); cfg_save(); }
			else if (menu_sel == OI_RCART) { ramcart = !ramcart; cfg_save(); if (running) console_start(disc_path[0] ? disc_path : 0); }
			else if (k == MK_ENTER) { menu_mode = M_MAIN; menu_sel = MI_OPTS; }
			break;
		}
	}
	else if (menu_mode == M_CTRL) {
		switch (k) {
		case MK_UP:   menu_sel = (menu_sel + CTRL_ITEMS - 1) % CTRL_ITEMS; break;
		case MK_DOWN: menu_sel = (menu_sel + 1) % CTRL_ITEMS; break;
		case MK_ESC: case MK_BACK: menu_mode = M_MAIN; menu_sel = MI_CTRL; break;
		case MK_LEFT: case MK_RIGHT: case MK_ENTER:
			if (menu_sel == CI_MDPAD)      { mdpad = !mdpad; core_write(); cfg_save(); }
			else if (menu_sel == CI_PAD3)  { pad3 = !pad3; core_write(); cfg_save(); }
			else if (menu_sel == CI_SWAP)  { joyswap = !joyswap; core_write(); cfg_save(); }
			else if (menu_sel == CI_REMAP) { if (k == MK_ENTER || k == MK_RIGHT) { menu_mode = M_REMAP; menu_sel = 0; } }
			else if (k == MK_ENTER) { menu_mode = M_MAIN; menu_sel = MI_CTRL; }
			break;
		}
	}
	else if (menu_mode == M_REMAP) {
		if (remap_wait) {
			// a key (MK_KEY | code) or Esc; a pad button comes from remap_poll
			if (k & MK_KEY) { keymap[remap_ord[remap_wait - 1]] = k & 0x7F; remap_done(); }
			else if (k == MK_ESC || k == MK_BACK) { remap_wait = 0; input_capture(0); }
		}
		else switch (k) {
		case MK_UP:   menu_sel = (menu_sel + REMAP_ITEMS - 1) % REMAP_ITEMS; break;
		case MK_DOWN: menu_sel = (menu_sel + 1) % REMAP_ITEMS; break;
		case MK_ESC: case MK_BACK: menu_mode = M_CTRL; menu_sel = CI_REMAP; break;
		case MK_ENTER: case MK_RIGHT:
			if (menu_sel < 12) { remap_wait = menu_sel + 1; remap_prev = pad_phys(); input_capture(1); }
			else if (menu_sel == 12) { memcpy(keymap, key_default, 12); memcpy(padmap, pad_default, 12); remap_done(); }
			else if (k == MK_ENTER) { menu_mode = M_CTRL; menu_sel = CI_REMAP; }
			break;
		}
		}
	else {
		switch (k) {
		case MK_UP:
			if (menu_sel <= 0) break;
			if (--menu_sel < menu_top) {
				int e = menu_top + wn - 1;
				win_load(SLOTP(wn - 1), 2); menu_top = e - wn;
				if (wn < WIN) { win_load(0, 0); menu_top = 0; }
			}
			break;
		case MK_DOWN:
			if (menu_sel >= file_count - 1) break;
			if (++menu_sel >= menu_top + wn) { win_load(SLOTP(0), 0); menu_top++; }
			break;
		case MK_LEFT:
			if (menu_top < WIN) win_start(0);
			else { win_load(SLOTP(0), 2); menu_top -= wn; menu_sel = menu_top; }
			break;
		case MK_RIGHT:
			if (menu_top + wn < file_count) { menu_top += wn; win_load(SLOTP(wn - 1), 0); menu_sel = menu_top; }
			else if (file_count) menu_sel = file_count - 1;
			break;
		case MK_ESC: case MK_BACK: menu_mode = M_MAIN; menu_sel = pick_bios ? MI_BIOS : MI_DISC; break;
		case MK_ENTER:
			if (!file_count) break;
			if (ISDIR(menu_sel)) {
				if (!strcmp(FNAME(menu_sel), "..")) { char *s = strrchr(cur_dir, '/'); if (s) *s = 0; }
				else if (is_card_name(FNAME(menu_sel))) strlcpy_(cur_dir, FNAME(menu_sel), sizeof(cur_dir));
				else { strlcat_(cur_dir, "/", sizeof(cur_dir)); strlcat_(cur_dir, FNAME(menu_sel), sizeof(cur_dir)); }
				win_start(0);
			}
			else {
				static char path[PATH_LEN];
				snprintf_(path, sizeof(path), "%s/%s", cur_dir, FNAME(menu_sel));
				draw_footer("Loading...", 0); osd_update();
				status_msg[0] = 0;
				if (pick_bios) {
					// the BIOS: kept in the settings, and the console starts
					// again with it (and the game that was in)
					strlcpy_(bios_path, path, sizeof(bios_path));
					cfg_save();
					menu_mode = M_MAIN; menu_sel = MI_BIOS;
					if (console_start(disc_path[0] ? disc_path : 0)) { menu_close(); return; }
					break;
				}
				int ok = disc_insert(path);
				menu_mode = M_MAIN; menu_sel = MI_DISC;
				if (ok && (mcd_loaded() || cart_in)) {
					strlcpy_(disc_path, path, sizeof(disc_path));
					cfg_save();
					menu_close();
					return;
				}
			}
			break;
		default:
			if (k > 0 && k < 0x100) { char l[2] = { (char)k, 0 }; win_start(l); }
			break;
		}
	}
	draw_menu();
}

// The menu with a joystick: directions move (repeating while held),
// fire 1 = Enter, fire 2 = back.  Either port.
static void joy_menu_poll(void)
{
	static uint32_t prev, t_next;
	uint32_t in = INPUTS, j = (in & 0x3F) | ((in >> 8) & 0x3F);
	uint32_t now = millis(), pressed = j & ~prev;
	if (pressed & 0x08) input_menu_push(MK_UP);
	if (pressed & 0x04) input_menu_push(MK_DOWN);
	if (pressed & 0x02) input_menu_push(MK_LEFT);
	if (pressed & 0x01) input_menu_push(MK_RIGHT);
	if (pressed & 0x10) input_menu_push(MK_ENTER);
	if (pressed & 0x20) input_menu_push(MK_ESC);
	if (pressed & 0x0F) t_next = now + 400;
	else if ((j & 0x0C) && (int32_t)(now - t_next) >= 0) {
		input_menu_push((j & 0x08) ? MK_UP : MK_DOWN);
		t_next = now + 80;
	}
	prev = j;
}

// ------------------------------------------------------------ main
static __attribute__((noinline)) void pick_home_card(void)
{
	FILINFO fi;
	int has0 = card_ok[0] && f_stat("0:/megacd", &fi) == FR_OK;
	int has1 = card_ok[1] && f_stat("1:/megacd", &fi) == FR_OK;
	home_card = (!has0 && has1) || (!card_ok[0] && card_ok[1]);
	f_chdrive(home_card ? "1:" : "0:");
}

// Start + Z on a 6-button Mega Drive pad (either port) opens and closes the
// menu; the console sees no pad until every button is up again
static void pad_menu_poll(void)
{
	static uint8_t was;
	uint32_t r = JOY_RAW;
	r = (r | (r >> 11)) & 0x7FF;         // {start, A, X, Y, Z, fire 2, fire 1, up, down, left, right}
	uint8_t on = (r & 0x440) == 0x440;   // Start and Z
	if (on && !was) { input_menu_toggle(); pads_hold = 1; core_write(); }
	was = on;
	if (pads_hold && !osd_visible() && !r) { pads_hold = 0; core_write(); }
}

int main(void)
{
	POST = 0x01;
	printf_("\n" VERSION " " MACHINE "\n");
	CORE_CFG = 0;
	set_video();
	osd_show(0);
	input_init();
	memcpy(keymap, key_default, 12);   // (0.67) the buttons as wired, until the settings say otherwise
	memcpy(padmap, pad_default, 12);

	for (int tries = 0; tries < 3 && !card_ok[0]; tries++) {
		card_ok[0] = f_mount(&fs[0], "0:", 1) == FR_OK;
		if (!card_ok[0]) delay_ms(200);
	}
	card_ok[1] = f_mount(&fs[1], "1:", 1) == FR_OK;
	sd_mounted = card_ok[0] | card_ok[1];
	pick_home_card();
	POST = sd_mounted ? 0x02 : 0x42;
	if (sd_mounted) { next_cfg_load(); cfg_load(); }
	set_video();
	core_write();

	// the console starts with the last disc (or none: the BIOS's own screen)
	int ok = sd_mounted && console_start(autoload && disc_path[0] ? disc_path : 0);
	if (!ok || !(mcd_loaded() || cart_in)) menu_open();

	uint16_t pad_prev = 0;
	for (;;) {
		input_poll();
		if (running) {
			mcd_poll();
			if (!(osd_visible() && menu_mode == M_FILES)) brm_poll();
		}
		POST = 0x80 | ((millis() >> 9) & 0x3F);
		pad_menu_poll();
		if (input_take_menu_toggle()) { if (osd_visible()) menu_close(); else menu_open(); }
		if (input_take_reset()) console_reset();
		if (osd_visible()) {
			if (remap_wait) remap_poll(); else joy_menu_poll();
			int k; while ((k = input_menu_key())) menu_key(k);
			static uint32_t scroll_next;
			if (scroll_on && osd_visible() && (int32_t)(millis() - scroll_next) >= 0) {
				scroll_next = millis() + 220;
				scroll_t++;
				draw_menu();
			}
		}
		uint16_t p = input_pad();
		if (p != pad_prev) { pad_prev = p; core_write(); }
		if (pads_fw) btn_map_write();      // (0.67) remapped pads, as often as the loop goes round
	}
}
