// mcdpi: the Raspberry Pi side of NEXTMegaCD's CHD discs.
//
// The Mega CD core's control CPU (fw/pi.c) starts this program on the
// Next's Pi accelerator (NextPi) from the Pi's serial console, then the two
// talk over that serial line (the Pi's GPIO 14/15, wired to the FPGA) at
// 3 Mbit/s.  The .chd stays on the Next's SD card: this program asks the
// core for the bytes of the file it needs (libchdr reads it through
// link_fread), decodes the hunks (LZMA, zlib, FLAC) and sends the core whole
// 2352-byte sectors, which the FPGA feeds straight to the CD controller.
//
// Core -> Pi:  5A cmd len(2) payload sum(2)   (sum: 16-bit sum of cmd..payload)
//   'P'  ping                          -> 'p' [protocol] [1: flow control on]
//   'O'  open: u32 file size           -> 'T' toc, or 'E' [code]
//   'S'  sector: u32 lba [u8 1: the stream's next] -> one sector packet (D1/A1), always
//        (PROTO 11: queued, so the core can ask for the next before this one
//        has come: they go back to back)
//   'X'  u8 id: the queued sectors not wanted -> 'x' id, after the one going out
//        (a stream's requests come in order: one missing, lost on the line,
//        is sent too when the next comes, so the core's count stays right)
//   'F'  file data: u32 offset, bytes  (answers 'R')
//   'Q'  quit (the console comes back)
// Pi -> core:  type len(2) payload, except sector packets: D1 (data) or A1
//   (CD audio) and 2352 bytes, no length.
//   'R'  read: u32 offset, u32 length
//   'T'  u8 tracks, then per track: u8 type (1 data), u32 start, u32 end
//        (LBA without the 150 of lead-in; end = the next track's index 0)
//
// GPL-3.0 (libchdr: BSD-3-Clause)
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <libchdr/chd.h>
#include <libchdr/cdrom.h>

#define PROTO     15          // (0.25: 2, the program /tmp/mcdpi2: a Pi still holding 1 gets the new one)
#define IDLE_EXIT 60          // seconds with no word from the core: give the console back
#define NSLOT     24          // decoded hunks kept (PROTO 14: 24; 0.29: 10, was 8)
#define AHEAD     6           // hunks read ahead of the one playing (0.29: 6, about 0.6 s of audio)

static struct termios tio_saved;
static int tio_ok;

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;     // everything below
static pthread_mutex_t txm = PTHREAD_MUTEX_INITIALIZER;    // the serial line out
static pthread_cond_t  cv = PTHREAD_COND_INITIALIZER;
static volatile time_t last_rx;
// PROTO 13: figures for the core's menu (a diagnostic line), since the last
// ping: bytes in and out, file bytes, sectors sent, hunks decoded and how
// long they took, the longest a sector waited for its hunk
static volatile uint32_t d_rx, d_tx, d_file, d_secs, d_dn, d_dsum, d_dmax, d_wmax, d_again;
static uint32_t us_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000000u + t.tv_nsec / 1000); }

// ------------------------------------------------------------ serial out
static void tx_all(const uint8_t *b, size_t n)
{
	while (n) {
		ssize_t w = write(1, b, n);
		if (w < 0) { if (errno == EINTR || errno == EAGAIN) continue; _exit(1); }
		d_tx += (uint32_t)w;
		b += w; n -= (size_t)w;
	}
}

static void send_pkt(uint8_t type, const void *p, uint16_t n)
{
	uint8_t b[3 + 1024];
	b[0] = type; b[1] = n & 255; b[2] = n >> 8;
	memcpy(b + 3, p, n);
	pthread_mutex_lock(&txm);
	tx_all(b, 3 + n);
	pthread_mutex_unlock(&txm);
}

static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// ------------------------------------------------------------ the file, through the core
static uint64_t f_size, f_pos;
static uint8_t *rd_buf;
static uint32_t rd_off, rd_len, rd_got;
static int rd_on;

static void send_read(uint32_t off, uint32_t len)
{
	uint8_t p[8];
	put32(p, off); put32(p + 4, len);
	send_pkt('R', p, 8);
}

