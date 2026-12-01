/* 68000 core interface: implemented by cpu/musashi/cpu_musashi.c or cpu/cyclone/cpu_cyclone.c */
#ifndef CPU_H
#define CPU_H
#include <stdint.h>

void     cpu_init(void);          /* once */
void     cpu_reset(void);         /* reads SSP/PC from the vectors */
int      cpu_run(int cycles);     /* returns the cycles actually executed */
uint32_t cpu_pc(void);            /* 68k PC (24-bit) between cpu_run calls */
void     cpu_set_irq(int level);
void     cpu_rom_prepare(void);   /* convert md.rom to the byte order the core fetches from */

/* shared memory map (system.c) */
uint32_t md_read8(uint32_t a);
uint32_t md_read16(uint32_t a);
uint32_t md_read32(uint32_t a);
void     md_write8(uint32_t a, uint32_t d);
void     md_write16(uint32_t a, uint32_t d);
void     md_write32(uint32_t a, uint32_t d);

/* called by the cores */
int      md_int_ack(int level);              /* returns -1 (autovector) */
int      md_sprite_hook(uint32_t a0, uint32_t a5);  /* emulates the instruction at HOOK_SPRITE */
#define  HOOK_SPRITE 0x9BA

/* ROM byte order: Cyclone fetches opcodes with native halfword loads, so its ROM copy is
   stored as little-endian 16-bit words. */
#ifdef CPU_CYCLONE
#define ROM8(a)       (md.rom[(a) ^ 1])
#define ROM16(a)      (*(const uint16_t *)(md.rom + (a)))
#define ROM16W(a, v)  (*(uint16_t *)(md.rom + (a)) = (uint16_t)(v))
#else
#define ROM8(a)       (md.rom[(a)])
#define ROM16(a)      ((uint16_t)((md.rom[(a)] << 8) | md.rom[(a) + 1]))
#define ROM16W(a, v)  (md.rom[(a)] = (uint8_t)((v) >> 8), md.rom[(a) + 1] = (uint8_t)(v))
#endif

#endif
