/*
** This is a bunch of remains of original fm.c from MAME project. All stuff
** unrelated to ym2612 was removed, multiple chip support was removed,
** some parts of code were slightly rewritten and tied to the emulator.
**
** SSG-EG was also removed, because it's rarely used, Sega2.doc even does not
** document it ("proprietary") and tells to write 0 to SSG-EG control register.
**
** updated with fixes from mame 0.216 (file version 1.5.1) (kub)
** SSG-EG readded from GenPlus (kub)
*/

/*
**
** File: fm.c -- software implementation of Yamaha FM sound generator
**
** Copyright (C) 2001, 2002, 2003 Jarek Burczynski (bujar at mame dot net)
** Copyright (C) 1998 Tatsuyuki Satoh , MultiArcadeMachineEmulator development
**
** Version 1.4 (final beta)
**
*/

/*
** History:
**
** 03-08-2003 Jarek Burczynski:
**  - fixed YM2608 initial values (after the reset)
**  - fixed flag and irqmask handling (YM2608)
**  - fixed BUFRDY flag handling (YM2608)
**
** 14-06-2003 Jarek Burczynski:
**  - implemented all of the YM2608 status register flags
**  - implemented support for external memory read/write via YM2608
**  - implemented support for deltat memory limit register in YM2608 emulation
**
** 22-05-2003 Jarek Burczynski:
**  - fixed LFO PM calculations (copy&paste bugfix)
**
** 08-05-2003 Jarek Burczynski:
**  - fixed SSG support
**
** 22-04-2003 Jarek Burczynski:
**  - implemented 100% correct LFO generator (verified on real YM2610 and YM2608)
**
** 15-04-2003 Jarek Burczynski:
**  - added support for YM2608's register 0x110 - status mask
**
** 01-12-2002 Jarek Burczynski:
**  - fixed register addressing in YM2608, YM2610, YM2610B chips. (verified on real YM2608)
**    The addressing patch used for early Neo-Geo games can be removed now.
**
** 26-11-2002 Jarek Burczynski, Nicola Salmoria:
**  - recreated YM2608 ADPCM ROM using data from real YM2608's output which leads to:
**  - added emulation of YM2608 drums.
**  - output of YM2608 is two times lower now - same as YM2610 (verified on real YM2608)
**
** 16-08-2002 Jarek Burczynski:
**  - binary exact Envelope Generator (verified on real YM2203);
**    identical to YM2151
**  - corrected 'off by one' error in feedback calculations (when feedback is off)
**  - corrected connection (algorithm) calculation (verified on real YM2203 and YM2610)
**
** 18-12-2001 Jarek Burczynski:
**  - added SSG-EG support (verified on real YM2203)
**
** 12-08-2001 Jarek Burczynski:
**  - corrected ym_sin_tab and ym_tl_tab data (verified on real chip)
**  - corrected feedback calculations (verified on real chip)
**  - corrected phase generator calculations (verified on real chip)
**  - corrected envelope generator calculations (verified on real chip)
**  - corrected FM volume level (YM2610 and YM2610B).
**  - changed YMxxxUpdateOne() functions (YM2203, YM2608, YM2610, YM2610B, YM2612) :
**    this was needed to calculate YM2610 FM channels output correctly.
**    (Each FM channel is calculated as in other chips, but the output of the channel
**    gets shifted right by one *before* sending to accumulator. That was impossible to do
**    with previous implementation).
**
** 23-07-2001 Jarek Burczynski, Nicola Salmoria:
**  - corrected YM2610 ADPCM type A algorithm and tables (verified on real chip)
**
** 11-06-2001 Jarek Burczynski:
**  - corrected end of sample bug in ADPCMA_calc_cha().
**    Real YM2610 checks for equality between current and end addresses (only 20 LSB bits).
**
** 08-12-98 hiro-shi:
** rename ADPCMA -> ADPCMB, ADPCMB -> ADPCMA
** move ROM limit check.(CALC_CH? -> 2610Write1/2)
** test program (ADPCMB_TEST)
** move ADPCM A/B end check.
** ADPCMB repeat flag(no check)
** change ADPCM volume rate (8->16) (32->48).
**
** 09-12-98 hiro-shi:
** change ADPCM volume. (8->16, 48->64)
** replace ym2610 ch0/3 (YM-2610B)
** change ADPCM_SHIFT (10->8) missing bank change 0x4000-0xffff.
** add ADPCM_SHIFT_MASK
** change ADPCMA_DECODE_MIN/MAX.
*/




/************************************************************************/
/*    comment of hiro-shi(Hiromitsu Shioya)                             */
/*    YM2610(B) = OPN-B                                                 */
/*    YM2610  : PSG:3ch FM:4ch ADPCM(18.5KHz):6ch DeltaT ADPCM:1ch      */
/*    YM2610B : PSG:3ch FM:6ch ADPCM(18.5KHz):6ch DeltaT ADPCM:1ch      */
/************************************************************************/

//#include <stdio.h>

#include <assert.h>
#include <string.h>


/* (OutRunners DS: chan_render_loop is the oversampling C renderer below, not PicoDrive's assembly) */
#include "pico_int.h"
#include "ym2612.h"

#ifndef EXTERNAL_YM2612
#include <stdlib.h>
// let it be 1 global to simplify things
YM2612 ym2612;

#else
extern YM2612 *ym2612_940;
#define ym2612 (*ym2612_940)

#endif

/* memset32: pico_int.h */


#ifndef __GNUC__
#pragma warning (disable:4100) // unreferenced formal parameter
#pragma warning (disable:4244)
#pragma warning (disable:4245) // signed/unsigned in conversion
#pragma warning (disable:4710)
#pragma warning (disable:4018) // signed/unsigned
#endif

#ifndef INLINE
#define INLINE __inline
#endif

#ifndef M_PI
#define M_PI    3.14159265358979323846
#endif


/* globals */

#define FREQ_SH			16  /* 16.16 fixed point (frequency calculations) */
#define EG_SH			16  /* 16.16 fixed point (envelope generator timing) */
#define LFO_SH			24  /*  8.24 fixed point (LFO calculations)       */

#define ENV_BITS		10
#define ENV_LEN			(1<<ENV_BITS)
#define ENV_STEP		(128.0/ENV_LEN)

#define MAX_ATT_INDEX	(ENV_LEN-1) /* 1023 */
#define MIN_ATT_INDEX	(0)			/* 0 */

#define EG_ATT			4
#define EG_DEC			3
#define EG_SUS			2
#define EG_REL			1
#define EG_OFF			0

#define SIN_BITS		10
#define SIN_LEN			(1<<SIN_BITS)
#define SIN_MASK		(SIN_LEN-1)

#define TL_RES_LEN		(256) /* 8 bits addressing (real chip) */

#define EG_TIMER_OVERFLOW (3*(1<<EG_SH)) /* envelope generator timer overflows every 3 samples (on real chip) */

/*  TL_TAB_LEN is calculated as:
*   13 - sinus amplitude bits     (Y axis)
*   2  - sinus sign bit           (Y axis)
*   TL_RES_LEN - sinus resolution (X axis)
*/
//#define TL_TAB_LEN (13*2*TL_RES_LEN)
#define TL_TAB_LEN (13*2*TL_RES_LEN)   /* (the big combined table is not used) */

/* ~3K wasted but oh well */
/* ym_tl_tab2, ym_sin_tab: precomputed (ym_tables.h), no maths library on the ARM7 */

#define ENV_QUIET		(2*13*TL_RES_LEN/8)

/* sin waveform table in 'decibel' scale (use only period/4 values) */
#include "ym_tables.h"
/* (code run rarely: kept in main RAM, with the ARM7 start-up code, to leave the fast IWRAM to the
   rendering) */
#define COLD __attribute__((section(".crt0"), noinline))


static int ym_init_tab;

/* sustain level table (3dB per step) */
/* bit0, bit1, bit2, bit3, bit4, bit5, bit6 */
/* 1,    2,    4,    8,    16,   32,   64   (value)*/
/* 0.75, 1.5,  3,    6,    12,   24,   48   (dB)*/

/* 0 - 15: 0, 3, 6, 9,12,15,18,21,24,27,30,33,36,39,42,93 (dB)*/
#define SC(db) (UINT32) ( db * (4.0/ENV_STEP) )
static const UINT32 sl_table[16]={
 SC( 0),SC( 1),SC( 2),SC(3 ),SC(4 ),SC(5 ),SC(6 ),SC( 7),
 SC( 8),SC( 9),SC(10),SC(11),SC(12),SC(13),SC(14),SC(31)
};
#undef SC


#if 0
#define RATE_STEPS (8)
static const UINT8 eg_inc[19*RATE_STEPS]={

/*cycle:0 1  2 3  4 5  6 7*/

/* 0 */ 0,1, 0,1, 0,1, 0,1, /* rates 00..11 0 (increment by 0 or 1) */
/* 1 */ 0,1, 0,1, 1,1, 0,1, /* rates 00..11 1 */
/* 2 */ 0,1, 1,1, 0,1, 1,1, /* rates 00..11 2 */
/* 3 */ 0,1, 1,1, 1,1, 1,1, /* rates 00..11 3 */

/* 4 */ 1,1, 1,1, 1,1, 1,1, /* rate 12 0 (increment by 1) */
/* 5 */ 1,1, 1,2, 1,1, 1,2, /* rate 12 1 */
/* 6 */ 1,2, 1,2, 1,2, 1,2, /* rate 12 2 */
/* 7 */ 1,2, 2,2, 1,2, 2,2, /* rate 12 3 */

/* 8 */ 2,2, 2,2, 2,2, 2,2, /* rate 13 0 (increment by 2) */
/* 9 */ 2,2, 2,4, 2,2, 2,4, /* rate 13 1 */
/*10 */ 2,4, 2,4, 2,4, 2,4, /* rate 13 2 */
/*11 */ 2,4, 4,4, 2,4, 4,4, /* rate 13 3 */

/*12 */ 4,4, 4,4, 4,4, 4,4, /* rate 14 0 (increment by 4) */
/*13 */ 4,4, 4,8, 4,4, 4,8, /* rate 14 1 */
/*14 */ 4,8, 4,8, 4,8, 4,8, /* rate 14 2 */
/*15 */ 4,8, 8,8, 4,8, 8,8, /* rate 14 3 */

/*16 */ 8,8, 8,8, 8,8, 8,8, /* rates 15 0, 15 1, 15 2, 15 3 (increment by 8) */
/*17 */ 16,16,16,16,16,16,16,16, /* rates 15 2, 15 3 for attack */
/*18 */ 0,0, 0,0, 0,0, 0,0, /* infinity rates for attack and decay(s) */
};
#endif


#define PACK(a0,a1,a2,a3,a4,a5,a6,a7) ((a7<<21)|(a6<<18)|(a5<<15)|(a4<<12)|(a3<<9)|(a2<<6)|(a1<<3)|(a0<<0))
static const UINT32 eg_inc_pack[19] =
{
/* 0 */ PACK(0,1,0,1,0,1,0,1), /* rates 00..11 0 (increment by 0 or 1) */
/* 1 */ PACK(0,1,0,1,1,1,0,1), /* rates 00..11 1 */
/* 2 */ PACK(0,1,1,1,0,1,1,1), /* rates 00..11 2 */
/* 3 */ PACK(0,1,1,1,1,1,1,1), /* rates 00..11 3 */

/* 4 */ PACK(1,1,1,1,1,1,1,1), /* rate 12 0 (increment by 1) */
/* 5 */ PACK(1,1,1,2,1,1,1,2), /* rate 12 1 */
/* 6 */ PACK(1,2,1,2,1,2,1,2), /* rate 12 2 */
/* 7 */ PACK(1,2,2,2,1,2,2,2), /* rate 12 3 */

/* 8 */ PACK(2,2,2,2,2,2,2,2), /* rate 13 0 (increment by 2) */
/* 9 */ PACK(2,2,2,3,2,2,2,3), /* rate 13 1 */
/*10 */ PACK(2,3,2,3,2,3,2,3), /* rate 13 2 */
/*11 */ PACK(2,3,3,3,2,3,3,3), /* rate 13 3 */

/*12 */ PACK(3,3,3,3,3,3,3,3), /* rate 14 0 (increment by 4) */
/*13 */ PACK(3,3,3,4,3,3,3,4), /* rate 14 1 */
/*14 */ PACK(3,4,3,4,3,4,3,4), /* rate 14 2 */
/*15 */ PACK(3,4,4,4,3,4,4,4), /* rate 14 3 */

/*16 */ PACK(4,4,4,4,4,4,4,4), /* rates 15 0, 15 1, 15 2, 15 3 (increment by 8) */
/*17 */ PACK(5,5,5,5,5,5,5,5), /* rates 15 2, 15 3 for attack */
/*18 */ PACK(0,0,0,0,0,0,0,0), /* infinity rates for attack and decay(s) */
};


