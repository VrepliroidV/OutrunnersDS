#ifndef RENDER_H
#define RENDER_H
void render_init(void);
void render_frame(void);
int render_waiting(void);
void render_commit(void);
void render_start_irq(void);
#endif
