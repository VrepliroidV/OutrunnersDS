/* OutRunners DS - the sound, on the ARM7.

   The game's sound driver is a Z80 program (uploaded by the 68k at boot) that, on the MD:
   - plays two 8-bit sample channels through the YM2612 DAC in its main loop (the two averaged,
     one byte from each every 668 Z80 cycles: 5.36 kHz), started by the 68k through its mailbox
     (Z80 RAM 0x1C01 / 0x1C02; the sample table at 0x0C5E, the data in the ROM from 0x180000);
   - once per frame, when the 68k sets 0x1C3F, runs its tick handler (0x0038): the music and the
     sound effects, written to the YM2612 and the PSG.
   Here: the Z80 (superzazu's z80.c) runs the driver's start-up code and its tick handler; the
   DAC loop is reproduced in C (same table, same averaging, same rate); the YM2612 is PicoDrive's
   register and envelope logic with a renderer at the chip's own rate and a low-pass down to the
   output's 17751 Hz (ym2612.arm.c), and the PSG is computed here; all three are mixed into a looping
   stereo buffer that two DS channels play. If the ARM7 runs out of time, the FM's least bright
   channels drop to one computation per output sample (ym_full). */
#include <nds.h>
#include <string.h>
#include "../../source/snd_shared.h"
#include "z80.h"
#include "ym2612.h"

/* (code run rarely: kept in main RAM, with the ARM7 start-up code, to leave the fast IWRAM to the
   rendering) */
#define COLD __attribute__((section(".crt0"), noinline))

#define SND_TICKS 944                     /* 16.76 MHz sound clock ticks per output sample: */
#define RATE_REAL (16756991 / SND_TICKS)   /* 17751 Hz, a third of the YM2612's own 53267 Hz (YM_CPO) */
#define YM_RATE   53267                   /* the chip's rate: 7670453 / 144 */
#define CYC_PER_SAMPLE (33513982 / RATE_REAL)   /* ARM7 cycles per output sample */
#define BUFLEN    SND_BUFLEN              /* samples per channel, looping (in main RAM: S->out) */
#define CHUNK     YM_CHUNK                /* (128) */
#define LEAD      896                     /* samples rendered ahead of the playing position (~50 ms) */
#define Z80_HZ    3579545
#define DAC_STEP  668                     /* Z80 cycles per DAC byte in the driver's loop */
#define MAIN_LOOP 0x0B3F                  /* the driver's main loop: start-up done */

extern YM2612 ym2612;
int  YM2612UpdateOne_(s32 *buffer, int length, int stereo, int is_buf_empty);
extern int ym_full;
void YM2612Init_(int clock, int rate, int flags);
int  YM2612Write_(unsigned int a, unsigned int v);

static snd_shared_t *S;
u8 z80_ram[0x2000];                       /* the driver's RAM (read directly by z80.c) */
#define zram z80_ram
static u32 bank;
static z80 Z;
static int z_on, z_boot;
static u32 written, played_hi, last_t1;

/* ---- the PSG (SN76489), computed here and mixed with the FM, so that both come out together ----
   Each output sample takes the share of its time that a square was high (no folding of the high
   notes); the noise does the same with its shift register. Amplitudes as the reference emulator mixes
   them next to the YM2612: the loudest channel swings +-2048. */