//#define O(a) (a*RATE_STEPS)
#define O(a) a

/*note that there is no O(17) in this table - it's directly in the code */
static const UINT8 eg_rate_select[32+64+32]={	/* Envelope Generator rates (32 + 64 rates + 32 RKS) */
/* 32 infinite time rates */
O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),

/* rates 00-11 */
O(18),O(18),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),
O( 0),O( 1),O( 2),O( 3),

/* rate 12 */
O( 4),O( 5),O( 6),O( 7),

/* rate 13 */
O( 8),O( 9),O(10),O(11),

/* rate 14 */
O(12),O(13),O(14),O(15),

/* rate 15 */
O(16),O(16),O(16),O(16),

/* 32 dummy rates (same as 15 3) */
O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16)

};
#undef O

/*rate  0,    1,    2,   3,   4,   5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15*/
/*shift 11,   10,   9,   8,   7,   6,  5,  4,  3,  2, 1,  0,  0,  0,  0,  0 */
/*mask  2047, 1023, 511, 255, 127, 63, 31, 15, 7,  3, 1,  0,  0,  0,  0,  0 */

#define O(a) (a*1)
static const UINT8 eg_rate_shift[32+64+32]={	/* Envelope Generator counter shifts (32 + 64 rates + 32 RKS) */
/* 32 infinite time rates */
O(11),O(11),O(11),O(11),O(11),O(11),O(11),O(11),
O(11),O(11),O(11),O(11),O(11),O(11),O(11),O(11),
O(11),O(11),O(11),O(11),O(11),O(11),O(11),O(11),
O(11),O(11),O(11),O(11),O(11),O(11),O(11),O(11),

/* rates 00-11 */
O(11),O(11),O(11),O(11),
O(10),O(10),O(10),O(10),
O( 9),O( 9),O( 9),O( 9),
O( 8),O( 8),O( 8),O( 8),
O( 7),O( 7),O( 7),O( 7),
O( 6),O( 6),O( 6),O( 6),
O( 5),O( 5),O( 5),O( 5),
O( 4),O( 4),O( 4),O( 4),
O( 3),O( 3),O( 3),O( 3),
O( 2),O( 2),O( 2),O( 2),
O( 1),O( 1),O( 1),O( 1),
O( 0),O( 0),O( 0),O( 0),

/* rate 12 */
O( 0),O( 0),O( 0),O( 0),

/* rate 13 */
O( 0),O( 0),O( 0),O( 0),

/* rate 14 */
O( 0),O( 0),O( 0),O( 0),

/* rate 15 */
O( 0),O( 0),O( 0),O( 0),

/* 32 dummy rates (same as 15 3) */
O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0)

};
#undef O

static const UINT8 dt_tab[4 * 32]={
/* this is YM2151 and YM2612 phase increment data (in 10.10 fixed point format)*/
/* FD=0 */
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
/* FD=1 */
	0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2,
	2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8,
/* FD=2 */
	1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5,
	5, 6, 6, 7, 8, 8, 9,10,11,12,13,14,16,16,16,16,
/* FD=3 */
	2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7,
	8 ,8, 9,10,11,12,13,14,16,17,19,20,22,22,22,22
};


/* OPN key frequency number -> key code follow table */
/* fnum higher 4bit -> keycode lower 2bit */
static const UINT8 opn_fktable[16] = {0,0,0,0,0,0,0,1,2,3,3,3,3,3,3,3};


/* 8 LFO speed parameters */
/* each value represents number of samples that one LFO level will last for */
static const UINT32 lfo_samples_per_step[8] = {108, 77, 71, 67, 62, 44, 8, 5};



/*There are 4 different LFO AM depths available, they are:
  0 dB, 1.4 dB, 5.9 dB, 11.8 dB
  Here is how it is generated (in EG steps):

  11.8 dB = 0, 2, 4, 6, 8, 10,12,14,16...126,126,124,122,120,118,....4,2,0
   5.9 dB = 0, 1, 2, 3, 4, 5, 6, 7, 8....63, 63, 62, 61, 60, 59,.....2,1,0
   1.4 dB = 0, 0, 0, 0, 1, 1, 1, 1, 2,...15, 15, 15, 15, 14, 14,.....0,0,0

  (1.4 dB is loosing precision as you can see)

  It's implemented as generator from 0..126 with step 2 then a shift
  right N times, where N is:
    8 for 0 dB
    3 for 1.4 dB
    1 for 5.9 dB
    0 for 11.8 dB
*/
static const UINT8 lfo_ams_depth_shift[4] = {8, 3, 1, 0};



/*There are 8 different LFO PM depths available, they are:
  0, 3.4, 6.7, 10, 14, 20, 40, 80 (cents)

  Modulation level at each depth depends on F-NUMBER bits: 4,5,6,7,8,9,10
  (bits 8,9,10 = FNUM MSB from OCT/FNUM register)

  Here we store only first quarter (positive one) of full waveform.
  Full table (lfo_pm_table) containing all 128 waveforms is build
  at run (init) time.

  One value in table below represents 4 (four) basic LFO steps
  (1 PM step = 4 AM steps).

  For example:
   at LFO SPEED=0 (which is 108 samples per basic LFO step)
   one value from "lfo_pm_output" table lasts for 432 consecutive
   samples (4*108=432) and one full LFO waveform cycle lasts for 13824
   samples (32*432=13824; 32 because we store only a quarter of whole
            waveform in the table below)
*/
static const UINT8 lfo_pm_output[7*8][8]={ /* 7 bits meaningful (of F-NUMBER), 8 LFO output levels per one depth (out of 32), 8 LFO depths */
/* FNUM BIT 4: 000 0001xxxx */
/* DEPTH 0 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 1 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 2 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 3 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 4 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 5 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 6 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 7 */ {0,   0,   0,   0,   1,   1,   1,   1},

/* FNUM BIT 5: 000 0010xxxx */
/* DEPTH 0 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 1 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 2 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 3 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 4 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 5 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 6 */ {0,   0,   0,   0,   1,   1,   1,   1},
/* DEPTH 7 */ {0,   0,   1,   1,   2,   2,   2,   3},

/* FNUM BIT 6: 000 0100xxxx */
/* DEPTH 0 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 1 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 2 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 3 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 4 */ {0,   0,   0,   0,   0,   0,   0,   1},
/* DEPTH 5 */ {0,   0,   0,   0,   1,   1,   1,   1},
/* DEPTH 6 */ {0,   0,   1,   1,   2,   2,   2,   3},
/* DEPTH 7 */ {0,   0,   2,   3,   4,   4,   5,   6},

/* FNUM BIT 7: 000 1000xxxx */
/* DEPTH 0 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 1 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 2 */ {0,   0,   0,   0,   0,   0,   1,   1},
/* DEPTH 3 */ {0,   0,   0,   0,   1,   1,   1,   1},
/* DEPTH 4 */ {0,   0,   0,   1,   1,   1,   1,   2},
/* DEPTH 5 */ {0,   0,   1,   1,   2,   2,   2,   3},
/* DEPTH 6 */ {0,   0,   2,   3,   4,   4,   5,   6},
/* DEPTH 7 */ {0,   0,   4,   6,   8,   8, 0xa, 0xc},

/* FNUM BIT 8: 001 0000xxxx */
/* DEPTH 0 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 1 */ {0,   0,   0,   0,   1,   1,   1,   1},
/* DEPTH 2 */ {0,   0,   0,   1,   1,   1,   2,   2},
/* DEPTH 3 */ {0,   0,   1,   1,   2,   2,   3,   3},
/* DEPTH 4 */ {0,   0,   1,   2,   2,   2,   3,   4},
/* DEPTH 5 */ {0,   0,   2,   3,   4,   4,   5,   6},
/* DEPTH 6 */ {0,   0,   4,   6,   8,   8, 0xa, 0xc},
/* DEPTH 7 */ {0,   0,   8, 0xc,0x10,0x10,0x14,0x18},

/* FNUM BIT 9: 010 0000xxxx */
/* DEPTH 0 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 1 */ {0,   0,   0,   0,   2,   2,   2,   2},
/* DEPTH 2 */ {0,   0,   0,   2,   2,   2,   4,   4},
/* DEPTH 3 */ {0,   0,   2,   2,   4,   4,   6,   6},
/* DEPTH 4 */ {0,   0,   2,   4,   4,   4,   6,   8},
/* DEPTH 5 */ {0,   0,   4,   6,   8,   8, 0xa, 0xc},
/* DEPTH 6 */ {0,   0,   8, 0xc,0x10,0x10,0x14,0x18},
/* DEPTH 7 */ {0,   0,0x10,0x18,0x20,0x20,0x28,0x30},

/* FNUM BIT10: 100 0000xxxx */
/* DEPTH 0 */ {0,   0,   0,   0,   0,   0,   0,   0},
/* DEPTH 1 */ {0,   0,   0,   0,   4,   4,   4,   4},
/* DEPTH 2 */ {0,   0,   0,   4,   4,   4,   8,   8},
/* DEPTH 3 */ {0,   0,   4,   4,   8,   8, 0xc, 0xc},
/* DEPTH 4 */ {0,   0,   4,   8,   8,   8, 0xc,0x10},
/* DEPTH 5 */ {0,   0,   8, 0xc,0x10,0x10,0x14,0x18},
/* DEPTH 6 */ {0,   0,0x10,0x18,0x20,0x20,0x28,0x30},
/* DEPTH 7 */ {0,   0,0x20,0x30,0x40,0x40,0x50,0x60},

};

/* all 128 LFO PM waveforms */
/* (DS ARM7: the 128 KB lfo_pm_table is computed on demand) */
static INT32 lfo_pm_val(UINT32 idx)
{
	UINT32 fnum = idx >> 8, depth = (idx >> 5) & 7, s = idx & 31, step, b;
	INT32 value = 0;
	step = (s & 8) ? ((s & 7) ^ 7) : (s & 7);
	for (b = 0; b < 7; b++) if (fnum & (1 << b)) value += lfo_pm_output[b * 8 + depth][step];
	return (s & 16) ? -value : value;
}

/* there are 2048 FNUMs that can be generated using FNUM/BLK registers
	but LFO works with one more bit of a precision so we really need 4096 elements */
/* (DS ARM7: fn_table[i] = i * 2048 * freqbase, computed: K = 16.16 fixed point) */
static UINT32 fn_K_int, fn_K_frac;
static inline UINT32 fn_val(UINT32 i) { return i * fn_K_int + ((i * fn_K_frac) >> 16); }

/* register number to channel number , slot offset */
#define OPN_CHAN(N) (N&3)
#define OPN_SLOT(N) ((N>>2)&3)

/* slot number */
#define SLOT1 0
#define SLOT2 2
#define SLOT3 1
#define SLOT4 3


/* OPN Mode Register Write */
static INLINE void set_timers( int v )
{
	/* b7 = CSM MODE */
	/* b6 = 3 slot mode */
	/* b5 = reset b */
	/* b4 = reset a */
	/* b3 = timer enable b */
	/* b2 = timer enable a */
	/* b1 = load b */
	/* b0 = load a */
	ym2612.OPN.ST.mode = v;

	/* reset Timer b flag */
	if( v & 0x20 )
		ym2612.OPN.ST.status &= ~2;

	/* reset Timer a flag */
	if( v & 0x10 )
		ym2612.OPN.ST.status &= ~1;
}

static INLINE void recalc_volout(FM_SLOT *SLOT)
{
	INT16 vol_out = SLOT->volume;
	if ((SLOT->ssg&0x0c) == 0x0c)
		vol_out = (0x200 - vol_out) & MAX_ATT_INDEX;
	SLOT->vol_out = vol_out + SLOT->tl;
}

