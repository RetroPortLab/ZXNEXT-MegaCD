#ifndef OSD_H
#define OSD_H

#define OSD_LINES 16
#define OSD_COLS  32

// line styles: each text line has its own text and background colour
enum { ST_BODY, ST_TITLE, ST_SEL, ST_FOOT, ST_WARN, ST_DIM, ST_COUNT };

void osd_clear(void);
void osd_print(int line, const char *s, int invert);   // invert: the selection bar
void osd_style(int line, int style);
void osd_rule(int line);                               // thin line along the bottom of a text line
void osd_item(int line, const char *icon, const char *label, const char *value, int sel, int arrows);
void osd_scrollbar(int first_line, int lines, int top, int shown, int total);
void osd_update(void);
void osd_show(int on);
int  osd_visible(void);

#endif
