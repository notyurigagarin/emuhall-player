/* The game's picture, drawn by the graphics card at the screen's own resolution (present.c). Not on Windows, whose
   player shows pictures through GDI, Direct3D or Vulkan and scales them the same ways in d3dhost.c and vkhost.c. */
#ifndef EMUHALL_PRESENT_H
#define EMUHALL_PRESENT_H
#include <stdint.h>
/* How the picture is scaled to the screen: display.smoothing. */
enum{EH_SCALE_SHARP=0,EH_SCALE_SMOOTH=1,EH_SCALE_CLEAN=2,EH_SCALE_FSR=3};
/* What is drawn over it: display.filter, in screen_filter's numbering (host.c). */
enum{EH_FILTER_NONE=0,EH_FILTER_CRT=1,EH_FILTER_LCD=2,EH_FILTER_CRT_SOFT=3,EH_FILTER_HANDHELD=4,EH_FILTER_WARM=5};
/* A frame the engine drew, copied on the graphics card into one of three textures (glhost.c, eh_gl_share), or into one of
   three Vulkan images (vkhost.c, eh_vk_share): then `vulkan` is set, `image` is Android's hardware buffer, `swap` means
   blue and red are exchanged, and `fence` is the file descriptor (plus one; 0 for none) the window waits for. */
#define EH_SHARED_SLOTS 3
typedef struct{unsigned texture,width,height;int slot;unsigned generation;void *image,*ready;int vulkan,swap,fence;} eh_shared_frame;
typedef struct{int left,top,width,height,output_w,output_h,target;} eh_present_place;
/* All of these run with the window renderer's own OpenGL context current. `get` finds OpenGL functions; `es` is set for
   OpenGL ES. They put back the state SDL's renderer does not set again itself. */
int eh_present_open(void *(*get)(const char*),int es);
unsigned eh_present_upload(const uint32_t *pixels,unsigned width,unsigned height);
/* Draws a whole texture, first row at the top. `swap`: it was made by eh_present_upload (blue and red exchanged). */
int eh_present_draw(unsigned texture,unsigned width,unsigned height,int swap,const eh_present_place *place,int scale,int filter);
void eh_present_forget(void); /* the context was lost: names are dropped, not deleted */
void eh_present_close(void);
#endif