static UINT8 ch_keyon[6];	/* (DS: a key-on since the channel's last chunk, see ch_judge) */
static INLINE void FM_KEYON(int c , int s )
{
	FM_SLOT *SLOT = &ym2612.CH[c].SLOT[s];
	if( !SLOT->key )
	{
		SLOT->key = 1;
		ch_keyon[c] = 1;
		SLOT->phase = 0;		/* restart Phase Generator */
		SLOT->ssg ^= SLOT->ssgn;
		SLOT->ssgn = 0;
		SLOT->state = (SLOT->sl == MIN_ATT_INDEX) ? EG_SUS : EG_DEC;
		if (SLOT->ar_ksr < 32+62) {
			if (SLOT->volume > MIN_ATT_INDEX) SLOT->state = EG_ATT;
		} else {
			SLOT->volume = MIN_ATT_INDEX;
		}
		recalc_volout(SLOT);
		ym2612.slot_mask |= (1<<s) << (c*4);
	}
}

static INLINE void FM_KEYOFF(int c , int s )
{
	FM_SLOT *SLOT = &ym2612.CH[c].SLOT[s];
	if( SLOT->key )
	{
		SLOT->key = 0;
		if (SLOT->state>EG_REL) {
			SLOT->state = EG_REL;/* phase -> Release */
			if (SLOT->ssg&0x08) {
				if (SLOT->ssg&0x04)
					SLOT->volume = (0x200 - SLOT->volume);
				if (SLOT->volume >= 0x200) {
					SLOT->volume = MAX_ATT_INDEX;
					SLOT->state  = EG_OFF;
				}
			}
		}
		SLOT->vol_out = SLOT->volume + SLOT->tl;
	}
}


/* set detune & multiple */
static INLINE void set_det_mul(FM_CH *CH, FM_SLOT *SLOT, int v)
{
	SLOT->mul = (v&0x0f)? (v&0x0f)*2 : 1;
	SLOT->DT  = ym2612.OPN.ST.dt_tab[(v>>4)&7];
	CH->SLOT[SLOT1].Incr=-1;
}

/* set total level */
static INLINE void set_tl(FM_SLOT *SLOT, int v)
{
	SLOT->tl = (v&0x7f)<<(ENV_BITS-7); /* 7bit TL */
	if (SLOT->state > EG_REL)
		recalc_volout(SLOT);
}

/* set attack rate & key scale  */
static INLINE void set_ar_ksr(FM_CH *CH, FM_SLOT *SLOT, int v)
{
	UINT8 old_KSR = SLOT->KSR;
	int eg_sh_ar, eg_sel_ar;

	SLOT->ar = (v&0x1f) ? 32 + ((v&0x1f)<<1) : 0;
	SLOT->ar_ksr = SLOT->ar + SLOT->ksr;

	SLOT->KSR = 3-(v>>6);
	if (SLOT->KSR != old_KSR)
	{
		CH->SLOT[SLOT1].Incr=-1;
	}

	/* refresh Attack rate */
	if ((SLOT->ar_ksr) < 32+62)
	{
		eg_sh_ar  = eg_rate_shift [SLOT->ar_ksr];
		eg_sel_ar = eg_rate_select[SLOT->ar_ksr];
	}
	else
	{
		eg_sh_ar  = 0;
		eg_sel_ar = 18;
	}

	SLOT->eg_pack_ar = eg_inc_pack[eg_sel_ar] | (eg_sh_ar<<24);
}

/* set decay rate */
static INLINE void set_dr(FM_SLOT *SLOT, int v)
{
	int eg_sh_d1r, eg_sel_d1r;

	SLOT->d1r = (v&0x1f) ? 32 + ((v&0x1f)<<1) : 0;

	eg_sh_d1r = eg_rate_shift [SLOT->d1r + SLOT->ksr];
	eg_sel_d1r= eg_rate_select[SLOT->d1r + SLOT->ksr];

	SLOT->eg_pack_d1r = eg_inc_pack[eg_sel_d1r] | (eg_sh_d1r<<24);
}

/* set sustain rate */
static INLINE void set_sr(FM_SLOT *SLOT, int v)
{
	int eg_sh_d2r, eg_sel_d2r;

	SLOT->d2r = (v&0x1f) ? 32 + ((v&0x1f)<<1) : 0;

	eg_sh_d2r = eg_rate_shift [SLOT->d2r + SLOT->ksr];
	eg_sel_d2r= eg_rate_select[SLOT->d2r + SLOT->ksr];

	SLOT->eg_pack_d2r = eg_inc_pack[eg_sel_d2r] | (eg_sh_d2r<<24);
}

/* set release rate */
static INLINE void set_sl_rr(FM_SLOT *SLOT, int v)
{
	int eg_sh_rr, eg_sel_rr;

	SLOT->sl = sl_table[ v>>4 ];

	if (SLOT->state == EG_DEC && (SLOT->volume >= (INT32)(SLOT->sl)))
		SLOT->state = EG_SUS;

	SLOT->rr  = 34 + ((v&0x0f)<<2);

	eg_sh_rr  = eg_rate_shift [SLOT->rr  + SLOT->ksr];
	eg_sel_rr = eg_rate_select[SLOT->rr  + SLOT->ksr];

	SLOT->eg_pack_rr = eg_inc_pack[eg_sel_rr] | (eg_sh_rr<<24);
}



static INLINE signed int op_calc(UINT32 phase, unsigned int env, signed int pm)
{
	int ret, sin = (phase>>16) + (pm>>1);
	int neg = sin & 0x200;
	if (sin & 0x100) sin ^= 0xff;
	sin&=0xff;
	env&=~1;

	// this was already checked
	// if (env >= ENV_QUIET) // 384
	//	return 0;

	{ int p = (env<<2) + ym_sin_tab[sin];        /* small tables: sin (256) + tl (13x256) */
	  ret = p >= 13*TL_RES_LEN ? 0 : ym_tl_tab2[p]; }

	return neg ? -ret : ret;
}

static INLINE signed int op_calc1(UINT32 phase, unsigned int env, signed int pm)
{
	int ret, sin = (phase+pm)>>16;
	int neg = sin & 0x200;
	if (sin & 0x100) sin ^= 0xff;
	sin&=0xff;
	env&=~1;

	// if (env >= ENV_QUIET) // 384
	//	return 0;

	{ int p = (env<<2) + ym_sin_tab[sin];        /* small tables: sin (256) + tl (13x256) */
	  ret = p >= 13*TL_RES_LEN ? 0 : ym_tl_tab2[p]; }

	return neg ? -ret : ret;
}

#if !defined(_ASM_YM2612_C) || defined(EXTERNAL_YM2612)
/* advance LFO to next sample */
static INLINE int advance_lfo(int lfo_ampm, UINT32 lfo_cnt_old, UINT32 lfo_cnt)
{
	UINT8 pos;
	UINT8 prev_pos;

	prev_pos = (lfo_cnt_old >> LFO_SH) & 127;

	pos = (lfo_cnt >> LFO_SH) & 127;

	/* update AM when LFO output changes */

	if (prev_pos != pos)
	{
		lfo_ampm &= 0xff;
		/* triangle (inverted) */
		/* AM: 0 to 126 step +2, 126 to 0 step -2 */
		if (pos<64)
			lfo_ampm |= ((pos^63) * 2) << 8;           /* 0 - 126 */
		else
			lfo_ampm |= ((pos&63) * 2) << 8;
	}
	else
	{
		return lfo_ampm;
	}

	/* PM works with 4 times slower clock */
	prev_pos >>= 2;
	pos >>= 2;
	/* update PM when LFO output changes */
	if (prev_pos != pos)
	{
		lfo_ampm &= ~0xff;
		lfo_ampm |= pos; /* 0 - 32 */
	}
	return lfo_ampm;
}

static INLINE void update_eg_phase(FM_SLOT *SLOT, UINT32 eg_cnt, UINT32 ssg_en)
{
	INT32 volume = SLOT->volume;
	UINT32 pack = SLOT->eg_pack[SLOT->state - 1];
	UINT32 shift = pack >> 24;
	INT32 eg_inc_val;

	if (eg_cnt & ((1 << shift) - 1))
		return;

	eg_inc_val = pack >> ((eg_cnt >> shift) & 7) * 3;
	eg_inc_val = (1 << (eg_inc_val & 7)) >> 1;

	if ((SLOT->ssg&0x08) && ssg_en) {
		switch (SLOT->state)
		{
		case EG_ATT:	/* attack phase */
			volume += ( ~volume * eg_inc_val ) >> 4;
			if ( volume <= MIN_ATT_INDEX )
			{
				volume = MIN_ATT_INDEX;
				SLOT->state = (SLOT->sl == MIN_ATT_INDEX) ? EG_SUS: EG_DEC;
			}
			break;

		case EG_DEC:	/* decay phase */
			if (volume < 0x200)
				volume += 4*eg_inc_val;
			if ( volume >= (INT32) SLOT->sl )
				SLOT->state = EG_SUS;
			break;

		case EG_SUS:	/* sustain phase */
			if (volume < 0x200)
				volume += 4*eg_inc_val;
			break;

		case EG_REL:	/* release phase */
			if (volume < 0x200)
				volume += 4*eg_inc_val;
			if ( volume >= 0x200 )
			{
				volume = MAX_ATT_INDEX;
				SLOT->state = EG_OFF;
			}
			break;
		}

		SLOT->vol_out = volume + SLOT->tl;
		if ((SLOT->ssg&0x04) && (SLOT->state > EG_REL))
			SLOT->vol_out = ((0x200 - volume) & MAX_ATT_INDEX) + SLOT->tl;
	} else {
		switch (SLOT->state)
		{
		case EG_ATT:		/* attack phase */
			volume += ( ~volume * eg_inc_val ) >> 4;
			if ( volume <= MIN_ATT_INDEX )
			{
				volume = MIN_ATT_INDEX;
				SLOT->state = (SLOT->sl == MIN_ATT_INDEX) ? EG_SUS: EG_DEC;
			}
			break;

		case EG_DEC:	/* decay phase */
			volume += eg_inc_val;
			if ( volume >= (INT32) SLOT->sl )
				SLOT->state = EG_SUS;
			break;

		case EG_SUS:	/* sustain phase */
			volume += eg_inc_val;
			if ( volume >= MAX_ATT_INDEX )
			{
				volume = MAX_ATT_INDEX;
				/* do not change SLOT->state (verified on real chip) */
			}
			break;

		case EG_REL:	/* release phase */
			volume += eg_inc_val;
			if ( volume >= MAX_ATT_INDEX )
			{
				volume = MAX_ATT_INDEX;
				SLOT->state = EG_OFF;
			}
			break;
		}

		SLOT->vol_out = volume + SLOT->tl;
	}
	SLOT->volume = volume;
}

static INLINE UINT32 update_ssg_eg_phase(FM_SLOT *SLOT, UINT32 phase)
{
	if (SLOT->ssg&0x01) {
		if (SLOT->ssg&0x02) {
			SLOT->ssg ^= SLOT->ssgn ^ 4;
			SLOT->ssgn = 4;
		}

		if (SLOT->state != EG_ATT && !(SLOT->ssg&0x04))
			SLOT->volume  = MAX_ATT_INDEX;
	} else {
		if (SLOT->ssg&0x02) {
			SLOT->ssg ^= 4;
			SLOT->ssgn ^= 4;
		} else
			phase = 0;

		if (SLOT->state != EG_ATT) {
			SLOT->state = (SLOT->sl == MIN_ATT_INDEX) ? EG_SUS : EG_DEC;
			if (SLOT->ar_ksr < 32+62) {
				if (SLOT->volume > MIN_ATT_INDEX) SLOT->state = EG_ATT;
			} else {
				SLOT->volume = MIN_ATT_INDEX;
			}
		}
	}
	recalc_volout(SLOT);
	return phase;
}
#endif


typedef struct
{
	UINT16 vol_out1; /* 00: current output from EG circuit (without AM from LFO) */
	UINT16 vol_out2;
	UINT16 vol_out3;
	UINT16 vol_out4;
	UINT32 lfo_init_sft16;
	UINT32 pad;
	UINT32 phase1;   /* 10 */
	UINT32 phase2;
	UINT32 phase3;
	UINT32 phase4;
	UINT32 incr1;    /* 20: phase step */
	UINT32 incr2;
	UINT32 incr3;
	UINT32 incr4;
	UINT32 lfo_cnt;  /* 30 */
	UINT32 lfo_inc;
	INT32  mem;      /* one sample delay memory */
	UINT32 eg_cnt;   /* envelope generator counter */
	FM_CH  *CH;      /* 40: envelope generator counter */
	UINT32 eg_timer;
	UINT32 eg_timer_add;
	UINT32 pack;     // 4c: stereo, lastchan, disabled, lfo_enabled | pan_r, pan_l, ams[2] | AMmasks[4] | FB[4] | lfo_ampm[16]
	UINT32 algo;     /* 50: algo[3], was_update, unused, upd_cnt[2], dac */
	INT32  op1_out;
#ifdef _MIPS_ARCH_ALLEGREX
	UINT32 pad1[3+8];
#endif
} chan_rend_context;


