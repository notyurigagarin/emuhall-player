#ifndef EMUHALL_DESKTOP_H
#define EMUHALL_DESKTOP_H
#include <stdint.h>
#include <stddef.h>
int eh_desktop_open(double rate,int hidden);
int eh_desktop_poll(void); /* bit 1: menu; bit 2: close; bit 4: full screen asked for (embedded);
   bit 8: Android, the game left the screen while it was played (always with bit 1) */
/* Linux: the launcher's X11 window to draw the game in (0: a window of its own). Before the first SDL call. With
   EMUHALL_EMBED_SOCKET set the launcher is on Wayland and shows the game itself (embed_wayland.h); any value but 0. */
void eh_desktop_embed(uintptr_t parent);
int eh_desktop_focus(void);
int eh_desktop_key(int key);
int16_t eh_desktop_pointer(unsigned id);
int eh_desktop_video(const uint32_t*,unsigned,unsigned,int,int);
void eh_desktop_audio(const int16_t*,size_t,int,int);
void eh_desktop_audio_frame(double,unsigned);
unsigned eh_desktop_audio_dry(void);
void eh_desktop_audio_rate(double);
void eh_desktop_audio_flush(void); /* drops what waits to be heard */
/* Rewind: whether the game offers it and whether it is going back now; whether its button is on screen; whether that
   button is held. */
void eh_desktop_rewind(int on,int running);
int eh_desktop_rewind_button(void);
int eh_desktop_rewind_held(void);
void eh_desktop_frame_rate(double fps); /* Android: the game's frame rate, for the screen's refresh rate. Cheap to repeat. */
void eh_desktop_pause(int);
void eh_desktop_close(void);
double eh_desktop_now(void);
int eh_desktop_gl_create(int,unsigned,unsigned);
void *eh_desktop_gl_proc(const char*);
void eh_desktop_gl_close(void);
/* Not on Windows: a hardware engine's frames drawn by the window's own renderer, without passing through the CPU.
   eh_desktop_shared: 1 when this window can (after eh_desktop_open). eh_desktop_video_shared draws one, 0 on failure.
   The rest is for glhost.c, with the engine's context current. */
#include "present.h"
int eh_desktop_shared(void);
int eh_desktop_video_shared(eh_shared_frame*,int);
int eh_desktop_share_export(unsigned texture,void **image);
void eh_desktop_share_unused(eh_shared_frame*); /* the frame is replaced before the window drew it */
void eh_desktop_share_drop(int slot,void **image);
void *eh_desktop_share_mark(void);
void eh_desktop_share_reuse(int slot);
/* The same for a Vulkan engine (vkhost.c): 1 when this window can open its pictures. eh_desktop_vulkan_idle waits until
   the window has finished drawing from a picture. */
int eh_desktop_shared_vulkan(void);
void eh_desktop_vulkan_idle(int slot);
/* How pictures are scaled (EH_SCALE_*) and the effect over them (EH_FILTER_*); eh_desktop_effects: 1 when this window
   draws the effects itself, so the picture must not be filtered before. */
void eh_desktop_picture(int scale,int filter);
int eh_desktop_effects(void);
int eh_desktop_shader_begin(void);
void eh_desktop_shader_end(void);
void eh_desktop_shader_close(void);
int eh_desktop_smoke(void);
/* On-screen touch controls (Android): RetroPad bits held by fingers; shown while visible is set. */
uint32_t eh_desktop_touch_buttons(void);
void eh_desktop_touch_visible(int visible);
/* A save/load touch button tapped: 1 save slot 1, 2 load slot 1, 3 save slot 2, 4 load slot 2; 0 none. */
int eh_desktop_touch_action(void);
void eh_desktop_touch_layout(const char *value);
void eh_desktop_touch_stick_mode(const char *value); /* "auto", "stick" or "dpad" */
void eh_desktop_touch_opacity(int percent); /* the touch buttons' opacity, 10-100 */
void eh_desktop_touch_n3ds(int on); /* a 3DS shows the New 3DS's ZL, ZR and C-stick */
void eh_desktop_touch_vibrate(int on); /* a click from the phone's motor when a touch button goes down */
void eh_desktop_notice(const char *text);
void eh_desktop_loading(const char *text); /* a short card over the game (save/load confirmations) */
int eh_desktop_touch_stick(int16_t *x,int16_t *y); /* 1 while the touch stick is the left control */
int eh_desktop_touch_rstick(int16_t *x,int16_t *y); /* 1 when the console has a right touch stick */
int eh_desktop_touch_shortcut(void);
void eh_desktop_touch_shortcuts(int on);
int eh_desktop_touch_describe(char *out,size_t cap);
#ifdef __ANDROID__
uint32_t eh_desktop_key_pad(void); /* RetroPad bits from controller presses that reached SDL as keys. */
int eh_desktop_background(void); /* The player's activity is off screen. */
void eh_desktop_orientation(const char *mode); /* landscape, portrait or auto: turns the game's screen now. */
#endif
#endif
