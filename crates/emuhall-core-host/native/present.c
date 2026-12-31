/* Draws the game's picture with shaders inside SDL's own OpenGL renderer, at the screen's resolution: scaling (sharp,
   smooth, clean pixels, FSR 1) and the screen effects. Drawn between two SDL_FlushRenderer calls, after which SDL sets
   its state again. The shaders are GLSL 1.20 / GLSL ES 1.00, because SDL asks for OpenGL 2.1 and OpenGL ES 2.0. */
#include "present.h"
#ifndef _WIN32
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL_opengl.h>
#include <SDL3/SDL_opengl_glext.h>
#define FUNCTIONS(X) \
 X(GLuint,glCreateShader,(GLenum)) X(void,glShaderSource,(GLuint,GLsizei,const GLchar*const*,const GLint*)) X(void,glCompileShader,(GLuint)) X(void,glGetShaderiv,(GLuint,GLenum,GLint*)) \
 X(void,glGetShaderInfoLog,(GLuint,GLsizei,GLsizei*,GLchar*)) X(void,glDeleteShader,(GLuint)) X(GLuint,glCreateProgram,(void)) X(void,glAttachShader,(GLuint,GLuint)) \
 X(void,glBindAttribLocation,(GLuint,GLuint,const GLchar*)) X(void,glLinkProgram,(GLuint)) X(void,glGetProgramiv,(GLuint,GLenum,GLint*)) X(void,glDeleteProgram,(GLuint)) X(void,glUseProgram,(GLuint)) \
 X(GLint,glGetUniformLocation,(GLuint,const GLchar*)) X(void,glUniform1i,(GLint,GLint)) X(void,glUniform1f,(GLint,GLfloat)) X(void,glUniform2f,(GLint,GLfloat,GLfloat)) X(void,glUniform4f,(GLint,GLfloat,GLfloat,GLfloat,GLfloat)) \
 X(void,glGenBuffers,(GLsizei,GLuint*)) X(void,glBindBuffer,(GLenum,GLuint)) X(void,glBufferData,(GLenum,GLsizeiptr,const void*,GLenum)) X(void,glDeleteBuffers,(GLsizei,const GLuint*)) \
 X(void,glVertexAttribPointer,(GLuint,GLint,GLenum,GLboolean,GLsizei,const void*)) X(void,glEnableVertexAttribArray,(GLuint)) X(void,glDisableVertexAttribArray,(GLuint)) X(void,glGetVertexAttribiv,(GLuint,GLenum,GLint*)) \
 X(void,glDrawArrays,(GLenum,GLint,GLsizei)) X(void,glViewport,(GLint,GLint,GLsizei,GLsizei)) X(void,glDisable,(GLenum)) X(void,glGetIntegerv,(GLenum,GLint*)) X(void,glPixelStorei,(GLenum,GLint)) \
 X(void,glGenTextures,(GLsizei,GLuint*)) X(void,glBindTexture,(GLenum,GLuint)) X(void,glTexParameteri,(GLenum,GLenum,GLint)) X(void,glTexImage2D,(GLenum,GLint,GLint,GLsizei,GLsizei,GLint,GLenum,GLenum,const void*)) \
 X(void,glTexSubImage2D,(GLenum,GLint,GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,const void*)) X(void,glDeleteTextures,(GLsizei,const GLuint*)) \
 X(void,glGenFramebuffers,(GLsizei,GLuint*)) X(void,glBindFramebuffer,(GLenum,GLuint)) X(void,glFramebufferTexture2D,(GLenum,GLenum,GLenum,GLuint,GLint)) X(GLenum,glCheckFramebufferStatus,(GLenum)) X(void,glDeleteFramebuffers,(GLsizei,const GLuint*))
#define DECLARE(ret,name,args) static ret (APIENTRY *p_##name)args;
FUNCTIONS(DECLARE)
/* opened: 0 not tried, 1 ready, -1 not available here (the caller draws without shaders). */
static int opened,gles;static unsigned upload_w,upload_h,between_w,between_h;
static GLuint quad,upload_texture,between_texture,between_buffer;
/* One program for each scaling and effect in use, compiled the first time it is asked for: a single shader with all of
   them cost several times more, because graphics cards run (or at least prepare) every branch. */
