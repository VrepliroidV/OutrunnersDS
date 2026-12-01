/* OutRunners DS - ARM9 main (stage 1: run the game core and measure speed) */
#include <nds.h>
#include <filesystem.h>
#include <fat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "md.h"
#include "cpu.h"
#include "render.h"
#include "snd_shared.h"
#ifdef LOADSTATE
#include "Cyclone.h"
#include "/tmp/stl/state_blob.h"
extern struct Cyclone cyc;
#endif

#ifdef EMBED_ROM
#include "outrunners_bin.h"
#endif
/* ---- the sound: the 68k's writes to the sound side go to the ARM7 (arm7/source/snd.c) through a
   ring in main RAM; the ARM7 keeps the driver's mailbox, which the 68k reads back ---- */
static snd_shared_t snd_mem __attribute__((aligned(32)));
static snd_shared_t *SND;                    /* the uncached view of snd_mem */
static void snd_event(int kind, unsigned a, unsigned v)
{
    if (kind == SND_EV_ZRAM && a >= 0x1C00 && a < 0x1C40) SND->zmirror[a - 0x1C00] = (uint8_t)v;
    uint32_t wr = SND->wr;
    if (wr - SND->rd >= SND_RING) {          /* full (the driver upload at boot): the ARM7 drains it */
        uint32_t rd0 = SND->rd, spin = 0;
        while (wr - SND->rd >= SND_RING) {
            if (SND->rd != rd0) { rd0 = SND->rd; spin = 0; }
            else if (++spin > (1u << 24)) {  /* the ARM7 stopped taking them (seconds): no sound, the game goes on */
                md_snd_event = 0; md_snd_mailbox = 0; return;
            }
        }
    }
    SND->ev[wr & (SND_RING - 1)] = SND_EV(kind, a, v);
    SND->wr = wr + 1;
}
static void snd_start(void)
{
    DC_FlushRange(&snd_mem, sizeof(snd_mem));  /* no dirty cache line of it left to be written back later */
    SND = (snd_shared_t *)memUncached(&snd_mem);
    memset((void *)SND, 0, sizeof(*SND));
    DC_FlushRange(md.rom, md.rom_size);      /* the ARM7 reads the samples and the music from the ROM */
    SND->rom = md.rom; SND->rom_size = md.rom_size;
    SND->magic = SND_MAGIC;
    md_snd_mailbox = SND->zmirror;
    md_snd_event = snd_event;
    fifoSendAddress(FIFO_USER_01, (void *)SND);
}

static void smd_deinterleave(uint8_t *buf, uint32_t *size)
{
    /* .smd: 512-byte header, then 16 KB blocks with odd bytes first, even bytes second */
    static uint8_t tmp[16384];
    uint32_t n = (*size - 512) / 16384;
    for (uint32_t b = 0; b < n; b++) {
        uint8_t *blk = buf + 512 + b * 16384;
        for (int i = 0; i < 8192; i++) { tmp[i * 2] = blk[8192 + i]; tmp[i * 2 + 1] = blk[i]; }
        memcpy(buf + b * 16384, tmp, 16384);
    }
    *size = n * 16384;
}

#ifndef EMBED_ROM
/* Reserved space for the ROM inside the .nds (ARM9 binary, main RAM).
   The external builder ("montador") fills it: 16-byte signature, u32 LE size
   at +16, data (plain .bin, already de-interleaved) at +32.
   When empty, the SD path reads the file into this same space, so no extra
   2 MB has to be allocated on a DS Lite (4 MB of RAM). */
