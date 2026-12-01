/* Memory map, I/O, interrupts and the frame loop. */
#include <string.h>
#include "md.h"
#include "cpu.h"

md_t md;

__attribute__((weak)) void plat_vblank(void) {}

/* ---------------- interrupts ---------------- */
static void update_irq(void)
{
    if (md.vdp.vint_pending && (md.vdp.reg[1] & 0x20)) cpu_set_irq(6);
    else if (md.vdp.hint_pending && (md.vdp.reg[0] & 0x10)) cpu_set_irq(4);
    else cpu_set_irq(0);
}

__attribute__((weak)) void host_on_vint(void) {}
int md_int_ack(int level)
{
    if (level == 6) { md.vdp.vint_pending = 0; host_on_vint(); }
    else if (level == 4) md.vdp.hint_pending = 0;
    update_irq();
    return -1;   /* autovector */
}

/* ---------------- joypad ---------------- */
static uint8_t pad_read(int p)
{
    uint8_t ctrl = md.io_ctrl[p], out = md.io_data[p];
    int th = (ctrl & 0x40) ? (out & 0x40) != 0 : 1;
    uint16_t b = p < 2 ? md.pad[p] : 0;
    uint8_t v;
    if (th) v = 0x40 | (~((b & (PAD_U | PAD_D | PAD_L | PAD_R)) | ((b & PAD_B) ? 0x10 : 0) | ((b & PAD_C) ? 0x20 : 0)) & 0x3F);
    else    v = (~(((b & PAD_U) ? 1 : 0) | ((b & PAD_D) ? 2 : 0) | ((b & PAD_A) ? 0x10 : 0) | ((b & PAD_START) ? 0x20 : 0)) & 0x33);
    uint8_t mask = 0x80 | ctrl;
    return (uint8_t)((out & mask) | (v & ~mask));
}

/* ---------------- memory ---------------- */
static uint8_t io_r8(uint32_t a)
{
    switch (a & 0x1F) {
    case 0x01: return md.version;
    case 0x03: return pad_read(0);
    case 0x05: return pad_read(1);
    case 0x07: return pad_read(2);
    case 0x09: return md.io_ctrl[0];
    case 0x0B: return md.io_ctrl[1];
    case 0x0D: return md.io_ctrl[2];
    }
    return 0;
}
static void io_w8(uint32_t a, uint8_t d)
{
    switch (a & 0x1F) {
    case 0x03: md.io_data[0] = d; break;
    case 0x05: md.io_data[1] = d; break;
    case 0x07: md.io_data[2] = d; break;
    case 0x09: md.io_ctrl[0] = d; break;
    case 0x0B: md.io_ctrl[1] = d; break;
    case 0x0D: md.io_ctrl[2] = d; break;
    }
}

/* the sound side (the DS frontend sets these; NULL: no sound) */
void (*md_snd_event)(int kind, unsigned addr, unsigned val);
const volatile uint8_t *md_snd_mailbox;   /* Z80 RAM 0x1C00..0x1C3F as the sound driver leaves it */

static uint8_t z80area_r8(uint32_t a)
{
    a &= 0xFFFF;
    if ((a & 0x1FFF) == 0x1C3F) return 0;  /* sound driver tick counter: the 68k waits for the Z80 to
                                              consume each tick; the sound side takes every one it is
                                              given, so the wait ends at once */
    if (md_snd_mailbox && (a & 0x1FFF) >= 0x1C00 && (a & 0x1FFF) < 0x1C40) return md_snd_mailbox[(a & 0x1FFF) - 0x1C00];
    if (a < 0x4000) return md.zram[a & 0x1FFF];
    if (a < 0x6000) return 0;          /* YM2612 status: never busy */
    return 0xFF;
}
static void z80area_w8(uint32_t a, uint8_t d)
{
    a &= 0xFFFF;
    if (a < 0x4000) { md.zram[a & 0x1FFF] = d; if (md_snd_event) md_snd_event(0, a & 0x1FFF, d); }
}

static uint16_t vdp_r16(uint32_t a)
{
    switch (a & 0x1C) {
    case 0x00: return vdp_data_r();
    case 0x04: return vdp_ctrl_r();
    case 0x08: case 0x0C: return vdp_hv_r();
    }
    return 0;
}
static void vdp_w16(uint32_t a, uint16_t d)
{
    switch (a & 0x1C) {
    case 0x00: vdp_data_w(d); break;
    case 0x04: vdp_ctrl_w(d); break;
    case 0x10: case 0x14: if (md_snd_event) md_snd_event(2, 0, d & 0xFF); break;   /* PSG */
    default: break;
    }
}

