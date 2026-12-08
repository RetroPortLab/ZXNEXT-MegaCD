// NEXTMegaCD: the Mega CD's drive.
//
// On MiSTer the ARM side plays the CD drive (Main_MiSTer support/megacd/
// megacdd.cpp, by srg320 and others): it reads the disc image, answers the
// drive commands the Mega CD's sub CPU sends through the gate array's CDD
// port, and feeds sectors to the CD controller (CDC) and the CD audio.  This
// is the same work for the control CPU, ported to C and FatFs: CUE sheets
// with one BIN for the whole disc or one per track, data tracks of 2048 or
// 2352 bytes a sector, audio tracks as raw 16-bit stereo.  0.20: CHD discs
// too, decoded by the Next's Pi accelerator (pi.c): the Pi sends each sector
// whole and the FPGA hands it to the CD controller.
//
// The hardware side (next/host_soc.v): register 0x30 takes the CDC's words,
// 0x31/0x32 the drive's command and status.
//
// GPL-3.0
#include "lib.h"
#include "hw.h"
#include "fatfs/ff.h"
#include "mcd.h"
#include "pi.h"

#define CDC_WORD   REG(0x30)   // W: [15:0] word, [17:16] 1 data, 2 CD audio, 3 subcode
#define CDD_IN     REG(0x31)   // R: [31] command, [30] reset, [29] CD audio has room, [7:0] command 39:32
#define CDD_CMD    REG(0x32)   // R: command 31:0
#define CDD_STHI   REG(0x31)   // W: status 39:32, [8] DM
#define CDD_STLO   REG(0x32)   // W: status 31:0 (sends it)

#define KIND_DATA  (1u << 16)
#define KIND_CDDA  (2u << 16)

// CDD commands
enum { CMD_IDLE, CMD_STOP, CMD_TOC, CMD_PLAY, CMD_SEEK, CMD_OPEN_, CMD_PAUSE, CMD_RESUME, CMD_FW_SCAN,
       CMD_RW_SCAN, CMD_TRACK_MOVE, CMD_TRACK_PLAY, CMD_TRAY_CLOSE, CMD_TRAY_OPEN };
#define CD_SCAN_SPEED 30

typedef struct {
	int32_t start, end;     // sectors (LBA, without the 150 of lead-in)
	int32_t offset;         // the track's file position = lba x 2352 - offset
	uint8_t type;           // 1 data, 0 audio
	uint8_t file;           // which FILE line of the .cue (0 the first)
} track_t;

#define MAX_TRACKS 99       // (0.48: 99 again, the sector buffer shared; 0.47: 54, 0.44: 65, 0.26: 95, 0.30: 92, 0.32: 87, 0.34: 80, 0.37: 72, 0.40: 71, 0.41: 70, 0.42: 69, 0.43: 68, was 99: for the stack; no Mega CD disc has so many)
static track_t trk[MAX_TRACKS + 1];
static int ntrk;                 // toc.last
static int32_t toc_end;
static uint16_t sector_size;     // the data track's
static int loaded;
static uint8_t is_chd;           // 0.20: the disc is a .chd, read through the Pi
static char cue_path[PATH_LEN];
static char pathbuf[PATH_LEN];    // a track file's path, while it is opened (one at a time)
static FIL fdata;                // the data track (the first file)
static FIL faud;                 // the audio track being played
static int faud_file = -1;       // its FILE number, -1 none

