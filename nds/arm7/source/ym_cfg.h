/* OutRunners DS: the FM's output rate, shared by ym2612.arm.c, ym_kern.s and snd.arm.c.
   YM_CPO chip samples (7670453 / 144 = 53267 Hz) per output sample: 3, an output of 17751 Hz. */
#ifndef YM_CFG_H
#define YM_CFG_H
#ifndef YM_CPO
#define YM_CPO 3
#endif
#define YM_CHUNK 128                                  /* output samples per call (snd.arm.c's chunk) */
#define CIC_G (YM_CPO * YM_CPO * YM_CPO)             /* the FM low-pass's gain (ym2612.arm.c) */
#define CIC_K ((65536 + CIC_G / 2) / CIC_G)              /* 1 / CIC_G, 16.16 */
#endif
