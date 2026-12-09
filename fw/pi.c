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
// run; it answers "MCDPI14 3" and both sides go to 3 Mbit/s.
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
#define FLOW     (1u << 19)      // 0.37: a byte waits while the Pi's RTS (GPIO 17) isn't at GO
#define GO       (1u << 20)
#define RTS_PIN  (1u << 10)      // (read)
#define DIV_CON  466u          // 115200
#define PI_PROTO 14            // mcdpi's (pi/mcdpi.c PROTO): /tmp/mcdpi14, "MCDPI14"
// The Pi's "3 Mbit/s" is 3.000 on its PL011 UART but 2.841 on the mini UART
// (250 MHz / 88), and "2 Mbit/s" 1.953 there: 5 % off is enough to spoil
// long packets while a ping still gets through, which is what 0.20 did
// (the .chd's header crawled in for two minutes, then "can't read").  So
// the FPGA's bit time is found by trying these (clocks a bit less one, at
// 53.81 MHz) with a long packet each way (0.24).
static const uint8_t div3[] = { 18, 17, 19, 16 };       // 2.83, 2.99, 2.69, 3.17 Mbit/s
static const uint8_t div2[] = { 27, 26, 28 };           // 1.92, 1.99, 1.86

static FIL *pf;
static uint8_t *pbuf;
static uint32_t div;
static uint8_t up;
static uint32_t rd_off, rd_len;      // the Pi's read still to answer
static uint32_t served;              // bytes of the file sent (0.24: shown if the open fails)
static uint32_t last_tx;
static uint8_t s_sent;               // sectors asked for (link_ok's test)
// 0.52: a stream of consecutive sectors, two asked for ahead (mcdpi
// queues them and sends them back to back: one at a time, the line stood
// idle between them and CD audio only just kept up: 0.51's U459 R0).
// Those from s_lo to s_hi are in (the FPGA's count of sectors done,
// PI_CTRL [7:0], read as it goes), up to s_next asked for.  A drop asks
// mcdpi to forget those queued ('X') and waits for its 'x', the gate shut,
// before asking again.
static int32_t s_lo, s_hi, s_next;
static uint8_t s_on;                 // (0.55) a stream (not s_lo < 0: a disc's reads start at -2, the lead-in)
static uint8_t s_done, s_drain, s_xid, s_xtry;
static uint32_t s_t;                 // the last sector in (or the first asked for)

// ------------------------------------------------------------ bytes
// A pause after each byte, found as it goes: the Pi's UART has a small FIFO
// and at full speed Linux doesn't always empty it in time.  Each piece the Pi
// asks for again doubles it (8 at most: CD audio needs ~120 KB/s of the
// file); 16 KB without a loss makes it one less.  (0.31 had none: 429 pieces
// lost in a song, where 0.30 lost 22; 0.32 has it back, with 0.31's quick
// answer to a loss.)
static uint32_t pace, pace_ok;
static void put(uint8_t c)
{
	PI_DATA = c;                                     // (the write waits while one goes out)
	for (volatile uint32_t i = 0; i < pace; i++) ;
}
// 0.30: a readout for the menu while a .chd plays: pieces of the file the
// Pi asked for again, sectors that took over 25 ms, the longest
static uint32_t st_lost, st_slow, st_max;
static uint8_t pi_fc;                // (0.37) the Pi has flow control on
static uint8_t fc_why, fc_uart;      // (0.41) why (or why not), the Pi's UART: for the readout
void pi_stats(char *b, int n)
{
	// (0.50: lost pieces, slow sectors (over 25 ms), the slowest's ms; the
	// flow control's p f u h dropped: it works)
	snprintf_(b, n, "L%u S%u M%u", (unsigned)st_lost, (unsigned)st_slow, (unsigned)st_max);
}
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
	if (t == 'R') {
		if (rd_len) {                                // asked again: lost
			st_lost++;
			// (0.39: the pause again whether flow control is on or not: 0.37 / 0.38
			// left it out with flow control, and it didn't help: the Next may not
			// bring the Pi's GPIO 17 to the FPGA, so nothing held the bytes back)
			pace = pace ? (pace < 8 ? pace * 2 : 8) : 2; pace_ok = 0;
		}
		rd_off = pi_get32(); rd_len = pi_get32();
		return 0;
	}
	*len = n;
	return t;
}

