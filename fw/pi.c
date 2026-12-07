// NEXTMegaCD 0.20: CHD discs, decoded by the Next's Pi accelerator.
//
// The .chd stays on the Next's SD card.  The Pi (NextPi) runs mcdpi (source
// in pi/, the program in \machines\megacd\mcdpi.gz), which decodes the
// disc's hunks: it asks this firmware for the bytes of the file it needs
// ('R'), and answers each sector asked for ('S') with the whole 2352 bytes,
// which the FPGA's framer (next/host_soc.v, registers 0x33/0x34) hands
// straight to the CD controller.
//
// Starting it: the Pi's serial console (115200 baud, prompt "SUP> "), as
// .pisend and the NextPi tools do: admin mode, mcdpi copied to /tmp in
// base64 if it isn't there yet (it stays until the Pi is switched off), then
// run; it answers "MCDPI1 3" and both sides go to 3 Mbit/s.
//
// GPL-3.0
#include "lib.h"
#include "hw.h"
#include "osd.h"
#include "pi.h"

#define PI_DATA  REG(0x33)     // W send a byte; R [8] a byte, [7:0] it
#define PI_CTRL  REG(0x34)     // W [15:0] bit time, [16] gate, [17] raw, [18] restart; R [7:0] sectors done
#define GATE     (1u << 16)
#define RAW      (1u << 17)
#define RESTART  (1u << 18)
#define DIV_CON  466u          // 115200
#define DIV_3M   17u
#define DIV_2M   26u

static FIL *pf;
static uint8_t *pbuf;
static uint32_t div;
static uint8_t up;
static uint32_t rd_off, rd_len;      // the Pi's read still to answer
static uint32_t last_tx;
static uint8_t s_sent, s_on;         // sectors asked for; the last one is wanted
static int32_t s_lba;
static uint32_t s_t;

// ------------------------------------------------------------ bytes
static void put(uint8_t c) { PI_DATA = c; }      // (the write waits while one goes out)
static void puts_(const char *s) { while (*s) put((uint8_t)*s++); }

static int getb_t(uint32_t ms)
{
	uint32_t t = millis();
	do { uint32_t v = PI_DATA; if (v & 0x100) return v & 0xFF; } while (millis() - t < ms);
	return -1;
}
int pi_getb(void) { int c = getb_t(50); return c < 0 ? 0 : c; }
uint32_t pi_get32(void) { uint32_t v = 0; for (int i = 0; i < 32; i += 8) v |= (uint32_t)pi_getb() << i; return v; }

// a packet to the Pi: 5A cmd len payload (a, then b) sum
static void pkt(uint8_t cmd, const uint8_t *a, int na, const uint8_t *b, int nb)
{
	int n = na + nb;
	uint16_t sum = cmd + (n & 255) + (n >> 8);
	put(0x5A); put(cmd); put(n & 255); put(n >> 8);
	for (int i = 0; i < n; i++) { uint8_t c = i < na ? a[i] : b[i - na]; sum += c; put(c); }
	put(sum & 255); put(sum >> 8);
	last_tx = millis();
}
static void pkt32(uint8_t cmd, uint32_t v) { pkt(cmd, (const uint8_t *)&v, 4, 0, 0); }

// the next packet from the Pi, if one has started: its type (its length in
// *len, its payload still to read), 0 none.  The Pi's reads are taken here.
static int next_pkt(int *len)
{
	uint32_t v = PI_DATA;
	if (!(v & 0x100)) return 0;
	int t = v & 0xFF;
	int n = pi_getb();
	n |= pi_getb() << 8;
	if (t == 'R') { rd_off = pi_get32(); rd_len = pi_get32(); return 0; }
	*len = n;
	return t;
}

// a packet's payload not wanted (or line noise read as one: it stops when
// nothing more comes)
static void skip(int n) { while (n-- > 0 && getb_t(5) >= 0) ; }

// one piece (512 bytes at most) of the file the Pi asked for
static void serve(void)
{
	UINT n = rd_len > 512 ? 512 : rd_len;
	if (!n) return;
	if (f_lseek(pf, rd_off) != FR_OK || f_read(pf, pbuf, n, &n) != FR_OK || !n) { rd_len = 0; return; }
	pkt('F', (const uint8_t *)&rd_off, 4, pbuf, n);
	rd_off += n; rd_len -= n;
}

// a packet of type t (or E); the Pi's reads answered meanwhile
static int wait_pkt(int t, uint32_t ms)
{
	uint32_t t0 = millis();
	while (millis() - t0 < ms) {
		int n = 0, k = next_pkt(&n);
		if (k == t) return n;
		if (k == 'E') return -1;
		if (k) skip(n);                                  // anything else: skipped
		if (rd_len) { serve(); t0 = millis(); }          // (the time runs from the last piece)
	}
	return -1;
}

static int ping(uint32_t d)
{
	div = d;
	PI_CTRL = d | RESTART;
	for (int i = 0; i < 4; i++) {
		pkt('P', 0, 0, 0, 0);
		if (wait_pkt('p', 30) >= 0) { pi_getb(); return 1; }
	}
	return 0;
}

// ------------------------------------------------------------ the console
static int seen;            // anything at all from the Pi

