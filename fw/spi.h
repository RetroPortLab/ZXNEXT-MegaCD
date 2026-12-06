// AmigaNext: Minimig host port helpers, named after Main_MiSTer's spi.cpp
#ifndef SPI_H
#define SPI_H

#include <stdint.h>
#include "hw.h"

static inline void EnableIO(void)    { HOST_CTRL = HOST_UIO; }
static inline void DisableIO(void)   { HOST_CTRL = 0; }
static inline void EnableFpga(void)  { HOST_CTRL = HOST_FPGA; }
static inline void DisableFpga(void) { HOST_CTRL = 0; }
static inline void EnableOsd(void)   { HOST_CTRL = HOST_OSD; }
static inline void DisableOsd(void)  { HOST_CTRL = 0; }

static inline uint16_t spi_w(uint16_t w) { HOST_DATA = w; return (uint16_t)HOST_DATA; }
static inline uint8_t  spi8(uint8_t b)   { return (uint8_t)spi_w(b); }

static inline void spi_uio_cmd8(uint8_t cmd, uint8_t parm)
{
	EnableIO(); spi8(cmd); spi8(parm); DisableIO();
}

static inline void spi_uio_cmd16(uint8_t cmd, uint16_t parm)
{
	EnableIO(); spi_w(cmd); spi_w(parm); DisableIO();
}

static inline void spi_uio_cmd32_cont(uint8_t cmd, uint32_t parm)
{
	EnableIO(); spi8(cmd);
	spi8(parm); spi8(parm >> 8); spi8(parm >> 16); spi8(parm >> 24);
}

static inline void spi_osd_cmd(uint8_t cmd) { EnableOsd(); spi8(cmd); DisableOsd(); }

// Minimig user_io commands (Main_MiSTer user_io.h)
#define UIO_MM2_WR   0xF0
#define UIO_MM2_RST  0xF1
#define UIO_MM2_AUD  0xF2
#define UIO_MM2_CHIP 0xF3
#define UIO_MM2_CPU  0xF4
#define UIO_MM2_MEM  0xF5
#define UIO_MM2_VID  0xF6
#define UIO_MM2_FLP  0xF7
#define UIO_MM2_HDD  0xF8
#define UIO_MM2_JOY  0xF9

// reset control bits (userio.v: {cpuhlt, cpurst, usrrst})
#define SPI_RST_USR 0x01
#define SPI_RST_CPU 0x02
#define SPI_CPU_HLT 0x04

#endif