// the drive (megacdd.cpp's cdd_t)
static uint32_t latency = 10;
static uint8_t status = CD_STAT_NO_DISC;
static uint8_t is_data = 1;
static int idx;                  // the track
static int32_t lba;
static int scan_off;
static int audio_off;
static uint8_t stat[10] = { 0xB, 0, 0, 0, 0, 0, 0, 0, 0, 0x4 };
static uint8_t comm[10];
static uint8_t has_command;
static uint8_t cdda_room;
static uint8_t late;               // 0.47: the tick's .chd sector wasn't in
// 0.48: a .chd's data sectors asked for ahead into the core's ring (d_ask the
// next to ask for, d_in those in it the drive hasn't reached), and let out
// one a tick: 3 flush and data mode, 6 a sector out, 1 flush (audio mode)
static uint8_t d_on, d_in;
// 0.50: the menu's readout: data ticks that waited, the CD audio ring run
// dry, its lowest (sectors, once it had filled); 0.51: the most of the time
// the word RAMs waited for the SRAM, and the PCM's share of it (%, ~20 ms)
static uint32_t m_late, m_dry;
static uint8_t m_rmin = 99, m_full, m_isdry, m_wmax, m_pmax;
static int32_t d_ask;
static void d_off(void) { CDDA_FLUSH = 1; d_on = 0; m_full = 0; pi_drop(); }
static void d_start(void) { d_off(); CDDA_FLUSH = 3; d_on = 1; d_in = 0; d_ask = lba; }

#define secbuf scratch      // (0.48: lib.c's, 2352 bytes: each use is over before main's next)

static int abs_(int v) { return v < 0 ? -v : v; }
static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static void lba_msf(int32_t l, uint8_t *m, uint8_t *s, uint8_t *f) { *m = (l / 75) / 60; *s = (l / 75) % 60; *f = l % 75; }

int mcd_loaded(void) { return loaded; }
int mcd_tracks(void) { return ntrk; }

// ------------------------------------------------------------ files
// the n-th FILE of the .cue as a path next to it (in secbuf's end: the
// parse is over by then)
static int cue_file_path(int n, char *out)
{
	FIL f; UINT got; int k = -1;
	char *buf = (char *)secbuf, line[160];
	if (f_open(&f, cue_path, FA_READ) != FR_OK) return 0;
	UINT len = 0, pos = 0; int done = 0;
	while (!done) {
		// a line
		int ln = 0;
		for (;;) {
			if (pos >= len) { if (f_read(&f, buf, 512, &got) != FR_OK || !got) { done = 1; break; } len = got; pos = 0; }
			char c = buf[pos++];
			if (c == '\n') break;
			if (c != '\r' && ln < (int)sizeof(line) - 1) line[ln++] = c;
		}
		line[ln] = 0;
		char *l = line; while (*l == ' ' || *l == '\t') l++;
		if (memcmp(l, "FILE", 4)) continue;
		if (++k != n) continue;
		l += 4; while (*l == ' ') l++;
		char *e;
		if (*l == '"') { l++; e = strchr(l, '"'); } else e = strchr(l, ' ');
		if (e) *e = 0;
		strlcpy_(out, cue_path, PATH_LEN);
		char *s = strrchr(out, '/');
		if (s) s[1] = 0; else out[0] = 0;
		strlcat_(out, l, PATH_LEN);
		f_close(&f);
		return 1;
	}
	f_close(&f);
	return 0;
}

static int open_audio(int file)
{
	char *p = pathbuf;
	if (faud_file == file) return 1;
	if (faud_file >= 0) f_close(&faud);
	faud_file = -1;
	if (!cue_file_path(file, p) || f_open(&faud, p, FA_READ) != FR_OK) return 0;
	faud_file = file;
	return 1;
}

// ------------------------------------------------------------ the .cue
static int pnum(char **p)
{
	int v = 0; char *s = *p;
	while (*s == ' ') s++;
	while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0';
	*p = s;
	return v;
}
static int pmsf(char *s)          // "mm:ss:ff" -> sectors, -1 if not one
{
	int m = pnum(&s); if (*s++ != ':') return -1;
	int c = pnum(&s); if (*s++ != ':') return -1;
	int f = pnum(&s);
	return f + c * 75 + m * 60 * 75;
}

