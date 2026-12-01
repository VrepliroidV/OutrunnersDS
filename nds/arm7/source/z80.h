#ifndef Z80_Z80_H_
#define Z80_Z80_H_

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef struct z80 z80;
struct z80 {
  uint8_t (*read_byte)(void*, uint16_t);
  void (*write_byte)(void*, uint16_t, uint8_t);
  uint8_t (*port_in)(z80*, uint8_t);
  void (*port_out)(z80*, uint8_t, uint8_t);
  void* userdata;

  unsigned long cyc; // cycle count (t-states)

  uint16_t pc, sp, ix, iy; // special purpose registers
  uint16_t mem_ptr; // "wz" register
  uint8_t a, b, c, d, e, h, l; // main registers
  uint8_t a_, b_, c_, d_, e_, h_, l_, f_; // alternate registers
  uint8_t i, r; // interrupt vector, memory refresh

  // flags: sign, zero, yf, half-carry, xf, parity/overflow, negative, carry
  uint8_t sf, zf, yf, hf, xf, pf, nf, cf;   /* (bytes, not bit fields: faster on the ARM7) */

  uint8_t iff_delay;
  uint8_t interrupt_mode;
  uint8_t int_data;
  uint8_t iff1, iff2;
  uint8_t halted;
  uint8_t int_pending, nmi_pending;
};

void z80_init(z80* const z);
void z80_step(z80* const z);
int z80_run(z80* const z, unsigned stop, int max);   /* (OutRunners DS) */
void z80_gen_nmi(z80* const z);
void z80_gen_int(z80* const z, uint8_t data);

#endif // Z80_Z80_H_