#if !defined(_ASM_YM2612_C) || defined(EXTERNAL_YM2612)
#include <limits.h>
static int clip(int n) 
{
	unsigned b = 14, s = n < 0;
	int m = s + INT_MAX;
	if (s + (n>>(b-1))) n = m >> (8*sizeof(int)-b);
	return n;
}

static void update_ssg_eg_channel(chan_rend_context *ct)
{
	FM_SLOT *SLOT;

	SLOT = &ct->CH->SLOT[SLOT1];
	if ((SLOT->ssg&0x08) && SLOT->state > EG_REL && SLOT->volume >= 0x200)
		ct->phase1 = update_ssg_eg_phase(SLOT, ct->phase1);
	SLOT = &ct->CH->SLOT[SLOT2];
	if ((SLOT->ssg&0x08) && SLOT->state > EG_REL && SLOT->volume >= 0x200)
		ct->phase2 = update_ssg_eg_phase(SLOT, ct->phase2);
	SLOT = &ct->CH->SLOT[SLOT3];
	if ((SLOT->ssg&0x08) && SLOT->state > EG_REL && SLOT->volume >= 0x200)
		ct->phase3 = update_ssg_eg_phase(SLOT, ct->phase3);
	SLOT = &ct->CH->SLOT[SLOT4];
	if ((SLOT->ssg&0x08) && SLOT->state > EG_REL && SLOT->volume >= 0x200)
		ct->phase4 = update_ssg_eg_phase(SLOT, ct->phase4);
}

static void update_eg_phase_channel(chan_rend_context *ct)
{
	FM_SLOT *SLOT;

	SLOT = &ct->CH->SLOT[SLOT1];
	if (SLOT->state != EG_OFF) update_eg_phase(SLOT, ct->eg_cnt, ct->pack & 2);
	SLOT = &ct->CH->SLOT[SLOT2];
	if (SLOT->state != EG_OFF) update_eg_phase(SLOT, ct->eg_cnt, ct->pack & 2);
	SLOT = &ct->CH->SLOT[SLOT3];
	if (SLOT->state != EG_OFF) update_eg_phase(SLOT, ct->eg_cnt, ct->pack & 2);
	SLOT = &ct->CH->SLOT[SLOT4];
	if (SLOT->state != EG_OFF) update_eg_phase(SLOT, ct->eg_cnt, ct->pack & 2);
}

static int update_algo_channel(chan_rend_context *ct, unsigned int eg_out, unsigned int eg_out2, unsigned int eg_out4)
{
	int m2,c1,c2=0;	/* Phase Modulation input for operators 2,3,4 */
	int smp = 0;

	switch( ct->algo&0x7 )
	{
		case 0:
		{
			/* M1---C1---MEM---M2---C2---OUT */
			m2 = ct->mem;
			c1 = ct->op1_out>>16;
			if( eg_out2 < ENV_QUIET ) {		/* SLOT 2 */
				ct->mem = op_calc(ct->phase2, eg_out2, c1);
			}
			else ct->mem = 0;

			if( eg_out  < ENV_QUIET ) {		/* SLOT 3 */
				c2  = op_calc(ct->phase3, eg_out,  m2);
			}
			if( eg_out4 < ENV_QUIET ) {		/* SLOT 4 */
				smp = op_calc(ct->phase4, eg_out4, c2);
			}
			break;
		}
		case 1:
		{
			/* M1------+-MEM---M2---C2---OUT */
			/*      C1-+                     */
			m2 = ct->mem;
			ct->mem = ct->op1_out>>16;
			if( eg_out2 < ENV_QUIET ) {		/* SLOT 2 */
				ct->mem+= op_calc(ct->phase2, eg_out2, 0);
			}

			if( eg_out  < ENV_QUIET ) {		/* SLOT 3 */
				c2  = op_calc(ct->phase3, eg_out,  m2);
			}
			if( eg_out4 < ENV_QUIET ) {		/* SLOT 4 */
				smp = op_calc(ct->phase4, eg_out4, c2);
			}
			break;
		}
		case 2:
		{
			/* M1-----------------+-C2---OUT */
			/*      C1---MEM---M2-+          */
			m2 = ct->mem;
			c2 = ct->op1_out>>16;
			if( eg_out2 < ENV_QUIET ) {		/* SLOT 2 */
				ct->mem = op_calc(ct->phase2, eg_out2, 0);
			}
			else ct->mem = 0;

			if( eg_out  < ENV_QUIET ) {		/* SLOT 3 */
				c2 += op_calc(ct->phase3, eg_out,  m2);
			}
			if( eg_out4 < ENV_QUIET ) {		/* SLOT 4 */
				smp = op_calc(ct->phase4, eg_out4, c2);
			}
			break;
		}
		case 3:
		{
			/* M1---C1---MEM------+-C2---OUT */
			/*                 M2-+          */
			c2 = ct->mem;
			c1 = ct->op1_out>>16;
			if( eg_out2 < ENV_QUIET ) {		/* SLOT 2 */
				ct->mem = op_calc(ct->phase2, eg_out2, c1);
			}
			else ct->mem = 0;

			if( eg_out  < ENV_QUIET ) {		/* SLOT 3 */
				c2 += op_calc(ct->phase3, eg_out,  0);
			}
			if( eg_out4 < ENV_QUIET ) {		/* SLOT 4 */
				smp = op_calc(ct->phase4, eg_out4, c2);
			}
			break;
		}
		case 4:
		{
			/* M1---C1-+-OUT */
			/* M2---C2-+     */
			/* MEM: not used */

			c1 = ct->op1_out>>16;
			if( eg_out  < ENV_QUIET ) {		/* SLOT 3 */
				c2  = op_calc(ct->phase3, eg_out,  0);
			}
			if( eg_out2 < ENV_QUIET ) {		/* SLOT 2 */
				smp = op_calc(ct->phase2, eg_out2, c1);
			}
			if( eg_out4 < ENV_QUIET ) {		/* SLOT 4 */
				smp+= op_calc(ct->phase4, eg_out4, c2);
			}
			break;
		}
		case 5:
		{
			/*    +----C1----+     */
			/* M1-+-MEM---M2-+-OUT */
			/*    +----C2----+     */
			m2 = ct->mem;
			ct->mem = c1 = c2 = ct->op1_out>>16;

			if( eg_out < ENV_QUIET ) {		/* SLOT 3 */
				smp = op_calc(ct->phase3, eg_out, m2);
			}
			if( eg_out2 < ENV_QUIET ) {		/* SLOT 2 */
				smp+= op_calc(ct->phase2, eg_out2, c1);
			}
			if( eg_out4 < ENV_QUIET ) {		/* SLOT 4 */
				smp+= op_calc(ct->phase4, eg_out4, c2);
			}
			break;
		}
		case 6:
		{
			/* M1---C1-+     */
			/*      M2-+-OUT */
			/*      C2-+     */
			/* MEM: not used */

			c1 = ct->op1_out>>16;
			if( eg_out < ENV_QUIET ) {		/* SLOT 3 */
				smp = op_calc(ct->phase3, eg_out,  0);
			}
			if( eg_out2 < ENV_QUIET ) {		/* SLOT 2 */
				smp+= op_calc(ct->phase2, eg_out2, c1);
			}
			if( eg_out4 < ENV_QUIET ) {		/* SLOT 4 */
				smp+= op_calc(ct->phase4, eg_out4, 0);
			}
			break;
		}
		case 7:
		{
			/* M1-+     */
			/* C1-+-OUT */
			/* M2-+     */
			/* C2-+     */
			/* MEM: not used*/

			smp = ct->op1_out>>16;
			if( eg_out < ENV_QUIET ) {		/* SLOT 3 */
				smp += op_calc(ct->phase3, eg_out,  0);
			}
			if( eg_out2 < ENV_QUIET ) {		/* SLOT 2 */
				smp += op_calc(ct->phase2, eg_out2, 0);
			}
			if( eg_out4 < ENV_QUIET ) {		/* SLOT 4 */
				smp += op_calc(ct->phase4, eg_out4, 0);
			}
			break;
		}
	}
	return smp;
}

/* (OutRunners DS) the channel renderer. The chip is set up at its own rate (clock / 144, 53267 Hz) and
   one output sample is YM_CPO (3, ym_cfg.h) chip samples: an output of 17751 Hz. A bright channel (a
   distorted guitar) is computed at every chip sample and brought down to the output's rate by a low-pass
   (a box of YM_CPO chip samples three times over: down 1 dB at 3 kHz, 3 dB at 5 kHz, 8 dB at 8 kHz, and
   more than 30 dB at what folds back below 4 kHz), so its high harmonics, up to the chip's own 26.6 kHz,
   no longer fold back into a hiss as they did with the old output (10653 Hz: 5 chip samples averaged).
   A dull or quiet channel is computed once per output sample (osr 1), its value held over the chip
   samples, through the same low-pass. The envelope (a step every 3 chip samples) and the LFO advance
   once per output sample. The operators run without branches: a quiet envelope is clamped to
   ENV_QUIET, where the level table reads 0, as the skipped operator gave. */
int ym_full = 6;                /* the most channels the load allows at the chip's rate (snd.arm.c): the brightest */
/* Each channel takes what its sound needs, judged on its last chunk: the energy of its output (e) and of
   the differences between its output samples (d), on every 4th output sample. A bright timbre (d / e over
   1/5: much of its sound above ~1.3 kHz, as a distorted guitar) folds back into a hiss unless it is
   computed at every chip sample; a dull one (a bass) or a near-silent one does not, and takes 1. Once
   bright, a channel stays so for ~0.46 s (64 chunks), so that a note's quieter or lower moments do not
   send it back and forth; a key-on takes it to YM_CPO for its next chunk, so that an attack is judged
   at the chip's rate (the judge only sees a chunk after it is rendered). */
static UINT8 ch_level[6] = {YM_CPO, YM_CPO, YM_CPO, YM_CPO, YM_CPO, YM_CPO};   /* 1: dull, YM_CPO: bright */
static UINT8 ch_hold[6];
static UINT8 ch_score[6];       /* how bright (d / e x 64, to 255): the order in which ym_full serves them */
static UINT8 ch_osr[6];         /* this chunk's computations per output sample (ch_allot) */
static int ch_e, ch_d;
/* the measure's scale: the low-pass's output (out x CIC_G) >> MEAS_SH, about out / 8; E_MIN: an rms of 16 (of 8191) */
#define MEAS_SH (32 - __builtin_clz(CIC_G * 8) - 1 + ((CIC_G * 8) & (CIC_G * 4) ? 1 : 0))
#define E_MIN ((int)((YM_CHUNK / 4 - 1) * 256LL * CIC_G * CIC_G / (1LL << (2 * MEAS_SH))))
static void ch_judge(int c)
{
	int e = ch_e, d = ch_d, lv;
	if (e >= E_MIN && d * 5 > e) { lv = YM_CPO; ch_hold[c] = 64; }   /* (e, d: on every 4th output sample but the first) */
	else if (ch_hold[c]) { ch_hold[c]--; lv = YM_CPO; }
	else lv = 1;
#ifdef FIXLV
	lv = FIXLV;
#endif
	ch_level[c] = lv;
	if (e >= E_MIN) { int sc = (int)(((long long)d * 64) / e); ch_score[c] = sc > 254 ? 254 : sc; }
}
/* once per chunk: which channels take the chip's rate. Those that need it (ch_level, or a key-on: an
   attack is judged at the chip's rate, the judge only sees a chunk after it is rendered), at most ym_full of
   them, the brightest first. */
static void ch_allot(void)
{
	int want[6], n = 0, c;
	for (c = 0; c < 6; c++) {
		if (ch_keyon[c]) { ch_keyon[c] = 0; ch_level[c] = YM_CPO; ch_score[c] = 255; }
		ch_osr[c] = 1;
		if (ch_level[c] == YM_CPO) want[n++] = c;
	}
	if (n > ym_full) {	/* (the brightest ym_full of them) */
		int i, j;
		for (i = 0; i < n; i++) for (j = i + 1; j < n; j++)
			if (ch_score[want[j]] > ch_score[want[i]]) { int t = want[i]; want[i] = want[j]; want[j] = t; }
		n = ym_full < 0 ? 0 : ym_full;
	}
	for (c = 0; c < n; c++) ch_osr[want[c]] = YM_CPO;
}
/* the low-pass's state, per channel: the three sums (k_cic_*) and the three differences' memories */
static s32 cic_i[6][3], cic_c[6][3];
#define EG_PER_OUT  ((YM_CPO << 16) / 3)        /* envelope steps per output sample, 16.16 */