#define ROM_SLOT_HDR 32
#define ROM_SLOT_DATA (MD_ROM_MAX + 512)
__attribute__((used, aligned(32)))
uint8_t rom_slot[ROM_SLOT_HDR + ROM_SLOT_DATA] = {
    'O','R','D','S','_','R','O','M','S','L','O','T','_','v','1', 0
};
static uint8_t *slot_base(void)
{
    uint8_t *p = rom_slot;
    __asm__ volatile("" : "+r"(p));     /* contents are patched after the build */
    return p;
}
static uint8_t *slot_rom(uint32_t *size)
{
    volatile uint8_t *h = slot_base();
    uint32_t n = h[16] | (h[17] << 8) | (h[18] << 16) | ((uint32_t)h[19] << 24);
    if (n == 0 || n > MD_ROM_MAX) return NULL;
    *size = n;
    return slot_base() + ROM_SLOT_HDR;
}
#endif

static uint8_t *load_rom(uint32_t *size)
{
#ifdef EMBED_ROM
    { *size = outrunners_bin_size; return (uint8_t *)outrunners_bin; }
#else
    static const char *dirs[] = { "sd:/", "fat:/", "/", "sd:/roms/", "fat:/roms/", "sd:/roms/md/", "fat:/roms/md/", NULL };
    static const char *names[] = { "outrunners.bin", "outrunners.smd", "outrunners.md", "outrunners.gen", "OutRunners.bin", "OutRunners.smd", NULL };
    char path[64];
    for (int d = 0; dirs[d]; d++)
        for (int n = 0; names[n]; n++) {
            snprintf(path, sizeof(path), "%s%s", dirs[d], names[n]);
            FILE *f = fopen(path, "rb");
            if (!f) continue;
            uint8_t *buf = slot_base() + ROM_SLOT_HDR;
            *size = fread(buf, 1, ROM_SLOT_DATA, f);
            fclose(f);
            if ((*size & 0x3FFF) == 512 && memcmp(buf + 0x100, "SEGA", 4) != 0) smd_deinterleave(buf, size);
            if (*size > MD_ROM_MAX) *size = MD_ROM_MAX;
            return buf;
        }
    return NULL;
#endif
}

volatile uint32_t dbg_stats[16];
/* per-frame log for profiling: md us, render us, vblank count, rebuilt flag */
typedef struct { uint16_t md_us, rd_us, vb, flags; } flog_t;
volatile flog_t flog[1024];
volatile uint32_t flog_n;
extern volatile uint32_t rprof[12];
extern volatile uint32_t render_why;
extern volatile u32 vblank_count;
static uint16_t map_keys(uint32_t k)
{
    uint16_t p = 0;
    if (k & KEY_UP) p |= PAD_U;
    if (k & KEY_DOWN) p |= PAD_D;
    if (k & KEY_LEFT) p |= PAD_L;
    if (k & KEY_RIGHT) p |= PAD_R;
    if (k & KEY_B) p |= PAD_B;
    if (k & KEY_A) p |= PAD_C;
    if (k & KEY_Y) p |= PAD_A;
    if (k & KEY_START) p |= PAD_START;
    return p;
}

/* The DS's buttons in the game's texts, patched in the loaded copy of the ROM (never in a file):
   the message panel says PRESS A-BUTTON, the control setup screen BUTTON Y / B / A for the MD's
   A / B / C (DS Y = MD A, B = B, A = C, see map_keys); and that screen's two columns move closer
   (UP..BUTTON from column 15 to 13, the actions from 25 to 23), so all of it fits the DS's 256 px
   (MD columns 5..34; MUSIC SELECT ended at 36). Each byte only when it holds the expected value.
   And leaving that screen: the game shows it for each player (player 2's copy on the bottom view)
   and each closes it with C; with no second player, a second C press closed player 2's. Player 1's
   EXIT now closes both: at $9A8A, bclr #0,$B726 (player 1's flag) becomes a jsr to a few
   instructions in unused ROM ($67700, FF-filled) that also clear player 2's flag and text buffer
   (the game's own clearing routine $9C70, as its player 2 exit at $9AA2 does). */