static int load_cue(const char **why)
{
	FIL f; UINT got;
	char *buf = (char *)secbuf, line[160];
	char *fname = pathbuf;
	if (f_open(&f, cue_path, FA_READ) != FR_OK) { *why = "Can't open the .cue"; return 0; }
	int pregap = 0, file_n = -1, opened = 0;
	int32_t fsize = 0;
	UINT len = 0, pos = 0; int eof = 0;
	ntrk = 0; toc_end = 0; sector_size = 0;
	memset(trk, 0, sizeof(trk));
	while (!eof) {
		int ln = 0;
		for (;;) {
			if (pos >= len) { if (f_read(&f, buf, 512, &got) != FR_OK || !got) { eof = 1; break; } len = got; pos = 0; }
			char c = buf[pos++];
			if (c == '\n') break;
			if (c != '\r' && ln < (int)sizeof(line) - 1) line[ln++] = c;
		}
		line[ln] = 0;
		char *l = line; while (*l == ' ' || *l == '\t') l++;
		if (!*l) continue;

		if (!memcmp(l, "FILE", 4)) {
			l += 4; while (*l == ' ') l++;
			char *e, *n = l;
			if (*n == '"') { n++; e = strchr(n, '"'); } else e = strchr(n, ' ');
			char *rest = e ? e + 1 : n + strlen(n);
			if (e) *e = 0;
			strlcpy_(fname, cue_path, PATH_LEN);
			char *s = strrchr(fname, '/');
			if (s) s[1] = 0; else fname[0] = 0;
			strlcat_(fname, n, PATH_LEN);
			FILINFO fi;
			if (f_stat(fname, &fi) != FR_OK) { f_close(&f); *why = "A .bin of the .cue is missing"; return 0; }
			if (!strchr(rest, 'B') && !strchr(rest, 'M') && !strchr(rest, 'W')) { f_close(&f); *why = "Unsupported file in the .cue"; return 0; }
			fsize = (int32_t)fi.fsize;
			file_n++;
			opened = 1;
			pregap = 0;
			trk[ntrk].offset = 0;
			trk[ntrk].file = file_n;
		}
		else if (!memcmp(l, "TRACK", 5)) {
			char *p = l + 5;
			int n = pnum(&p);
			if (n != ntrk + 1) break;                   // missing tracks
			if (!ntrk) {
				if (strchr(p, '/')) {
					if (!memcmp(strchr(p, '/') + 1, "2048", 4)) sector_size = 2048;
					else if (!memcmp(strchr(p, '/') + 1, "2352", 4)) sector_size = 2352;
				}
				if (sector_size && strchr(p, 'M')) trk[0].type = 1;   // MODE1/...
			}
			else if (!opened) trk[ntrk - 1].end = 0;
		}
		else if (!memcmp(l, "PREGAP", 6)) {
			int v = pmsf(l + 6);
			if (v > 0) pregap += v;
		}
		else if (!memcmp(l, "INDEX", 5)) {
			char *p = l + 5;
			int n = pnum(&p);
			int v = pmsf(p);
			if (v < 0) continue;
			if (n == 0) {
				if (ntrk && !trk[ntrk - 1].end) trk[ntrk - 1].end = v + pregap;
			}
			else if (n == 1) {
				trk[ntrk].offset += pregap * 2352;
				if (!opened) {
					// another track of the same file
					trk[ntrk].file = file_n;
					trk[ntrk].start = v + pregap;
					if (ntrk && !trk[ntrk - 1].end) trk[ntrk - 1].end = trk[ntrk].start;
				}
				else {
					trk[ntrk].start = toc_end + pregap;
					trk[ntrk].offset += toc_end * 2352;
					int ss = trk[ntrk].type ? sector_size : 2352;
					trk[ntrk].end = trk[ntrk].start + (fsize + ss - 1) / ss;
					trk[ntrk].start += v;
					toc_end = trk[ntrk].end;
				}
				ntrk++;
				opened = 0;
				if (ntrk == MAX_TRACKS) break;
			}
		}
	}
	f_close(&f);
	if (ntrk && !trk[ntrk - 1].end) {
		toc_end += pregap;
		trk[ntrk - 1].end = toc_end;
	}
	if (!ntrk) { *why = "No tracks in the .cue"; return 0; }
	return 1;
}