static int sn_reg[8], sn_latch;
static const s16 sn_amp[16] = {2048, 1627, 1292, 1026, 815, 648, 514, 409, 325, 258, 205, 163, 129, 103, 82, 0};
#define PSG_STEP ((u32)(((u64)(Z80_HZ / 16) << 16) / RATE_REAL))   /* PSG clocks per output sample, 16.16 */
typedef struct { u32 cnt; u32 period; int out; } sn_ch_t;
static sn_ch_t sn_ch[4];
static u32 sn_lfsr = 0x8000;
static u32 sn_fastk;                        /* fast noise: sqrt(period / PSG_STEP), 16.16 (0: not fast) */
static void psg_period(int c)
{
    u32 n;
    if (c < 3) n = sn_reg[c * 2];
    else { int r = sn_reg[6] & 3; n = (r == 3 ? sn_reg[4] : (0x10u << r)) * 2; }   /* the noise shifts every 2 periods */
    if (!n) n = 1;                           /* Sega's PSG: a period of 0 acts as 1 */
    sn_ch[c].period = n << 16;
    if (c == 3) {                            /* fast noise: sqrt(period / step) for its level */
        u32 r = (u32)(((u64)(n << 16) << 16) / PSG_STEP);    /* period / step, 16.16 */
        if (r * 4 > 0x10000) sn_fastk = 0;
        else { u32 x = 0x10000; for (int i = 0; i < 12; i++) x = (x + (u32)(((u64)r << 16) / x)) >> 1; sn_fastk = x; }
    }
}
static void psg_write(int d)
{
#if !defined(PROF_YM) && !defined(PROF_K3)
    S->stats[7]++;
#endif
    if (d & 0x80) {
        sn_latch = (d >> 4) & 7;
        if (sn_latch & 1) sn_reg[sn_latch] = d & 15;
        else if (sn_latch == 6) sn_reg[6] = d & 7;
        else sn_reg[sn_latch] = (sn_reg[sn_latch] & 0x3F0) | (d & 15);
    } else {
        if (sn_latch & 1) sn_reg[sn_latch] = d & 15;
        else if (sn_latch == 6) sn_reg[6] = d & 7;
        else sn_reg[sn_latch] = (sn_reg[sn_latch] & 15) | ((d & 0x3F) << 4);
    }
    if (sn_latch == 6) { sn_lfsr = 0x8000; psg_period(3); }
    else if (!(sn_latch & 1)) { psg_period(sn_latch >> 1); if (sn_latch == 4 && (sn_reg[6] & 3) == 3) psg_period(3); }
}
/* one output sample of a tone channel: the high time over the sample, -1..1 scaled by amp
   (amp given as amplitude x 2^16 / PSG_STEP, so that a multiply replaces the division) */
static inline int sn_tone(sn_ch_t *c, int amp, int full)
{
    u32 cnt = c->cnt;
    if (cnt > PSG_STEP) { c->cnt = cnt - PSG_STEP; return c->out ? full : -full; }   /* no edge: the usual case */
    u32 rem = PSG_STEP, high = 0, per = c->period;
    int out = c->out;
    if (per < (7u << 16)) {                  /* above 16 kHz: it averages to its middle level */
        c->cnt = per; return 0;
    }
    while (rem >= cnt) { if (out) high += cnt; rem -= cnt; out ^= 1; cnt = per; }
    cnt -= rem; if (out) high += rem;
    c->cnt = cnt; c->out = out;
    return ((s32)(high * 2 - PSG_STEP) * amp) >> 16;
}
static inline int sn_noise(int amp)
{
    sn_ch_t *c = &sn_ch[3];
    u32 lf = sn_lfsr;
    int white = sn_reg[6] & 4;
    if (sn_fastk) {    /* 4+ shifts per output sample: one shift, the level of their average (white noise) */
        u32 fb = white ? ((lf ^ (lf >> 3)) & 1) : (lf & 1);
        lf = (lf >> 1) | (fb << 15); sn_lfsr = lf;
        return (((lf & 1) ? (s32)PSG_STEP : -(s32)PSG_STEP) * amp >> 16) * (s32)sn_fastk >> 16;
    }
    u32 rem = PSG_STEP, high = 0, cnt = c->cnt, per = c->period;
    while (rem >= cnt) {
        if (lf & 1) high += cnt;
        rem -= cnt; cnt = per;
        u32 fb = white ? ((lf ^ (lf >> 3)) & 1) : (lf & 1);
        lf = (lf >> 1) | (fb << 15);
    }
    cnt -= rem; if (lf & 1) high += rem;
    c->cnt = cnt; sn_lfsr = lf;
    return ((s32)(high * 2 - PSG_STEP) * amp) >> 16;
}
static COLD void psg_reset(void)
{
    for (int i = 0; i < 8; i++) sn_reg[i] = (i & 1) ? 15 : 0;
    for (int c = 0; c < 4; c++) { sn_ch[c].cnt = 1 << 16; sn_ch[c].out = 1; psg_period(c); }
    sn_lfsr = 0x8000;
    for (int ch = 8; ch < 16; ch++) SCHANNEL_CR(ch) = 0;    /* (the DS's own PSG channels: unused) */
}

