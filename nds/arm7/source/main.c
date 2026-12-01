// SPDX-License-Identifier: Zlib
// ARM7 of OutRunners DS: BlocksDS's default ARM7 core (input, FIFO, RTC, power) plus the
// game's sound (snd.c), which runs in the main loop.
//
// Based on the BlocksDS default ARM7 core:
// Copyright (C) 2005 Michael Noland (joat), Jason Rogers (Dovoto)
// Copyright (C) 2005-2015 Dave Murphy (WinterMute)
// Copyright (C) 2023 Antonio Niño Díaz

#include <nds.h>

void snd_init(void);
void snd_poll(void);

volatile bool exit_loop = false;

void power_button_callback(void)
{
    exit_loop = true;
}

void vblank_handler(void)
{
    inputGetAndSend();
}

int main(void)
{
#ifdef PAINT_STACK	/* (test builds: mark the free memory between the data and the stack, to see how much gets used) */
    {   extern char __end__[]; register char *sp_ asm("sp"); char *sp = sp_;
        for (unsigned *p = (unsigned *)(((unsigned)__end__ + 3) & ~3u); (char *)p < sp - 64; p++) *p = 0xA5A5A5A5u; }
#endif
    enableSound();
    readUserSettings();
    ledBlink(0);
    touchInit();
    irqInit();
    fifoInit();
    installSoundFIFO();
    installSystemFIFO();
    setPowerButtonCB(power_button_callback);
    initClockIRQTimer(LIBNDS_DEFAULT_TIMER_RTC);
    irqSet(IRQ_VBLANK, vblank_handler);
    irqEnable(IRQ_VBLANK);
    snd_init();

    while (!exit_loop)
    {
        const uint16_t key_mask = KEY_SELECT | KEY_START | KEY_L | KEY_R;
        uint16_t keys_pressed = ~REG_KEYINPUT;
        if ((keys_pressed & key_mask) == key_mask)
            exit_loop = true;
        snd_poll();                     /* renders up to its lead, then sleeps to the next frame */
        cothread_yield_irq(IRQ_VBLANK);
    }
    return 0;
}