/* level of an operator: pt = the level table at its envelope (ym_tl_tab + 4 * env) */
#define OPC(phase, pm, pt) ({ int s_ = (int)((phase) >> 16) + ((pm) >> 1); \
	int r_ = *(const UINT16 *)((const char *)(pt) + ym_sin512x2[s_ & 0x1ff]); (s_ & 0x200) ? -r_ : r_; })
#define OPC1(phase, pm, pt) ({ int s_ = (int)(((phase) + (UINT32)(pm)) >> 16); \
	int r_ = *(const UINT16 *)((const char *)(pt) + ym_sin512x2[s_ & 0x1ff]); (s_ & 0x200) ? -r_ : r_; })
#define CLIP14(v) ((v) > 8191 ? 8191 : (v) < -8192 ? -8192 : (v))
#define LVL(v) (ym_tl_tab + ((((v) < ENV_QUIET ? (v) : ENV_QUIET) & ~1u) << 2))

static inline int eg_due(const FM_SLOT *S, UINT32 cnt)
{
	UINT32 st = S->state;
	if (!st) return 0;
	return !(cnt & ((1u << (S->eg_pack[st - 1] >> 24)) - 1));
}


/* the fast path (no LFO, no SSG-EG, the usual case): the envelope runs first, slot by slot, over the
   whole chunk, leaving the changes of its level; the operator loop runs between them */
#define EG_MAX ((YM_CHUNK * YM_CPO + 2) / 3 + 2)    /* (the most envelope counts in a chunk, + 1) */
static UINT8 eg_at[EG_MAX];  /* the output sample of each envelope count of the chunk */
static UINT32 eg_c0, eg_nc;      /* the count before the chunk, the number of counts in it */
static UINT32 eg_end_t, eg_end_c;

/* once per chunk: where the envelope counts fall (the same for every channel) */
static void eg_prepare(int length)
{
	UINT32 egt = ym2612.OPN.eg_timer, c = ym2612.OPN.eg_cnt; int i, n = 0;
	eg_c0 = c;
	for (i = 0; i < length; i++) {
		egt += EG_PER_OUT;
		while (egt >= 0x10000) { egt -= 0x10000; if (++c >= 4096) c = 1; eg_at[n++] = i; }
	}
	eg_nc = n; eg_end_t = egt; eg_end_c = c;
}

/* one slot over the chunk: only the counts where its rate steps are visited */
static UINT32 eg_am;	/* the LFO's amplitude modulation for the slot being prepared (0: none) */
#define LVL_AM(v) LVL((v) + eg_am)
/* the level of each slot over the chunk, as its changes: from output sample chg_at[k][n] on, the level
   table at ym_tl_tab + chg_po[k][n] (an offset: half the room of a pointer, the ARM7's memory is tight) */
static UINT8 chg_at[4][EG_MAX];
static UINT16 chg_po[4][EG_MAX];
static int chg_n[4];
static const UINT16 *chg_p0[4];
static void eg_slot(FM_SLOT *S, int k)
{
	/* (update_eg_phase without SSG-EG, kept in registers: the steps of a chunk in one loop) */
	UINT32 st = S->state, j = 0;
	int n = 0;
	const UINT16 *pt = LVL_AM(S->vol_out);
	UINT8 *at_ = chg_at[k]; UINT16 *po_ = chg_po[k];
	chg_p0[k] = pt;
	if (st) {
		INT32 vol = S->volume;
		const INT32 tl = S->tl, sl = (INT32)S->sl;
		const UINT32 am = eg_am, c0 = eg_c0 + 1, nc = eg_nc;
		UINT32 vout = S->vol_out;
		while (st) {
			const UINT32 pack = S->eg_pack[st - 1], shift = pack >> 24, m = (1u << shift) - 1;
			for (;;) {
				UINT32 v = c0 + j; if (v > 4095) v -= 4095;      /* the value of count j */
				if (v & m) {                                     /* to the next multiple of m + 1 */
					UINT32 d = (v | m) + 1;
					j += d <= 4095 ? d - v : (4095 - v) + (m + 1);
					if (j >= nc) goto done;
					v = c0 + j; if (v > 4095) v -= 4095;
				} else if (j >= nc) goto done;
				{
					const int inc_ = (1 << ((pack >> ((v >> shift) & 7) * 3) & 7)) >> 1;
					UINT32 nst = st;
					switch (st) {
					case EG_ATT:
						vol += (~vol * inc_) >> 4;
						if (vol <= MIN_ATT_INDEX) { vol = MIN_ATT_INDEX; nst = (sl == MIN_ATT_INDEX) ? EG_SUS : EG_DEC; }
						break;
					case EG_DEC:
						vol += inc_;
						if (vol >= sl) nst = EG_SUS;
						break;
					case EG_SUS:
						vol += inc_;
						if (vol >= MAX_ATT_INDEX) vol = MAX_ATT_INDEX;
						break;
					default:	/* EG_REL */
						vol += inc_;
						if (vol >= MAX_ATT_INDEX) { vol = MAX_ATT_INDEX; nst = EG_OFF; }
						break;
					}
					vout = (UINT16)(vol + tl);
					{	const UINT16 *np = LVL(vout + am);
						if (np != pt) {                                  /* (a step within one level of the table: nothing to change) */
							UINT32 at = eg_at[j];
							pt = np;
							if (n && at_[n - 1] == at) po_[n - 1] = (UINT16)(pt - ym_tl_tab);      /* (two steps in one output sample) */
							else { at_[n] = at; po_[n] = (UINT16)(pt - ym_tl_tab); n++; }
						}
					}
					j++;
					if (nst != st) { st = nst; break; }
				}
			}
		}
	done:
		S->volume = vol; S->state = st; S->vol_out = vout;
	}
	chg_n[k] = n;
}

/* The operators of a chunk, one operator at a time: each pass takes one operator over all the
   computations of the chunk (length x osr), with its phase, step and level in registers, writing to
   or adding into a buffer of the chunk's computations (a modulator, or the sum of the carriers). The
   same arithmetic as the chip's sample by sample (each modulator is the other operator's output of
   the same computation or of the one before, as there), a third faster on the ARM7 than one loop
   doing the four operators, which ran out of registers. */
#ifdef PROF_YM
u32 prof_ym[8]; static u16 prof_t0;
#define PROF_MARK(k) { prof_ym[k] += (u16)(*(volatile u16 *)0x04000108 - prof_t0); prof_t0 = *(volatile u16 *)0x04000108; }
#endif
static s16 pb_a[YM_CHUNK * YM_CPO], pb_b[YM_CHUNK * YM_CPO];
#define PASSFN static __attribute__((noinline, noclone))

#define OPV(s_, pt) ({ int r_ = *(const UINT16 *)((const char *)(pt) + ym_sin512x4[(s_) & 0x1ff]); ((s_) & 0x200) ? -r_ : r_; })
/* the level segments of slot k (from the envelope pass): computations [n, n1) at level table pt */
#define FOR_SEGS(k, CODE) do { \
	const UINT16 *pt = chg_p0[k]; int i0_ = 0, m_ = 0; const int nch_ = chg_n[k]; \
	for (;;) { \
		int i1_ = m_ < nch_ ? chg_at[k][m_] : length; \
		if (i1_ > i0_) { int n = i0_ * osr; const int n1 = i1_ * osr; CODE } \
		if (m_ >= nch_) break; \
		pt = ym_tl_tab + chg_po[k][m_++]; i0_ = i1_; \
	} } while (0)

/* the loops themselves: ym_kern.s (the same arithmetic as OPV, a third fewer cycles than compiled) */
UINT32 k_op1(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *dst, int count, INT32 *op1, int fbsh);
UINT32 k_mod_set(UINT32 a, UINT32 inc, const UINT16 *pt, const s16 *src, s16 *dst, int count);
UINT32 k_mod_add(UINT32 a, UINT32 inc, const UINT16 *pt, const s16 *src, s16 *dst, int count);
UINT32 k_free_set(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *dst, int count);
UINT32 k_free_add(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *dst, int count);
UINT32 k_mod_delay(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *buf, int count, INT32 *mem);
UINT32 k_free_add_delay(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *buf, int count, INT32 *mem);
UINT32 k_free_delay(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *dst, int count, INT32 *mem);
UINT32 k_cic_mod(UINT32 a, UINT32 inc, const UINT16 *pt, const s16 *src, s32 *out, int nsmp, int osr, const s16 *add, s32 *st);
UINT32 k_cic_free(UINT32 a, UINT32 inc, const UINT16 *pt, const s16 *add, s32 *out, int nsmp, int osr, s32 *st);

/* operator 1 (the feedback one): dst[n] = its output of the computation before (as the others use it) */
PASSFN void pass_op1(chan_rend_context *ct, UINT32 inc, int length, int osr, s16 *dst)
{
	UINT32 a = ct->phase1; INT32 op1 = ct->op1_out;
	const int fbsh = (ct->pack & 0xf000) >> 12;
	FOR_SEGS(0, a = k_op1(a, inc, pt, dst + n, n1 - n, &op1, fbsh ? fbsh : 32););
	ct->phase1 = a; ct->op1_out = op1;
}
/* operator k (1-3: 2-4), modulated by src (or not), into dst: = or +=; or delayed one computation
   through *mem (the chip's memory between operators 2 and 3 or 4) */
#define COMMA_ARGS(...) , __VA_ARGS__
#define PASS(NAME, ARGS, CALL) \
PASSFN UINT32 NAME(int k, UINT32 a, UINT32 inc, int length, int osr ARGS) \
{ FOR_SEGS(k, a = CALL;); return a; }
PASS(pass_mod_set, COMMA_ARGS(const s16 *src, s16 *dst), k_mod_set(a, inc, pt, src + n, dst + n, n1 - n))
PASS(pass_mod_add, COMMA_ARGS(const s16 *src, s16 *dst), k_mod_add(a, inc, pt, src + n, dst + n, n1 - n))
PASS(pass_free_add, COMMA_ARGS(s16 *dst), k_free_add(a, inc, pt, dst + n, n1 - n))
PASS(pass_free_set, COMMA_ARGS(s16 *dst), k_free_set(a, inc, pt, dst + n, n1 - n))
PASS(pass_mod_delay, COMMA_ARGS(s16 *buf, INT32 *mem), k_mod_delay(a, inc, pt, buf + n, n1 - n, mem))
PASS(pass_free_add_delay, COMMA_ARGS(s16 *buf, INT32 *mem), k_free_add_delay(a, inc, pt, buf + n, n1 - n, mem))
PASS(pass_free_delay, COMMA_ARGS(s16 *dst, INT32 *mem), k_free_delay(a, inc, pt, dst + n, n1 - n, mem))

/* the last operator (a carrier), straight to the output: its computations (+ the sum of the other
   carriers, add) through the low-pass (k_cic_*: the sums; here the differences), the chip's 14-bit clip
   (at the low-pass's gain, CIC_G, taken out once for the whole mix in snd.arm.c), into the mix's plane
   for its pan (buffer: [0, length) both sides, then left only, then right only); and the channel's
   measure (ch_judge). mod: modulated by src, else unmodulated */