/* ---- the Z80's view ---- */
static inline u8 rom_rd(u32 ra) { return ra < S->rom_size ? S->rom[ra ^ 1] : 0xFF; }
static void zram_w(u16 a, u8 d)
{
    a &= 0x1FFF; zram[a] = d;
    if (a >= 0x1C00 && a < 0x1C40) S->zmirror[a - 0x1C00] = d;
}
static u8 z_rd(void *u, u16 a)
{
    (void)u;
    if (a < 0x4000) return zram[a & 0x1FFF];
    if (a < 0x6000) return 0;                                  /* YM2612 status: never busy */
    if (a >= 0x8000) return rom_rd((bank << 15) | (a & 0x7FFF));
    return 0xFF;
}
static void z_wr(void *u, u16 a, u8 d)
{
    (void)u;
    if (a < 0x4000) { zram_w(a, d); return; }
    if (a < 0x6000) { YM2612Write_(a & 3, d); return; }
    if (a < 0x6100) { bank = (bank >> 1) | ((u32)(d & 1) << 8); return; }
    if (a == 0x7F11) psg_write(d);
}
static u8 z_in(z80 *z, u8 p) { (void)z; (void)p; return 0xFF; }
static void z_out(z80 *z, u8 p, u8 v) { (void)z; (void)p; (void)v; }

static void z80_call(u16 addr)
{
    Z.sp = 0x1FF0 - 2; zram[Z.sp] = 0xFE; zram[Z.sp + 1] = 0xFF;   /* returns to 0xFFFE */
    Z.pc = addr;
#if !defined(PROF_YM) && !defined(PROF_K3)
    S->stats[5] += z80_run(&Z, 0xFFFE, 200000); S->stats[6]++;
#else
    z80_run(&Z, 0xFFFE, 200000);
#endif
}

/* ---- the driver's DAC loop ---- */
typedef struct { u32 addr; int len; } dch_t;
static dch_t dch[2];
static int dac_cur = 0x80;
static u32 dac_acc;
static void dac_silence(int c) { dch[c].addr = 0xFFFF0C55; dch[c].len = 4; }
static void dac_start(int c, int id)
{
    int t = 0xC5E + (id - 1) * 5;
    if (id < 1 || t + 4 >= 0x1C00) { dac_silence(c); return; }
    dch[c].addr = zram[t] | (zram[t + 1] << 8); dch[c].len = zram[t + 2] | (zram[t + 3] << 8);
    zram_w(c ? 0x1C2A : 0x1C24, zram[t + 4]);
    if (!dch[c].len) dac_silence(c);
}
static inline int dac_byte(int c)
{
    u8 b;
    if (dch[c].addr >> 16) b = zram[dch[c].addr & 0x1FFF];
    else b = rom_rd(0x180000 | ((u32)(zram[c ? 0x1C2A : 0x1C24] & 15) << 15) | (dch[c].addr & 0x7FFF));
    dch[c].addr++;
    if (--dch[c].len <= 0) {
        if (!(dch[c].addr >> 16)) {
            if (c == 0) zram_w(0x1C19, 0);
            else { zram_w(0x1C1B, 0); zram_w(0x1C40, zram[0x1C40] & ~4); }
        }
        dac_silence(c);
    }
    return b;
}
static void driver_commands(void)
{
    if (zram[0x1C1A]) { dac_silence(0); dac_silence(1); zram_w(0x1C40, zram[0x1C40] & ~4); zram_w(0x1C1A, 0); }
    if (zram[0x1C01]) { int id = zram[0x1C01]; zram_w(0x1C19, id); dac_start(0, id); zram_w(0x1C01, 0); }
    if (zram[0x1C02]) { zram_w(0x1C03, zram[0x1C02]); zram_w(0x1C1B, zram[0x1C02]); zram_w(0x1C40, zram[0x1C40] | 4); }
    if (zram[0x1C03]) { dac_start(1, zram[0x1C03]); zram_w(0x1C02, 0); zram_w(0x1C03, 0); }
}

