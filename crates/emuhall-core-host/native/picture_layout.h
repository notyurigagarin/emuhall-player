/* Copyright 2026 Braza IO Capital Holding. SPDX-License-Identifier: MIT */
#ifndef EMUHALL_PICTURE_LAYOUT_H
#define EMUHALL_PICTURE_LAYOUT_H
#include <math.h>
#include <string.h>
/* Not a real shape: the picture fills the whole space (display.aspect "stretch"). */
#define EH_ASPECT_STRETCH 1000.0f
/* Display aspect may differ from stored pixels (PS2 commonly has non-square pixels). */
static inline void eh_picture_fit(unsigned cw,unsigned ch,unsigned fw,unsigned fh,float aspect,int integer_scale,int *width,int *height){
    if(!cw||!ch||!fw||!fh){*width=*height=0;return;}
    if(aspect==EH_ASPECT_STRETCH&&!integer_scale){*width=(int)cw;*height=(int)ch;return;}
    double ratio=isfinite(aspect)&&aspect>0.01f&&aspect<100.0f?aspect:(double)fw/fh;
    int w=(int)cw,h=(int)(w/ratio+0.5);
    if(h>(int)ch){h=(int)ch;w=(int)(h*ratio+0.5);}
    if(integer_scale){unsigned sx=cw/fw,sy=ch/fh,scale=sx<sy?sx:sy;if(scale){w=(int)(fw*scale);h=(int)(fh*scale);}}
    *width=w;*height=h;
}
/* What is drawn over the picture (cards, the FPS counter, the rewind button) is measured for a picture up to 1080 lines
   high; on 2K, 4K and larger screens it grows with the picture, so it reads the same from the same distance. */
static inline float eh_overlay_scale(float picture_height){float k=picture_height/1080.0f;return k>1.0f?k:1.0f;}
/* How long a one-line notice stays: longer when there is more to read. */
static inline long eh_notice_ms(const char *text){size_t n=strlen(text);return 2500+(n>30?(long)(n-30)*110:0);}
/* The rewind button on computers: below the FPS counter, at the picture's top right. Relative to the picture. */
static inline void eh_rewind_button(float width,float height,float *x,float *y,float *w,float *h){
    float k=eh_overlay_scale(height),margin=(width<640?12:24)*k;
    *w=116*k;*h=36*k;*x=width-margin-*w;*y=margin+40*k;
}
#endif