// 0.25: a piece of the file lost on the way (the Pi's UART overran: it has a
// small FIFO and Linux is not always quick to empty it) is asked for again at
// once, not after a timeout; at most every 30 ms, as a piece already on its
// way can still come after the one lost
static struct timespec last_again;
static void again_if_gap(void)
{
	// (caller holds mx)
	if (!rd_on || rd_got >= rd_len) return;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	long ms = (now.tv_sec - last_again.tv_sec) * 1000 + (now.tv_nsec - last_again.tv_nsec) / 1000000;
	if (ms < 30) return;                      // (0.33: 30 ms again)
	last_again = now;
	d_again++;
	send_read(rd_off + rd_got, rd_len - rd_got);
}

// PROTO 14: the .chd's bytes kept in the Pi's RAM as they come: a hunk
// read again (CD audio looping, a seek back, a hunk read ahead and dropped)
// comes from here, not over the line, which takes ~100 KB/s at most (the
// PL011's 32-byte FIFO: its RTS stops the core thousands of times a
// second; 0.57's readout: Batman Returns at 27 sectors a second, the line
// carrying twice the file it needed)
typedef struct ce { uint32_t off, len; struct ce *next; uint8_t d[]; } ce;
#define CBINS 8192
static ce *cbin[CBINS];
static size_t c_bytes, c_max;
static volatile uint32_t c_hit, c_miss;
static pthread_mutex_t cm = PTHREAD_MUTEX_INITIALIZER;
static unsigned cb(uint32_t off) { return (off * 2654435761u) >> 19 & (CBINS - 1); }
static void c_clear(void)
{
	pthread_mutex_lock(&cm);
	for (int i = 0; i < CBINS; i++) while (cbin[i]) { ce *e = cbin[i]; cbin[i] = e->next; free(e); }
	c_bytes = 0;
	if (!c_max) {
		// what the cache may take: the RAM free now, less 150 MB, at most 200 MB
		// (PROTO 15, was less 96 MB, at most 400 MB: the Pi's / and /tmp are
		// in its RAM too (NextPi's overlay on a tmpfs), so a big cache could
		// leave no room for anything else, mcdpi's own next copy included)
		FILE *f = fopen("/proc/meminfo", "r");
		char l[128]; unsigned long kb = 0;
		while (f && fgets(l, sizeof(l), f)) if (sscanf(l, "MemAvailable: %lu", &kb) == 1) break;
		if (f) fclose(f);
		size_t avail = (size_t)kb * 1024;
		c_max = avail > (150u << 20) ? avail - (150u << 20) : 0;
		if (c_max > (200u << 20)) c_max = 200u << 20;
	}
	pthread_mutex_unlock(&cm);
}
static int c_get(uint32_t off, uint32_t len, void *to)
{
	pthread_mutex_lock(&cm);
	ce *e = cbin[cb(off)];
	while (e && !(e->off == off && e->len >= len)) e = e->next;
	if (e) memcpy(to, e->d, len);
	pthread_mutex_unlock(&cm);
	if (e) c_hit++; else c_miss++;
	return e != 0;
}
static void c_put(uint32_t off, uint32_t len, const void *from)
{
	pthread_mutex_lock(&cm);
	ce *x = cbin[cb(off)];
	while (x && !(x->off == off && x->len >= len)) x = x->next;
	if (!x && c_bytes + len + sizeof(ce) <= c_max) {
		ce *e = malloc(sizeof(ce) + len);
		if (!e) c_max = c_bytes;                 // (no more RAM: none more kept)
		else {
			e->off = off; e->len = len; memcpy(e->d, from, len);
			unsigned b = cb(off);
			e->next = cbin[b]; cbin[b] = e;
			c_bytes += sizeof(ce) + len;
		}
	}
	pthread_mutex_unlock(&cm);
}