int mcd_load(const char *cue, const char **why)
{
	m_late = m_dry = 0; m_rmin = 99; m_wmax = m_pmax = 0;
	char *p = pathbuf;
	UINT n;
	mcd_unload();
	strlcpy_(cue_path, cue, sizeof(cue_path));
	const char *ext = strrchr(cue, '.');
	if (ext && !strcasecmp(ext, ".chd")) {
		// the table of contents from the Pi: per track type, start, end
		if (f_open(&fdata, cue, FA_READ) != FR_OK) { *why = "Can't open the .chd"; return 0; }
		if (!pi_open(&fdata, secbuf, why)) { f_close(&fdata); return 0; }
		ntrk = pi_getb();
		if (ntrk > MAX_TRACKS) ntrk = MAX_TRACKS;
		for (int i = 0; i < ntrk; i++) { trk[i].type = pi_getb(); trk[i].start = pi_get32(); trk[i].end = pi_get32(); }
		if (!ntrk) { f_close(&fdata); *why = "No tracks in the .chd"; return 0; }
		toc_end = trk[ntrk - 1].end;
		sector_size = 2352;
		is_chd = 1;
	}
	else {
	if (!load_cue(why)) return 0;
	if (!cue_file_path(0, p) || f_open(&fdata, p, FA_READ) != FR_OK) { *why = "Can't open the .bin"; return 0; }
	}
	if (!sector_size) {
		f_read(&fdata, secbuf, 16, &n);
		sector_size = (n == 16 && !memcmp(secbuf, "SEGADISCSYSTEM", 14)) ? 2048 : 2352;
	}
	trk[ntrk].start = toc_end;
	trk[ntrk].end = toc_end;
	loaded = 1;
	status = CD_STAT_STOP;
	latency = 10;
	printf_("mcd: %s, %d tracks, %u-byte sectors, %d sectors\n", cue, ntrk, sector_size, (int)toc_end);
	return 1;
}

void mcd_unload(void)
{
	if (loaded) f_close(&fdata);
	if (faud_file >= 0) f_close(&faud);
	faud_file = -1;
	loaded = 0;
	is_chd = 0;
	pi_drop();
	ntrk = 0;
	toc_end = 0;
	memset(trk, 0, sizeof(trk));
	status = CD_STAT_OPEN;
}

// ------------------------------------------------------------ the drive
static void seek_lba(int32_t l, int play)
{
	int i = 0;
	latency = play ? 11 : 0;
	latency += (abs_(l - lba) * 120) / 270000;
	lba = l;
	while (trk[i].end <= l && i < ntrk) i++;
	idx = i;
	if (l < trk[i].start) l = trk[i].start;
	if (is_chd) pi_drop();
	else if (i < ntrk) {
		if (trk[i].type) f_lseek(&fdata, (FSIZE_t)l * sector_size);
		else if (open_audio(trk[i].file)) f_lseek(&faud, (FSIZE_t)l * 2352 - trk[i].offset);
	}
	if (play) audio_off = 0;
}

void mcd_reset(void)
{
	latency = 10;
	idx = 0;
	lba = 0;
	scan_off = 0;
	is_data = 1;
	// (0.13: STOP, as MiSTer's cdd_t::Reset, disc or not: the BIOS checks for
	// an all-zero STOP status after its reset, and 0.12's NO_DISC here made it
	// give up on the drive.  update() turns it into NO_DISC 10 ticks later.)
	status = CD_STAT_STOP;
	audio_off = 0;
	d_off();
	memset(stat, 0, sizeof(stat));
	stat[9] = 0xF;
}

