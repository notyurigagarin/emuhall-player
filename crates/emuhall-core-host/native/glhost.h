/* Hardware (OpenGL) rendering for engines (glhost.c). */
#ifndef EMUHALL_GLHOST_H
#define EMUHALL_GLHOST_H
#include <stdint.h>
#include "libretro.h"

int eh_gl_create(int core_profile,unsigned major,unsigned minor); /* 1 when a context of at least that version exists. */
int eh_gl_framebuffer(unsigned width,unsigned height,int with_depth,int with_stencil);
int eh_gl_fit(unsigned width,unsigned height,int with_depth,int with_stencil); /* grows the picture; never shrinks it */
uintptr_t eh_gl_current_framebuffer(void);
retro_proc_address_t eh_gl_proc(const char *name);
/* Starts reading the frame just drawn and delivers the previous one into out (1), nothing yet (0) or fails (-1). */
int eh_gl_read(unsigned width,unsigned height,int bottom_left,uint32_t *out,unsigned *out_w,unsigned *out_h);
/* Not on Windows: copies the frame just drawn, on the graphics card, into a texture the window's renderer can draw
   (present.h); eh_gl_capture then fetches the last such picture when the player needs its pixels. Both 0 on failure. */
#include "present.h"
int eh_gl_share(unsigned width,unsigned height,int bottom_left,eh_shared_frame *out);
int eh_gl_capture(uint32_t *out,unsigned *out_w,unsigned *out_h);
void eh_gl_destroy(void);
#endif