static void rom_texts(uint8_t *r, uint32_t size)
{
    static const struct { uint32_t a; uint8_t from, to; } P[] = {
        {0x55AFB, 0x0D, 0x0B},                                       /* PRESS C-BUTTON -> A-BUTTON */
        {0xEFA5F, 0x0B, 0x23}, {0xEFA6F, 0x0D, 0x0B},                 /* BUTTON A -> Y, C -> A (player 1) */
        {0xEFA88, 0x0B, 0x23}, {0xEFA98, 0x0D, 0x0B},                 /* (player 2) */
        {0xEF9AB, 15, 13}, {0xEF9AE, 15, 13}, {0xEF9B1, 15, 13}, {0xEF9B4, 15, 13}, {0xEF9B7, 15, 13},
        {0xEF9C0, 15, 13}, {0xEF9C3, 15, 13}, {0xEF9C6, 15, 13}, {0xEF9C9, 15, 13}, {0xEF9CC, 15, 13},
        {0xEFAAF, 25, 23}, {0xEFAB2, 25, 23}, {0xEFAB5, 25, 23}, {0xEFAB8, 25, 23}, {0xEFABB, 25, 23},
        {0xEFABE, 25, 23}, {0xEFAC1, 25, 23}, {0xEFAC4, 25, 23}, {0xEFAC7, 25, 23}, {0xEFACA, 25, 23},
    };
    for (unsigned i = 0; i < sizeof(P) / sizeof(P[0]); i++)
        if (P[i].a < size && r[P[i].a] == P[i].from) r[P[i].a] = P[i].to;
    static const uint8_t exit_both[] = {
        0x08, 0xB8, 0x00, 0x00, 0xB7, 0x26,              /* bclr.b #0,$b726.w      player 1 out */
        0x08, 0x38, 0x00, 0x01, 0xB7, 0x26,              /* btst.b #1,$b726.w      player 2 in? */
        0x67, 0x1A,                                      /* beq.s  (rts) */
        0x08, 0xB8, 0x00, 0x01, 0xB7, 0x26,              /* bclr.b #1,$b726.w      player 2 out */
        0x1F, 0x38, 0xB7, 0x21,                          /* move.b $b721.w,-(a7) */
        0x11, 0xFC, 0x00, 0x01, 0xB7, 0x21,              /* move.b #1,$b721.w      (player 2's buffer) */
        0x4E, 0xB9, 0x00, 0x00, 0x9C, 0x70,              /* jsr    $9c70.l         clear its text */
        0x11, 0xDF, 0xB7, 0x21,                          /* move.b (a7)+,$b721.w */
        0x4E, 0x75 };                                    /* rts */
    static const uint8_t call_old[6] = {0x08, 0xB8, 0x00, 0x00, 0xB7, 0x26}, call_new[6] = {0x4E, 0xB9, 0x00, 0x06, 0x77, 0x00};
    int free_ok = size >= 0x67700 + sizeof(exit_both);
    for (unsigned i = 0; free_ok && i < sizeof(exit_both); i++) if (r[0x67700 + i] != 0xFF) free_ok = 0;
    if (free_ok && !memcmp(r + 0x9A8A, call_old, 6)) { memcpy(r + 0x67700, exit_both, sizeof(exit_both)); memcpy(r + 0x9A8A, call_new, 6); }
}

/* JINGLE BELL with the other songs, patched in the loaded copy of the ROM (never in a file).
   The game hides it: it plays only when both players hold MUSIC SELECT at once in a race
   ($AEAA..$AEDA), which also adds it to the options' BGM list ($807F bit 1). Here:
   - the BGM list always has it (at $9B9C the "secret found?" branch becomes two nops);
   - MUSIC SELECT in a race goes SPEED KING .. LAST WAVE, MEGA RADIO STATION, JINGLE BELL and
     back. $81EE is the song index (1..$B); the new step $D is the game's own JINGLE BELL title
     (message $40) and plays sound $1D. The cycle at $AFB0 jumps to new code at $67740;
   - in a race against the computer, player 1's MUSIC SELECT did nothing: with two views the game
     checks player 2 first and returns when player 2 is the computer ($AF64 bne $AFE6); it now
     goes on to player 1's check ($AF94);
   - MEGA RADIO STATION, which plays the music of the area the car is in, followed player 2's
     area with two views ($AB96); against the computer it now follows player 1's ($A996), new
     code at $67790.
   $67740.. is unused ROM (FF-filled), after the control screen's code at $67700. Each change
   only when the bytes are the expected ones. */
