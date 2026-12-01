/* Musashi glue (reference core; used by the host tools and as a fallback DS build). */
#include "md.h"
#include "cpu.h"
#include "m68k.h"

unsigned int m68k_read_memory_8(unsigned int a)  { return md_read8(a); }
unsigned int m68k_read_memory_16(unsigned int a) { return md_read16(a); }
unsigned int m68k_read_memory_32(unsigned int a) { return md_read32(a); }
void m68k_write_memory_8(unsigned int a, unsigned int d)  { md_write8(a, d); }
void m68k_write_memory_16(unsigned int a, unsigned int d) { md_write16(a, d); }
void m68k_write_memory_32(unsigned int a, unsigned int d) { md_write32(a, d); }
unsigned int m68k_read_disassembler_8(unsigned int a)  { return md_read8(a); }
unsigned int m68k_read_disassembler_16(unsigned int a) { return md_read16(a); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return md_read32(a); }

int md_illegal(int opcode)
{
    (void)opcode;
    if ((m68k_get_reg(NULL, M68K_REG_PPC) & 0xFFFFFF) != HOOK_SPRITE) return 0;
    md_sprite_hook(m68k_get_reg(NULL, M68K_REG_A0), m68k_get_reg(NULL, M68K_REG_A5));
    m68k_set_reg(M68K_REG_PC, HOOK_SPRITE + 4);
    return 1;
}

void cpu_rom_prepare(void) {}
void cpu_init(void) { m68k_init(); m68k_set_cpu_type(M68K_CPU_TYPE_68000); }
void cpu_reset(void) { m68k_pulse_reset(); }
int  cpu_run(int cycles) { return m68k_execute(cycles); }
uint32_t cpu_pc(void) { return m68k_get_reg(NULL, M68K_REG_PC) & 0xFFFFFF; }
void cpu_set_irq(int level) { m68k_set_irq(level); }