// the text a (1) or b (2) from the console, 0 if neither in time
static int wait_for2(const char *a, const char *b, uint32_t ms)
{
	uint32_t t = millis();
	int ka = 0, kb = 0;
	while (millis() - t < ms) {
		int c = getb_t(1);
		if (c < 0) continue;
		seen = 1;
		if (c == a[ka]) { if (!a[++ka]) return 1; } else ka = (c == a[0]);
		if (b) { if (c == b[kb]) { if (!b[++kb]) return 2; } else kb = (c == b[0]); }
	}
	return 0;
}
static int wait_for(const char *s, uint32_t ms) { return wait_for2(s, 0, ms); }

static void note(const char *s)
{
	osd_print(15, s, 0);
	osd_style(15, ST_FOOT);
	osd_update();
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// mcdpi.gz from the core's folder to /tmp/mcdpi1, in base64 (one line at a
// time, each echoed back before the next goes)
static int upload(void)
{
	static const char *const where[2] = { "0:/machines/megacd/mcdpi.gz", "1:/machines/megacd/mcdpi.gz" };
	FIL f;
	int i = 0;
	while (f_open(&f, where[i], FA_READ) != FR_OK) if (++i == 2) return 0;
	note(" Copying mcdpi to the Pi...");
	puts_("base64 -d >/tmp/m.gz <<'Z'\r");
	wait_for("\n", 1000);
	UINT n;
	int ok = 1;
	while (ok && f_read(&f, pbuf, 57, &n) == FR_OK && n) {
		for (UINT j = 0; j < n; j += 3) {
			uint32_t v = pbuf[j] << 16 | (j + 1 < n ? pbuf[j + 1] << 8 : 0) | (j + 2 < n ? pbuf[j + 2] : 0);
			put(b64[v >> 18]); put(b64[(v >> 12) & 63]);
			put(j + 1 < n ? b64[(v >> 6) & 63] : '='); put(j + 2 < n ? b64[v & 63] : '=');
		}
		put('\r');
		ok = wait_for("\n", 1000);
	}
	f_close(&f);
	puts_("Z\rgunzip -c /tmp/m.gz >/tmp/mcdpi1 && chmod +x /tmp/mcdpi1; rm -f /tmp/m.gz\r");
	return ok && wait_for("SUP", 5000);
}

static int start(void)
{
	if (up && ping(div)) return 1;
	up = 0;
	if (ping(DIV_3M) || ping(DIV_2M)) return up = 1;
	int was = osd_visible();
	if (!was) { osd_clear(); osd_show(1); }
	note(" Waiting for the Pi...");
	PI_CTRL = DIV_CON | RAW | RESTART;
	seen = 0;
	int ok = 0;
	// its prompt (it may still be starting: a minute, if it says anything)
	for (int i = 0; i < 30 && !ok && (i < 5 || seen); i++) {
		puts_("\x03\r");
		ok = wait_for("SUP", 2000);
	}
	if (ok) {
		puts_("nextpi-admin_enable\r");
		wait_for("SUP#", 3000);
		// (the command's own echo has HA''VE and NE''ED split)
		puts_("test -x /tmp/mcdpi1 && echo HA''VE || echo NE''ED\r");
		ok = wait_for2("HAVE", "NEED", 3000);
		if (ok == 2) ok = upload();
	}
	if (ok) {
		note(" Starting mcdpi on the Pi...");
		puts_("/tmp/mcdpi1\r");
		ok = 0;
		if (wait_for("MCDPI1 ", 5000)) {
			int c = getb_t(100);
			delay_ms(20);
			ok = ping(c == '2' ? DIV_2M : DIV_3M);
		}
	}
	if (!ok) PI_CTRL = DIV_CON;
	if (!was) osd_show(0);
	return up = ok;
}

// ------------------------------------------------------------ the disc
int pi_open(FIL *f, uint8_t *buf512, const char **why)
{
	pf = f; pbuf = buf512;
	rd_len = 0;
	pi_drop();
	if (!start()) { *why = seen ? "The Pi didn't start mcdpi" : "No answer from the Pi"; return 0; }
	pkt32('O', (uint32_t)f_size(f));
	int n = wait_pkt('T', 3000);
	if (n <= 0) { *why = "The Pi can't read this .chd"; return 0; }
	return n;
}

void pi_service(void)
{
	int n = 0, k = next_pkt(&n);
	if (k) skip(n);                                // (pings' answers)
	if (rd_len) serve();
	if (millis() - last_tx > 20000) pkt('P', 0, 0, 0, 0);   // (mcdpi gives the console back after a minute of silence)
}

void pi_drop(void)
{
	if (s_on) PI_CTRL = div;                     // the gate shut: it is thrown away
	s_on = 0;
}

int pi_sector(int32_t lba, int ask)
{
	uint8_t done = PI_CTRL & 0xFF;
	if (s_sent != done) {
		// on its way; a second without it: lost, start again
		if (millis() - s_t > 1000) { PI_CTRL = div | RESTART; s_sent = done; s_on = 0; }
		return 0;
	}
	if (s_on && s_lba == lba) { s_on = 0; return 1; }
	s_on = 0;
	if (ask) {
		PI_CTRL = div | GATE;
		s_on = 1; s_lba = lba; s_sent++; s_t = millis();
		pkt32('S', (uint32_t)lba);
	}
	return 0;
}