// a packet's payload not wanted (or line noise read as one: it stops when
// nothing more comes)
static void skip(int n) { while (n-- > 0 && getb_t(5) >= 0) ; }

// one piece (256 bytes at most, 0.43: was 512) of the file the Pi asked for
static void serve(void)
{
	// (0.56: 1 KB pieces, was 256: fewer calls a piece costs (FatFs, the
	// packet); mcdpi takes up to 1021)
	UINT n = rd_len > 1016 ? 1016 : rd_len;
	if (!n) return;
	if (f_lseek(pf, rd_off) != FR_OK || f_read(pf, pbuf, n, &n) != FR_OK || !n) { rd_len = 0; return; }
	pkt('F', (const uint8_t *)&rd_off, 4, pbuf, n);
	rd_off += n; rd_len -= n; served += n;
	if ((pace_ok += n) >= 16384) { pace_ok = 0; if (pace) pace--; }
	// 0.31: an empty piece at the end, so the Pi sees at once that the last
	// one went missing (it had to wait for its timeout: 0.30's readout showed
	// a sector 229 ms late for each lost piece)
	if (!rd_len) pkt('F', (const uint8_t *)&rd_off, 4, 0, 0);
}

// a packet of type t (or E); the Pi's reads answered meanwhile
static int wait_pkt(int t, uint32_t ms)
{
	uint32_t t0 = millis(), t_all = t0;
	while (millis() - t0 < ms && millis() - t_all < 30000) {     // (0.24: 30 s at most in all)
		int n = 0, k = next_pkt(&n);
		if (k == t) return n;
		if (k == 'E') return -1;
		if (k) skip(n);                                  // anything else: skipped
		if (rd_len) { serve(); t0 = millis(); }          // (the time runs from the last piece)
	}
	return -1;
}

// (0.37: the answer is the protocol, then 1 if flow control is on)
static int ping(uint32_t d)
{
	div = d;
	PI_CTRL = d | RESTART;
	for (int i = 0; i < 4; i++) {
		pkt('P', 0, 0, 0, 0);
		int n = wait_pkt('p', 30);
		if (n >= 0) {
			// (0.52: an older mcdpi still running from before (it quits after a
			// minute of silence) answered too, and was kept: told to quit, so
			// this one is started; PROTO 10 didn't know 'X', and the drive
			// waited for its answer for ever)
			if (pi_getb() != PI_PROTO) { skip(n - 1); pkt('Q', 0, 0, 0, 0); delay_ms(50); return 0; }
			pi_fc = n >= 2 ? pi_getb() : 0; fc_why = n >= 3 ? pi_getb() : 0; fc_uart = n >= 4 ? pi_getb() : 0; skip(n - 4); return 1;
		}
	}
	return 0;
}

// the line at bit time d, tested both ways: a ping carrying 256 bytes (the Pi
// answers only if their sum is right), then a whole sector from the Pi (2353
// bytes, thrown away: it must arrive whole), then a ping again
static int link_ok(uint32_t d)
{
	if (!ping(d)) return 0;
	for (int k = 0; k < 2; k++) {
		for (int i = 0; i < 256; i++) pbuf[i] = (i & 1) ? (uint8_t)(i * 37) : (k ? 0xFF : 0x00);
		// (0.31: three tries: the Pi loses a byte now and then at any speed)
		int got = 0;
		for (int t = 0; t < 3 && !got; t++) {
			pkt('P', pbuf, 256, 0, 0);
			int n = wait_pkt('p', 40);
			if (n >= 0) { skip(n); got = 1; }
		}
		if (!got) return 0;
		uint8_t s0 = PI_CTRL & 0xFF;
		pkt32('S', 0);
		uint32_t t = millis();
		while ((uint8_t)(PI_CTRL & 0xFF) == s0 && millis() - t < 80) ;
		if ((uint8_t)(PI_CTRL & 0xFF) == s0) { PI_CTRL = d | RESTART; return 0; }
		s_sent = PI_CTRL & 0xFF;
		pkt('P', 0, 0, 0, 0);
		int n = wait_pkt('p', 30);
		if (n < 0) return 0;
		skip(n);
	}
	return 1;
}