static void stat_pos(int32_t l, uint8_t type)
{
	uint8_t m, s, f;
	lba_msf(l, &m, &s, &f);
	stat[2] = bcd(m) >> 4; stat[3] = bcd(m) & 0xF;
	stat[4] = bcd(s) >> 4; stat[5] = bcd(s) & 0xF;
	stat[6] = bcd(f) >> 4; stat[7] = bcd(f) & 0xF;
	stat[8] = type;
}

static void command_exec(void)
{
	uint8_t c = comm[0];
	// drop buffered CD audio when the play position jumps or stops: STOP, PLAY, SEEK, PAUSE,
	// FW/RW_SCAN, TRACK_MOVE, TRACK_PLAY, TRAY_OPEN
	if (c < 16 && (0x2F5A >> c) & 1) d_off();
	switch (c) {
	case CMD_IDLE:
		if (latency <= 3) {
			stat[0] = status;
			if (stat[1] == 0x0F) { stat[1] = 0; stat_pos(lba + 150, trk[idx].type ? 4 : 0); }
			else if (stat[1] == 0x00) stat_pos(lba + 150, trk[idx].type ? 4 : 0);
			else if (stat[1] == 0x01) stat_pos(abs_(lba - trk[idx].start), trk[idx].type ? 4 : 0);
			else if (stat[1] == 0x02) {
				stat[2] = idx < ntrk ? bcd(idx + 1) >> 4 : 0xA;
				stat[3] = idx < ntrk ? bcd(idx + 1) & 0xF : 0xA;
			}
		}
		break;

	case CMD_STOP:
		status = CD_STAT_STOP;
		is_data = 1;
		memset(stat, 0, 9);
		stat[0] = status;
		break;

	case CMD_TOC:
		if (status == CD_STAT_STOP) status = CD_STAT_TOC;
		stat[0] = status;
		switch (comm[3]) {
		case 0: stat[1] = 0; stat_pos(lba + 150, trk[idx].type << 2); break;
		case 1: stat[1] = 1; stat_pos(abs_(lba - trk[idx].start), trk[idx].type << 2); break;
		case 2:
			stat[1] = 2;
			stat[2] = idx < ntrk ? bcd(idx + 1) >> 4 : 0xA;
			stat[3] = idx < ntrk ? bcd(idx + 1) & 0xF : 0xA;
			stat[4] = stat[5] = stat[6] = stat[7] = stat[8] = 0;
			break;
		case 3: stat[1] = 3; stat_pos(toc_end + 150, 0); break;
		case 4:
			stat[1] = 4; stat[2] = 0; stat[3] = 1;
			stat[4] = bcd(ntrk) >> 4; stat[5] = bcd(ntrk) & 0xF;
			stat[6] = stat[7] = stat[8] = 0;
			break;
		case 5: {
			int t = comm[4] * 10 + comm[5];
			if (t < 1) t = 1;
			if (t > MAX_TRACKS) t = MAX_TRACKS;
			stat[1] = 5;
			stat_pos(trk[t - 1].start + 150, 0);
			stat[6] |= trk[t - 1].type << 3;
			stat[8] = bcd(t) & 0xF;
			break;
		}
		case 6:
			stat[1] = 6;
			memset(stat + 2, 0, 7);
			break;
		default: break;
		}
		break;

	case CMD_PLAY:
	case CMD_SEEK: {
		int32_t l = (comm[6] * 10 + comm[7]) + (comm[4] * 10 + comm[5]) * 75 + (comm[2] * 10 + comm[3]) * 60 * 75 - 150;
		int play = comm[0] == CMD_PLAY;
		seek_lba(l, play);
		is_data = 1;
		status = play ? CD_STAT_PLAY : CD_STAT_SEEK;
		memset(stat, 0, 9);
		stat[0] = play ? CD_STAT_SEEK : status;
		stat[1] = 0xF;
		break;
	}

	case CMD_PAUSE:
		is_data = 1;
		status = CD_STAT_PAUSE;
		stat[0] = status;
		break;

	case CMD_RESUME:
		status = CD_STAT_PLAY;
		stat[0] = status;
		audio_off = 0;
		break;

	case CMD_FW_SCAN:
	case CMD_RW_SCAN:
		scan_off = comm[0] == CMD_FW_SCAN ? CD_SCAN_SPEED : -CD_SCAN_SPEED;
		status = 3;          // CD_STAT_SCAN
		stat[0] = status;
		break;

	case CMD_TRACK_MOVE:
		is_data = 1;
		status = CD_STAT_PAUSE;
		stat[0] = status;
		break;

	case CMD_TRACK_PLAY: {
		int t = comm[2] * 10 + comm[3];
		if (t > 0) t--;
		if (t > MAX_TRACKS) t = MAX_TRACKS;
		seek_lba(trk[t].start, 1);
		is_data = 1;
		status = CD_STAT_PLAY;
		memset(stat, 0, 9);
		stat[0] = CD_STAT_SEEK;
		stat[1] = 0xF;
		break;
	}

	case CMD_TRAY_CLOSE:
		is_data = 1;
		status = loaded ? CD_STAT_TOC : CD_STAT_NO_DISC;
		stat[0] = CD_STAT_STOP;
		break;

	case CMD_TRAY_OPEN:
		is_data = 1;
		status = CD_STAT_OPEN;
		stat[0] = CD_STAT_OPEN;
		break;

	default:
		stat[0] = status;
		break;
	}
}