typedef struct{GLuint program;int refused;GLint picture,place,size,out,swap,lines;} variant;
static variant variants[4][6],easu;

static const char vertex_source[]=
"attribute vec2 corner;uniform vec4 place;varying vec2 uv;\n"
"void main(){uv=corner;gl_Position=vec4(place.xy+corner*place.zw,0.0,1.0);}\n";

/* The last pass: takes the picture (scaled by the sampler, by the clean-pixel rule, or already by FSR's first pass and
   sharpened here) and adds the screen effect. `size` is the texture's, `outsize` the drawn picture's, both in pixels;
   `lines` is the console's own resolution as far as the effects care (an engine drawing at 4x still has 224 lines).
   RCAS, the sharpening of FSR 1: Copyright (c) 2021 Advanced Micro Devices, Inc., MIT licence, rewritten from
   ffx_fsr1.h for GLSL without gathers or bit casts (licence: third-party/notices/FSR1-LICENSE.txt, also in the packages' notices). */
static const char picture_source[]=
"uniform sampler2D picture;uniform vec2 size;uniform vec2 outsize;uniform vec2 lines;uniform int swap;varying vec2 uv;\n"
"vec3 tap(vec2 p){vec3 c=texture2D(picture,p).rgb;return swap==1?c.bgr:c;}\n"
"vec3 clean(vec2 p){\n"
" vec2 ratio=max(outsize/size,vec2(1.0));vec2 at=p*size;vec2 cell=floor(at);vec2 f=at-cell-0.5;vec2 flatpart=0.5-0.5/ratio;\n"
" f=(f-clamp(f,-flatpart,flatpart))*ratio+0.5;return tap((cell+f)/size);}\n"
"vec3 rcas(vec2 p){\n"
" vec2 d=1.0/size;vec3 b=tap(p-vec2(0.0,d.y));vec3 l=tap(p-vec2(d.x,0.0));vec3 e=tap(p);vec3 r=tap(p+vec2(d.x,0.0));vec3 h=tap(p+vec2(0.0,d.y));\n"
" vec3 low=min(min(b,l),min(r,h));vec3 high=max(max(b,l),max(r,h));\n"
" vec3 hitlow=min(low,e)/max(4.0*high,vec3(0.0001));vec3 hithigh=(1.0-max(high,e))/min(4.0*low-4.0,vec3(-0.0001));\n"
" vec3 lobes=max(-hitlow,hithigh);float lobe=max(-0.1875,min(max(lobes.r,max(lobes.g,lobes.b)),0.0))*0.87;\n"
" return ((b+l+r+h)*lobe+e)/(4.0*lobe+1.0);}\n"
"#if SCALING==2\n#define sample_picture clean\n#elif SCALING==3\n#define sample_picture rcas\n#else\n#define sample_picture tap\n#endif\n"
"void main(){\n"
" vec3 c=sample_picture(uv);vec2 d=uv*2.0-1.0;vec2 pixel=uv*outsize;vec2 step1=outsize/lines;\n"
"#if EFFECT==1||EFFECT==3\n"
/* Scan lines need room: they fade out below three screen pixels a line instead of turning into moire. */
"  float room=clamp((step1.y-1.5)/1.5,0.0,1.0);float wave=0.5-0.5*cos(6.2831853*uv.y*lines.y);\n"
"  vec2 side=vec2(0.5/lines.x,0.0);vec3 bleed=(sample_picture(uv+side)+sample_picture(uv-side))*0.5;\n"
"#if EFFECT==1\n"
"   c=mix(c,bleed,0.35);float bright=max(c.r,max(c.g,c.b));\n"
"   c*=mix(1.0,mix(0.45+0.25*bright,1.12,wave),room);float col=mod(floor(pixel.x),3.0);\n"
"   c*=mix(vec3(1.0),vec3(col<0.5?1.06:0.90,(col>0.5&&col<1.5)?1.06:0.90,col>1.5?1.06:0.90),room);c*=1.0-0.10*dot(d,d);\n"
"#else\n  c=mix(c,bleed,0.5);c*=mix(1.0,mix(0.80,1.04,wave),room);c*=1.0-0.14*dot(d,d);\n#endif\n"
"#elif EFFECT==2||EFFECT==4\n"
"  vec2 cell=fract(uv*lines);vec2 room=clamp(step1-1.5,0.0,1.0);\n"
/* One darker screen pixel between two of the console's, on its left and top. */
"  vec2 gap=mix(vec2(1.0),smoothstep(0.4,1.3,cell*step1),room);\n"
"#if EFFECT==2\n  c*=mix(0.70,1.03,gap.x*gap.y);\n#else\n"
"  float third=floor(cell.x*3.0);vec3 stripe=vec3(third<0.5?1.0:0.90,(third>0.5&&third<1.5)?1.0:0.90,third>1.5?1.0:0.90);\n"
"   c*=mix(vec3(0.94),stripe,room.x)*mix(0.85,1.0,gap.y);c=mix(vec3(0.12,0.17,0.10),c,0.94);\n#endif\n"
"#elif EFFECT==5\n c*=vec3(1.04,1.0,0.91);c*=1.0-0.09*dot(d,d);\n#endif\n"
" gl_FragColor=vec4(clamp(c,0.0,1.0),1.0);}\n";

