/* OutRunners DS: what the ARM9 (the MD's 68k) and the ARM7 (the sound) share in main RAM.
   The ARM9 queues the 68k's writes to the sound side (the Z80 driver's RAM, the Z80 reset line,
   the PSG); the ARM7 runs the driver, the YM2612 and the PSG and keeps a copy of the driver's
   mailbox (Z80 RAM 0x1C00-0x1C3F) that the 68k reads. The ARM9 only touches this through its
   uncached mirror. */
#ifndef SND_SHARED_H
#define SND_SHARED_H
#include <stdint.h>

#define SND_MAGIC   0x534E4431u      /* "SND1" */
#define SND_RING    2048             /* events; a power of two */
#define SND_BUFLEN  2048             /* output samples per channel (looping): 115 ms at 17751 Hz */

enum { SND_EV_ZRAM = 0, SND_EV_RESET = 1, SND_EV_PSG = 2 };
#define SND_EV(kind, addr, val) (((uint32_t)(kind) << 24) | ((uint32_t)((addr) & 0xFFFF) << 8) | ((val) & 0xFF))

typedef struct {
    volatile uint32_t magic;
    volatile uint32_t wr, rd;                /* ring indices: the ARM9 moves wr, the ARM7 rd */
    volatile uint32_t ev[SND_RING];
    volatile uint8_t  zmirror[64];           /* Z80 RAM 0x1C00..0x1C3F as the driver leaves it */
    const uint8_t    *rom;                   /* the MD ROM (16-bit words swapped for the CPU core) */
    uint32_t          rom_size;
    volatile uint32_t ready;                 /* the ARM7 has started the sound */
    volatile uint32_t stats[16];             /* ARM7 load figures (tests) */
    int16_t           out[2][SND_BUFLEN] __attribute__((aligned(32)));   /* the stream the DS plays (left, right) */
} snd_shared_t;

#endif
