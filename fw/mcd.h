// NEXTMegaCD: the Mega CD's drive, played by the control CPU (mcd.c)
#ifndef MCD_H
#define MCD_H

#include <stdint.h>

// CDD status (Main_MiSTer support/megacd/megacd.h)
#define CD_STAT_STOP        0x00
#define CD_STAT_PLAY        0x01
#define CD_STAT_SEEK        0x02
#define CD_STAT_SCAN        0x03
#define CD_STAT_PAUSE       0x04
#define CD_STAT_OPEN        0x05
#define CD_STAT_TOC         0x09
#define CD_STAT_NO_DISC     0x0B
#define CD_STAT_END         0x0C

int  mcd_load(const char *cue, const char **why);   // 1 = the disc is in
void mcd_unload(void);                              // no disc (tray open)
void mcd_reset(void);                               // the console restarts
void mcd_poll(void);                                // often: commands, status, sectors
int  mcd_loaded(void);
int  mcd_is_chd(void);     // 0.30
void mcd_stats(char *b, int n);   // 0.50: the menu's readout for a .chd
int  mcd_tracks(void);

#endif