static size_t link_fread(void *ptr, size_t size, size_t nmemb, core_file *f)
{
	(void)f;
	uint64_t len = (uint64_t)size * nmemb;
	if (!size || f_pos >= f_size) return 0;
	if (f_pos + len > f_size) len = f_size - f_pos;
	if (f_pos && c_get((uint32_t)f_pos, (uint32_t)len, ptr)) { f_pos += len; return (size_t)(len / size); }
	uint32_t off0 = (uint32_t)f_pos;
	pthread_mutex_lock(&mx);
	rd_buf = ptr; rd_off = (uint32_t)f_pos; rd_len = (uint32_t)len; rd_got = 0; rd_on = 1;
	pthread_mutex_unlock(&mx);
	send_read(rd_off, rd_len);
	int tries = 0;
	pthread_mutex_lock(&mx);
	while (rd_got < rd_len) {
		uint32_t before = rd_got;
		struct timespec t;
		clock_gettime(CLOCK_REALTIME, &t);
		t.tv_nsec += 300000000L;                 // (0.33: 300 ms again: 0.31's 80 ms asked again for pieces only slow, and
		                                         // each such ask slowed the core's line; a lost last piece shows by the empty one after it)
		if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
		int r = 0;
		while (rd_got == before && r != ETIMEDOUT) r = pthread_cond_timedwait(&cv, &mx, &t);
		if (rd_got != before) { tries = 0; continue; }
		if (++tries > 30) break;
		uint32_t o = rd_off + rd_got, l = rd_len - rd_got;
		pthread_mutex_unlock(&mx);
		send_read(o, l);                       // lost on the way: again from where it stopped
		pthread_mutex_lock(&mx);
	}
	uint32_t got = rd_got;
	rd_on = 0;
	pthread_mutex_unlock(&mx);
	if (!off0 && got == len) {
		// (the header, always read over the line: not the cached one's, another disc)
		uint8_t old[128];
		if (len <= sizeof(old) && c_get(0, (uint32_t)len, old) && memcmp(old, ptr, len)) c_clear();
		c_hit = c_miss = 0;
	}
	if (got == len) c_put(off0, got, ptr);
	f_pos += got;
	return got / size;
}

static int link_fseek(core_file *f, int64_t off, int whence)
{
	(void)f;
	if (whence == SEEK_SET) f_pos = (uint64_t)off;
	else if (whence == SEEK_CUR) f_pos += (uint64_t)off;
	else f_pos = f_size + (uint64_t)off;
	return 0;
}
static uint64_t link_fsize(core_file *f) { (void)f; return f_size; }
static int link_fclose(core_file *f) { (void)f; return 0; }
static core_file link_file = { 0, link_fsize, link_fread, link_fclose, link_fseek };

// ------------------------------------------------------------ the disc
typedef struct {
	int32_t start, end;        // LBA of index 1, of the next track's index 0
	int32_t frames;            // frames stored from index 1 on
	uint32_t chd1;             // the CHD frame of index 1
	uint8_t type;              // 0 audio, 1 data 2048, 2 data raw (2352)
} trk_t;

static chd_file *chd;
static trk_t trk[CD_MAX_TRACKS];
static int ntrk;
static uint32_t hunkbytes, fph, totalhunks;

static struct { int32_t hunk; uint32_t age; uint8_t *buf; } slot[NSLOT];
static uint32_t age_now;
static int32_t want = -1, pref = -1;   // the hunk a sector waits for, the one to read ahead
static int dec_busy, dec_hunk = -1, gen;

static int find_slot(int32_t h) { for (int i = 0; i < NSLOT; i++) if (slot[i].hunk == h) return i; return -1; }

// the decoder: the hunk asked for, else the next one ahead
static void *decoder(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&mx);
	for (;;) {
		int32_t h = -1;
		while (!chd || (h = (want >= 0 && find_slot(want) < 0) ? want : (pref >= 0 && find_slot(pref) < 0) ? pref : -1) < 0)
			pthread_cond_wait(&cv, &mx);
		if ((uint32_t)h >= totalhunks) { if (want == h) want = -1; if (pref == h) pref = -1; pthread_cond_broadcast(&cv); continue; }
		// the oldest slot (never one being read: sectors are copied out under the lock)
		int s = 0;
		for (int i = 1; i < NSLOT; i++) if (slot[i].age < slot[s].age) s = i;
		slot[s].hunk = -1;
		dec_busy = 1; dec_hunk = h;
		int g = gen;
		chd_file *c = chd;
		pthread_mutex_unlock(&mx);
		uint32_t t0 = us_now();
		chd_error e = chd_read(c, (uint32_t)h, slot[s].buf);
		uint32_t dt = us_now() - t0;
		pthread_mutex_lock(&mx);
		d_dn++; d_dsum += dt; if (dt > d_dmax) d_dmax = dt;
		dec_busy = 0; dec_hunk = -1;
		if (g == gen) {
			if (e != CHDERR_NONE) memset(slot[s].buf, 0, hunkbytes);
			slot[s].hunk = h;
			slot[s].age = ++age_now;
		}
		if (want == h) want = -1;
		if (pref == h) pref = -1;
		pthread_cond_broadcast(&cv);
	}
	return 0;
}

static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