// the first bit time of the list that passes
static int calibrate(const uint8_t *d, int n)
{
	for (int i = 0; i < n; i++) if (link_ok(d[i])) return 1;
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

// mcdpi.gz from the core's folder to /tmp/mcdpi14, in base64 (one line at a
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
	puts_("Z\rgunzip -c /tmp/m.gz >/tmp/mcdpi14 && chmod +x /tmp/mcdpi14; rm -f /tmp/m.gz\r");
	return ok && wait_for("SUP", 5000);
}

// 0.37: flow control.  The line is quiet now, the Pi's FIFO empty, so RTS
// is at its "send" level: that level is GO, whichever way round the Pi has it.
// (ping() and calibrate() set div without them, so a Pi that has none gets none)
static void flow(void)
{
	delay_ms(5);
	div |= FLOW | ((PI_CTRL & RTS_PIN) ? GO : 0);
	PI_CTRL = div;
}

static int start(void)
{
	if (up && ping(div)) return 1;
	up = 0;
	if (calibrate(div3, sizeof(div3)) || calibrate(div2, sizeof(div2))) { if (pi_fc) flow(); return up = 1; }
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
		puts_("test -x /tmp/mcdpi14 && echo HA''VE || echo NE''ED\r");
		ok = wait_for2("HAVE", "NEED", 3000);
		if (ok == 2) ok = upload();
	}
	if (ok) {
		note(" Starting mcdpi on the Pi...");
		puts_("/tmp/mcdpi14\r");
		ok = 0;
		if (wait_for("MCDPI14 ", 5000)) {
			int c = getb_t(100);
			delay_ms(20);
			ok = c == '2' ? calibrate(div2, sizeof(div2)) : calibrate(div3, sizeof(div3));
			if (ok && pi_fc) flow();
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
	served = 0;
	pace = pace_ok = 0; st_lost = st_slow = st_max = 0;
	pkt32('O', (uint32_t)f_size(f));
	int n = wait_pkt('T', 3000);
	if (n <= 0) {
		// (with how much of the file went, and the line's speed: for a report)
		// (in the caller's sector buffer: free until the next disc)
		char *msg = (char *)pbuf;
		snprintf_(msg, 48, "Pi can't read .chd (%uK, %u)", (unsigned)(served >> 10), (unsigned)div);
		*why = msg;
		return 0;
	}
	return n;
}

// 0.57: a diagnostic readout (Console options, a .chd loaded), each second:
// the Pi's figures from its ping's answer, and the Next's own: sectors in,
// the file's bytes out, the bytes the Pi's RTS held back
static uint16_t pd[13];
static uint32_t nd_t, nd_secs, nd_served, nd_holds, nd_r[3];
static void diag_tick(void)
{
	if (millis() - nd_t < 1000) return;
	uint32_t ms = millis() - nd_t, c = PI_CTRL;
	nd_t = millis();
	nd_r[0] = (uint32_t)(s_hi - nd_secs) * 1000 / ms;           // (s_hi: sectors in, as counted)
	nd_r[1] = (served - nd_served) * 1000 / ms / 1024;
	nd_r[2] = ((c >> 20) - nd_holds) & 0xFFF;
	nd_secs = s_hi; nd_served = served; nd_holds = c >> 20;
	pkt('P', 0, 0, 0, 0);
}
void pi_diag(char *a, char *b, char *c, int n)
{
	snprintf_(a, n, "Nx %us/s f%uK rts%u $%uM %u%%", (unsigned)nd_r[0], (unsigned)nd_r[1], (unsigned)nd_r[2], pd[11], pd[12]);   // (0.58: the Pi's cache, MB and hits)
	snprintf_(b, n, "Pi %u.%u/%ums w%u cpu%u%%", pd[0] / 10, pd[0] % 10, pd[1], pd[2], pd[3]);
	snprintf_(c, n, "rx %uK tx %uK f%uK s%u oe%u r%u", pd[5], pd[6], pd[7], pd[9], pd[4], pd[8]);
}

void pi_service(void)
{
	diag_tick();
	int n = 0, k = next_pkt(&n);
	if (k == 'x') { if (n >= 1 && pi_getb() == s_xid) { s_drain = 0; s_done = PI_CTRL & 0xFF; } skip(n - 1); }   // (0.52) all sent before it are in
	else if (k == 'p') {                           // (0.57) the Pi's figures
		for (int i = 0; i < n && i < 5 + 26; i++) { uint8_t b = pi_getb(); if (i >= 5) ((uint8_t *)pd)[i - 5] = b; }
		skip(n - 31);
	}
	else if (k) skip(n);                           // (pings' answers)
	// (0.26: the file's pieces for up to 3 ms, not one a call: CD audio needs
	// ~110 KB/s of the .chd)
	// (0.43: more than one only while a sector is on its way: when one is in,
	// or none is asked for, back to the drive at once, so the next is asked
	// for without waiting behind the file's bytes, which the Pi's flow
	// control now holds back as it needs)
	// (0.55: and with none on its way, one piece only: 0.52-0.54 went on for
	// 4 ms whenever no sector came, so while the Pi read ahead the drive's
	// status went late and the BIOS gave up ("checking disc"))
	for (uint32_t t = millis(), d = PI_CTRL & 0xFF; rd_len && millis() - t < 4; ) {
		serve();
		if ((PI_CTRL & 0xFF) != d || s_next <= s_hi || s_drain) break;
	}
	if (millis() - last_tx > 20000) pkt('P', 0, 0, 0, 0);   // (mcdpi gives the console back after a minute of silence)
}

// (0.52) the sectors in since the last look
static void track(void)
{
	uint8_t d = PI_CTRL & 0xFF;
	uint8_t n = d - s_done;
	if (!n) return;
	s_done = d;
	if (s_drain) return;
	s_hi += n;
	uint32_t ms = millis() - s_t;               // (for the menu's readout)
	if (ms > 25) st_slow++;
	if (ms > st_max) st_max = ms;
	s_t = millis();
}

// those asked for and still to come: not wanted
static void forget(void)
{
	if (s_next > s_hi && !s_drain) {
		PI_CTRL = div;                           // the gate shut: they are thrown away
		s_xid++; pkt('X', &s_xid, 1, 0, 0);
		s_drain = 1; s_xtry = 0; s_t = millis();
	}
	s_next = s_hi;
}

void pi_drop(void)
{
	track();
	forget();
	s_on = 0;
}

int pi_have(int32_t lba)
{
	track();
	return s_on && lba >= s_lo && lba < s_hi;
}

void pi_stream(int32_t from, int32_t limit, int ask)
{
	track();
	if (s_drain) {
		// (no 'x' in 500 ms: asked again; the third time the line's framer
		// started again first, in case it lost its place: 0.52 did that each
		// time, and with a sector coming in it lost it)
		if (millis() - s_t < 500) return;
		if (++s_xtry >= 3) { PI_CTRL = div | RESTART; s_xtry = 0; }
		s_xid++; pkt('X', &s_xid, 1, 0, 0);
		s_t = millis();
		return;
	}
	if (!s_on || from < s_lo || from > s_hi) {
		pi_drop();
		s_lo = s_hi = s_next = from; s_on = 1;
		if (s_drain) return;
	}
	// one not here after a second: lost; those after it again
	if (s_next > s_hi && millis() - s_t > 1000) { forget(); return; }
	while (ask && s_next - s_hi < 2 && s_next < limit) {
		if (s_next == s_hi) s_t = millis();
		PI_CTRL = div | GATE;
		uint8_t cont = s_next > s_lo;              // (mcdpi sends one before it too, if that was lost)
		pkt('S', (const uint8_t *)&s_next, 4, &cont, 1);
		s_next++;
	}
}

int32_t pi_next(void) { return s_next; }