uint32_t md_read8(uint32_t a)
{
    a &= 0xFFFFFF;
    if (a >= 0xE00000) return md.ram[a & 0xFFFF];
    if (a < 0x400000) return a < md.rom_size ? ROM8(a) : 0xFF;
    if ((a & 0xFF0000) == 0xA00000) return z80area_r8(a);
    if ((a & 0xFFFFE0) == 0xA10000) return io_r8(a);
    if (a == 0xA11100 || a == 0xA11101) return (md.z80_busreq && md.z80_reset) ? 0x00 : 0x01;
    if ((a & 0xFFFFE0) == 0xC00000) { uint16_t w = vdp_r16(a & ~1); return (a & 1) ? (w & 0xFF) : (w >> 8); }
    return 0xFF;
}

uint32_t md_read16(uint32_t a)
{
    a &= 0xFFFFFF;
    if (a >= 0xE00000) { a &= 0xFFFF; return (md.ram[a] << 8) | md.ram[a + 1]; }
    if (a < 0x400000) return a < md.rom_size ? ROM16(a) : 0xFFFF;
    if ((a & 0xFFFFE0) == 0xC00000) return vdp_r16(a);
    if ((a & 0xFF0000) == 0xA00000) { uint8_t b = z80area_r8(a); return (b << 8) | b; }
    if ((a & 0xFFFFE0) == 0xA10000) { uint8_t b = io_r8(a | 1); return (b << 8) | b; }
    if (a == 0xA11100) return ((md.z80_busreq && md.z80_reset) ? 0x00 : 0x01) << 8;
    return 0xFFFF;
}

uint32_t md_read32(uint32_t a)
{
    uint32_t m = a & 0xFFFFFF;
    if (m >= 0xE00000 && (m & 0xFFFF) <= 0xFFFC) {
        const uint8_t *p = md.ram + (m & 0xFFFF);
        return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    }
    return (md_read16(a) << 16) | md_read16(a + 2);
}

void md_write8(uint32_t a, uint32_t d)
{
    a &= 0xFFFFFF;
    if (a >= 0xE00000) { md.ram[a & 0xFFFF] = (uint8_t)d; return; }
    if ((a & 0xFFFFE0) == 0xC00000) { vdp_w16(a & ~1, (uint16_t)((d & 0xFF) | ((d & 0xFF) << 8))); return; }
    if ((a & 0xFF0000) == 0xA00000) { z80area_w8(a, (uint8_t)d); return; }
    if ((a & 0xFFFFE0) == 0xA10000) { io_w8(a, (uint8_t)d); return; }
    if (a == 0xA11100) { md.z80_busreq = d & 1; return; }
    if (a == 0xA11200) { md.z80_reset = d & 1; if (md_snd_event) md_snd_event(1, 0, d & 1); return; }
}

void md_write16(uint32_t a, uint32_t d)
{
    a &= 0xFFFFFF;
    if (a >= 0xE00000) { a &= 0xFFFF; md.ram[a] = (uint8_t)(d >> 8); md.ram[a + 1] = (uint8_t)d; return; }
    if ((a & 0xFFFFE0) == 0xC00000) { vdp_w16(a, (uint16_t)d); return; }
    if ((a & 0xFF0000) == 0xA00000) { z80area_w8(a, (uint8_t)(d >> 8)); return; }
    if ((a & 0xFFFFE0) == 0xA10000) { io_w8(a | 1, (uint8_t)d); return; }
    if (a == 0xA11100) { md.z80_busreq = (d >> 8) & 1; return; }
    if (a == 0xA11200) { md.z80_reset = (d >> 8) & 1; if (md_snd_event) md_snd_event(1, 0, (d >> 8) & 1); return; }
}

void md_write32(uint32_t a, uint32_t d)
{
    uint32_t m = a & 0xFFFFFF;
    if (m >= 0xE00000 && (m & 0xFFFF) <= 0xFFFC) {
        uint8_t *p = md.ram + (m & 0xFFFF);
        p[0] = (uint8_t)(d >> 24); p[1] = (uint8_t)(d >> 16); p[2] = (uint8_t)(d >> 8); p[3] = (uint8_t)d;
        return;
    }
    md_write16(a, d >> 16);
    md_write16(a + 2, d & 0xFFFF);
}