/* ---- the 68k's writes ---- */
static int z_delay;                          /* the start-up delay loop is behind */
static COLD void z80_start(void)
{
    z80_init(&Z);
    Z.read_byte = z_rd; Z.write_byte = z_wr; Z.port_in = z_in; Z.port_out = z_out;
    z_boot = 1; z_on = 0; z_delay = 0;
}
static void boot_steps(int n)
{
    if (Z.pc != MAIN_LOOP) {
        if (!z_delay) {                          /* 0x0050: djnz $ inside a loop on C: skipped */
            n -= z80_run(&Z, 0x0050, n);
            if (Z.pc == 0x0050) { Z.b = 1; Z.c = 1; z_delay = 1; }
        }
        if (z_delay && n > 0) z80_run(&Z, MAIN_LOOP, n);
    }
    if (Z.pc == MAIN_LOOP) { z_boot = 0; z_on = 1; dac_silence(0); dac_silence(1); }
}
static void events(void)
{
    u32 rd = S->rd, wr = S->wr;
    while (rd != wr) {
        u32 e = S->ev[rd & (SND_RING - 1)]; rd++;
        u32 kind = e >> 24, a = (e >> 8) & 0xFFFF, v = e & 0xFF;
        if (kind == SND_EV_ZRAM) zram_w((u16)a, (u8)v);
        else if (kind == SND_EV_RESET) { if (!v) z_on = z_boot = 0; else if (!z_on && !z_boot) z80_start(); }
        else if (kind == SND_EV_PSG) psg_write(v);
    }
    S->rd = rd;
}

/* ---- rendering ---- */
/* the mix, at the FM low-pass's gain (CIC_G): both sides (with the PSG and the DAC), left only, right only */
static s32 mix[CHUNK * 3];
#define Z80_PER_SAMPLE_Q16 ((u32)(((u64)Z80_HZ << 16) / RATE_REAL))
#if (CIC_G & (CIC_G - 1)) == 0
#define FMS(x) ((x) >> __builtin_ctz(CIC_G))
#else
#define FMS(x) ((s32)(((s64)(x) * CIC_K) >> 16))
#endif
static void render_chunk(u32 pos)
{
    u16 ty = TIMER_DATA(2);
    YM2612UpdateOne_(mix, CHUNK, 1, 1);
    S->stats[2] += (u16)(TIMER_DATA(2) - ty);                  /* YM2612 */
#ifdef PROF_YM
    { extern u32 prof_ym[8]; S->stats[5] = prof_ym[0]; S->stats[6] = prof_ym[1]; S->stats[7] = prof_ym[2]; S->stats[9] = prof_ym[3]; S->stats[10] = prof_ym[4]; }
#endif
#ifdef PROF_MIX
    u16 tm0 = TIMER_DATA(2);
#endif
    /* the PSG and the DAC loop, each in its own pass, into the mix; then the clip and the copy to the
       playing buffer, two samples per 32-bit write */
#define AMPK(a) (int)(((u32)(a) << 16) / PSG_STEP)
    for (int c = 0; c < 3; c++) {
        const int vol = sn_reg[2 * c + 1];
        if (vol == 15) continue;
        sn_ch_t *ch = &sn_ch[c]; const int amp = AMPK(sn_amp[vol]), full = sn_amp[vol];
        for (int i = 0; i < CHUNK; i++) mix[i] += sn_tone(ch, amp, full) * CIC_G;
    }
    if (sn_reg[7] != 15) {
        const int a3 = AMPK(sn_amp[sn_reg[7]]);
        for (int i = 0; i < CHUNK; i++) mix[i] += sn_noise(a3) * CIC_G;
    }
    const u32 pan = ym2612.OPN.pan;
    int has_lr = 0;                                              /* an FM channel on one side only */
    for (int c = 0; c < 6; c++) { u32 p_ = (pan >> (2 * c)) & 3; if (p_ == 1 || p_ == 2) has_lr = 1; }
    if (z_on) {
        const int dacen = ym2612.dacen, dac_l = ym2612.REGS[0x1b6] & 0x80, dac_r = ym2612.REGS[0x1b6] & 0x40;
        s32 *dd = 0;                                             /* where the DAC goes: both sides, or one side's plane */
        if (dacen && dac_l && dac_r) dd = mix;
        else if (dacen && (dac_l || dac_r)) { dd = mix + (dac_l ? CHUNK : 2 * CHUNK); has_lr = 1; }
        u32 acc = dac_acc; int cur = dac_cur;
        for (int i = 0; i < CHUNK; i++) {
            acc += Z80_PER_SAMPLE_Q16;
            while (acc >= (DAC_STEP << 16)) {
                acc -= DAC_STEP << 16;
                int a = dac_byte(0), b = dac_byte(1);
                cur = (a + b) >> 1;
            }
            if (dd) dd[i] += ((cur - 0x80) << 6) * CIC_G;
        }
        dac_acc = acc; dac_cur = cur;
    }
    pos &= (BUFLEN - 1) & ~(u32)(CHUNK - 1);                     /* (CHUNK divides BUFLEN: never past its end) */
    u32 *w0 = (u32 *)(S->out[0] + pos), *w1 = (u32 *)(S->out[1] + pos);
#define CLIP16(v) if ((u32)((v) + 32768) > 65535) (v) = (v) < 0 ? -32768 : 32767
    if (has_lr) {
        for (int i = 0; i < CHUNK; i += 2) {
            s32 b0 = mix[i], b1 = mix[i + 1];
            s32 l0 = FMS(b0 + mix[CHUNK + i]), l1 = FMS(b1 + mix[CHUNK + i + 1]);
            s32 r0 = FMS(b0 + mix[2 * CHUNK + i]), r1 = FMS(b1 + mix[2 * CHUNK + i + 1]);
            CLIP16(l0); CLIP16(l1); CLIP16(r0); CLIP16(r1);
            w0[i >> 1] = (u16)l0 | ((u32)l1 << 16);
            w1[i >> 1] = (u16)r0 | ((u32)r1 << 16);
        }
    } else {
        for (int i = 0; i < CHUNK; i += 2) {
            s32 v0 = FMS(mix[i]), v1 = FMS(mix[i + 1]);
            CLIP16(v0); CLIP16(v1);
            w0[i >> 1] = w1[i >> 1] = (u16)v0 | ((u32)v1 << 16);
        }
    }
#ifdef PROF_MIX
    S->stats[9] += (u16)(TIMER_DATA(2) - tm0);
#endif
#ifdef PROF_K3
    { extern u32 prof_k3[4]; for (int k = 0; k < 4; k++) S->stats[5 + k] = prof_k3[k]; }
#endif
}