// one sector, always sent (zeros if it can't be read)
static int cancels;                      // (mx) 'X's seen: a sector waiting for its hunk gives up
static void serve_sector(int32_t lba)
{
	static uint8_t out[1 + 2352];
	uint8_t *o = out + 1;
	int t = 0;
	pthread_mutex_lock(&mx);
	while (t < ntrk - 1 && lba >= trk[t].end) t++;
	int audio = !ntrk || trk[t].type == 0;
	memset(o, 0, 2352);
	if (chd && ntrk && lba >= trk[t].start && lba - trk[t].start < trk[t].frames) {
		uint32_t fr = trk[t].chd1 + (uint32_t)(lba - trk[t].start);
		int32_t h = (int32_t)(fr / fph);
		int s;
		int c0 = cancels;
		uint32_t w0 = us_now();
		while ((s = find_slot(h)) < 0 && chd && c0 == cancels) { want = h; pthread_cond_broadcast(&cv); pthread_cond_wait(&cv, &mx); }
		uint32_t wt = us_now() - w0;
		if (wt > d_wmax) d_wmax = wt;
		if (s >= 0) {
			const uint8_t *src = slot[s].buf + (fr % fph) * CD_FRAME_SIZE;
			slot[s].age = ++age_now;
			if (audio) for (int i = 0; i < 2352; i += 2) { o[i] = src[i + 1]; o[i + 1] = src[i]; }   // CHD keeps CD audio big-endian
			else if (trk[t].type == 2) memcpy(o, src, 2352);
			else memcpy(o + 16, src, 2048);
			// the first of the next AHEAD hunks not decoded yet: the .chd's bytes
			// come in at the line's pace, so a hunk late now and then is caught up
			for (int k = 1; k <= AHEAD; k++)
				if (find_slot(h + k) < 0) { if (dec_hunk != h + k) { pref = h + k; pthread_cond_broadcast(&cv); } break; }
		}
	}
	pthread_mutex_unlock(&mx);
	if (!audio && (!ntrk || trk[t].type != 2 || !o[1])) {
		// sync and header, as the core's .bin path makes them
		int l = lba + 150;
		memset(o, 0xFF, 12); o[0] = o[11] = 0;
		o[12] = bcd(l / 75 / 60); o[13] = bcd(l / 75 % 60); o[14] = bcd(l % 75); o[15] = 1;
	}
	out[0] = audio ? 0xA1 : 0xD1;
	d_secs++;
	pthread_mutex_lock(&txm);
	tx_all(out, sizeof(out));
	pthread_mutex_unlock(&txm);
}

static void close_disc(void)
{
	// (caller holds mx) stop the decoder's work and wait for it
	gen++;
	chd_file *c = chd;
	chd = 0;
	want = pref = -1;
	while (dec_busy) pthread_cond_wait(&cv, &mx);
	for (int i = 0; i < NSLOT; i++) slot[i].hunk = -1;
	ntrk = 0;
	if (c) { pthread_mutex_unlock(&mx); chd_close(c); pthread_mutex_lock(&mx); }
}

static int open_disc(uint32_t size)
{
	pthread_mutex_lock(&mx);
	close_disc();
	pthread_mutex_unlock(&mx);
	// (PROTO 14) the cache kept for the same disc opened again (a reset):
	// one of another size, or whose header differs (link_fread), clears it
	static uint32_t c_size;
	if (size != c_size || !c_max) c_clear();
	c_size = size;
	f_size = size; f_pos = 0;
	chd_file *c = 0;
	chd_error e = chd_open_core_file(&link_file, CHD_OPEN_READ, 0, &c);
	if (e != CHDERR_NONE) return 10 + e;
	const chd_header *h = chd_get_header(c);
	if (h->unitbytes != CD_FRAME_SIZE || h->hunkbytes % CD_FRAME_SIZE) { chd_close(c); return 2; }
	int n = 0;
	int32_t disc = 0;
	uint32_t pos = 0;
	for (; n < CD_MAX_TRACKS; n++) {
		char meta[256], type[32], sub[32], pgtype[32] = "", pgsub[32] = "";
		int tn = 0, frames = 0, pregap = 0, postgap = 0;
		uint32_t got = 0;
		memset(meta, 0, sizeof(meta));
		if (chd_get_metadata(c, CDROM_TRACK_METADATA2_TAG, n, meta, sizeof(meta) - 1, &got, 0, 0) == CHDERR_NONE)
			sscanf(meta, CDROM_TRACK_METADATA2_FORMAT, &tn, type, sub, &frames, &pregap, pgtype, pgsub, &postgap);
		else if (chd_get_metadata(c, CDROM_TRACK_METADATA_TAG, n, meta, sizeof(meta) - 1, &got, 0, 0) == CHDERR_NONE)
			sscanf(meta, CDROM_TRACK_METADATA_FORMAT, &tn, type, sub, &frames);
		else break;
		trk_t *t = &trk[n];
		t->type = !strcmp(type, "AUDIO") ? 0 : !strcmp(type, "MODE1") ? 1 : 2;
		int stored = pgtype[0] == 'V';        // the pregap is in the file
		if (n) trk[n - 1].end = disc;
		t->start = disc + pregap;
		t->chd1 = pos + (stored ? pregap : 0);
		t->frames = frames - (stored ? pregap : 0);
		t->end = t->start + t->frames;
		disc = t->end + postgap;
		pos += (frames + CD_TRACK_PADDING - 1) / CD_TRACK_PADDING * CD_TRACK_PADDING;
	}
	if (!n) { chd_close(c); return 3; }
	trk[n - 1].end = disc;
	pthread_mutex_lock(&mx);
	hunkbytes = h->hunkbytes;
	fph = h->hunkbytes / CD_FRAME_SIZE;
	totalhunks = h->totalhunks;
	for (int i = 0; i < NSLOT; i++) {
		free(slot[i].buf);
		slot[i].buf = malloc(hunkbytes);
		slot[i].hunk = -1;
		slot[i].age = 0;
	}
	ntrk = n;
	chd = c;
	pref = 0;                              // the first hunk, ahead of the BIOS
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mx);
	return 0;
}