static void rom_music(uint8_t *r, uint32_t size)
{
    static const uint8_t st_old[4] = {0x67, 0x00, 0x00, 0x12}, st_new[4] = {0x4E, 0x71, 0x4E, 0x71};
    static const uint8_t p1_old[4] = {0x66, 0x00, 0x00, 0x80}, p1_new[4] = {0x66, 0x00, 0x00, 0x2E};
    static const uint8_t cyc_old[6] = {0x52, 0x38, 0x81, 0xEE, 0x0C, 0x38}, cyc_new[6] = {0x4E, 0xF9, 0x00, 0x06, 0x77, 0x40};
    static const uint8_t rad_old[6] = {0x10, 0x38, 0xA9, 0x96, 0x08, 0x38}, rad_new[6] = {0x4E, 0xF9, 0x00, 0x06, 0x77, 0x90};
    static const uint8_t cycle[] = {
        0x10, 0x38, 0x81, 0xEE,                  /* move.b $81ee.w,d0 */
        0x52, 0x00,                              /* addq.b #1,d0 */
        0x0C, 0x00, 0x00, 0x0C,                  /* cmpi.b #$c,d0 */
        0x65, 0x08,                              /* bcs.s  ok          1..$b */
        0x66, 0x04,                              /* bne.s  wrap */
        0x70, 0x0D,                              /* moveq  #$d,d0      after MEGA RADIO STATION */
        0x60, 0x02,                              /* bra.s  ok */
        0x70, 0x01,                              /* wrap: moveq #1,d0 */
        0x11, 0xC0, 0x81, 0xEE,                  /* ok: move.b d0,$81ee.w */
        0x0C, 0x00, 0x00, 0x0D,                  /* cmpi.b #$d,d0 */
        0x66, 0x02,                              /* bne.s  snd */
        0x70, 0x1D,                              /* moveq  #$1d,d0     JINGLE BELL */
        0x4E, 0xB8, 0x05, 0x10,                  /* snd: jsr $510.w    (Z80 bus) */
        0x13, 0xC0, 0x00, 0xA0, 0x1C, 0x00,      /* move.b d0,$a01c00.l */
        0x4E, 0xB8, 0x05, 0x26,                  /* jsr $526.w */
        0x70, 0x00,                              /* moveq  #0,d0 */
        0x10, 0x38, 0x81, 0xEE,                  /* move.b $81ee.w,d0 */
        0xD0, 0x40, 0xD0, 0x40,                  /* add.w d0,d0 (x2) */
        0x06, 0x40, 0x00, 0x0C,                  /* addi.w #$c,d0      title message */
        0xD0, 0x41,                              /* add.w d1,d0        (player) */
        0x4E, 0xB8, 0x07, 0xEC,                  /* jsr $7ec.w */
        0x4E, 0x75 };                            /* rts */
    static const uint8_t radio[] = {
        0x10, 0x38, 0xA9, 0x96,                  /* move.b $a996.w,d0  player 1's area */
        0x08, 0x38, 0x00, 0x01, 0x81, 0xF6,      /* btst.b #1,$81f6.w */
        0x66, 0x06,                              /* bne.s  two */
        0x4A, 0x38, 0xAA, 0x55,                  /* tst.b  $aa55.w */
        0x67, 0x14,                              /* beq.s  cmp */
        0x08, 0x38, 0x00, 0x01, 0x81, 0xEF,      /* two: btst.b #1,$81ef.w */
        0x66, 0x0C,                              /* bne.s  cmp         player 2 is the computer */
        0x08, 0x38, 0x00, 0x02, 0x81, 0xF6,      /* btst.b #2,$81f6.w */
        0x66, 0x0A,                              /* bne.s  out */
        0x10, 0x38, 0xAB, 0x96,                  /* move.b $ab96.w,d0  player 2's area */
        0x4E, 0xF9, 0x00, 0x00, 0xAF, 0x32,      /* cmp: jmp $af32.l */
        0x4E, 0x75 };                            /* out: rts */
    if (size < 0x67790 + sizeof(radio)) return;
    int free_ok = 1;
    for (unsigned i = 0x67740; i < 0x67790 + sizeof(radio); i++) if (r[i] != 0xFF) free_ok = 0;
    if (!memcmp(r + 0x9B9C, st_old, 4)) memcpy(r + 0x9B9C, st_new, 4);
    if (!free_ok) return;
    if (!memcmp(r + 0xAFB0, cyc_old, 6)) { memcpy(r + 0x67740, cycle, sizeof(cycle)); memcpy(r + 0xAFB0, cyc_new, 6); }
    if (!memcmp(r + 0xAF64, p1_old, 4)) memcpy(r + 0xAF64, p1_new, 4);
    if (!memcmp(r + 0xAF0E, rad_old, 6)) { memcpy(r + 0x67790, radio, sizeof(radio)); memcpy(r + 0xAF0E, rad_new, 6); }
}