static u32 played(void)
{   /* samples played so far: timer 1 counts timer 0's overflows, one per sample */
    u32 t1 = TIMER_DATA(1);
    if (t1 < last_t1) played_hi += 0x10000;
    last_t1 = t1;
    return played_hi + t1;
}

static COLD void shared_handler(void *address, void *userdata)
{
    (void)userdata;
    snd_shared_t *p = (snd_shared_t *)address;
    if (p && p->magic == SND_MAGIC) S = p;
}

COLD void snd_init(void)
{
    fifoSetAddressHandler(FIFO_USER_01, shared_handler, 0);
}

static int started;
static COLD void start_output(void)
{
    YM2612Init_(7670453, YM_RATE, 0);
    memset(zram, 0, sizeof(zram));
    dac_silence(0); dac_silence(1);
    psg_reset();
    memset(S->out, 0, sizeof(S->out));
    u16 st = (u16)(0x10000 - SND_TICKS);
    u32 n = 0x10000 - st;                                      /* 16.76 MHz ticks per sample */
    for (int c = 0; c < 2; c++) {
        SCHANNEL_CR(c) = 0;
        SCHANNEL_SOURCE(c) = (u32)S->out[c];
        SCHANNEL_REPEAT_POINT(c) = 0;
        SCHANNEL_LENGTH(c) = BUFLEN * 2 / 4;
        SCHANNEL_TIMER(c) = st;
    }
    TIMER_CR(0) = 0; TIMER_CR(1) = 0;
    TIMER_DATA(0) = (u16)(0x10000 - 2 * n);                    /* 33.51 MHz: twice the sound clock */
    TIMER_DATA(1) = 0;
    int irq = enterCriticalSection();
    SCHANNEL_CR(0) = SCHANNEL_ENABLE | SOUND_REPEAT | SOUND_FORMAT_16BIT | SOUND_PAN(0) | 127;
    SCHANNEL_CR(1) = SCHANNEL_ENABLE | SOUND_REPEAT | SOUND_FORMAT_16BIT | SOUND_PAN(127) | 127;
    TIMER_CR(1) = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(0) = TIMER_ENABLE | TIMER_DIV_1;
    TIMER_DATA(2) = 0; TIMER_CR(2) = TIMER_ENABLE | TIMER_DIV_64;   /* load measure */
    leaveCriticalSection(irq);
    played_hi = 0; last_t1 = 0; written = LEAD;               /* the first LEAD samples: silence */
    started = 1; S->ready = 1;
}