// ------------------------------------------------------------ jobs (open, sectors): one at a time
// (PROTO 11: a queue, so a sector asked for while one goes out waits its turn
// instead of holding up the reader; 'X' empties it)
#define JQ 8
static struct { int cmd; uint32_t arg; } jq[JQ];
static int jq_r, jq_w;
static pthread_cond_t jcv = PTHREAD_COND_INITIALIZER;
static int32_t s_expect = -1;           // the next sector of the stream (the reader's)

static void *server(void *arg)
{
	(void)arg;
	for (;;) {
		pthread_mutex_lock(&mx);
		while (jq_r == jq_w) pthread_cond_wait(&jcv, &mx);
		int cmd = jq[jq_r].cmd;
		uint32_t a = jq[jq_r].arg;
		jq_r = (jq_r + 1) % JQ;
		pthread_cond_broadcast(&jcv);
		pthread_mutex_unlock(&mx);
		if (cmd == 'O') {
			int e = open_disc(a);
			if (e) { uint8_t c = (uint8_t)e; send_pkt('E', &c, 1); }
			else {
				uint8_t p[1 + CD_MAX_TRACKS * 9];
				p[0] = (uint8_t)ntrk;
				for (int i = 0; i < ntrk; i++) {
					p[1 + i * 9] = trk[i].type ? 1 : 0;
					put32(p + 2 + i * 9, (uint32_t)trk[i].start);
					put32(p + 6 + i * 9, (uint32_t)trk[i].end);
				}
				send_pkt('T', p, (uint16_t)(1 + ntrk * 9));
			}
		}
		else if (cmd == 'X') { uint8_t id = (uint8_t)a; send_pkt('x', &id, 1); }
		else serve_sector((int32_t)a);
	}
	return 0;
}

static void job(int cmd, uint32_t a)
{
	pthread_mutex_lock(&mx);
	if (cmd == 'X') {
		// (those waiting dropped; the one going out finishes, at once if its
		// hunk isn't in (zeros: the core throws it away), then 'x')
		jq_r = jq_w; cancels++; pthread_cond_broadcast(&cv);
	}
	while ((jq_w + 1) % JQ == jq_r) pthread_cond_wait(&jcv, &mx);
	jq[jq_w].cmd = cmd; jq[jq_w].arg = a;
	jq_w = (jq_w + 1) % JQ;
	pthread_cond_broadcast(&jcv);
	pthread_mutex_unlock(&mx);
}

