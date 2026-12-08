#ifndef LIB_H
#define LIB_H

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

#define PATH_LEN 260   // a folder (up to 128) + "/" + a long file name (up to 128) + 0 (0.30: 260, was 288, for the stack)

void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
int   strcmp(const char *a, const char *b);
int   strcasecmp(const char *a, const char *b);
char *strcpy(char *d, const char *s);
void  strlcpy_(char *d, const char *s, size_t n);
void  strlcat_(char *d, const char *s, size_t n);

static inline int tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static inline int toupper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }

// one 2 KB buffer shared by jobs that never run at the same time: the file
// list, a BIOS, cartridge or backup RAM being loaded or written, the settings
// (0.18: was 3 KB, the settings in the last 1 KB; the list is never needed
// again after a save, so they share the start, and the 1 KB went to the BIOS
// choice)
extern uint8_t scratch[2352];

// debug text out of the UART (joystick port pin 7): only in a firmware built
// with "make EXTRA=-DUART_DEBUG", to keep the room for the menu's features
#ifdef UART_DEBUG
void printf_(const char *fmt, ...);
#else
#define printf_(...) ((void)0)
#endif
void snprintf_(char *dst, size_t n, const char *fmt, ...);
void vsnprintf_(char *dst, size_t n, const char *fmt, va_list ap);

#endif