static s32 pb_sum[YM_CHUNK];
#ifdef PROF_K3
u32 prof_k3[4]; static u16 pk_t;
#define PK(k) { u16 t_ = *(volatile u16 *)0x04000108; prof_k3[k] += (u16)(t_ - pk_t); pk_t = t_; }
#else
#define PK(k)
#endif
PASSFN int out_pass(chan_rend_context *ct, int mod, const s16 *src, const s16 *add, s32 *buffer, int length, int osr, UINT32 inc)
{
	UINT32 a = ct->phase4;
	const int c = ct->CH - ym2612.CH;
	PK(1)
	{	/* the sums, segment by segment of its level (the segments are whole output samples) */
		const UINT16 *pt = chg_p0[3]; int i0 = 0, m = 0; const int nch = chg_n[3];
		for (;;) {
			int i1 = m < nch ? chg_at[3][m] : length;
			if (i1 > i0) {
				if (mod) a = k_cic_mod(a, inc, pt, src + i0 * osr, pb_sum + i0, i1 - i0, osr, add ? add + i0 * osr : 0, cic_i[c]);
				else a = k_cic_free(a, inc, pt, add + i0 * osr, pb_sum + i0, i1 - i0, osr, cic_i[c]);
			}
			if (m >= nch) break;
			pt = ym_tl_tab + chg_po[3][m++]; i0 = i1;
		}
	}
	ct->phase4 = a;
	PK(2)
	const int pan = ct->pack & 0x30;
	if (!pan) { ch_e = ch_d = 0; return 0; }
	s32 *dst = buffer + (pan == 0x30 ? 0 : pan == 0x20 ? length : 2 * length);
	s32 c1 = cic_c[c][0], c2 = cic_c[c][1], c3 = cic_c[c][2];
	const s32 hi = 8191 * CIC_G, lo = -8192 * CIC_G;
	int e_sum = 0, d_sum = 0, had = 0, prev = 0, i;
	for (i = 0; i < length; i++) {
		s32 v = pb_sum[i], d1 = v - c1, d2, d3;
		c1 = v; d2 = d1 - c2; c2 = d1; d3 = d2 - c3; c3 = d2;
		if (d3 > hi) d3 = hi; else if (d3 < lo) d3 = lo;
		if ((i & 3) == 3) prev = d3 >> MEAS_SH;	/* (the measure: about out / 8) */
		else if (!(i & 3) && i) { int o_ = d3 >> MEAS_SH, d_ = o_ - prev; e_sum += o_ * o_; d_sum += d_ * d_; }
		dst[i] += d3;
		had |= d3;
	}
	cic_c[c][0] = c1; cic_c[c][1] = c2; cic_c[c][2] = c3;
	ch_e = e_sum; ch_d = d_sum;
	PK(3)
	return had != 0;
}
#define out_mod(ct, k, a, inc, buffer, length, osr, src) out_pass(ct, 1, src, 0, buffer, length, osr, inc)
#define out_mod_add(ct, k, a, inc, buffer, length, osr, src, add) out_pass(ct, 1, src, add, buffer, length, osr, inc)
#define out_free_add(ct, k, a, inc, buffer, length, osr, add) out_pass(ct, 0, 0, add, buffer, length, osr, inc)

static int render_passes(chan_rend_context *ct, s32 *buffer, int length, int osr, const UINT32 *inc)
{
	s16 *A = pb_a, *B = pb_b;
	INT32 mem = ct->mem;
	int had;
	pass_op1(ct, inc[0], length, osr, A);                           /* A: operator 1 (as used) */
#ifdef PROF_YM
	PROF_MARK(1)
#endif
	switch (ct->algo & 7) {
	case 0:	/* 1 > 2 > 3 > 4 */
		ct->phase2 = pass_mod_delay(1, ct->phase2, inc[1], length, osr, A, &mem);
		ct->phase3 = pass_mod_set(2, ct->phase3, inc[2], length, osr, A, A);
		had = out_mod(ct, 3, ct->phase4, inc[3], buffer, length, osr, A);
		break;
	case 1:	/* (1 + 2) > 3 > 4 */
		ct->phase2 = pass_free_add_delay(1, ct->phase2, inc[1], length, osr, A, &mem);
		ct->phase3 = pass_mod_set(2, ct->phase3, inc[2], length, osr, A, A);
		had = out_mod(ct, 3, ct->phase4, inc[3], buffer, length, osr, A);
		break;
	case 2:	/* (1 + (2 > 3)) > 4 */
		ct->phase2 = pass_free_delay(1, ct->phase2, inc[1], length, osr, B, &mem);
		ct->phase3 = pass_mod_add(2, ct->phase3, inc[2], length, osr, B, A);
		had = out_mod(ct, 3, ct->phase4, inc[3], buffer, length, osr, A);
		break;
	case 3:	/* ((1 > 2) + 3) > 4 */
		ct->phase2 = pass_mod_delay(1, ct->phase2, inc[1], length, osr, A, &mem);
		ct->phase3 = pass_free_add(2, ct->phase3, inc[2], length, osr, A);
#ifdef PROF_YM
		PROF_MARK(2)
#endif
		had = out_mod(ct, 3, ct->phase4, inc[3], buffer, length, osr, A);
#ifdef PROF_YM
		PROF_MARK(3)
#endif
		break;
	case 4:	/* (1 > 2) + (3 > 4) */
		ct->phase2 = pass_mod_set(1, ct->phase2, inc[1], length, osr, A, A);
		ct->phase3 = pass_free_set(2, ct->phase3, inc[2], length, osr, B);
		had = out_mod_add(ct, 3, ct->phase4, inc[3], buffer, length, osr, B, A);
		break;
	case 5:	/* 1 > (2, 3, 4); 3 through the memory */
		{	int n, nn = length * osr;
			for (n = 0; n < nn; n++) { s16 t_ = A[n]; B[n] = (s16)mem; mem = t_; }
		}
		ct->phase3 = pass_mod_set(2, ct->phase3, inc[2], length, osr, B, B);
		ct->phase2 = pass_mod_add(1, ct->phase2, inc[1], length, osr, A, B);
		had = out_mod_add(ct, 3, ct->phase4, inc[3], buffer, length, osr, A, B);
		break;
	case 6:	/* (1 > 2) + 3 + 4 */
		ct->phase2 = pass_mod_set(1, ct->phase2, inc[1], length, osr, A, A);
		ct->phase3 = pass_free_add(2, ct->phase3, inc[2], length, osr, A);
		had = out_free_add(ct, 3, ct->phase4, inc[3], buffer, length, osr, A);
		break;
	default:	/* 1 + 2 + 3 + 4 */
		ct->phase2 = pass_free_add(1, ct->phase2, inc[1], length, osr, A);
		ct->phase3 = pass_free_add(2, ct->phase3, inc[2], length, osr, A);
		had = out_free_add(ct, 3, ct->phase4, inc[3], buffer, length, osr, A);
		break;
	}
	ct->mem = mem;
	return had;
}



static void chan_render_loop(chan_rend_context *ct, s32 *buffer, int length)
{
#ifdef PROF_YM
	prof_t0 = *(volatile u16 *)0x04000108;
#endif
	const int c = ct->CH - ym2612.CH;
#ifdef PROF_K3
	pk_t = *(volatile u16 *)0x04000108;
#endif
	const int osr = ch_osr[c];
	UINT32 inc[4] = { ct->incr1, ct->incr2, ct->incr3, ct->incr4 };
	int k;
	for (k = 0; k < 4; k++)	/* the phase step of one computation: YM_CPO / osr chip samples (osr: 1 or YM_CPO) */
		inc[k] = osr == YM_CPO ? inc[k] : inc[k] * YM_CPO;
	if (ct->pack & 4) {	/* output disabled (the DAC on channel 6): the envelope and the phases go on */
		eg_slot(&ct->CH->SLOT[SLOT1], 0);
		eg_slot(&ct->CH->SLOT[SLOT2], 1);
		eg_slot(&ct->CH->SLOT[SLOT3], 2);
		eg_slot(&ct->CH->SLOT[SLOT4], 3);
		ct->eg_timer = eg_end_t; ct->eg_cnt = eg_end_c;
		ct->phase1 += ct->incr1 * YM_CPO * length; ct->phase2 += ct->incr2 * YM_CPO * length;
		ct->phase3 += ct->incr3 * YM_CPO * length; ct->phase4 += ct->incr4 * YM_CPO * length;
		return;
	}
	{	/* the LFO (not used by this game): its AM taken once per chunk, its PM is in the increments;
		   SSG-EG (not used either) is not emulated */
		UINT32 pack = ct->pack, am = (pack & 8) ? pack >> (((pack & 0xc0) >> 6) + 24) : 0;
		eg_am = (pack & (1 << (SLOT1 + 8))) ? am : 0; eg_slot(&ct->CH->SLOT[SLOT1], 0);
		eg_am = (pack & (1 << (SLOT2 + 8))) ? am : 0; eg_slot(&ct->CH->SLOT[SLOT2], 1);
		eg_am = (pack & (1 << (SLOT3 + 8))) ? am : 0; eg_slot(&ct->CH->SLOT[SLOT3], 2);
		eg_am = (pack & (1 << (SLOT4 + 8))) ? am : 0; eg_slot(&ct->CH->SLOT[SLOT4], 3);
		eg_am = 0;
		if (pack & 8) {	/* advance the LFO over the chunk */
			UINT32 lc = ct->lfo_cnt, inc4 = ct->lfo_inc * YM_CPO * length;
			ct->pack = (pack & 0xffff) | (advance_lfo(pack >> 16, lc, lc + inc4) << 16);
			ct->lfo_cnt = lc + inc4;
		}
	}
	ct->eg_timer = eg_end_t; ct->eg_cnt = eg_end_c;
#ifdef PROF_YM	/* (test builds: the time of the envelope and set-up, and of the operators) */
	PROF_MARK(0)
#endif
	PK(0)
	if (render_passes(ct, buffer, length, osr, inc)) ct->algo |= 8;
#ifdef PROF_YM
	{ extern u32 prof_ym[8]; prof_ym[4] += osr * length; }
#endif
	ch_judge(c);
}
#else
void chan_render_loop(chan_rend_context *ct, s32 *buffer, unsigned short length);
#endif

static chan_rend_context crct;

static void chan_render_prep(void)
{
	crct.lfo_init_sft16 = ym2612.OPN.lfo_ampm << 16;
	crct.lfo_inc = ym2612.OPN.lfo_inc;
}

static void chan_render_finish(s32 *buffer, int length, int active_chans)
{
	ym2612.OPN.eg_cnt = eg_end_c;	/* (DS: as eg_prepare found, whether or not a channel played) */
	ym2612.OPN.eg_timer = eg_end_t;
	ym2612.OPN.lfo_cnt += ym2612.OPN.lfo_inc * length * YM_CPO;	/* (DS: an output sample is YM_CPO chip samples) */
}

static UINT32 update_lfo_phase(const FM_SLOT *SLOT, UINT32 block_fnum)
{
	UINT32 fnum_lfo;
	INT32  lfo_fn_table_index_offset;
	UINT8  blk;
	UINT32 fn;
	int fc,fdt;

	fnum_lfo   = ((block_fnum & 0x7f0) >> 4) * 32 * 8;
	lfo_fn_table_index_offset = lfo_pm_val( fnum_lfo + crct.CH->pms + ((crct.pack>>16)&0xff) );
	if (lfo_fn_table_index_offset)	/* LFO phase modulation active */
	{
		block_fnum = block_fnum*2 + lfo_fn_table_index_offset;
		blk = (block_fnum&0x7000) >> 12;
		fn  = block_fnum & 0xfff;

		/* phase increment counter */
		fc = (fn_val(fn)>>(7-blk));

		fdt = fc + SLOT->DT[crct.CH->kcode];
		if (fdt < 0) fdt += fn_val(0x7ff*2) >> 2;

		return (fdt * SLOT->mul) >> 1;
	} else
		return SLOT->Incr;
}