/* EASU, the edge-following enlargement of FSR 1. Same origin and licence as RCAS above. */
static const char easu_source[]=
"uniform sampler2D picture;uniform vec2 size;uniform vec2 outsize;uniform int swap;varying vec2 uv;\n"
"vec3 tap(vec2 cell){vec3 c=texture2D(picture,(cell+0.5)/size).rgb;return swap==1?c.bgr:c;}\n"
"float luma(vec3 c){return c.b*0.5+c.r*0.5+c.g;}\n"
"void corner_shape(inout vec2 dir,inout float len,float w,float a,float b,float c,float d,float e){\n"
" float dc=d-c;float cb=c-b;float lx=max(abs(dc),abs(cb));float dx=d-b;lx=clamp(abs(dx)/max(lx,0.0001),0.0,1.0);dir.x+=dx*w;len+=lx*lx*w;\n"
" float ec=e-c;float ca=c-a;float ly=max(abs(ec),abs(ca));float dy=e-a;ly=clamp(abs(dy)/max(ly,0.0001),0.0,1.0);dir.y+=dy*w;len+=ly*ly*w;}\n"
"void add(inout vec3 sum,inout float weight,vec2 off,vec2 dir,vec2 len,float lob,float clp,vec3 c){\n"
" vec2 v=vec2(dot(off,dir),dot(off,vec2(-dir.y,dir.x)))*len;float d2=min(dot(v,v),clp);\n"
" float wb=0.4*d2-1.0;float wa=lob*d2-1.0;wb*=wb;wa*=wa;wb=1.5625*wb-0.5625;float w=wb*wa;sum+=c*w;weight+=w;}\n"
"void main(){\n"
" vec2 pp=uv*size-0.5;vec2 fp=floor(pp);pp-=fp;\n"
" vec3 b=tap(fp+vec2(0.0,-1.0));vec3 c=tap(fp+vec2(1.0,-1.0));\n"
" vec3 e=tap(fp+vec2(-1.0,0.0));vec3 f=tap(fp);vec3 g=tap(fp+vec2(1.0,0.0));vec3 h=tap(fp+vec2(2.0,0.0));\n"
" vec3 i=tap(fp+vec2(-1.0,1.0));vec3 j=tap(fp+vec2(0.0,1.0));vec3 k=tap(fp+vec2(1.0,1.0));vec3 l=tap(fp+vec2(2.0,1.0));\n"
" vec3 n=tap(fp+vec2(0.0,2.0));vec3 o=tap(fp+vec2(1.0,2.0));\n"
" float bl=luma(b);float cl=luma(c);float el=luma(e);float fl=luma(f);float gl=luma(g);float hl=luma(h);\n"
" float il=luma(i);float jl=luma(j);float kl=luma(k);float ll=luma(l);float nl=luma(n);float ol=luma(o);\n"
" vec2 dir=vec2(0.0);float len=0.0;\n"
" corner_shape(dir,len,(1.0-pp.x)*(1.0-pp.y),bl,el,fl,gl,jl);corner_shape(dir,len,pp.x*(1.0-pp.y),cl,fl,gl,hl,kl);\n"
" corner_shape(dir,len,(1.0-pp.x)*pp.y,fl,il,jl,kl,nl);corner_shape(dir,len,pp.x*pp.y,gl,jl,kl,ll,ol);\n"
" float d2=dot(dir,dir);if(d2<0.000030517578)dir=vec2(1.0,0.0);else dir/=sqrt(d2);\n"
" len*=0.5;len*=len;float stretch=dot(dir,dir)/max(abs(dir.x),abs(dir.y));vec2 len2=vec2(1.0+(stretch-1.0)*len,1.0-0.5*len);\n"
" float lob=0.5-0.29*len;float clp=1.0/lob;vec3 sum=vec3(0.0);float weight=0.0;\n"
" add(sum,weight,vec2(0.0,-1.0)-pp,dir,len2,lob,clp,b);add(sum,weight,vec2(1.0,-1.0)-pp,dir,len2,lob,clp,c);\n"
" add(sum,weight,vec2(-1.0,1.0)-pp,dir,len2,lob,clp,i);add(sum,weight,vec2(0.0,1.0)-pp,dir,len2,lob,clp,j);\n"
" add(sum,weight,-pp,dir,len2,lob,clp,f);add(sum,weight,vec2(-1.0,0.0)-pp,dir,len2,lob,clp,e);\n"
" add(sum,weight,vec2(1.0,1.0)-pp,dir,len2,lob,clp,k);add(sum,weight,vec2(2.0,1.0)-pp,dir,len2,lob,clp,l);\n"
" add(sum,weight,vec2(2.0,0.0)-pp,dir,len2,lob,clp,h);add(sum,weight,vec2(1.0,0.0)-pp,dir,len2,lob,clp,g);\n"
" add(sum,weight,vec2(1.0,2.0)-pp,dir,len2,lob,clp,o);add(sum,weight,vec2(0.0,2.0)-pp,dir,len2,lob,clp,n);\n"
" vec3 low=min(min(f,g),min(j,k));vec3 high=max(max(f,g),max(j,k));gl_FragColor=vec4(min(high,max(low,sum/weight)),1.0);}\n";

