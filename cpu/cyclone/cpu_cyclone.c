/* Cyclone glue: the 68000 runs as generated ARM assembly (Cyclone.s, GPLv2/MAME licence).
   Cyclone fetches opcodes straight from memory with halfword loads, so the ROM is kept as
   little-endian 16-bit words; RAM stays big-endian and is only reached through the handlers. */
#include <string.h>
#include "md.h"
#include "cpu.h"
#include "Cyclone.h"

struct Cyclone cyc;
volatile uint32_t cpu_ram_exec;   /* jumps into non-ROM space (unexpected for this game) */

/* ---- memory handlers, called directly by Cyclone (MEMHANDLERS_DIRECT_PREFIX "cyclone_") ---- */
#define IS_RAM(a) (((a) & 0xE00000) == 0xE00000)
#define IS_ROM(a) (((a) & 0xFFFFFF) < md.rom_size)

unsigned int cyclone_read8(unsigned int a)
{
    if (IS_RAM(a)) return md.ram[a & 0xFFFF];
    if (IS_ROM(a)) return md.rom[(a & 0xFFFFFF) ^ 1];
    return md_read8(a);
}
unsigned int cyclone_read16(unsigned int a)
{
    if (IS_RAM(a)) { const uint8_t *p = md.ram + (a & 0xFFFF); return (p[0] << 8) | p[1]; }
    if (IS_ROM(a)) return *(const uint16_t *)(md.rom + (a & 0xFFFFFE));
    return md_read16(a);
}
unsigned int cyclone_read32(unsigned int a)
{
    if (IS_RAM(a) && (a & 0xFFFF) <= 0xFFFC) {
        const uint8_t *p = md.ram + (a & 0xFFFF);
        return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    }
    if (IS_ROM(a)) { const uint16_t *p = (const uint16_t *)(md.rom + (a & 0xFFFFFE)); return ((uint32_t)p[0] << 16) | p[1]; }
    return md_read32(a);
}
void cyclone_write8(unsigned int a, unsigned char d)
{
    if (IS_RAM(a)) { md.ram[a & 0xFFFF] = d; return; }
    md_write8(a, d);
}
void cyclone_write16(unsigned int a, unsigned short d)
{
    if (IS_RAM(a)) { uint8_t *p = md.ram + (a & 0xFFFF); p[0] = (uint8_t)(d >> 8); p[1] = (uint8_t)d; return; }
    md_write16(a, d);
}
void cyclone_write32(unsigned int a, unsigned int d)
{
    if (IS_RAM(a) && (a & 0xFFFF) <= 0xFFFC) {
        uint8_t *p = md.ram + (a & 0xFFFF);
        p[0] = (uint8_t)(d >> 24); p[1] = (uint8_t)(d >> 16); p[2] = (uint8_t)(d >> 8); p[3] = (uint8_t)d;
        return;
    }
    md_write32(a, d);
}
unsigned int cyclone_fetch8(unsigned int a)  { return cyclone_read8(a); }
unsigned int cyclone_fetch16(unsigned int a) { return cyclone_read16(a); }
unsigned int cyclone_fetch32(unsigned int a) { return cyclone_read32(a); }

/* takes and returns PC in "membase + pc" form */
unsigned int cyclone_checkpc(unsigned int pc)
{
    pc = (pc - cyc.membase) & 0xFFFFFF;
    if (pc >= md.rom_size) { cpu_ram_exec++; pc = 0x200; }   /* never expected here */
    cyc.membase = (int)(uintptr_t)md.rom;
    return cyc.membase + pc;
}

static int irq_ack(int level) { return md_int_ack(level); }

static int unrecognized(void)
{
    uint32_t pc = (cyc.pc - cyc.membase) & 0xFFFFFF;     /* address of the opcode */
    if (pc != HOOK_SPRITE) return 0;
    md_sprite_hook(cyc.a[0], cyc.a[5]);
    cyc.pc = cyc.membase + HOOK_SPRITE + 4;
    cyc.cycles -= 16;
    return 1;
}

void cpu_rom_prepare(void)
{
    static uint8_t *done;
    if (done == md.rom) return;
    for (uint32_t i = 0; i + 1 < md.rom_size; i += 2) { uint8_t t = md.rom[i]; md.rom[i] = md.rom[i + 1]; md.rom[i + 1] = t; }
    done = md.rom;
}

void cpu_init(void) { CycloneInit(); }

void cpu_reset(void)
{
    memset(&cyc, 0, sizeof(cyc));
    cyc.IrqCallback = irq_ack;
    cyc.UnrecognizedCallback = unrecognized;
    CycloneReset(&cyc);
}

int cpu_run(int cycles)
{
    cyc.cycles = cycles;
    CycloneRun(&cyc);
    return cycles - cyc.cycles;
}

uint32_t cpu_pc(void) { return (cyc.pc - cyc.membase) & 0xFFFFFF; }
void cpu_set_irq(int level) { cyc.irq = (unsigned char)level; }