// ------------------------------------------------------------ flow control (0.37)
// The mini UART (the Pi Zero's serial console) has an 8-byte receive FIFO,
// and at 2.8 Mbit/s Linux doesn't always empty it in time: bytes from the
// core were lost (0.30-0.36's "lost").  Its auto-RTS de-asserts RTS (GPIO 17,
// ALT5) when 4 bytes are waiting, and the FPGA, wired to GPIO 17, holds the
// next byte until it is back.  Linux's driver doesn't do this for the mini
// UART, so the registers are set here (root: NextPi's admin mode).
static volatile uint32_t *gpio, *aux;
static uint32_t fsel1_saved, cntl_saved;
// 0.41: what happened, for the core's readout: fc_why 1 on (mini UART), 2 on
// (PL011, CRTSCTS), 10 + errno/16.. no /dev/mem, 11 no mmap, 12 not a UART we
// know; uart_kind 1 mini UART (ttyS0), 2 PL011 (ttyAMA0), 0 other
static uint8_t fc_why, uart_kind, fc_err;
static int pl011;
static volatile uint32_t *uart0;
static void which_uart(void)
{
	char l[64]; ssize_t n = readlink("/proc/self/fd/0", l, sizeof(l) - 1);
	if (n <= 0) return;
	l[n] = 0;
	if (strstr(l, "ttyS")) uart_kind = 1;
	else if (strstr(l, "ttyAMA")) uart_kind = 2;
}
static int flow_on(void)
{
	which_uart();
	if (uart_kind == 2) {
		// 0.42, the PL011 (ttyAMA0, Mike's NextPi: 0.41 said u2 f11, /dev/mem
		// can't map the UART, its driver holds it): Linux's own flow control
		// (CRTSCTS, main), GPIO 17 its RTS and 16 its CTS (ALT3), through
		// /dev/gpiomem; GPIO 16 pulled down, so CTS always says "send" (the
		// FPGA doesn't drive it)
		int fd = open("/dev/gpiomem", O_RDWR | O_SYNC);
		if (fd < 0) { fc_why = 13; fc_err = (uint8_t)errno; return 0; }
		void *g = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		close(fd);
		if (g == MAP_FAILED) { fc_why = 14; fc_err = (uint8_t)errno; return 0; }
		gpio = g;
		fsel1_saved = gpio[1];
		gpio[37] = 1;                                  // GPPUD: pull down
		for (volatile int i = 0; i < 1000; i++) ;
		gpio[38] = 1u << 16;                           // GPPUDCLK0: GPIO 16
		for (volatile int i = 0; i < 1000; i++) ;
		gpio[37] = 0; gpio[38] = 0;
		gpio[1] = (fsel1_saved & ~(0x3Fu << 18)) | (7u << 18) | (7u << 21);
		pl011 = 1; fc_why = 2;
		return 1;
	}
	uint32_t base = 0x20000000;                   // (the Pi Zero's; read from the device tree if it's there)
	int fd = open("/proc/device-tree/soc/ranges", O_RDONLY);
	if (fd >= 0) {
		uint8_t r[8];
		if (read(fd, r, 8) == 8) {
			uint32_t b = (uint32_t)r[4] << 24 | r[5] << 16 | r[6] << 8 | r[7];
			if (b) base = b;
		}
		close(fd);
	}
	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { fc_why = 10; fc_err = (uint8_t)errno; return 0; }
	void *g = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, base + 0x200000);
	void *a = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, base + (uart_kind == 2 ? 0x201000 : 0x215000));
	close(fd);
	if (g == MAP_FAILED || a == MAP_FAILED) { fc_why = 11; fc_err = (uint8_t)errno; return 0; }
	if (uart_kind != 1) { fc_why = 12; return 0; }
	gpio = g; aux = a;
	fsel1_saved = gpio[1];
	cntl_saved = aux[0x60 / 4];
	// AUX_MU_CNTL: bit 2 receive auto flow control (RTS), bits 5:4 = 3:
	// de-assert RTS when the FIFO has 4 spaces left
	aux[0x60 / 4] = (cntl_saved & ~0x7Cu) | 0x04 | 0x30;
	// GPIO 17: ALT5 (RTS1)
	gpio[1] = (fsel1_saved & ~(7u << 21)) | (2u << 21);
	fc_why = 1;
	return 1;
}
static void flow_off(void)
{
	if (!gpio) return;
	gpio[1] = (gpio[1] & ~(0x3Fu << 18)) | (fsel1_saved & (0x3Fu << 18));
	if (aux) aux[0x60 / 4] = cntl_saved;
	if (uart0) uart0[0x30 / 4] &= ~(1u << 14);
}

// ------------------------------------------------------------ the console
static void restore(void)
{
	if (tio_ok) { tcdrain(1); tcsetattr(0, TCSANOW, &tio_saved); }
	flow_off();
}
static void on_sig(int s) { (void)s; restore(); _exit(0); }

static void *watchdog(void *arg)
{
	(void)arg;
	for (;;) {
		sleep(5);
		if (time(0) - last_rx > IDLE_EXIT) { restore(); _exit(0); }
	}
	return 0;
}