static void send_status(void)
{
	uint8_t s = 0;
	for (int i = 0; i < 9; i++) s += stat[i];
	uint8_t n9 = ~s & 0xF;
	uint32_t lo = 0;
	for (int i = 7; i >= 0; i--) lo = (lo << 4) | (stat[i] & 0xF);
	CDD_STHI = (uint32_t)(stat[8] & 0xF) | ((uint32_t)n9 << 4) | (is_data ? 0x100u : 0);
	CDD_STLO = lo;
}

// the words of a buffer to the CDC (the first byte of each pair low, as the
// ARM side's 16-bit transfers do)
static void send_words(const uint8_t *b, int bytes, uint32_t kind)
{
	const uint16_t *w = (const uint16_t *)b;
	for (int i = 0; i < bytes / 2; i++) CDC_WORD = kind | w[i];
}

static void send_zero(int bytes, uint32_t kind)
{
	for (int i = 0; i < bytes / 2; i++) CDC_WORD = kind;
}

static void sector_data(void)
{
	UINT n;
	uint8_t m, s, f;
	// sync (12 bytes), header (minute, second, frame, mode 1), 2048 bytes, the rest
	static const uint8_t sync[12] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
	lba_msf(lba + 150, &m, &s, &f);
	uint8_t hdr[4] = { bcd(m), bcd(s), bcd(f), 0x01 };
	if (lba >= 0) {
		f_lseek(&fdata, (FSIZE_t)lba * sector_size + (sector_size == 2048 ? 0 : 16));
		if (f_read(&fdata, secbuf, 2048, &n) != FR_OK || n != 2048) memset(secbuf, 0, 2048);
	}
	else memset(secbuf, 0, 2048);
	send_words(sync, 12, KIND_DATA);
	send_words(hdr, 4, KIND_DATA);
	send_words(secbuf, 2048, KIND_DATA);
	send_zero(2352 - 2048 - 16, KIND_DATA);
}

// CD audio: two sectors the first time after a play (to fill the buffer
// ahead), then one; silence before the track's start (its pregap)
static void sector_audio(void)
{
	UINT n;
	int len = 2352 + 2352 - audio_off;
	audio_off = 2352;
	while (len > 0) {
		if (is_data || faud_file < 0 || f_read(&faud, secbuf, 2352, &n) != FR_OK || n != 2352) memset(secbuf, 0, 2352);
		send_words(secbuf, 2352, KIND_CDDA);
		len -= 2352;
	}
}

