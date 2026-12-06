// AmigaNext on-screen display, drawn into osd.v
// 16 lines x 32 characters (256 x 128 pixels).  Protocol as Main_MiSTer:
// 0x20|line followed by 256 column bytes writes a line; 0x41/0x40 shows/hides.
// AmigaNext adds 0x60: 16 text colours, 16 background colours, 16 flags
// (bit 0 = solid background), one per line, colours as RRRGGGBB.
#include "lib.h"
#include "spi.h"
#include "osd.h"
#include "font.h"
#define ICONS_TABLE
#include "icons.h"

#define OSD_CMD_WRITE   0x20
#define OSD_CMD_ENABLE  0x41
#define OSD_CMD_DISABLE 0x40
#define OSD_CMD_COLOURS 0x60

// Workbench 1.3 colours: blue, white, black, orange
static const uint8_t style_fg[ST_COUNT]    = { 0xFF, 0xFF, 0x00, 0xDB, 0xFF, 0x92 };
static const uint8_t style_bg[ST_COUNT]    = { 0x01, 0x0A, 0xF0, 0x05, 0xC0, 0x01 };
static const uint8_t style_solid[ST_COUNT] = { 1,    1,    1,    1,    1,    1    };

// the text, not the pixels (512 bytes instead of 4 KB): each line is drawn
// from it when it is sent.  Plus a thin rule under some lines, and the one
// scroll bar in the last column.
static char    txt[OSD_LINES][OSD_COLS];  // 0 = blank
static uint16_t rules, sb_lines;          // per line: rule / scroll bar on it
static int     sb_first, sb_pos, sb_len;
static uint8_t line_style[OSD_LINES];
static uint32_t dirty;
static int styles_dirty = 1;
static int visible;

void osd_clear(void)
{
	memset(txt, 0, sizeof(txt));
	rules = sb_lines = 0;
	for (int i = 0; i < OSD_LINES; i++) osd_style(i, ST_BODY);
	dirty = 0xFFFF;
}

void osd_style(int line, int style)
{
	if (line < 0 || line >= OSD_LINES || line_style[line] == style) return;
	line_style[line] = style;
	styles_dirty = 1;
}

static const unsigned char *glyph(unsigned char c)
{
	c &= 0x7F;
	return c < 32 ? iconfont[c] : charfont[c - 32];
}

// text from a column on, no clearing
static void put(int line, int col, const char *s)
{
	for (; *s && col < OSD_COLS; s++, col++) txt[line][col] = *s;
	dirty |= 1u << line;
}

// a line cleared: text, rule and scroll bar
static void blank(int line)
{
	memset(txt[line], 0, OSD_COLS);
	rules &= ~(1u << line); sb_lines &= ~(1u << line);
	dirty |= 1u << line;
}

void osd_print(int line, const char *s, int invert)
{
	if (line < 0 || line >= OSD_LINES) return;
	blank(line);
	put(line, 0, s);
	if (invert) osd_style(line, ST_SEL);
	else if (line_style[line] == ST_SEL) osd_style(line, ST_BODY);
}

void osd_rule(int line)
{
	if (line < 0 || line >= OSD_LINES) return;
	rules |= 1u << line;
	dirty |= 1u << line;
}

// " I label            value " with the value right-aligned; a selected
// value that can be changed gets arrows either side
void osd_item(int line, const char *icon, const char *label, const char *value, int sel, int arrows)
{
	if (line < 0 || line >= OSD_LINES) return;
	blank(line);
	if (icon) put(line, 1, icon);
	int lc = label ? strlen(label) : 0;
	if (label) put(line, 3, label);
	osd_style(line, sel ? ST_SEL : ST_BODY);
	if (!value) return;
	int first = 3 + lc + (lc ? 1 : 0);          // first column the value may use
	int last = 30;                              // column 31 is the right arrow
	int vl = strlen(value), room = last - first + 1 - (arrows ? 1 : 0);
	if (vl > room) vl = room > 0 ? room : 0;
	int col = last - vl + 1;
	char buf[OSD_COLS + 1];
	memcpy(buf, value, vl); buf[vl] = 0;
	put(line, col, buf);
	if (sel && arrows) { put(line, col - 1, IC_LARROW); put(line, 31, IC_RARROW); }
}

// a scroll bar in the last column
void osd_scrollbar(int first_line, int lines, int top, int shown, int total)
{
	if (total <= shown) return;
	int px = lines * 8;
	int len = px * shown / total; if (len < 4) len = 4;
	int pos = (px - len) * top / (total - shown);
	sb_first = first_line; sb_pos = pos; sb_len = len;
	for (int l = 0; l < lines; l++) {
		txt[first_line + l][31] = 0;
		sb_lines |= 1u << (first_line + l);
		dirty |= 1u << (first_line + l);
	}
}

void osd_update(void)
{
	if (styles_dirty) {
		EnableOsd();
		spi8(OSD_CMD_COLOURS);
		for (int i = 0; i < OSD_LINES; i++) spi8(style_fg[line_style[i]]);
		for (int i = 0; i < OSD_LINES; i++) spi8(style_bg[line_style[i]]);
		for (int i = 0; i < OSD_LINES; i++) spi8(style_solid[line_style[i]]);
		DisableOsd();
		styles_dirty = 0;
	}
	for (int l = 0; l < OSD_LINES; l++) {
		if (!(dirty & (1u << l))) continue;
		EnableOsd();
		spi8(OSD_CMD_WRITE | l);
		for (int col = 0; col < OSD_COLS; col++) {
			uint8_t px[8];
			char ch = txt[l][col];
			if (ch) { const unsigned char *g = glyph((uint8_t)ch); for (int c = 0; c < 8; c++) px[c] = g[c]; }
			else memset(px, 0, 8);
			if (col == 31 && (sb_lines & (1u << l))) {
				memset(px, 0, 8);
				for (int r = 0; r < 8; r++) {
					int y = (l - sb_first) * 8 + r;
					if (y >= sb_pos && y < sb_pos + sb_len) { px[2] |= 1 << r; px[3] |= 1 << r; px[4] |= 1 << r; px[5] |= 1 << r; }
					else if (!(y & 1)) px[4] |= 1 << r;
				}
			}
			if (rules & (1u << l)) for (int c = 0; c < 8; c++) { int x = col * 8 + c; if (x >= 4 && x < 252) px[c] |= 0x80; }
			for (int c = 0; c < 8; c++) spi8(px[c]);
		}
		DisableOsd();
	}
	dirty = 0;
}

void osd_show(int on)
{
	visible = on;
	spi_osd_cmd(on ? OSD_CMD_ENABLE : OSD_CMD_DISABLE);
}

int osd_visible(void) { return visible; }