// (PROTO 13) the ping's answer: the protocol, flow control, then u16s: a
// hunk's decoding (average, 0.1 ms; longest, ms), the longest a sector
// waited (ms), the CPU busy (%), the UART's overruns (all), bytes in and out
// and the file's (KB/s), pieces asked for again (all), sectors and hunks a
// second; all since the last ping
static uint32_t oe_count(void)
{
	FILE *f = fopen(uart_kind == 1 ? "/proc/tty/driver/serial" : "/proc/tty/driver/ttyAMA", "r");
	if (!f) return 65535;
	char l[256]; uint32_t oe = 0;
	while (fgets(l, sizeof(l), f)) { char *q = strstr(l, "oe:"); if (q && strstr(l, "rx:")) { char *rx = strstr(l, "rx:"); if (atol(rx + 3) > 0) oe += (uint32_t)atol(q + 3); } }
	fclose(f);
	return oe;
}
static void ping_reply(uint8_t *v)
{
	static uint32_t t_last, c_tot, c_idle;
	uint32_t now = us_now(), ms = (now - t_last) / 1000;
	if (!ms) ms = 1;
	t_last = now;
	unsigned long long u, n, sy, id, io, irq, sirq;
	uint32_t cpu = 0;
	FILE *f = fopen("/proc/stat", "r");
	if (f && fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu", &u, &n, &sy, &id, &io, &irq, &sirq) == 7) {
		uint32_t tot = (uint32_t)(u + n + sy + id + io + irq + sirq), idle = (uint32_t)(id + io);
		if (tot != c_tot) cpu = 100 - (idle - c_idle) * 100 / (tot - c_tot);
		c_tot = tot; c_idle = idle;
	}
	if (f) fclose(f);
	uint32_t w[13];
	w[0] = d_dn ? d_dsum / d_dn / 100 : 0;
	w[1] = d_dmax / 1000;
	w[2] = d_wmax / 1000;
	w[3] = cpu;
	w[4] = oe_count();
	w[5] = d_rx * 1000 / ms / 1024;
	w[6] = d_tx * 1000 / ms / 1024;
	w[7] = d_file * 1000 / ms / 1024;
	w[8] = d_again;
	w[9] = d_secs * 1000 / ms;
	w[10] = d_dn * 1000 / ms;
	w[11] = (uint32_t)(c_bytes >> 20);                 // (PROTO 14) the cache: MB, its hits (%)
	w[12] = c_hit + c_miss ? c_hit * 100 / (c_hit + c_miss) : 0;
	c_hit = c_miss = 0;
	d_rx = d_tx = d_file = d_secs = d_dn = d_dsum = d_dmax = d_wmax = 0;
	v[0] = PROTO; v[1] = gpio != 0; v[2] = fc_why; v[3] = uart_kind; v[4] = fc_err;
	for (int i = 0; i < 13; i++) { uint32_t x = w[i] > 65535 ? 65535 : w[i]; v[5 + 2 * i] = x & 255; v[6 + 2 * i] = x >> 8; }
}