static int chan_render(s32 *buffer, int length, int c, UINT32 flags) // flags: stereo, ?, disabled, ?, pan_r, pan_l
{
	crct.CH = &ym2612.CH[c];
	crct.mem = crct.CH->mem_value;		/* one sample delay memory */
	crct.lfo_cnt = ym2612.OPN.lfo_cnt;

	flags &= 0x37;

	if (crct.lfo_inc) {
		flags |= 8;
		flags |= crct.lfo_init_sft16;
		flags |= crct.CH->AMmasks << 8;
		if (crct.CH->ams == 8) // no ams
		     flags &= ~0xf00;
		else flags |= (crct.CH->ams&3)<<6;
	}
	flags |= (crct.CH->FB&0xf)<<12;				/* feedback shift */
	crct.pack = flags;

	crct.eg_cnt = ym2612.OPN.eg_cnt;			/* envelope generator counter */
	crct.eg_timer = ym2612.OPN.eg_timer;

	/* precalculate phase modulation incr */
	crct.phase1 = crct.CH->SLOT[SLOT1].phase;
	crct.phase2 = crct.CH->SLOT[SLOT2].phase;
	crct.phase3 = crct.CH->SLOT[SLOT3].phase;
	crct.phase4 = crct.CH->SLOT[SLOT4].phase;

	crct.op1_out = crct.CH->op1_out;
	crct.algo = crct.CH->ALGO & 7;
	crct.algo |= crct.CH->upd_cnt << 4;
	if (ym2612.OPN.ST.flags & ST_DAC)
		crct.algo |= 0x80;

	if(crct.CH->pms && (ym2612.OPN.ST.mode & 0xC0) && c == 2) {
		/* 3 slot mode */
		crct.incr1 = update_lfo_phase(&crct.CH->SLOT[SLOT1], ym2612.OPN.SL3.block_fnum[1]);
		crct.incr2 = update_lfo_phase(&crct.CH->SLOT[SLOT2], ym2612.OPN.SL3.block_fnum[2]);
		crct.incr3 = update_lfo_phase(&crct.CH->SLOT[SLOT3], ym2612.OPN.SL3.block_fnum[0]);
		crct.incr4 = update_lfo_phase(&crct.CH->SLOT[SLOT4], crct.CH->block_fnum);
	}
	else if(crct.CH->pms)
	{
		crct.incr1 = update_lfo_phase(&crct.CH->SLOT[SLOT1], crct.CH->block_fnum);
		crct.incr2 = update_lfo_phase(&crct.CH->SLOT[SLOT2], crct.CH->block_fnum);
		crct.incr3 = update_lfo_phase(&crct.CH->SLOT[SLOT3], crct.CH->block_fnum);
		crct.incr4 = update_lfo_phase(&crct.CH->SLOT[SLOT4], crct.CH->block_fnum);
	}
	else	/* no LFO phase modulation */
	{
		crct.incr1 = crct.CH->SLOT[SLOT1].Incr;
		crct.incr2 = crct.CH->SLOT[SLOT2].Incr;
		crct.incr3 = crct.CH->SLOT[SLOT3].Incr;
		crct.incr4 = crct.CH->SLOT[SLOT4].Incr;
	}

	chan_render_loop(&crct, buffer, length);

	crct.CH->op1_out = crct.op1_out;
	crct.CH->mem_value = crct.mem;
	if (crct.CH->SLOT[SLOT1].state | crct.CH->SLOT[SLOT2].state | crct.CH->SLOT[SLOT3].state | crct.CH->SLOT[SLOT4].state)
	{
		crct.CH->SLOT[SLOT1].phase = crct.phase1;
		crct.CH->SLOT[SLOT2].phase = crct.phase2;
		crct.CH->SLOT[SLOT3].phase = crct.phase3;
		crct.CH->SLOT[SLOT4].phase = crct.phase4;
	}
	else
		ym2612.slot_mask &= ~(0xf << (c*4));
	crct.CH->upd_cnt = (crct.algo >> 4) & 0x7;

	return (crct.algo & 8) >> 3; // had output
}

/* update phase increment and envelope generator */
static INLINE void refresh_fc_eg_slot(FM_SLOT *SLOT, int fc, int kc)
{
	int ksr, fdt;

	/* (frequency) phase increment counter */
	fdt = fc+SLOT->DT[kc];
	/* detect overflow */
//	if (fdt < 0) fdt += fn_table[0x7ff*2] >> (7-blk-1);
	if (fdt < 0) fdt += fn_val(0x7ff*2) >> 2;
	SLOT->Incr = fdt*SLOT->mul >> 1;

	ksr = kc >> SLOT->KSR;
	if( SLOT->ksr != ksr )
	{
		int eg_sh, eg_sel;
		SLOT->ksr = ksr;
		SLOT->ar_ksr = SLOT->ar + ksr;

		/* calculate envelope generator rates */
		if ((SLOT->ar_ksr) < 32+62)
		{
			eg_sh  = eg_rate_shift [SLOT->ar_ksr];
			eg_sel = eg_rate_select[SLOT->ar_ksr];
		}
		else
		{
			eg_sh  = 0;
			eg_sel = 18;
		}

		SLOT->eg_pack_ar = eg_inc_pack[eg_sel] | (eg_sh<<24);

		eg_sh  = eg_rate_shift [SLOT->d1r + ksr];
		eg_sel = eg_rate_select[SLOT->d1r + ksr];

		SLOT->eg_pack_d1r = eg_inc_pack[eg_sel] | (eg_sh<<24);

		eg_sh  = eg_rate_shift [SLOT->d2r + ksr];
		eg_sel = eg_rate_select[SLOT->d2r + ksr];

		SLOT->eg_pack_d2r = eg_inc_pack[eg_sel] | (eg_sh<<24);

		eg_sh  = eg_rate_shift [SLOT->rr  + ksr];
		eg_sel = eg_rate_select[SLOT->rr  + ksr];

		SLOT->eg_pack_rr = eg_inc_pack[eg_sel] | (eg_sh<<24);
	}
}

/* update phase increment counters */
static __attribute__((noinline)) void refresh_fc_eg_chan(FM_CH *CH)
{
	if( CH->SLOT[SLOT1].Incr==-1){
		int fc = CH->fc;
		int kc = CH->kcode;
		refresh_fc_eg_slot(&CH->SLOT[SLOT1] , fc , kc );
		refresh_fc_eg_slot(&CH->SLOT[SLOT2] , fc , kc );
		refresh_fc_eg_slot(&CH->SLOT[SLOT3] , fc , kc );
		refresh_fc_eg_slot(&CH->SLOT[SLOT4] , fc , kc );
	}
}

static COLD void refresh_fc_eg_chan_sl3(void)
{
	if( ym2612.CH[2].SLOT[SLOT1].Incr==-1)
	{
		refresh_fc_eg_slot(&ym2612.CH[2].SLOT[SLOT1], ym2612.OPN.SL3.fc[1], ym2612.OPN.SL3.kcode[1] );
		refresh_fc_eg_slot(&ym2612.CH[2].SLOT[SLOT2], ym2612.OPN.SL3.fc[2], ym2612.OPN.SL3.kcode[2] );
		refresh_fc_eg_slot(&ym2612.CH[2].SLOT[SLOT3], ym2612.OPN.SL3.fc[0], ym2612.OPN.SL3.kcode[0] );
		refresh_fc_eg_slot(&ym2612.CH[2].SLOT[SLOT4], ym2612.CH[2].fc , ym2612.CH[2].kcode );
	}
}

/* initialize time tables (DS ARM7: integer maths, same values as the double version;
   fb_num/fb_den = clock / (rate * prescaler)) */
static UINT32 fb_num, fb_den;
static COLD void init_timetables(const UINT8 *dttable)
{
	int i,d;

	/* DeTune table */
	for (d = 0;d <= 3;d++){
		for (i = 0;i <= 31;i++){
			ym2612.OPN.ST.dt_tab[d][i]   = (INT32)(((UINT64)dttable[d*32 + i] * fb_num << (FREQ_SH-10)) / fb_den);
			ym2612.OPN.ST.dt_tab[d+4][i] = -ym2612.OPN.ST.dt_tab[d][i];
		}
	}
}


static COLD void reset_channels(FM_CH *CH)
{
	int c,s;

	ym2612.OPN.ST.mode   = 0;	/* normal mode */
	ym2612.OPN.ST.TA     = 0;
	//ym2612.OPN.ST.TAC    = 0;
	ym2612.OPN.ST.TB     = 0;
	//ym2612.OPN.ST.TBC    = 0;

	for( c = 0 ; c < 6 ; c++ )
	{
		CH[c].fc = 0;
		for(s = 0 ; s < 4 ; s++ )
		{
			CH[c].SLOT[s].Incr = -1;
			CH[c].SLOT[s].key = 0;
			CH[c].SLOT[s].phase = 0;
			CH[c].SLOT[s].ar = CH[c].SLOT[s].ksr = 0;
			CH[c].SLOT[s].ar_ksr = 0;
			CH[c].SLOT[s].ssg = CH[c].SLOT[s].ssgn = 0;
			CH[c].SLOT[s].state= EG_OFF;
			CH[c].SLOT[s].volume = MAX_ATT_INDEX;
			CH[c].SLOT[s].vol_out = MAX_ATT_INDEX;
		}
		CH[c].mem_value = CH[c].op1_out = 0;
	}
	ym2612.slot_mask = 0;
	ym2612.ssg_mask = 0;
}

/* initialize generic tables */
static void init_tables(void)
{
	signed int i,x,y,p;
	signed int n;

	if (ym_init_tab) return;
	ym_init_tab = 1;

	(void)i; (void)x; (void)n;
	(void)y; (void)p;


	/* (LFO PM table: computed on demand, see lfo_pm_val) */
}


/* CSM Key Controll */
#if 0
INLINE void CSMKeyControll(FM_CH *CH)
{
	/* this is wrong, atm */

	/* all key on */
	FM_KEYON(CH,SLOT1);
	FM_KEYON(CH,SLOT2);
	FM_KEYON(CH,SLOT3);
	FM_KEYON(CH,SLOT4);
}
#endif


/* prescaler set (and make time tables) */
static COLD void OPNSetPres(int pres)
{
	int i;

	/* frequency base */
	fb_num = ym2612.OPN.ST.clock;
	fb_den = ym2612.OPN.ST.rate * pres;
	if (!ym2612.OPN.ST.rate) { fb_num = 0; fb_den = 1; }

	ym2612.OPN.eg_timer_add  = (UINT32)(((UINT64)fb_num << EG_SH) / fb_den);
	ym2612.OPN.ST.freqbase = 0; /* (unused: the integer ratio above is used instead) */

	/* make time tables */
	init_timetables( dt_tab );

	/* there are 2048 FNUMs that can be generated using FNUM/BLK registers
        but LFO works with one more bit of a precision so we really need 4096 elements */
	/* calculate fnumber -> increment counter table */
	{	/* fn_table[i] = i * 32 * freqbase * 2^(16-10): kept as one 16.16 constant */
		UINT64 K16 = ((UINT64)fb_num << (5 + FREQ_SH - 10 + 16)) / fb_den;
		fn_K_int = (UINT32)(K16 >> 16); fn_K_frac = (UINT32)(K16 & 0xffff);
	}

	/* LFO freq. table */
	for(i = 0; i < 8; i++)
	{
		/* Amplitude modulation: 64 output levels (triangle waveform); 1 level lasts for one of "lfo_samples_per_step" samples */
		/* Phase modulation: one entry from lfo_pm_output lasts for one of 4 * "lfo_samples_per_step" samples  */
		ym2612.OPN.lfo_freq[i] = (UINT32)(((UINT64)fb_num << LFO_SH) / ((UINT64)fb_den * lfo_samples_per_step[i]));
	}
}