// 0.20, CHD: lba's sector from the Pi (1 = it has gone to the CD controller;
// it was asked for a tick ago, see chd_ahead), or silence for an audio
// track's pregap
static int chd_play(void)
{
	int audio = !trk[idx].type;
	if (audio && lba < trk[idx].start) {
		if (!cdda_room) return 0;
		send_zero(2352, KIND_CDDA);
		return 1;
	}
	if (audio) {
		if (d_on) d_off();
		is_data = 0;
		return pi_sector(lba, cdda_room);
	}
	if (!d_on) d_start();
	if (!d_in) { m_late++; return 0; }
	CDDA_FLUSH = 6; d_in--;
	return 1;
}

// (0.48) the data sectors ahead: the next asked for as each comes in
static void d_fill(void)
{
	for (int k = 0; k < 2; k++) {
		if (!pi_sector(d_ask, cdda_room && d_in < 40 && d_ask < trk[idx].end)) return;
		d_in++; d_ask++;
	}
}

// ask for the next sector now, so it is there by the next tick (audio only
// when its buffer has room for it: it goes in as it comes)
static void chd_ahead(void)
{
	if (status != CD_STAT_PLAY || idx >= ntrk || d_on) return;
	int audio = !trk[idx].type;
	if (audio && (lba < trk[idx].start || !cdda_room)) return;
	pi_sector(lba, 1);
}

static void update(void)
{
	if (is_chd && status != CD_STAT_PLAY) d_off();
	if (status == CD_STAT_STOP || status == 0x0E || status == CD_STAT_OPEN) {
		if (latency > 0) { latency--; return; }
		if (!loaded) status = CD_STAT_NO_DISC;
	}
	else if (status == CD_STAT_SEEK) {
		if (latency > 0) { latency--; return; }
		status = CD_STAT_PAUSE;
	}
	else if (status == CD_STAT_PLAY) {
		// (0.48: a .chd's data asked for ahead from the seek's start)
		if (is_chd && !d_on && idx < ntrk && trk[idx].type) d_start();
		if (latency > 0) { latency--; return; }
		if (idx >= ntrk) { status = CD_STAT_END; return; }
		if (is_chd) { if (!chd_play()) { late = 1; return; } }
		else if (!trk[idx].type && !cdda_room) return;    // the CD audio buffer is full: next time
		else if (trk[idx].type) sector_data();
		else {
			if (lba >= trk[idx].start) is_data = 0;
			sector_audio();
		}
		lba++;
		if (lba >= trk[idx].end) {
			idx++;
			is_data = 1;
			if (!is_chd && idx < ntrk && !trk[idx].type && open_audio(trk[idx].file))
				f_lseek(&faud, (FSIZE_t)trk[idx].start * 2352 - trk[idx].offset);
		}
		if (is_chd) chd_ahead();
	}
	else if (status == 3) {           // scan
		lba += scan_off;
		if (lba >= trk[idx].end) {
			idx++;
			if (idx < ntrk) lba = trk[idx].start;
			else { lba = toc_end; status = CD_STAT_END; is_data = 1; return; }
		}
		else if (lba < trk[idx].start) {
			if (idx > 0) { idx--; lba = trk[idx].end; }
			else lba = 0;
		}
		is_data = trk[idx].type;
		if (is_chd) ;
		else if (trk[idx].type) f_lseek(&fdata, (FSIZE_t)lba * sector_size);
		else if (open_audio(trk[idx].file)) f_lseek(&faud, (FSIZE_t)lba * 2352 - trk[idx].offset);
	}
}

