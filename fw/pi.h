// NEXTMegaCD 0.20: CHD discs, decoded by the Next's Pi accelerator (pi.c)
#ifndef PI_H
#define PI_H

#include <stdint.h>
#include "fatfs/ff.h"

// the link up (the Pi program started, uploaded first if need be), the .chd
// (open in *f) opened there; then the table of contents follows: pi_getb()
// per byte.  0 and *why if it failed.
int  pi_open(FIL *f, uint8_t *buf512, const char **why);
int  pi_getb(void);
uint32_t pi_get32(void);
// often, while a CHD is in: the Pi's reads of the file, a ping now and then
void pi_service(void);
// lba's sector: 1 = it has gone to the CD controller; 0 = not yet (asked for
// now if ask and nothing is on its way)
void pi_stats(char *b, int n);   // 0.30: the menu's readout
// 0.52: a stream of sectors from 'from' on (those before limit; two asked
// for ahead while ask); pi_have: lba's has come (gone to the CD audio, or
// the ring); pi_drop: those on their way not wanted (a seek, a pause)
void pi_stream(int32_t from, int32_t limit, int ask);
int  pi_have(int32_t lba);
int32_t pi_next(void);
void pi_drop(void);
void pi_diag(char *a, char *b, char *c, int n);   // 0.57

#endif
