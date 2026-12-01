/* OutRunners DS port - Mega Drive side of the runtime (portable C). */
#ifndef MD_H
#define MD_H
#include <stdint.h>

#define MD_ROM_MAX   0x200000
#define LINES_NTSC   262
#define CYCLES_LINE  488          /* 68k cycles per scanline (3420/7) */

typedef struct {
    uint8_t  vram[0x10000];       /* big-endian byte order */
    uint16_t cram[64];            /* raw MD format 0000BBB0GGG0RRR0 */
    uint16_t vsram[40];
    uint8_t  reg[32];
    uint16_t addr;
    uint8_t  code;
    uint8_t  pending;             /* first half of a command written */
    uint8_t  dmafill;             /* DMA fill armed (waits for data write) */
    uint16_t status;
    int      hint_counter;
    uint8_t  vint_pending, hint_pending;
    /* dirty tracking for the DS renderer */
    uint32_t tile_dirty[2048 / 32];
    uint8_t  cram_dirty;
    uint64_t cram_wmask;          /* CRAM entries written since the last VINT (vblank-time uploads) */
    uint32_t dma_words;           /* statistics */
} vdp_t;

typedef struct {
    uint8_t  *rom;                /* big-endian */
    uint32_t rom_size;
    uint8_t  ram[0x10000];        /* big-endian */
    uint8_t  zram[0x2000];
    uint8_t  z80_busreq, z80_reset;
    uint8_t  io_data[3], io_ctrl[3];
    uint16_t pad[2];              /* active-high buttons: bit0 U,1 D,2 L,3 R,4 B,5 C,6 A,7 START */
    uint8_t  version;
    int      line;                /* current scanline */
    uint32_t frame;
    int      hint_enabled_delivery; /* 0 = ignore H-int (DS renderer reads tables) */
    int      idle_skip;           /* skip the game's wait-for-vblank loop */
    int      idle;
    uint32_t cycles_run, dma_words_frame;
    uint8_t  sat_view_build[80], sat_view[80];   /* view (0 top / 1 bottom / 0xFF unknown) of each SAT slot */
    vdp_t    vdp;
    int      blank_lines, blank_acc; /* active lines of the last frame with the display switched off */
} md_t;

extern md_t md;

/* buttons */
enum { PAD_U = 1, PAD_D = 2, PAD_L = 4, PAD_R = 8, PAD_B = 16, PAD_C = 32, PAD_A = 64, PAD_START = 128 };

void md_init(uint8_t *rom, uint32_t size);
/* the sound side: 68k writes to the Z80 RAM (kind 0), the Z80 reset line (1), the PSG (2) */
extern void (*md_snd_event)(int kind, unsigned addr, unsigned val);
extern const volatile uint8_t *md_snd_mailbox;
void md_reset(void);
void md_run_frame(void);

/* VDP */
void     vdp_reset(void);
void     vdp_ctrl_w(uint16_t d);
void     vdp_data_w(uint16_t d);
uint16_t vdp_ctrl_r(void);
uint16_t vdp_data_r(void);
uint16_t vdp_hv_r(void);

/* hooks the platform layer can implement (weak defaults in system.c) */
void plat_vblank(void);           /* called at the start of every vblank, after VINT is raised */

#endif