/* the FM's computations follow the load, measured over ~0.36 s windows of rendering: above 86% busy,
   one channel fewer at the chip's rate (the least bright goes to one computation per output sample;
   all of them at once when the buffer runs low); under 70%, one more (a try: as each channel only takes
   what its sound needs, the cost is not known in advance). After a step down, ~3 s before a try. */
static u32 w_busy, w_smp, osr_hold;
static u8 osr_lows, osr_downs, osr_ups;   /* (diagnostics: the changes, by cause) */
static void osr_window(void)
{
    u32 f1000 = (u32)(((u64)w_busy * 64 * 1000) / ((u64)w_smp * CYC_PER_SAMPLE));
    if (osr_hold) osr_hold--;
#ifdef TEST_OSR5	/* (test builds: no change, to measure the load) */
    if (0) {}
#else
    if (f1000 > 860 && ym_full > 0) { ym_full--; osr_hold = 8; if (osr_downs < 255) osr_downs++; }
#endif   /* (then ~3 s before a try) */
    else if (!osr_hold && ym_full < 6 && f1000 < 700) { ym_full++; osr_hold = 3; if (osr_ups < 255) osr_ups++; }
    S->stats[14] = ym_full | osr_lows << 8 | osr_downs << 16 | osr_ups << 24; S->stats[15] = f1000;
    w_busy = w_smp = 0;
}

void snd_poll(void)
{
    if (!S) return;
    if (!started) { start_output(); S->stats[12] = LEAD; }
    u32 now = played();
    s32 lead = (s32)(written - now);
    if (lead < (s32)S->stats[12]) S->stats[12] = lead < 0 ? 0 : lead;  /* (diagnostics: the lowest lead seen, */
    if (lead < 0) S->stats[13]++;                                       /*  and the times the buffer ran dry) */
    if (-lead > BUFLEN / 2) { written = (now + 64 + CHUNK - 1) & ~(u32)(CHUNK - 1); S->stats[4]++; }   /* fell far behind: skip ahead */
    /* (to a whole chunk: a chunk written from anywhere else would run past the end of the playing
       buffer, over what follows it in main RAM: the MD's state) */
#ifndef TEST_OSR5
    if (lead < LEAD / 4 && z_on && ym_full > 0 && !osr_hold) { ym_full = 0; osr_hold = 3; if (osr_lows < 255) osr_lows++; }
#endif   /* running low */
    while ((s32)(written - now) < LEAD) {
        u16 t0 = TIMER_DATA(2);
        events();
        if (z_boot) {                                       /* the driver's start-up: in slices, up to ~1/3 of a chunk's time */
            u16 tb = TIMER_DATA(2);
            do boot_steps(200); while (z_boot && (u16)(TIMER_DATA(2) - tb) < (u16)(CHUNK * CYC_PER_SAMPLE / 64 / 3));
        }
        u16 tz = TIMER_DATA(2);
        if (z_on) { driver_commands(); if (zram[0x1C3F]) z80_call(0x0038); }
        u16 tr = TIMER_DATA(2);
        S->stats[3] += (u16)(tr - tz);                          /* Z80 tick handler */
        render_chunk(written);
        written += CHUNK;
        u16 t1 = TIMER_DATA(2);
        S->stats[0] += (u16)(t1 - t0); S->stats[1] += CHUNK;   /* busy time (units of 64 cycles), samples */
        w_busy += (u16)(t1 - t0); w_smp += CHUNK;
        if (w_smp >= 6400) osr_window();
    }
#if !defined(PROF_YM) && !defined(PROF_MIX)
    for (int i = 0; i < 4; i++) S->stats[8 + i] = sn_reg[2 * i] | (u32)sn_reg[2 * i + 1] << 16;   /* (diagnostics) */
#endif
}
