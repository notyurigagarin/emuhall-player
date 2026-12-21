#ifndef EMUHALL_DESKTOP_H
#define EMUHALL_DESKTOP_H
#include <stdint.h>
#include <stddef.h>
int eh_desktop_open(double rate,int hidden);
int eh_desktop_poll(void); /* bit 1: menu; bit 2: close; bit 4: full screen asked for (embedded) */
/* Linux: the launcher's X11 window to draw the game in (0: a window of its own). Before the first SDL call. With
   EMUHALL_EMBED_SOCKET set the launcher is on Wayland and shows the game itself (embed_wayland.h); any value but 0. */
void eh_desktop_embed(uintptr_t parent);
int eh_desktop_focus(void);
int eh_desktop_key(int key);
int16_t eh_desktop_pointer(unsigned id);
int eh_desktop_video(const uint32_t*,unsigned,unsigned,int,int);
void eh_desktop_audio(const int16_t*,size_t,unsigned,int,unsigned);
void eh_desktop_audio_rate(double);
void eh_desktop_pause(int);
void eh_desktop_close(void);
double eh_desktop_now(void);
int eh_desktop_gl_create(int,unsigned,unsigned);
void *eh_desktop_gl_proc(const char*);
void eh_desktop_gl_close(void);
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
