@ OutRunners DS - the YM2612 operators, one operator over a run of computations (ARM7, IWRAM).
@ Called by ym2612.arm.c for each segment where the operator's level stays put. The same
@ arithmetic as its C (OPV): s = phase >> 16 (+ modulation >> 1); the level table at the offset
@ ym_sin512x4[s & 0x1ff], negated when s & 0x200.
@ Registers in the loops: r0 phase, r1 step, r2 level table, r7 ym_sin512x4, r8 0x1ff.

    .arm
    .section .text.ym_kern, "ax", %progbits
    .align 2

@ the scaffolding: count in \cnt; the body for one computation in the macro \pt; two per turn
.macro LOOP2 cnt, pt
    tst     \cnt, #1
    beq     1f
    \pt
1:  movs    \cnt, \cnt, lsr #1
    beq     3f
2:  \pt
    \pt
    subs    \cnt, \cnt, #1
    bne     2b
3:
.endm

@ the level of the operator at s (in \s, any sign) -> \v (scratch \t: none needed besides \v)
.macro LEVEL s, v
    and     \v, r8, \s
    ldr     \v, [r7, \v, lsl #2]
    tst     \s, #0x200
    ldrh    \v, [r2, \v]
    rsbne   \v, \v, #0
.endm
@ the same, unmodulated: s = phase >> 16 (r0)
.macro LEVEL0 v
    and     \v, r8, r0, lsr #16
    ldr     \v, [r7, \v, lsl #2]
    tst     r0, #0x02000000
    ldrh    \v, [r2, \v]
    rsbne   \v, \v, #0
.endm

.macro PROLOGUE
    push    {r4-r11, lr}
    ldr     r7, =ym_sin512x4
    ldr     r8, =0x1ff
.endm
.macro EPILOGUE
    pop     {r4-r11, lr}
    bx      lr
.endm

@ UINT32 k_op1(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *dst, int count, INT32 *op1, int fbsh)
@ dst[n] = operator 1's output of the computation before; op1 = (output n-1 << 16) | output n;
@ fbsh: the feedback shift (32: no feedback, the shift then gives 0)
.macro P_OP1
    add     r9, r5, r5, lsl #16
    mov     r9, r9, asr #16
    add     r9, r0, r9, lsl r6
    and     r10, r8, r9, lsr #16
    ldr     r10, [r7, r10, lsl #2]
    tst     r9, #0x02000000
    ldrh    r10, [r2, r10]
    rsbne   r10, r10, #0
    strh    r5, [r3], #2
    mov     r5, r5, lsl #16
    mov     r10, r10, lsl #16
    orr     r5, r5, r10, lsr #16
    add     r0, r0, r1
.endm
    .global k_op1
k_op1:
    PROLOGUE
    ldr     r4, [sp, #36]
    ldr     r11, [sp, #40]
    ldr     r6, [sp, #44]
    ldr     r5, [r11]
    LOOP2   r4, P_OP1
    str     r5, [r11]
    EPILOGUE
    .pool

@ UINT32 k_mod_set(UINT32 a, UINT32 inc, const UINT16 *pt, const s16 *src, s16 *dst, int count)
@ dst[n] = OP(a, src[n])   (src may be dst)
.macro P_MOD_SET
    ldrsh   r9, [r3], #2
    mov     r10, r0, lsr #16
    add     r9, r10, r9, asr #1
    LEVEL   r9, r10
    strh    r10, [r4], #2
    add     r0, r0, r1
.endm
    .global k_mod_set
k_mod_set:
    PROLOGUE
    ldr     r4, [sp, #36]
    ldr     r5, [sp, #40]
    LOOP2   r5, P_MOD_SET
    EPILOGUE
    .pool

@ UINT32 k_mod_add(UINT32 a, UINT32 inc, const UINT16 *pt, const s16 *src, s16 *dst, int count)
@ dst[n] += OP(a, src[n])
.macro P_MOD_ADD
    ldrsh   r9, [r3], #2
    mov     r10, r0, lsr #16
    add     r9, r10, r9, asr #1
    LEVEL   r9, r10
    ldrsh   r11, [r4]
    add     r10, r10, r11
    strh    r10, [r4], #2
    add     r0, r0, r1
.endm
    .global k_mod_add
k_mod_add:
    PROLOGUE
    ldr     r4, [sp, #36]
    ldr     r5, [sp, #40]
    LOOP2   r5, P_MOD_ADD
    EPILOGUE
    .pool

@ UINT32 k_free_set(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *dst, int count)
.macro P_FREE_SET
    LEVEL0  r10
    strh    r10, [r3], #2
    add     r0, r0, r1
.endm
    .global k_free_set
k_free_set:
    PROLOGUE
    ldr     r5, [sp, #36]
    LOOP2   r5, P_FREE_SET
    EPILOGUE
    .pool

@ UINT32 k_free_add(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *dst, int count)
.macro P_FREE_ADD
    LEVEL0  r10
    ldrsh   r11, [r3]
    add     r10, r10, r11
    strh    r10, [r3], #2
    add     r0, r0, r1
.endm
    .global k_free_add
k_free_add:
    PROLOGUE
    ldr     r5, [sp, #36]
    LOOP2   r5, P_FREE_ADD
    EPILOGUE
    .pool

@ UINT32 k_mod_delay(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *buf, int count, INT32 *mem)
@ v = OP(a, buf[n]); buf[n] = mem; mem = v
.macro P_MOD_DELAY
    ldrsh   r9, [r3]
    mov     r10, r0, lsr #16
    add     r9, r10, r9, asr #1
    LEVEL   r9, r10
    strh    r6, [r3], #2
    mov     r6, r10
    add     r0, r0, r1
.endm
    .global k_mod_delay
k_mod_delay:
    PROLOGUE
    ldr     r5, [sp, #36]
    ldr     r11, [sp, #40]
    ldr     r6, [r11]
    LOOP2   r5, P_MOD_DELAY
    str     r6, [r11]
    EPILOGUE
    .pool

@ UINT32 k_free_add_delay(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *buf, int count, INT32 *mem)
@ v = buf[n] + OP(a); buf[n] = mem; mem = v
.macro P_FREE_ADD_DELAY
    LEVEL0  r10
    ldrsh   r9, [r3]
    add     r10, r10, r9
    strh    r6, [r3], #2
    mov     r6, r10
    add     r0, r0, r1
.endm
    .global k_free_add_delay
k_free_add_delay:
    PROLOGUE
    ldr     r5, [sp, #36]
    ldr     r11, [sp, #40]
    ldr     r6, [r11]
    LOOP2   r5, P_FREE_ADD_DELAY
    str     r6, [r11]
    EPILOGUE
    .pool

@ UINT32 k_free_delay(UINT32 a, UINT32 inc, const UINT16 *pt, s16 *dst, int count, INT32 *mem)
@ v = OP(a); dst[n] = mem; mem = v
.macro P_FREE_DELAY
    LEVEL0  r10
    strh    r6, [r3], #2
    mov     r6, r10
    add     r0, r0, r1
.endm
    .global k_free_delay
k_free_delay:
    PROLOGUE
    ldr     r5, [sp, #36]
    ldr     r11, [sp, #40]
    ldr     r6, [r11]
    LOOP2   r5, P_FREE_DELAY
    str     r6, [r11]
    EPILOGUE
    .pool

@ the last operator (a carrier), into the output's low-pass (a CIC filter: three running sums at the chip's
@ rate here, three differences at the output's rate in ym2612.arm.c, which make a box of YM_CPO chip samples
@ three times over, 3 x YM_CPO - 2 taps)
@ UINT32 k_cic_mod(UINT32 a, UINT32 inc, const UINT16 *pt, const s16 *src, s32 *out, int nsmp, int osr, const s16 *add, s32 *st)
@ UINT32 k_cic_free(UINT32 a, UINT32 inc, const UINT16 *pt, const s16 *add, s32 *out, int nsmp, int osr, s32 *st)
@ each computation x = OP(a, src[n]) (+ add[n] when add is not NULL), or OP(a) + add[n]; the sums st[0..2]
@ (i1 += x, i2 += i1, i3 += i2) take each chip sample: osr YM_CPO, a computation each; osr 1, one computation
@ held over the YM_CPO chip samples. out[i] = i3 at the end of output sample i. (The sums wrap around: the
@ differences give the exact result anyway.)
#include "ym_cfg.h"
.macro INTEG
    add     r6, r6, r10
    add     r12, r12, r6
    add     lr, lr, r12
.endm
.macro X_MOD
    ldrsh   r9, [r3], #2
    mov     r10, r0, lsr #16
    add     r9, r10, r9, asr #1
    LEVEL   r9, r10
    add     r0, r0, r1
.endm
.macro X_MOD_ADD
    ldrsh   r9, [r3], #2
    mov     r10, r0, lsr #16
    add     r9, r10, r9, asr #1
    LEVEL   r9, r10
    ldrsh   r9, [r11], #2
    add     r0, r0, r1
    add     r10, r10, r9
.endm
.macro X_FREE_ADD
    LEVEL0  r10
    ldrsh   r9, [r3], #2
    add     r0, r0, r1
    add     r10, r10, r9
.endm
@ the loop over the output samples (r5), osr in r9 at entry; the sums in r6, r12, lr
.macro CIC body
    cmp     r9, #1
    beq     5f
4:  .rept   YM_CPO
    \body
    INTEG
    .endr
    str     lr, [r4], #4
    subs    r5, r5, #1
    bne     4b
    b       7f
5:  \body
    .rept   YM_CPO
    INTEG
    .endr
    str     lr, [r4], #4
    subs    r5, r5, #1
    bne     5b
7:
.endm
    .global k_cic_mod
k_cic_mod:
    PROLOGUE
    ldr     r4, [sp, #36]
    ldr     r5, [sp, #40]
    ldr     r11, [sp, #48]
    ldr     r9, [sp, #52]
    ldmia   r9, {r6, r12, lr}
    ldr     r9, [sp, #44]
    cmp     r11, #0
    bne     8f
    CIC     X_MOD
    b       9f
8:  CIC     X_MOD_ADD
9:  ldr     r9, [sp, #52]
    stmia   r9, {r6, r12, lr}
    EPILOGUE
    .pool

    .global k_cic_free
k_cic_free:
    PROLOGUE
    ldr     r4, [sp, #36]
    ldr     r5, [sp, #40]
    ldr     r9, [sp, #48]
    ldmia   r9, {r6, r12, lr}
    ldr     r9, [sp, #44]
    CIC     X_FREE_ADD
    ldr     r9, [sp, #48]
    stmia   r9, {r6, r12, lr}
    EPILOGUE
    .pool