int main(int argc, char **argv)
{
#ifdef EXC_HANDLER
    defaultExceptionHandler();
#endif
#ifdef DEBUG_CONSOLE
    consoleDemoInit();
#endif
    uint32_t size = 0;
    uint8_t *rom = NULL;
#ifndef EMBED_ROM
    rom = slot_rom(&size);              /* ROM placed inside the .nds by the builder */
    if (!rom) { fatInitDefault(); rom = load_rom(&size); }
#else
    rom = load_rom(&size);
#endif
    if (!rom) {
        consoleDemoInit();
        printf("OutRunners DS\n\nROM nao encontrada.\n\nColoque outrunners.smd (ou .bin)\nna raiz do cartao SD, ou use o\nmontador para colocar a ROM\ndentro deste .nds.\n");
        while (1) swiWaitForVBlank();
    }
    if (size < 0x200000 || memcmp(rom + 0x180, "GM G-4119", 9) != 0) {
        consoleDemoInit();
        printf("OutRunners DS\n\nEsta ROM nao e a versao japonesa\n(G-4119) suportada.\nPressione START para tentar\nmesmo assim.\n");
        while (1) { swiWaitForVBlank(); scanKeys(); if (keysDown() & KEY_START) break; }
    }
    if (isDSiMode()) setCpuClock(true);     /* 133 MHz ARM9 on DSi */
    dbg_stats[10] = isDSiMode();
    rom_texts(rom, size);
    rom_music(rom, size);
    md_init(rom, size);
    snd_start();
    md.hint_enabled_delivery = 0;
    md.idle_skip = 1;
    render_init();
    render_start_irq();
    cpuStartTiming(0);
    uint32_t acc = 0, worst = 0, n = 0;
    while (1) {
        scanKeys();
        md.pad[0] = map_keys(keysHeld());
#ifdef LOADSTATE
        {   /* test builds only: continue from a saved MD state */
            static int lf;
            if (++lf == LOADSTATE) {
                uint8_t *rom = md.rom; uint32_t rs = md.rom_size;
                memcpy(&md, st_md, sizeof(md)); md.rom = rom; md.rom_size = rs;
                const struct Cyclone *sc = (const struct Cyclone *)st_cyc;
                memcpy(cyc.d, sc->d, sizeof(cyc.d)); memcpy(cyc.a, sc->a, sizeof(cyc.a));
                cyc.pc = cyc.membase + (sc->pc - sc->membase);
                cyc.srh = sc->srh; cyc.not_pol = sc->not_pol; cyc.flags = sc->flags; cyc.irq = sc->irq;
                cyc.osp = sc->osp; cyc.xc = sc->xc; cyc.state_flags = sc->state_flags;
                memset(md.vdp.tile_dirty, 0xFF, sizeof(md.vdp.tile_dirty)); md.vdp.cram_dirty = 1;
                snd_event(SND_EV_RESET, 0, 0);                   /* the sound driver: reloaded and restarted */
                for (int i = 0; i < 0x2000; i++) snd_event(SND_EV_ZRAM, i, md.zram[i]);
                snd_event(SND_EV_RESET, 0, 1);
            }
        }
#endif
#ifdef AUTOPLAY
        {   /* scripted inputs by MD frame (test builds only) */
            uint32_t f = md.frame; uint16_t p = 0;
#ifdef AUTOPLAY_ORIG
            if (f >= 764 && f < 830 && ((f - 764) % 33) < 4) p |= PAD_START;  /* title -> mode menu */
            if (f >= 860 && f < 864) p |= PAD_D;                                /* ORIGINAL */
#else
            if (f >= 764 && f < 900 && ((f - 764) % 33) < 4) p |= PAD_START;   /* several presses: the title ignores some */
#endif
#ifdef AUTOPLAY_CS
            if (f >= 950 && f < 954) p |= PAD_C;                                /* ARCADE, then stay on the car select */
#elif defined(AUTOPLAY_MAN)
#ifdef AUTOPLAY_BROWSE2
            const int nb = AUTOPLAY_BROWSE2, c0 = 1160 + nb * 50 + 50, mt = c0 + 300;
            if ((f >= 900 && f < 904) || (f >= c0 && f < c0 + 180 && ((f - c0) % 60) < 4)) p |= PAD_C;
            if (f >= 1160 && f < 1160 + nb * 50 && ((f - 1160) % 50) < 4) p |= PAD_R;   /* other cars first */
#else
            const int mt = 1440;
            if (f >= 900 && f < 1320 && ((f - 900) % 60) < 4) p |= PAD_C;     /* mode and car, then MANUAL and confirm */
#endif
#ifndef AUTOPLAY_AUTOBOX
            if (f >= mt && f < mt + 80) p |= PAD_R;                             /* MANUAL while held */
#endif
            if (f >= mt + 50 && f < mt + 54) p |= PAD_C;
#elif defined(AUTOPLAY_CTRL)
            if ((f >= 929 && f < 933) || (f >= 963 && f < 967)) p |= PAD_D;                         /* OPTIONS */
            if ((f >= 997 && f < 1001) || (f >= 1285 && f < 1289)) p |= PAD_C;                      /* OPTIONS, CONTROL */
            if (f >= 1251 && f < 1255) p |= PAD_U;
#ifdef AUTOPLAY_CTRL_TYPES
            if (f >= 1380 && f < 1384) p |= PAD_U;                                                   /* the control types A..E, A */
            if (f >= 1400 && f < 1550 && ((f - 1400) % 30) < 4) p |= PAD_R;
            if (f >= 1570 && f < 1574) p |= PAD_D;
            if (f >= 1600 && f < 1604) p |= PAD_C;                                                   /* EXIT */
#else
            if (f >= 1471 && f < 1475) p |= PAD_C;                                                   /* EXIT */
#endif
#elif defined(AUTOPLAY_TRANS)
            if (f >= 900 && f < 1320 && ((f - 900) % 60) < 4) p |= PAD_C;     /* mode and car, then toggle the gearbox */
            if (f >= 1450 && f < 2400 && ((f - 1450) % 70) < 3) p |= (((f - 1450) / 70) & 1) ? PAD_L : PAD_R;
#elif defined(AUTOPLAY_BROWSE3)
            /* into the car select, two steps to the right, and the car picked as soon as the walk
               allows: C pressed again and again from AUTOPLAY_BROWSE3 frames after the second step */
            if (f >= 900 && f < 904) p |= PAD_C;
            if (f >= 1160 && f < 1260 && ((f - 1160) % 50) < 3) p |= PAD_R;
            if (f >= 1210 + AUTOPLAY_BROWSE3 && f < 1400 && ((f - 1210 - AUTOPLAY_BROWSE3) % 8) < 3) p |= PAD_C;   /* (pressed again and again) */
#elif defined(AUTOPLAY_BROWSE)
            if (f >= 900 && f < 904) p |= PAD_C;                                /* into the car select, then browse the cars */
            if (f >= 1100 && f < 1700 && ((f - 1100) % 50) < 3) p |= PAD_R;
#ifdef AUTOPLAY_BROWSE_LR
            if (f >= 1700 && f < 2500 && ((f - 1700) % 40) < 3) p |= (((f - 1700) / 200) & 1) ? PAD_R : PAD_L;   /* back and forth */
#endif
#else
            if (f >= 900 && f < 1500 && ((f - 900) % 60) < 4) p |= PAD_C;
#ifdef AUTOPLAY_GEARMAN
            if (f >= 1060 && f < 1100) p |= PAD_R;                              /* the MANUAL board, held through the confirm */
#endif
#endif
#if defined(AUTOPLAY_IDLE) || defined(AUTOPLAY_CS) || defined(AUTOPLAY_BROWSE) || defined(AUTOPLAY_BROWSE3) || defined(AUTOPLAY_TRANS) || defined(AUTOPLAY_MAN) || defined(AUTOPLAY_CTRL)
            if (0) {
#else
            if (f >= 1600) {
#endif
                p |= PAD_B;
                int x = (int16_t)((md.ram[0x8990] << 8) | md.ram[0x8991]);
                int tgt = 0;
#ifdef AUTOPLAY_FORK
                if (f >= AUTOPLAY_FORK_A && f < AUTOPLAY_FORK_B) tgt = AUTOPLAY_FORK;   /* pick a branch at a fork */
#ifdef AUTOPLAY_FORK2
                if (f >= AUTOPLAY_FORK2_A && f < AUTOPLAY_FORK2_B) tgt = AUTOPLAY_FORK2;
#endif
#endif
#ifdef AUTOPLAY_PATH
                {   /* a route: at stage k (RAM $AA83 - 208) keep left (bit k clear) or right (bit k set) */
                    int st = md.ram[0xAA83] - 208;
#ifndef AUTOPLAY_PATH_W
#define AUTOPLAY_PATH_W 150
#endif
#ifndef AUTOPLAY_PATH_C
#define AUTOPLAY_PATH_C 0                                  /* stages driven in the middle */
#endif
                    if (st >= 0 && st < 8) tgt = ((AUTOPLAY_PATH_C >> st) & 1) ? 0 : ((AUTOPLAY_PATH >> st) & 1) ? AUTOPLAY_PATH_W : -AUTOPLAY_PATH_W;
                }
#endif
                if (x > tgt + 24) p |= PAD_L; else if (x < tgt - 24) p |= PAD_R;
#ifdef AUTOPLAY_MUSIC
                if (f >= 2300 && ((f - 2300) % 200) < 4) p |= PAD_A;         /* MUSIC SELECT now and then */
#endif
            }
            md.pad[0] = p;
#ifdef AUTOPLAY_LONG
            if (f >= 1600) { md.ram[0x81CC] = 40; md.ram[0x81D4] = 40; }   /* endless time: go through the courses */
#endif
#ifdef AUTOPLAY_TIMEOUT
            if (f >= AUTOPLAY_TIMEOUT && f < AUTOPLAY_TIMEOUT + 4) { md.ram[0x81CC] = 0; md.ram[0x81D4] = 0; }   /* time over after some driving: the map */
#endif
        }
#endif
#ifdef VF_TEST
        if (md.frame >= 1000 && md.frame < 1004) { md.ram[0x803D] = VF_TEST; md.ram[0xB6F7] = VF_TEST; }   /* test: next attract car */
#endif
        uint32_t t0 = cpuGetTiming();
        md_run_frame();
        uint32_t t1 = cpuGetTiming();
        {   /* the game logic runs at 20 fps: one MD frame in three is heavy. Rebuilding the picture
               right after it would overrun the 16.7 ms budget, so it moves to the next (light) frame;
               the MD itself shows the finished update only then (scenery maps follow one frame later). */
            static int deferred;
            uint32_t md_us = (t1 - t0) * 1000 / 33514;
            /* a picture rendered but not shown yet stays as it is: rendering over it again while a
               slow frame keeps straddling the vblank would leave the screen frozen on an old one */
            if (render_waiting()) { }
            else if (md_us > 8500 && !deferred) deferred = 1;
            else { render_frame(); deferred = 0; }
        }
        uint32_t dt = cpuGetTiming() - t0;
        {   static uint32_t last_rb;
            volatile flog_t *e = &flog[flog_n & 1023];
            e->md_us = (uint16_t)((t1 - t0) * 1000 / 33514); e->rd_us = (uint16_t)((t0 + dt - t1) * 1000 / 33514);
            e->vb = (uint16_t)vblank_count; e->flags = (uint16_t)((rprof[11] != last_rb) | (md.frame > 1700 ? 2 : 0) | (render_why << 2));
            last_rb = rprof[11]; flog_n++;
        }
        dbg_stats[0] = (t1 - t0) * 1000 / 33514; dbg_stats[1] = (cpuGetTiming() - t1) * 1000 / 33514;
        if (dbg_stats[0] > dbg_stats[4]) dbg_stats[4] = dbg_stats[0];
        if (dbg_stats[1] > dbg_stats[5]) dbg_stats[5] = dbg_stats[1];
        dbg_stats[2] += dbg_stats[0]; dbg_stats[3] += dbg_stats[1]; dbg_stats[6]++;
        { uint32_t tot = dbg_stats[0] + dbg_stats[1];
          if (md.frame > 1700) { if (tot > 15500) dbg_stats[11]++; if (tot > dbg_stats[12]) dbg_stats[12] = tot; dbg_stats[13]++;
            if (tot > 15500 && dbg_stats[0] > 15500) { dbg_stats[14]++; if (dbg_stats[0] > dbg_stats[9+0]) {} }
            if (dbg_stats[0] > 15500) { dbg_stats[8] = md.cycles_run; dbg_stats[9] = md.dma_words_frame; dbg_stats[7] = dbg_stats[0]; }
            else { dbg_stats[5] = md.cycles_run; dbg_stats[4] = dbg_stats[0]; } if (dbg_stats[1] > 6000) dbg_stats[15]++; } }
        acc += dt; if (dt > worst) worst = dt; n++;
        if (n == 60) {
            /* timer at 33.514 MHz; report through the no$gba debug channel */
            char buf[96];
            snprintf(buf, sizeof(buf), "frame %lu: avg %lu us max %lu us", (unsigned long)md.frame,
                     (unsigned long)(acc / 60 * 1000 / 33514), (unsigned long)(worst * 1000 / 33514));
            nocashMessage(buf);
            acc = worst = n = 0;
        }
        /* pace the MD to real time: run frames back to back while behind, wait when ahead */
        static uint32_t md_done = 0;
        md_done++;
        if ((int32_t)(vblank_count - md_done) > 6) md_done = vblank_count - 6;   /* too far behind: drop time */
        while ((int32_t)(md_done - vblank_count) > 0) swiWaitForVBlank();
    }
}

uint32_t md_ticks(void) { return cpuGetTiming(); }