/* write a OPN register (0x30-0xff) */
static COLD int OPNWriteReg(int r, int v)
{
	int ret = 1;
	FM_CH *CH;
	FM_SLOT *SLOT;

	UINT8 c = OPN_CHAN(r);

	if (c == 3) return 0; /* 0xX3,0xX7,0xXB,0xXF */

	if (r >= 0x100) c+=3;

	CH = &ym2612.CH[c];

	SLOT = &(CH->SLOT[OPN_SLOT(r)]);

	switch( r & 0xf0 ) {
	case 0x30:	/* DET , MUL */
		set_det_mul(CH,SLOT,v);
		break;

	case 0x40:	/* TL */
		set_tl(SLOT,v);
		break;

	case 0x50:	/* KS, AR */
		set_ar_ksr(CH,SLOT,v);
		break;

	case 0x60:	/* bit7 = AM ENABLE, DR | depends on ksr */
		set_dr(SLOT,v);
		if(v&0x80) CH->AMmasks |=   1<<OPN_SLOT(r);
		else       CH->AMmasks &= ~(1<<OPN_SLOT(r));
		break;

	case 0x70:	/*     SR | depends on ksr */
		set_sr(SLOT,v);
		break;

	case 0x80:	/* SL, RR | depends on ksr */
		set_sl_rr(SLOT,v);
		break;

	case 0x90:	/* SSG-EG */
		SLOT->ssg =  v&0x0f;
		SLOT->ssg ^= SLOT->ssgn;
		if (v&0x08) ym2612.ssg_mask |=   1<<(OPN_SLOT(r) + c*4);
		else        ym2612.ssg_mask &= ~(1<<(OPN_SLOT(r) + c*4));
		if (SLOT->state > EG_REL)
			recalc_volout(SLOT);
		break;

	case 0xa0:
		switch( OPN_SLOT(r) ){
		case 0:		/* 0xa0-0xa2 : FNUM1 | depends on fn_h (below) */
			{
				UINT32 fn = ((UINT32)(ym2612.OPN.ST.fn_h & 7) << 8) | v;
				UINT8 blk = ym2612.OPN.ST.fn_h >> 3;
				/* keyscale code */
				CH->kcode = (blk<<2) | opn_fktable[fn >> 7];
				/* phase increment counter */
				CH->fc = fn_val(fn*2)>>(7-blk);

				/* store fnum in clear form for LFO PM calculations */
				CH->block_fnum = (blk<<11) | fn;

				CH->SLOT[SLOT1].Incr=-1;
			}
			break;
		case 1:		/* 0xa4-0xa6 : FNUM2,BLK */
			ym2612.OPN.ST.fn_h = v & 0x3f;
			ret = 0;
			break;
		case 2:		/* 0xa8-0xaa : 3CH FNUM1 */
			if(r < 0x100)
			{
				UINT32 fn = (((UINT32)(ym2612.OPN.SL3.fn_h&7))<<8) + v;
				UINT8 blk = ym2612.OPN.SL3.fn_h>>3;
				/* keyscale code */
				ym2612.OPN.SL3.kcode[c]= (blk<<2) | opn_fktable[fn >> 7];
				/* phase increment counter */
				ym2612.OPN.SL3.fc[c] = fn_val(fn*2)>>(7-blk);
				ym2612.OPN.SL3.block_fnum[c] = (blk<<11) | fn;
				ym2612.CH[2].SLOT[SLOT1].Incr=-1;
			}
			break;
		case 3:		/* 0xac-0xae : 3CH FNUM2,BLK */
			if(r < 0x100)
				ym2612.OPN.SL3.fn_h = v&0x3f;
			ret = 0;
			break;
		default:
			ret = 0;
			break;
		}
		break;

	case 0xb0:
		switch( OPN_SLOT(r) ){
		case 0:		/* 0xb0-0xb2 : FB,ALGO */
			{
				int feedback = (v>>3)&7;
				CH->ALGO = v&7;
				CH->FB   = feedback ? feedback+6 : 0;
			}
			break;
		case 1:		/* 0xb4-0xb6 : L , R , AMS , PMS (YM2612/YM2610B/YM2610/YM2608) */
			{
				int panshift = c<<1;

				/* b0-2 PMS */
				CH->pms = (v & 7) * 32; /* CH->pms = PM depth * 32 (index in lfo_pm_table) */

				/* b4-5 AMS */
				CH->ams = lfo_ams_depth_shift[(v>>4) & 3];

				/* PAN :  b7 = L, b6 = R */
				ym2612.OPN.pan &= ~(3<<panshift);
				ym2612.OPN.pan |= ((v & 0xc0) >> 6) << panshift; // ..LRLR
			}
			break;
		default:
			ret = 0;
			break;
		}
		break;
	default:
		ret = 0;
		break;
	}

	return ret;
}


/*******************************************************************************/
/*      YM2612 local section                                                   */
/*******************************************************************************/

/* Generate samples for YM2612 */
int YM2612UpdateOne_(s32 *buffer, int length, int stereo, int is_buf_empty)
{
	int pan;
	int active_chs = 0;
	int flags = stereo ? 1:0;

	// if !is_buf_empty, it means it has valid samples to mix with, else it may contain trash
	if (is_buf_empty) memset32(buffer, 0, length * 3);	/* (DS: the three planes, see out_pass) */

/*
	{
		int c, s;
		ppp();
		for (c = 0; c < 6; c++) {
			int slr = 0, slm;
			printf("%i: ", c);
			for (s = 0; s < 4; s++) {
				if (ym2612.CH[c].SLOT[s].state != EG_OFF) slr = 1;
				printf(" %i", ym2612.CH[c].SLOT[s].state != EG_OFF);
			}
			slm = (ym2612.slot_mask&(0xf<<(c*4))) ? 1 : 0;
			printf(" | %i", slm);
			printf(" | %i\n", ym2612.CH[c].SLOT[SLOT1].Incr==-1);
			if (slr != slm) exit(1);
		}
	}
*/
	/* refresh PG and EG */
	refresh_fc_eg_chan( &ym2612.CH[0] );
	refresh_fc_eg_chan( &ym2612.CH[1] );
	if( (ym2612.OPN.ST.mode & 0xc0) )
		/* 3SLOT MODE */
		refresh_fc_eg_chan_sl3();
	else
		refresh_fc_eg_chan( &ym2612.CH[2] );
	refresh_fc_eg_chan( &ym2612.CH[3] );
	refresh_fc_eg_chan( &ym2612.CH[4] );
	refresh_fc_eg_chan( &ym2612.CH[5] );

	pan = ym2612.OPN.pan;

	/* mix to 32bit dest */
	// flags: stereo, ssg_enabled, disabled, _, pan_r, pan_l
	chan_render_prep();
	eg_prepare(length);	/* (DS: where the envelope counts fall in this chunk) */
	ch_allot();		/* (DS: which channels take the chip's rate) */
#define	BIT_IF(v,b,c)	{ v &= ~(1<<(b)); if (c) v |= 1<<(b); }
	BIT_IF(flags, 1, (ym2612.ssg_mask & 0x00000f) && (ym2612.OPN.ST.flags & 1));
	if (ym2612.slot_mask & 0x00000f) active_chs |= chan_render(buffer, length, 0, flags|((pan&0x003)<<4)) << 0;
	BIT_IF(flags, 1, (ym2612.ssg_mask & 0x0000f0) && (ym2612.OPN.ST.flags & 1));
	if (ym2612.slot_mask & 0x0000f0) active_chs |= chan_render(buffer, length, 1, flags|((pan&0x00c)<<2)) << 1;
	BIT_IF(flags, 1, (ym2612.ssg_mask & 0x000f00) && (ym2612.OPN.ST.flags & 1));
	if (ym2612.slot_mask & 0x000f00) active_chs |= chan_render(buffer, length, 2, flags|((pan&0x030)   )) << 2;
	BIT_IF(flags, 1, (ym2612.ssg_mask & 0x00f000) && (ym2612.OPN.ST.flags & 1));
	if (ym2612.slot_mask & 0x00f000) active_chs |= chan_render(buffer, length, 3, flags|((pan&0x0c0)>>2)) << 3;
	BIT_IF(flags, 1, (ym2612.ssg_mask & 0x0f0000) && (ym2612.OPN.ST.flags & 1));
	if (ym2612.slot_mask & 0x0f0000) active_chs |= chan_render(buffer, length, 4, flags|((pan&0x300)>>4)) << 4;
	ym2612.OPN.lfo_ampm = crct.pack >> 16; // need_save; now because ch5 might skip updating it
	BIT_IF(flags, 1, (ym2612.ssg_mask & 0xf00000) && (ym2612.OPN.ST.flags & 1));
	if (ym2612.slot_mask & 0xf00000) active_chs |= chan_render(buffer, length, 5, flags|((pan&0xc00)>>6)|(!!ym2612.dacen<<2)) << 5;
#undef	BIT_IF
	chan_render_finish(buffer, length, active_chs);

	return active_chs; // 1 if buffer updated
}


/* initialize YM2612 emulator */
COLD void YM2612Init_(int clock, int rate, int flags)
{
	memset(&ym2612, 0, sizeof(ym2612));
	memset(cic_i, 0, sizeof(cic_i)); memset(cic_c, 0, sizeof(cic_c));	/* (DS: the output's low-pass) */
	init_tables();

	ym2612.OPN.ST.clock = clock;
	ym2612.OPN.ST.rate = rate;
	ym2612.OPN.ST.flags = flags;

	OPNSetPres( 6*24 );

	/* Extend handler */
	YM2612ResetChip_();
}


/* reset */
COLD void YM2612ResetChip_(void)
{
	int i;

	memset(ym2612.REGS, 0, sizeof(ym2612.REGS));

	set_timers( 0x30 ); /* mode 0 , timer reset */
	ym2612.REGS[0x27] = 0x30;

	ym2612.OPN.eg_timer = 0;
	ym2612.OPN.eg_cnt   = 0;
	ym2612.OPN.lfo_inc = 0;
	ym2612.OPN.lfo_cnt = 0;
	ym2612.OPN.lfo_ampm = 126 << 8;
	ym2612.OPN.ST.status = 0;

	reset_channels( &ym2612.CH[0] );
	for(i = 0xb6 ; i >= 0xb4 ; i-- )
	{
		OPNWriteReg(i      ,0xc0);
		OPNWriteReg(i|0x100,0xc0);
		ym2612.REGS[i      ] = 0xc0;
		ym2612.REGS[i|0x100] = 0xc0;
	}
	for(i = 0xb2 ; i >= 0x30 ; i-- )
	{
		OPNWriteReg(i      ,0);
		OPNWriteReg(i|0x100,0);
	}
	for(i = 0x26 ; i >= 0x20 ; i-- ) OPNWriteReg(i,0);
	/* DAC mode clear */
	ym2612.dacen = 0;
	ym2612.dacout = 0;
	ym2612.addr_A1 = 0;
}


/* YM2612 write */
/* a = address */
/* v = value   */
/* returns 1 if sample affecting state changed */
COLD int YM2612Write_(unsigned int a, unsigned int v)
{
	int addr, ret=1;

	v &= 0xff;	/* adjust to 8 bit bus */

	switch( a & 3 ){
	case 0:	/* address port 0 */
	case 2:	/* address port 1 */
		/* reminder: this is not used, see ym2612_write_local() */
		ym2612.OPN.ST.address = v;
		ym2612.addr_A1 = (a & 2) >> 1;
		ret = 0;
		break;

	case 1:
	case 3:	/* data port */
		addr = ym2612.OPN.ST.address | ((int)ym2612.addr_A1 << 8);

		switch( addr & 0x1f0 )
		{
		case 0x20:	/* 0x20-0x2f Mode */
			switch( addr )
			{
			case 0x22:	/* LFO FREQ (YM2608/YM2610/YM2610B/YM2612) */
				if (v&0x08) /* LFO enabled ? */
				{
					ym2612.OPN.lfo_inc = ym2612.OPN.lfo_freq[v&7];
				}
				else
				{
					ym2612.OPN.lfo_inc = 0;
					ym2612.OPN.lfo_cnt = 0;
					ym2612.OPN.lfo_ampm = 126 << 8;
				}
				break;
#if 0 // handled elsewhere
			case 0x24: { // timer A High 8
					int TAnew = (ym2612.OPN.ST.TA & 0x03)|(((int)v)<<2);
					if(ym2612.OPN.ST.TA != TAnew) {
						// we should reset ticker only if new value is written. Outrun requires this.
						ym2612.OPN.ST.TA = TAnew;
						ym2612.OPN.ST.TAC = (1024-TAnew)*18;
						ym2612.OPN.ST.TAT = 0;
					}
				}
				ret=0;
				break;
			case 0x25: { // timer A Low 2
					int TAnew = (ym2612.OPN.ST.TA & 0x3fc)|(v&3);
					if(ym2612.OPN.ST.TA != TAnew) {
						ym2612.OPN.ST.TA = TAnew;
						ym2612.OPN.ST.TAC = (1024-TAnew)*18;
						ym2612.OPN.ST.TAT = 0;
					}
				}
				ret=0;
				break;
			case 0x26: // timer B
				if(ym2612.OPN.ST.TB != v) {
					ym2612.OPN.ST.TB = v;
					ym2612.OPN.ST.TBC  = (256-v)<<4;
					ym2612.OPN.ST.TBC *= 18;
					ym2612.OPN.ST.TBT  = 0;
				}
				ret=0;
				break;
#endif
			case 0x27:	/* mode, timer control */
				set_timers( v );
				ret=0;
				break;
			case 0x28:	/* key on / off */
				{
					UINT8 c;

					c = v & 0x03;
					if( c == 3 ) { ret=0; break; }
					if( v&0x04 ) c+=3;
					if(v&0x10) FM_KEYON(c,SLOT1); else FM_KEYOFF(c,SLOT1);
					if(v&0x20) FM_KEYON(c,SLOT2); else FM_KEYOFF(c,SLOT2);
					if(v&0x40) FM_KEYON(c,SLOT3); else FM_KEYOFF(c,SLOT3);
					if(v&0x80) FM_KEYON(c,SLOT4); else FM_KEYOFF(c,SLOT4);
					break;
				}
			case 0x2a:	/* DAC data (YM2612) */
				ym2612.dacout = ((int)v - 0x80) << DAC_SHIFT;
				ret=0;
				break;
			case 0x2b:	/* DAC Sel  (YM2612) */
				/* b7 = dac enable */
				ym2612.dacen = v & 0x80;
				ret=0;
				break;
			default:
				break;
			}
			break;
		default:	/* 0x30-0xff OPN section */
			/* write register */
			ret = OPNWriteReg(addr,v);
		}
		break;
	}

	return ret;
}