/* ---------------- game hooks ---------------- */
/* 0x9BA: move.w $28(a5),(a0) in the sprite builder is replaced by ILLEGAL; we emulate it and
   remember which view (from the object's anchor line) every SAT slot belongs to. */
/* HOOK_SPRITE (0x9BA): move.w $28(a5),(a0) in the sprite builder is replaced by ILLEGAL; the core
   calls this to emulate it and to remember which view (from the object's anchor line) every
   SAT slot belongs to. */
int md_sprite_hook(uint32_t a0, uint32_t a5)
{
    uint32_t w = md_read16(a5 + 0x28);
    md_write16(a0, w);
    int slot = (int)(((a0 & 0xFFFF) - 0x8280) >> 3);
    if (slot >= 0 && slot < 80) md.sat_view_build[slot] = ((int)(w & 0x3FF) - 128 < 104) ? 0 : 1;
    return 1;
}

void md_on_sat_dma(void)
{
    memcpy(md.sat_view, md.sat_view_build, sizeof(md.sat_view));
    memset(md.sat_view_build, 0xFF, sizeof(md.sat_view_build));
}

static void install_hooks(void)
{
    if (md.rom_size > HOOK_SPRITE + 4 && ROM16(HOOK_SPRITE) == 0x30AD)
        ROM16W(HOOK_SPRITE, 0x4AFC);    /* ILLEGAL, keeps the $0028 word */
    memset(md.sat_view, 0xFF, sizeof(md.sat_view));
    memset(md.sat_view_build, 0xFF, sizeof(md.sat_view_build));
}

/* ---------------- frame loop ---------------- */
void md_reset(void)
{
    memset(md.ram, 0, sizeof(md.ram));
    memset(md.zram, 0, sizeof(md.zram));
    md.z80_busreq = 0; md.z80_reset = 0;
    memset(md.io_data, 0, sizeof(md.io_data));
    memset(md.io_ctrl, 0, sizeof(md.io_ctrl));
    vdp_reset();
    cpu_reset();
    md.frame = 0;
}

void md_init(uint8_t *rom, uint32_t size)
{
    memset(&md, 0, sizeof(md));
    md.rom = rom; md.rom_size = size;
    md.version = 0x80;            /* overseas NTSC (same value as the reference emulator) */
    md.hint_enabled_delivery = 1;
    cpu_rom_prepare();
    cpu_init();
    install_hooks();
    md_reset();
}

volatile uint32_t md_prof[8];   /* profiling: [0] cpu ticks [1] vblank hook ticks [2] lines run [3] frames */
extern uint32_t md_ticks(void) __attribute__((weak));
static inline uint32_t mdt(void) { return md_ticks ? md_ticks() : 0; }
void md_run_frame(void)
{
    vdp_t *v = &md.vdp;
    uint32_t dw0 = v->dma_words;
    md.cycles_run = 0;
    for (int line = 0; line < LINES_NTSC; line++) {
        md.line = line;
        if (line == 0) { v->hint_counter = v->reg[10]; md.blank_acc = 0; }
        if (line < 224 && !(v->reg[1] & 0x40)) md.blank_acc++;
        if (line == 224) md.blank_lines = md.blank_acc;
        if (line <= 224) {
            if (--v->hint_counter < 0) {
                v->hint_counter = v->reg[10];
                if (md.hint_enabled_delivery) { v->hint_pending = 1; update_irq(); }
            }
        }
        if (line == 224) {
            v->cram_wmask = 0;
            v->vint_pending = 1;
            update_irq();
            { uint32_t t = mdt(); plat_vblank(); md_prof[1] += mdt() - t; }
            md.idle = 0;
        }
        if (md.idle) continue;
        { uint32_t t = mdt(); md.cycles_run += cpu_run(CYCLES_LINE); md_prof[0] += mdt() - t; md_prof[2]++; }
        if (md.idle_skip) {
            /* main loop polling $8098 (0x872..0x87A) -> nothing to do until the next vblank */
            uint32_t pc = cpu_pc();
            if (pc >= 0x872 && pc <= 0x87A && (md.ram[0x8098] | md.ram[0x8099])) md.idle = 1;
        }
    }
    md.dma_words_frame = v->dma_words - dw0;
    md_prof[3]++;
    md.frame++;
}