static GLuint compile(GLenum type,const char *choice,const char *source){
    const char *parts[]={gles?"#version 100\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n":"#version 120\n",choice,source};
    if(gles&&type==GL_VERTEX_SHADER)parts[0]="#version 100\nprecision highp float;\n";
    GLuint shader=p_glCreateShader(type);if(!shader)return 0;
    p_glShaderSource(shader,3,parts,NULL);p_glCompileShader(shader);GLint ok=0;p_glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
    if(!ok){char log[1000]="";p_glGetShaderInfoLog(shader,sizeof(log)-1,NULL,log);fprintf(stderr,"The picture's shader was refused: %s\n",log);p_glDeleteShader(shader);return 0;}
    return shader;
}
static int make(variant *v,const char *choice,const char *fragment){
    if(v->program)return 1;
    if(v->refused)return 0;
    GLuint vs=compile(GL_VERTEX_SHADER,"",vertex_source),fs=vs?compile(GL_FRAGMENT_SHADER,choice,fragment):0,program=fs?p_glCreateProgram():0;GLint ok=0;
    if(program){p_glAttachShader(program,vs);p_glAttachShader(program,fs);p_glBindAttribLocation(program,0,"corner");p_glLinkProgram(program);p_glGetProgramiv(program,GL_LINK_STATUS,&ok);}
    if(vs){p_glDeleteShader(vs);}
    if(fs){p_glDeleteShader(fs);}
    if(!ok){if(program){fprintf(stderr,"The picture's shader could not be linked\n");p_glDeleteProgram(program);}v->refused=1;return 0;}
    v->program=program;
    /* A name a variant does not use has no place (-1), which OpenGL ignores when it is set. */
    v->picture=p_glGetUniformLocation(program,"picture");v->place=p_glGetUniformLocation(program,"place");v->size=p_glGetUniformLocation(program,"size");
    v->out=p_glGetUniformLocation(program,"outsize");v->swap=p_glGetUniformLocation(program,"swap");v->lines=p_glGetUniformLocation(program,"lines");
    return 1;
}
static variant *picture_variant(int scale,int filter){
    char choice[64];snprintf(choice,sizeof(choice),"#define SCALING %d\n#define EFFECT %d\n",scale,filter);
    variant *v=&variants[scale][filter];return make(v,choice,picture_source)?v:NULL;
}
int eh_present_open(void *(*get)(const char*),int es){
    if(opened)return opened>0;
    opened=-1;gles=es;
#define LOAD(ret,name,args) {void *pointer=get(#name);memcpy(&p_##name,&pointer,sizeof(pointer));if(!p_##name){fprintf(stderr,"The picture is drawn without shaders: %s is missing\n",#name);return 0;}}
    FUNCTIONS(LOAD)
    if(!picture_variant(EH_SCALE_SMOOTH,EH_FILTER_NONE))return 0;
    static const GLfloat corners[]={0,0,1,0,0,1,1,1};GLint buffer=0;p_glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&buffer);
    p_glGenBuffers(1,&quad);p_glBindBuffer(GL_ARRAY_BUFFER,quad);p_glBufferData(GL_ARRAY_BUFFER,sizeof(corners),corners,GL_STATIC_DRAW);p_glBindBuffer(GL_ARRAY_BUFFER,(GLuint)buffer);
    p_glGenTextures(1,&upload_texture);p_glGenTextures(1,&between_texture);p_glGenFramebuffers(1,&between_buffer);
    opened=1;return 1;
}
static void texture_rules(GLint filter){
    p_glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,filter);p_glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,filter);
    p_glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);p_glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
}
unsigned eh_present_upload(const uint32_t *pixels,unsigned width,unsigned height){
    if(opened<1||!pixels||!width||!height)return 0;
    GLint bound=0,alignment=4,row=0;p_glGetIntegerv(GL_TEXTURE_BINDING_2D,&bound);p_glGetIntegerv(GL_UNPACK_ALIGNMENT,&alignment);if(!gles)p_glGetIntegerv(GL_UNPACK_ROW_LENGTH,&row);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT,4);if(!gles)p_glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
    p_glBindTexture(GL_TEXTURE_2D,upload_texture);
    if(width!=upload_w||height!=upload_h){texture_rules(GL_NEAREST);p_glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,(GLsizei)width,(GLsizei)height,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);upload_w=width;upload_h=height;}
    else p_glTexSubImage2D(GL_TEXTURE_2D,0,0,0,(GLsizei)width,(GLsizei)height,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT,alignment);if(!gles)p_glPixelStorei(GL_UNPACK_ROW_LENGTH,row);p_glBindTexture(GL_TEXTURE_2D,(GLuint)bound);
    return upload_texture;
}
/* Consoles drew 144 to 300 lines; an engine drawing at a multiple of that is brought back to it for the effects. */
static float console_lines(unsigned size){
    unsigned times=size<=300?1:(size+120)/240;return (float)size/(float)times;
}
int eh_present_draw(unsigned texture,unsigned width,unsigned height,int swap,const eh_present_place *at,int scale,int filter){
    if(opened<1||!texture||!width||!height||at->width<1||at->height<1||at->output_w<1||at->output_h<1)return 0;
    if(scale<0||scale>EH_SCALE_FSR){scale=EH_SCALE_SHARP;}
    if(filter<0||filter>EH_FILTER_WARM){filter=EH_FILTER_NONE;}
    GLint bound=0,buffer=0,enabled=0,framebuffer=0;
    p_glGetIntegerv(GL_TEXTURE_BINDING_2D,&bound);p_glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&buffer);p_glGetIntegerv(GL_FRAMEBUFFER_BINDING,&framebuffer);
    p_glGetVertexAttribiv(0,GL_VERTEX_ATTRIB_ARRAY_ENABLED,&enabled);
    p_glDisable(GL_BLEND);p_glDisable(GL_SCISSOR_TEST);
    p_glBindBuffer(GL_ARRAY_BUFFER,quad);p_glEnableVertexAttribArray(0);p_glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,0,NULL);
    p_glBindTexture(GL_TEXTURE_2D,texture);
    /* FSR enlarges; a picture already as large as its place is only made smaller, which the smooth scaling does. */
    if(scale==EH_SCALE_FSR&&((unsigned)at->width<=width||(unsigned)at->height<=height))scale=EH_SCALE_SMOOTH;
    if(scale==EH_SCALE_FSR&&!make(&easu,"",easu_source))scale=EH_SCALE_SMOOTH;
    float source_w=(float)width,source_h=(float)height;
    if(scale==EH_SCALE_FSR){
        texture_rules(GL_NEAREST);
        p_glBindTexture(GL_TEXTURE_2D,between_texture);
        if(between_w!=(unsigned)at->width||between_h!=(unsigned)at->height){
            texture_rules(GL_NEAREST);p_glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,at->width,at->height,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);between_w=(unsigned)at->width;between_h=(unsigned)at->height;
        }
        p_glBindFramebuffer(GL_FRAMEBUFFER,between_buffer);p_glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,between_texture,0);
        if(p_glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE){
            p_glBindTexture(GL_TEXTURE_2D,texture);p_glViewport(0,0,at->width,at->height);p_glUseProgram(easu.program);
            p_glUniform1i(easu.picture,0);p_glUniform4f(easu.place,-1,-1,2,2);p_glUniform2f(easu.size,source_w,source_h);p_glUniform2f(easu.out,(float)at->width,(float)at->height);p_glUniform1i(easu.swap,swap);
            p_glDrawArrays(GL_TRIANGLE_STRIP,0,4);
            texture=between_texture;source_w=(float)at->width;source_h=(float)at->height;swap=0;
        }else scale=EH_SCALE_SMOOTH;
        p_glBindFramebuffer(GL_FRAMEBUFFER,(GLuint)framebuffer);p_glBindTexture(GL_TEXTURE_2D,texture);
    }
    texture_rules(scale==EH_SCALE_SMOOTH||scale==EH_SCALE_CLEAN?GL_LINEAR:GL_NEAREST);
    p_glViewport(0,0,at->output_w,at->output_h);
    /* A window's rows count from the bottom, a render target's from the top (as SDL draws into it). */
    float x=2.0f*(float)at->left/(float)at->output_w-1,w=2.0f*(float)at->width/(float)at->output_w,y=2.0f*(float)at->top/(float)at->output_h-1,h=2.0f*(float)at->height/(float)at->output_h;
    if(!at->target){y=-y;h=-h;}
    /* A combination this graphics chip refuses is drawn without the effect. */
    variant *v=picture_variant(scale,filter);if(!v)v=&variants[EH_SCALE_SMOOTH][EH_FILTER_NONE];
    float lines=console_lines(height);p_glUseProgram(v->program);
    p_glUniform1i(v->picture,0);p_glUniform4f(v->place,x,y,w,h);p_glUniform2f(v->size,source_w,source_h);p_glUniform2f(v->out,(float)at->width,(float)at->height);
    p_glUniform2f(v->lines,(float)width*lines/(float)height,lines);p_glUniform1i(v->swap,swap);
    p_glDrawArrays(GL_TRIANGLE_STRIP,0,4);
    p_glUseProgram(0);if(!enabled)p_glDisableVertexAttribArray(0);
    p_glBindBuffer(GL_ARRAY_BUFFER,(GLuint)buffer);p_glBindTexture(GL_TEXTURE_2D,(GLuint)bound);
    return 1;
}
void eh_present_forget(void){opened=0;upload_w=upload_h=between_w=between_h=0;memset(variants,0,sizeof(variants));memset(&easu,0,sizeof(easu));quad=upload_texture=between_texture=between_buffer=0;}
void eh_present_close(void){
    if(opened>0){
        for(int i=0;i<4;i++)for(int n=0;n<6;n++)if(variants[i][n].program)p_glDeleteProgram(variants[i][n].program);
        if(easu.program){p_glDeleteProgram(easu.program);}
        p_glDeleteBuffers(1,&quad);
        p_glDeleteTextures(1,&upload_texture);p_glDeleteTextures(1,&between_texture);p_glDeleteFramebuffers(1,&between_buffer);
    }
    eh_present_forget();
}
#else
int eh_present_open(void *(*get)(const char*),int es){(void)get;(void)es;return 0;}
unsigned eh_present_upload(const uint32_t *pixels,unsigned width,unsigned height){(void)pixels;(void)width;(void)height;return 0;}
int eh_present_draw(unsigned texture,unsigned width,unsigned height,int swap,const eh_present_place *place,int scale,int filter){(void)texture;(void)width;(void)height;(void)swap;(void)place;(void)scale;(void)filter;return 0;}
void eh_present_forget(void){}
void eh_present_close(void){}
#endif