int main(void)
{
	// (anything on stderr would go down the serial line)
	int nul = open("/dev/null", O_WRONLY);
	if (nul >= 0) dup2(nul, 2);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_sig); signal(SIGHUP, on_sig); signal(SIGINT, on_sig);

	// 0.25: no kernel messages on this line while it carries packets (an
	// overrun report would land in the middle of a sector)
	{
		int k = open("/proc/sys/kernel/printk", O_WRONLY);
		if (k >= 0) { if (write(k, "1\n", 2) < 0) {} close(k); }
	}

	struct termios t;
	if (tcgetattr(0, &tio_saved) == 0) tio_ok = 1;
	t = tio_saved;
	cfmakeraw(&t);
	t.c_cflag |= CLOCAL | CREAD;
	t.c_cflag &= ~CRTSCTS;
	t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
	tcsetattr(0, TCSANOW, &t);

	// the speed: 3 Mbit/s if the Pi's UART clock allows it, else 2
	int code = 3;
	struct termios f = t;
	cfsetispeed(&f, B3000000); cfsetospeed(&f, B3000000);
	{
		// (0.37: then F if flow control is on, else N; it starts after the
		// hello, at the new speed)
		char hello[32];
		int n = snprintf(hello, sizeof(hello), "\r\nMCDPI%d %d%c\r\n", PROTO, code, flow_on() ? 'F' : 'N');
		tx_all((const uint8_t *)hello, (size_t)n);
		tcdrain(1);
		usleep(3000);
	}
	if (pl011) f.c_cflag |= CRTSCTS;              // (0.42)
	if (tcsetattr(0, TCSANOW, &f) != 0) {
		// (the core tries 2 Mbit/s when 3 doesn't answer)
		cfsetispeed(&f, B2000000); cfsetospeed(&f, B2000000);
		tcsetattr(0, TCSANOW, &f);
	}
	tcflush(0, TCIFLUSH);
	// (again, in case the driver rewrote the control register with the speed)
	if (aux) aux[0x60 / 4] = (aux[0x60 / 4] & ~0x7Cu) | 0x04 | 0x30;
	if (uart0) uart0[0x30 / 4] = (uart0[0x30 / 4] & ~(1u << 15)) | (1u << 14);

	for (int i = 0; i < NSLOT; i++) slot[i].hunk = -1;
	last_rx = time(0);
	pthread_t th;
	pthread_create(&th, 0, decoder, 0);
	pthread_create(&th, 0, server, 0);
	// 0.27: the sector server and this reader before the decoder, in real
	// time if Linux lets us (root), and never paged out: a sector late by a
	// few ms makes the CD audio skip (its buffer holds two)
	{
		struct sched_param sp;
		sp.sched_priority = 20;
		pthread_setschedparam(th, SCHED_FIFO, &sp);
		sp.sched_priority = 30;
		pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
		mlockall(MCL_CURRENT | MCL_FUTURE);
	}
	pthread_create(&th, 0, watchdog, 0);

	// packets from the core
	static uint8_t pk[4 + 1024 + 2];
	int st = 0, need = 0, have = 0;
	uint8_t buf[4096];
	for (;;) {
		ssize_t n = read(0, buf, sizeof(buf));
		if (n > 0) d_rx += (uint32_t)n;
		if (n == 0) break;
		if (n < 0) { if (errno == EINTR || errno == EAGAIN) continue; break; }
		last_rx = time(0);
		for (ssize_t i = 0; i < n; i++) {
			uint8_t b = buf[i];
			if (st == 0) { if (b == 0x5A) { st = 1; have = 0; } continue; }
			pk[have++] = b;
			if (have == 3) {
				need = 3 + (pk[1] | pk[2] << 8) + 2;
				if (need > (int)sizeof(pk)) { st = 0; continue; }
			}
			if (have < 3 || have < need) continue;
			st = 0;
			uint16_t sum = 0;
			for (int k = 0; k < need - 2; k++) sum += pk[k];
			if (sum != (pk[need - 2] | pk[need - 1] << 8)) {          // spoilt: the core asks again
				if (pk[0] == 'F') { pthread_mutex_lock(&mx); again_if_gap(); pthread_mutex_unlock(&mx); }
				continue;
			}
			int len = need - 5;
			uint8_t *p = pk + 3;
			switch (pk[0]) {
			case 'P': { uint8_t v[5 + 2 * 13]; ping_reply(v); send_pkt('p', v, sizeof(v)); break; }   // (0.37: and flow control; 0.41: why, which UART; PROTO 13: the figures)
			case 'O': if (len >= 4) job('O', get32(p)); break;
			case 'S':
				if (len >= 4) {
					int32_t l = (int32_t)get32(p);
					// (PROTO 11) one before it lost: sent too
					if (len >= 5 && p[4] && s_expect >= 0 && l > s_expect && l - s_expect <= 4)   // ([4] 1: it follows the last)
						for (int32_t k = s_expect; k < l; k++) job('S', (uint32_t)k);
					job('S', (uint32_t)l);
					s_expect = l + 1;
				}
				break;
			case 'X': s_expect = -1; job('X', len >= 1 ? p[0] : 0); break;
			case 'Q': restore(); return 0;
			case 'F':
				if (len >= 4) {
					uint32_t off = get32(p);
					pthread_mutex_lock(&mx);
					if (rd_on && off == rd_off + rd_got && (uint32_t)(len - 4) <= rd_len - rd_got) {
						memcpy(rd_buf + rd_got, p + 4, (size_t)(len - 4));
						d_file += (uint32_t)(len - 4);
						rd_got += (uint32_t)(len - 4);
						pthread_cond_broadcast(&cv);
					}
					else if (rd_on && off > rd_off + rd_got) again_if_gap();     // one went missing
					pthread_mutex_unlock(&mx);
				}
				break;
			default: break;
			}
		}
	}
	restore();
	return 0;
}