void mcd_stats(char *b, int n)
{
	*b = 0;
	if (is_chd) { pi_stats(b, n); int l = strlen(b); snprintf_(b + l, n - l, " T%u U%u R%u ", (unsigned)m_late, (unsigned)m_dry, (unsigned)m_rmin); }
	int l = strlen(b);
	snprintf_(b + l, n - l, "W%u P%u", (unsigned)(m_wmax * 25u >> 5), (unsigned)(m_pmax * 25u >> 5));
}

// (0.50) the readout's ring and SRAM figures, each poll
static void stats_poll(void)
{
	uint32_t r = RING_STAT;
	uint8_t w = r >> 25, p = (r >> 18) & 0x7F;
	if (w > m_wmax) m_wmax = w;
	if (p > m_pmax) m_pmax = p;
	if (!is_chd || d_on || is_data || status != CD_STAT_PLAY || latency) return;
	uint32_t secs = (r & 0x1FFFF) / 1176;
	if (secs >= 20) m_full = 1;
	if (!m_full) return;
	if (secs < m_rmin) m_rmin = secs;
	if (!(r & 0x1FFFF)) { if (!m_isdry) m_dry++; m_isdry = 1; }
	else m_isdry = 0;
}


// Main_MiSTer's mcd_poll: the command at once, its status (and a sector) on
// the next tick; ticks every 13 or 14 ms (75 a second), every 10 ms while
// CD audio plays so its buffer stays full
void mcd_poll(void)
{
	static uint32_t next, due;
	static uint8_t adj;
	uint32_t in = CDD_IN;
	cdda_room = (in >> 29) & 1;
	if (is_chd) { pi_service(); if (d_on) d_fill(); }
	stats_poll();
	if (in & (3u << 30)) {
		uint32_t lo = CDD_CMD;
		if (in & (1u << 30)) {
			printf_("mcd: reset\n");
			mcd_reset();
			lo = 0xFF; in &= ~0xFFu;
		}
		for (int i = 0; i < 8; i++) comm[i] = (lo >> (4 * i)) & 0xF;
		comm[8] = in & 0xF; comm[9] = (in >> 4) & 0xF;
		command_exec();
		has_command = 1;
	}
	uint32_t now = millis();
	// 0.27, CD audio from a .chd: the tick at once when the sector asked for
	// is in (it went into the audio buffer as it came) or when the buffer
	// has room and none is asked for: a sector takes 8 ms on the line, so
	// with 10 ms ticks one late by 2 ms cost a whole tick, and the audio
	// came at 50 sectors a second, not 75: it skipped
	// (0.47: a data sector that was late, too: video streamed from the disc
	// fell behind for good, as each late sector cost a whole tick)
	int chd_play = is_chd && status == CD_STAT_PLAY && latency == 0;
	if (chd_play) {
		int st = pi_state();
		if (d_on) { if (late && d_in) next = now; }
		else if (st == 1 && (late || !is_data)) next = now;
		else if (!is_data && st == 2 && cdda_room) next = now;
	}
	if ((int32_t)(now - next) < 0) return;
	if (has_command) { send_status(); has_command = 0; }
	late = 0;
	update();
	if (!is_data && status == CD_STAT_PLAY && latency == 0) { next = due = now + 10; adj = 0; return; }
	uint32_t step = 13 + (!adj ? 1 : 0);
	if (++adj >= 3) adj = 0;
	if (chd_play && is_data && status == CD_STAT_PLAY) {
		// (0.47) a .chd's data: 75 sectors a second on average, from when
		// they were due, not from when a late one came (catching up at most
		// 1 a 6 ms; one 200 ms behind or more: the schedule from now)
		if (late) { next = now + step; return; }     // (it comes: the tick at once, above)
		due += step;
		if ((int32_t)(now - due) > 200) due = now + step;
		next = (int32_t)(due - now) < 6 ? now + 6 : due;
	}
	else next = due = now + step;
}

int mcd_is_chd(void) { return is_chd; }
