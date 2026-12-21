#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
/* Portable SDL3 desktop surface. The worker owns SDL and all callbacks stay on
   its main thread. The proven Win32 presenter remains the Windows default. */
#include "desktop.h"
#include "achievements.h"
#include "audio_pacing.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#ifdef _WIN32
#include <windows.h>
static void *open_library(void){return (void*)LoadLibraryExW(L"SDL3.dll",NULL,LOAD_LIBRARY_SEARCH_APPLICATION_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);}
static void *symbol(void *lib,const char *name){FARPROC f=GetProcAddress((HMODULE)lib,name);void *p=NULL;memcpy(&p,&f,sizeof(p));return p;}
static void close_library(void *lib){FreeLibrary((HMODULE)lib);}
#else
#include <dlfcn.h>
#include <unistd.h>
static void *open_library(void){
#ifdef __APPLE__
    void *lib=dlopen("@executable_path/libSDL3.dylib",RTLD_NOW|RTLD_LOCAL);if(!lib)lib=dlopen("libSDL3.dylib",RTLD_NOW|RTLD_LOCAL);
#else
    /* The bundled SDL is looked up beside the player first, by absolute path: AppImage tooling rewrites the player's
       library search path, so the build's rpath cannot be relied on. Portable folder: beside the player. Packages
       (.deb, .rpm, AppImage): ../lib/EmuHall. A system SDL3 is the last resort. */
    void *lib=NULL;char exe[4096];ssize_t n=readlink("/proc/self/exe",exe,sizeof(exe)-1);
    if(n>0){
        exe[n]=0;char *slash=strrchr(exe,'/');
        if(slash){
            *slash=0;const char *places[]={"%s/libSDL3.so.0","%s/../lib/EmuHall/libSDL3.so.0","%s/../lib/libSDL3.so.0"};
            for(unsigned i=0;i<sizeof(places)/sizeof(places[0])&&!lib;i++){char path[4200];snprintf(path,sizeof(path),places[i],exe);lib=dlopen(path,RTLD_NOW|RTLD_LOCAL);}
        }
    }
    if(!lib)lib=dlopen("libSDL3.so.0",RTLD_NOW|RTLD_LOCAL);
    if(!lib)lib=dlopen("libSDL3.so",RTLD_NOW|RTLD_LOCAL);
    if(!lib)fprintf(stderr,"SDL3 could not be loaded: %s\n",dlerror());
#endif
    return lib;
}
static void *symbol(void *lib,const char *name){return dlsym(lib,name);}
static void close_library(void *lib){dlclose(lib);}
#endif
#define FUNCTIONS(X) \
 X(void,SDL_SetMainReady,(void)) X(bool,SDL_SetAppMetadata,(const char*,const char*,const char*)) X(bool,SDL_InitSubSystem,(SDL_InitFlags)) X(void,SDL_QuitSubSystem,(SDL_InitFlags)) X(const char*,SDL_GetError,(void)) \
 X(SDL_Window*,SDL_CreateWindow,(const char*,int,int,SDL_WindowFlags)) X(void,SDL_DestroyWindow,(SDL_Window*)) \
 X(SDL_Renderer*,SDL_CreateRenderer,(SDL_Window*,const char*)) X(void,SDL_DestroyRenderer,(SDL_Renderer*)) \
 X(SDL_Texture*,SDL_CreateTexture,(SDL_Renderer*,SDL_PixelFormat,SDL_TextureAccess,int,int)) X(void,SDL_DestroyTexture,(SDL_Texture*)) \
 X(bool,SDL_UpdateTexture,(SDL_Texture*,const SDL_Rect*,const void*,int)) X(bool,SDL_SetTextureScaleMode,(SDL_Texture*,SDL_ScaleMode)) \
 X(bool,SDL_SetRenderDrawColor,(SDL_Renderer*,Uint8,Uint8,Uint8,Uint8)) X(bool,SDL_RenderClear,(SDL_Renderer*)) \
 X(bool,SDL_RenderFillRect,(SDL_Renderer*,const SDL_FRect*)) X(bool,SDL_RenderDebugText,(SDL_Renderer*,float,float,const char*)) X(bool,SDL_SetRenderScale,(SDL_Renderer*,float,float)) \
 X(bool,SDL_RenderTexture,(SDL_Renderer*,SDL_Texture*,const SDL_FRect*,const SDL_FRect*)) X(bool,SDL_RenderPresent,(SDL_Renderer*)) \
 X(bool,SDL_SetRenderVSync,(SDL_Renderer*,int)) X(bool,SDL_GetRenderOutputSize,(SDL_Renderer*,int*,int*)) \
 X(bool,SDL_GetWindowSize,(SDL_Window*,int*,int*)) X(SDL_Window*,SDL_GetKeyboardFocus,(void)) \
 X(const bool*,SDL_GetKeyboardState,(int*)) X(SDL_MouseButtonFlags,SDL_GetMouseState,(float*,float*)) \
 X(bool,SDL_PollEvent,(SDL_Event*)) X(Uint64,SDL_GetTicksNS,(void)) X(void,SDL_Delay,(Uint32)) \
 X(bool,SDL_HideWindow,(SDL_Window*)) X(bool,SDL_ShowWindow,(SDL_Window*)) X(bool,SDL_RaiseWindow,(SDL_Window*)) \
 X(bool,SDL_SetWindowFullscreen,(SDL_Window*,bool)) \
 X(SDL_AudioStream*,SDL_OpenAudioDeviceStream,(SDL_AudioDeviceID,const SDL_AudioSpec*,SDL_AudioStreamCallback,void*)) \
 X(bool,SDL_ResumeAudioStreamDevice,(SDL_AudioStream*)) X(bool,SDL_PauseAudioStreamDevice,(SDL_AudioStream*)) \
 X(bool,SDL_SetAudioStreamFrequencyRatio,(SDL_AudioStream*,float)) X(bool,SDL_ClearAudioStream,(SDL_AudioStream*)) X(void,SDL_DestroyAudioStream,(SDL_AudioStream*)) \
 X(int,SDL_GetAudioStreamQueued,(SDL_AudioStream*)) X(bool,SDL_PutAudioStreamData,(SDL_AudioStream*,const void*,int)) \
 X(bool,SDL_SetAudioStreamFormat,(SDL_AudioStream*,const SDL_AudioSpec*,const SDL_AudioSpec*)) \
 X(bool,SDL_GL_SetAttribute,(SDL_GLAttr,int)) X(SDL_GLContext,SDL_GL_CreateContext,(SDL_Window*)) \
 X(SDL_Window*,SDL_GL_GetCurrentWindow,(void)) X(SDL_GLContext,SDL_GL_GetCurrentContext,(void)) \
 X(bool,SDL_GL_MakeCurrent,(SDL_Window*,SDL_GLContext)) X(bool,SDL_GL_DestroyContext,(SDL_GLContext)) X(SDL_FunctionPointer,SDL_GL_GetProcAddress,(const char*)) \
 X(bool,SDL_SetHint,(const char*,const char*)) X(bool,SDL_SetRenderDrawBlendMode,(SDL_Renderer*,SDL_BlendMode)) \
 X(bool,SDL_RenderGeometry,(SDL_Renderer*,SDL_Texture*,const SDL_Vertex*,int,const int*,int)) X(bool,SDL_RenderLines,(SDL_Renderer*,const SDL_FPoint*,int)) \
 X(bool,SDL_SetRenderDrawColorFloat,(SDL_Renderer*,float,float,float,float)) X(bool,SDL_SetTextureAlphaModFloat,(SDL_Texture*,float)) \
 X(bool,SDL_SetTextureBlendMode,(SDL_Texture*,SDL_BlendMode)) X(bool,SDL_SetTextureColorMod,(SDL_Texture*,Uint8,Uint8,Uint8)) \
 X(SDL_PropertiesID,SDL_GetWindowProperties,(SDL_Window*)) X(void*,SDL_GetPointerProperty,(SDL_PropertiesID,const char*,void*)) \
 X(Sint64,SDL_GetNumberProperty,(SDL_PropertiesID,const char*,Sint64)) X(SDL_PropertiesID,SDL_GetTextureProperties,(SDL_Texture*)) \
 X(bool,SDL_SetRenderTarget,(SDL_Renderer*,SDL_Texture*)) X(bool,SDL_FlushRenderer,(SDL_Renderer*)) X(bool,SDL_GetTextureSize,(SDL_Texture*,float*,float*))
#define DECLARE(ret,name,args) static ret (SDLCALL *p_##name)args;
FUNCTIONS(DECLARE)
static void *library;static int video_ready,audio_ready,fullscreen;
static SDL_Window *window,*gl_window;static SDL_GLContext gl_context;
static SDL_Renderer *renderer;static SDL_Texture *texture;static SDL_AudioStream *audio;
#include "gamepad.h"
static void touch_event(const SDL_Event *e);
static void fingers_release(int slot);
#ifdef __ANDROID__
static int touch_visible=1;
static void android_activity_call(const char *method);
/* The player's activity is off screen; menu_handoff: the pause menu sent it behind the launcher on purpose;
   android_unfocused: something covers it (the recent-apps view, the notification shade). SDL only reports the
   background once the activity stops, and a phone that supports split screen (Samsung's) does not stop it for the
   recent-apps view: the game kept running there at SDL's 100 ms paused-event pace, its sound chopped. */
static int android_background,android_unfocused,menu_handoff;
/* A controller press reaches SDL as a key while SDL has not opened that controller (SDL_sysjoystick.c: B arrives
   as Escape, which would open the pause menu). Such presses are mapped to the RetroPad here and SDL is asked to
   open the controller. */
static uint32_t key_pad;
static int pad_key_bit(unsigned raw){
    switch(raw){
    case 96:return EH_B;case 97:return EH_A;case 99:return EH_Y;case 100:return EH_X;     /* BUTTON_A/B/X/Y */
    case 102:return EH_L;case 103:return EH_R;case 104:return EH_L2;case 105:return EH_R2; /* L1 R1 L2 R2 */
    case 106:return EH_L3;case 107:return EH_R3;case 108:return EH_START;case 109:return EH_SELECT;
    case 19:return EH_UP;case 20:return EH_DOWN;case 21:return EH_LEFT;case 22:return EH_RIGHT; /* DPAD_* */
    }
    return -1;
}
uint32_t eh_desktop_key_pad(void){return android_background||android_unfocused?0:key_pad;}
int eh_desktop_background(void){return android_background||android_unfocused;}
#else
static int touch_visible;
#endif
#ifdef __ANDROID__
static void android_core_current(void);
#define core_current() android_core_current()
#else
#define core_current() do{if(gl_context)p_SDL_GL_MakeCurrent(gl_window,gl_context);}while(0)
#endif
static unsigned texture_w,texture_h;static unsigned source_rate=48000;static int touch_system;static SDL_FRect picture;static int output_w,output_h;
static int ensure(void){
    if(library){return 1;}
    library=open_library();if(!library){fprintf(stderr,"SDL3 runtime is unavailable\n");return 0;}
    int ok=1;
#define LOAD(ret,name,args) {void *f=symbol(library,#name);if(!f)ok=0;else memcpy(&p_##name,&f,sizeof(p_##name));}
    FUNCTIONS(LOAD)
    if(!ok){close_library(library);library=NULL;fprintf(stderr,"SDL3 runtime is too old or incomplete\n");return 0;}return 1;
}
/* Linux: the game inside the launcher's window, as on Windows. The launcher passes its X11 window (embed:<xid>); the
   player's SDL window is created hidden and borderless on X11, made a child of that window, kept at its size and given
   the keyboard while it is shown. The launcher runs on X11 (or XWayland) whenever an X display is available, so this
   also works in Wayland sessions. Without an X11 parent the game keeps its own window. Xlib is loaded at run time
   (SDL loads it too) with only the calls used here; the types are declared to keep the X headers out of the build. */
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
typedef unsigned long eh_xid;
typedef int (*eh_xerror_fn)(void*,void*);
#define X11_FUNCTIONS(X) X(int,ReparentWindow,(void*,eh_xid,eh_xid,int,int)) X(int,MoveResizeWindow,(void*,eh_xid,int,int,unsigned,unsigned)) \
 X(int,GetGeometry,(void*,eh_xid,eh_xid*,int*,int*,unsigned*,unsigned*,unsigned*,unsigned*)) X(int,GetInputFocus,(void*,eh_xid*,int*)) \
 X(int,SetInputFocus,(void*,eh_xid,int,unsigned long)) X(int,RaiseWindow,(void*,eh_xid)) \
 X(int,QueryTree,(void*,eh_xid,eh_xid*,eh_xid*,eh_xid**,unsigned*)) X(int,Free,(void*)) \
 X(eh_xerror_fn,SetErrorHandler,(eh_xerror_fn)) X(int,Sync,(void*,int)) X(int,Flush,(void*))
#define X11_DECLARE(ret,name,args) ret (*name)args;
static struct{void *lib,*display;eh_xid parent,child;int active,shown;unsigned w,h;double next_check;X11_FUNCTIONS(X11_DECLARE)} x11;
static uintptr_t embed_parent;
void eh_desktop_embed(uintptr_t parent){embed_parent=parent;}
/* Xlib's default error handler ends the process. Requests on the launcher's window can fail once it is gone (the
   follow-up check then ends the game), so errors are reported once and otherwise ignored while embedded. */
typedef struct{int type;void *display;eh_xid resource;unsigned long serial;unsigned char error_code,request_code,minor_code;} eh_xerror;
static int x11_error(void *display,void *event){
    (void)display;const eh_xerror *e=event;static int told;
    if(told++<4)fprintf(stderr,"X11 request %u failed with error %u (window 0x%lx)\n",e->request_code,e->error_code,e->resource);
    return 0;
}
static int x11_load(void){
    if(x11.lib)return 1;
    void *lib=dlopen("libX11.so.6",RTLD_NOW|RTLD_LOCAL);if(!lib){fprintf(stderr,"libX11 unavailable: %s\n",dlerror());return 0;}
    int ok=1;
#define X11_LOAD(ret,name,args) {void *f=dlsym(lib,"X" #name);if(!f)ok=0;else memcpy(&x11.name,&f,sizeof(x11.name));}
    X11_FUNCTIONS(X11_LOAD)
    if(!ok){dlclose(lib);return 0;}
    x11.lib=lib;return 1;
}
/* Whether `w` is the launcher's window or one inside it (GTK keeps the keyboard on a small focus window of its own). */
static int x11_in_parent(eh_xid w){
    for(int depth=0;depth<8&&w>1;depth++){
        if(w==x11.parent)return 1;
        eh_xid root=0,up=0,*children=NULL;unsigned n=0;
        if(!x11.QueryTree(x11.display,w,&root,&up,&children,&n))return 0;
        if(children)x11.Free(children);
        if(up==root)return 0;
        w=up;
    }
    return 0;
}
/* Keeps the game at the launcher window's size and, while shown, holding the keyboard. 0: the launcher's window is gone. */
static int x11_follow(int force){
    double now=p_SDL_GetTicksNS()/1000000.0;
    if(!force&&now<x11.next_check)return 1;
    x11.next_check=now+100;
    eh_xid root;int x,y;unsigned w,h,border,depth;
    if(!x11.GetGeometry(x11.display,x11.parent,&root,&x,&y,&w,&h,&border,&depth))return 0;
    if(force||w!=x11.w||h!=x11.h){x11.MoveResizeWindow(x11.display,x11.child,0,0,w?w:1,h?h:1);x11.w=w;x11.h=h;}
    if(x11.shown){
        /* Topmost among the launcher window's children: a window the web view makes later would cover the game. */
        eh_xid top_root=0,top_parent=0,*children=NULL;unsigned count=0;
        if(x11.QueryTree(x11.display,x11.parent,&top_root,&top_parent,&children,&count)&&children){
            if(count&&children[count-1]!=x11.child)x11.RaiseWindow(x11.display,x11.child);
            x11.Free(children);
        }
        eh_xid focus=0;int revert=0;x11.GetInputFocus(x11.display,&focus,&revert);
        if(focus!=x11.child&&x11_in_parent(focus))x11.SetInputFocus(x11.display,x11.child,2/*RevertToParent*/,0/*CurrentTime*/);
    }
    x11.Flush(x11.display);
    return 1;
}
static int x11_attach(void){
    SDL_PropertiesID props=p_SDL_GetWindowProperties(window);
    x11.display=p_SDL_GetPointerProperty(props,"SDL.window.x11.display",NULL);
    x11.child=(eh_xid)p_SDL_GetNumberProperty(props,"SDL.window.x11.window",0);
    x11.parent=(eh_xid)embed_parent;
    if(!x11.display||!x11.child||!x11_load())return 0;
    x11.SetErrorHandler(x11_error);
    eh_xid root;int x,y;unsigned w,h,border,depth;
    if(!x11.GetGeometry(x11.display,x11.parent,&root,&x,&y,&w,&h,&border,&depth)){fprintf(stderr,"The launcher's window is unavailable\n");return 0;}
    x11.ReparentWindow(x11.display,x11.child,x11.parent,0,0);
    x11.MoveResizeWindow(x11.display,x11.child,0,0,w?w:1,h?h:1);x11.w=w;x11.h=h;
    x11.Sync(x11.display,0);
    x11.active=1;return 1;
}
static void x11_show(int shown){
    x11.shown=shown;
    if(shown){p_SDL_ShowWindow(window);x11.RaiseWindow(x11.display,x11.child);x11_follow(1);}
    else p_SDL_HideWindow(window); /* The keyboard returns to the launcher (RevertToParent). */
}
#include "embed_wayland.h"
#else
void eh_desktop_embed(uintptr_t parent){(void)parent;}
#endif
/* Linux: OpenGL contexts through EGL, on X11 too (SDL would use GLX there). Engines that render on a context shared with
   ours find it through EGL first: the PS2 engine's capture loads EGL from the current display and, with a GLX context
   current, called an EGL 1.4 entry point it had not loaded and crashed. */
static int video_init(void){
    if(!ensure())return 0;
    if(!video_ready){
        p_SDL_SetMainReady();p_SDL_SetAppMetadata("EmuHall","0.1.0-dev","dev.emuhall.player");
#if !defined(_WIN32)&&!defined(__APPLE__)
        p_SDL_SetHint("SDL_VIDEO_FORCE_EGL","1");
#endif
#ifdef __ANDROID__
        /* Keep running behind the pause menu: the launcher's commands (save, quit) are handled on this loop. */
        p_SDL_SetHint("SDL_ANDROID_BLOCK_ON_PAUSE","0");
        /* Back opens the pause menu instead of closing the activity. Orientation: the person's choice
           (PlayerActivity sets EMUHALL_ORIENTATION: landscape, portrait or auto). */
        p_SDL_SetHint("SDL_ANDROID_TRAP_BACK_BUTTON","1");
        {const char *o=getenv("EMUHALL_ORIENTATION");
         p_SDL_SetHint("SDL_ORIENTATIONS",o&&!strcmp(o,"portrait")?"Portrait PortraitUpsideDown":o&&!strcmp(o,"auto")?"LandscapeLeft LandscapeRight Portrait PortraitUpsideDown":"LandscapeLeft LandscapeRight");}
#endif
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
        if(embed_parent&&wl_socket()){
            /* No window of ours has the focus, so SDL must not hold controllers back; host.c asks eh_desktop_focus. */
            p_SDL_SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS","1");
        }else if(embed_parent){
            p_SDL_SetHint("SDL_VIDEO_DRIVER","x11");
            if(p_SDL_InitSubSystem(SDL_INIT_VIDEO)){video_ready=1;return 1;}
            fprintf(stderr,"X11 unavailable (%s); the game opens in its own window\n",p_SDL_GetError());
            p_SDL_SetHint("SDL_VIDEO_DRIVER",NULL);embed_parent=0;
        }
#endif
        if(!p_SDL_InitSubSystem(SDL_INIT_VIDEO))return 0;
        video_ready=1;
    }
    return 1;
}
double eh_desktop_now(void){return ensure()?p_SDL_GetTicksNS()/1000000.0:0;}
int eh_desktop_open(double rate,int hidden){
    if(!video_init())return 0;
    const char *system=getenv("EMUHALL_SYSTEM");touch_system=system&&(!strcmp(system,"nds")||!strcmp(system,"3ds"));
    source_rate=(unsigned)rate;
    #ifdef __ANDROID__
    window=p_SDL_CreateWindow("EmuHall",0,0,SDL_WINDOW_FULLSCREEN|SDL_WINDOW_HIGH_PIXEL_DENSITY);
#else
#if !defined(_WIN32)&&!defined(__APPLE__)
    /* The X11 window is adopted once the renderer exists: an OpenGL renderer makes SDL recreate the window. */
    if(embed_parent&&wl_socket()){
        if(!wl_open()){embed_parent=0;p_SDL_SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS",NULL);}
    }else if(embed_parent){
        window=p_SDL_CreateWindow("EmuHall game",960,720,SDL_WINDOW_BORDERLESS|SDL_WINDOW_HIDDEN|SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if(window)renderer=p_SDL_CreateRenderer(window,NULL);
        if(!window||!renderer||!x11_attach()){
            fprintf(stderr,"The game could not be placed in the launcher's window; it opens in its own window\n");
            if(renderer)p_SDL_DestroyRenderer(renderer);renderer=NULL;
            if(window)p_SDL_DestroyWindow(window);window=NULL;embed_parent=0;x11.active=0;
        }
    }
#endif
    if(!window)window=p_SDL_CreateWindow("EmuHall",960,720,SDL_WINDOW_RESIZABLE|SDL_WINDOW_HIGH_PIXEL_DENSITY|(hidden?SDL_WINDOW_HIDDEN:0));
#endif
   if(!window)return 0;
    if(!renderer)renderer=p_SDL_CreateRenderer(window,NULL);
    if(!renderer)return 0;
    p_SDL_SetRenderVSync(renderer,0); /* Core-rate scheduling is independent of monitor refresh. */
    if(p_SDL_InitSubSystem(SDL_INIT_AUDIO)){
        audio_ready=1;SDL_AudioSpec spec;memset(&spec,0,sizeof(spec));spec.format=SDL_AUDIO_S16;spec.channels=2;spec.freq=(int)rate;
        audio=p_SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&spec,NULL,NULL);
        if(audio)p_SDL_ResumeAudioStreamDevice(audio);else fprintf(stderr,"SDL audio unavailable: %s\n",p_SDL_GetError());
    }
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    if(x11.active&&!hidden)x11_show(1);
    if(wl.active&&!hidden)wl_show(1);
#endif
    core_current();
    return 1;
}
#ifdef __ANDROID__
/* One full-screen window: input counts while it is on screen (SDL's keyboard focus is not reliable there). */
int eh_desktop_focus(void){return window&&!android_background&&!android_unfocused;}
#else
int eh_desktop_focus(void){
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    if(wl.active)return wl.focus&&wl.shown;
#endif
    return window&&p_SDL_GetKeyboardFocus()==window;
}
#endif
int eh_desktop_poll(void){
    if(!window){return 0;}
    SDL_Event e;int result=0;
    while(p_SDL_PollEvent(&e)){
        touch_event(&e);
#ifdef __ANDROID__
        if(e.type==SDL_EVENT_KEY_DOWN||e.type==SDL_EVENT_KEY_UP){
            int bit=pad_key_bit(e.key.raw);
            if(bit>=0&&e.key.raw>=96){
                if(e.type==SDL_EVENT_KEY_DOWN)key_pad|=1u<<bit;else key_pad&=~(1u<<bit);
                static int told;if(!told){told=1;fprintf(stderr,"Controller button %u arrived as a key: SDL had not opened the controller\n",(unsigned)e.key.raw);}
                eh_pad_refresh();continue;
            }
            if(bit>=0){if(e.type==SDL_EVENT_KEY_DOWN)key_pad|=1u<<bit;else key_pad&=~(1u<<bit);}
        }
        if(e.type==SDL_EVENT_JOYSTICK_ADDED||e.type==SDL_EVENT_JOYSTICK_REMOVED)eh_pad_refresh();
        /* Home, the app switcher or a call: pause at once (the launcher shows the pause menu). Coming back to a
           paused player shows that menu again instead of a frozen picture. */
        if(e.type==SDL_EVENT_WILL_ENTER_BACKGROUND||e.type==SDL_EVENT_DID_ENTER_BACKGROUND){
            if(!android_background){android_background=1;key_pad=0;if(!menu_handoff)result|=1;}
        }
        /* Back on screen while the game waits in the launcher's menu: bring the launcher forward (sending this task
           back left a black window or the home screen). */
        if(e.type==SDL_EVENT_DID_ENTER_FOREGROUND){android_background=0;if(menu_handoff)android_activity_call("emuhallShowLauncher");}
        /* Covered (recent apps, notification shade): the game holds still and silent until it has focus again. The
           pause menu's own hand-off also takes the focus; its audio is the menu's business (eh_desktop_pause). */
        if(e.type==SDL_EVENT_WINDOW_FOCUS_LOST&&!android_unfocused){
            android_unfocused=1;key_pad=0;for(int i=0;i<10;i++)fingers_release(i);
            if(audio&&!menu_handoff){p_SDL_PauseAudioStreamDevice(audio);p_SDL_ClearAudioStream(audio);}
        }
        if(e.type==SDL_EVENT_WINDOW_FOCUS_GAINED&&android_unfocused){
            android_unfocused=0;if(audio&&!menu_handoff){p_SDL_ClearAudioStream(audio);p_SDL_ResumeAudioStreamDevice(audio);}
        }
#endif
        if(e.type==SDL_EVENT_QUIT||e.type==SDL_EVENT_WINDOW_CLOSE_REQUESTED)result|=2;
        int toggle=0;
        if(e.type==SDL_EVENT_MOUSE_BUTTON_DOWN&&e.button.button==SDL_BUTTON_LEFT&&e.button.clicks==2&&!touch_system&&!touch_visible)toggle=1;
        if(e.type==SDL_EVENT_KEY_DOWN&&!e.key.repeat){
            if(e.key.scancode==SDL_SCANCODE_ESCAPE||e.key.scancode==SDL_SCANCODE_SPACE||e.key.scancode==SDL_SCANCODE_AC_BACK)result|=1;
            if(e.key.scancode==SDL_SCANCODE_F11)toggle=1;
        }
        /* Inside the launcher the launcher's window goes full screen, as on Windows. */
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
        if(toggle&&x11.active){result|=4;toggle=0;}
#endif
        if(toggle){fullscreen=!fullscreen;p_SDL_SetWindowFullscreen(window,fullscreen);}
    }
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    if(x11.active&&!x11_follow(0))result|=2;
    if(wl.active){
        wl_receive();if(wl.closed)result|=2;
        if(wl.menu&&wl.shown)result|=1;
        if(wl.toggles&&wl.shown)result|=4;
        wl.menu=wl.toggles=0;
    }
#endif
#ifdef __ANDROID__
    /* Coming back from the background, SDL binds its own context again; the engine's next frame must draw into its
       own (a PS2 game drew into SDL's after the app returned, every read-back failed and the game ended, 2026-12-11). */
    android_core_current();
#endif
    return result;
}
int eh_desktop_key(int key){
    if(!eh_desktop_focus()){return 0;}
    SDL_Scancode sc=SDL_SCANCODE_UNKNOWN;
    if(key>='A'&&key<='Z')sc=(SDL_Scancode)(SDL_SCANCODE_A+key-'A');
    else if(key>='1'&&key<='9')sc=(SDL_Scancode)(SDL_SCANCODE_1+key-'1');
    else if(key==48)sc=SDL_SCANCODE_0;
    else if(key>=96&&key<=105)sc=key==96?SDL_SCANCODE_KP_0:(SDL_Scancode)(SDL_SCANCODE_KP_1+key-97);
    else if(key>=112&&key<=123)sc=(SDL_Scancode)(SDL_SCANCODE_F1+key-112);
    else switch(key){
        case 13:sc=SDL_SCANCODE_RETURN;break;case 8:sc=SDL_SCANCODE_BACKSPACE;break;case 9:sc=SDL_SCANCODE_TAB;break;
        case 37:sc=SDL_SCANCODE_LEFT;break;case 38:sc=SDL_SCANCODE_UP;break;case 39:sc=SDL_SCANCODE_RIGHT;break;case 40:sc=SDL_SCANCODE_DOWN;break;
        case 160:sc=SDL_SCANCODE_LSHIFT;break;case 161:sc=SDL_SCANCODE_RSHIFT;break;case 162:sc=SDL_SCANCODE_LCTRL;break;case 163:sc=SDL_SCANCODE_RCTRL;break;
        case 164:sc=SDL_SCANCODE_LALT;break;case 165:sc=SDL_SCANCODE_RALT;break;case 188:sc=SDL_SCANCODE_COMMA;break;case 190:sc=SDL_SCANCODE_PERIOD;break;
        case 191:sc=SDL_SCANCODE_SLASH;break;case 186:sc=SDL_SCANCODE_SEMICOLON;break;case 222:sc=SDL_SCANCODE_APOSTROPHE;break;
        case 219:sc=SDL_SCANCODE_LEFTBRACKET;break;case 221:sc=SDL_SCANCODE_RIGHTBRACKET;break;case 220:sc=SDL_SCANCODE_BACKSLASH;break;
        case 189:sc=SDL_SCANCODE_MINUS;break;case 187:sc=SDL_SCANCODE_EQUALS;break;case 192:sc=SDL_SCANCODE_GRAVE;break;
    }
    int count=0;const bool *keys=p_SDL_GetKeyboardState(&count);
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    if(wl.active){keys=wl.keys;count=SDL_SCANCODE_COUNT;}
#endif
    if(key==16)return keys&&count>SDL_SCANCODE_RSHIFT&&(keys[SDL_SCANCODE_LSHIFT]||keys[SDL_SCANCODE_RSHIFT]);
    return keys&&sc>SDL_SCANCODE_UNKNOWN&&(int)sc<count&&keys[sc];
}
int16_t eh_desktop_pointer(unsigned id){
    if(id==3)return window?1:0;
    if(!window||!picture.w||!picture.h)return id==2?0:-32768;
    float x=0,y=0;SDL_MouseButtonFlags buttons=p_SDL_GetMouseState(&x,&y);int ww=0,wh=0;
    p_SDL_GetWindowSize(window,&ww,&wh);
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    if(wl.active){x=wl.x;y=wl.y;buttons=wl.buttons;ww=output_w;wh=output_h;}
#endif
    if(ww<=0||wh<=0)return 0;
    x=x*output_w/ww-picture.x;y=y*output_h/wh-picture.y;
    int inside=x>=0&&y>=0&&x<picture.w&&y<picture.h;
    if(id==2)return inside&&(buttons&SDL_BUTTON_LMASK)?1:0;
    if(!inside)return -32768;
    return id==0?(int16_t)(x*65534/picture.w-32767):id==1?(int16_t)(y*65534/picture.h-32767):0;
}
/* ---- Text in the launcher's font (Saira Extra Condensed SemiBold, embedded by build.rs) through stb_truetype.
   `size` is the height of a capital letter in pixels; text is UTF-8. Each (text, size) is drawn once into a white
   texture and tinted when used; the cache keeps the most recently used strings (labels and cards repeat). ---- */
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
extern const unsigned char eh_ui_font[];
static stbtt_fontinfo ui_font;static int ui_font_state;static float ui_cap_units=700;
static int font_ready(void){
    if(!ui_font_state){
        ui_font_state=stbtt_InitFont(&ui_font,eh_ui_font,stbtt_GetFontOffsetForIndex(eh_ui_font,0))?1:-1;
        int x0,y0,x1,y1;if(ui_font_state>0&&stbtt_GetCodepointBox(&ui_font,'H',&x0,&y0,&x1,&y1)&&y1>0)ui_cap_units=(float)y1;
    }
    return ui_font_state>0;
}
static unsigned utf8_next(const char **cursor){
    const unsigned char *s=(const unsigned char*)*cursor;unsigned c=*s;int extra=c>=0xF0?3:c>=0xE0?2:c>=0xC0?1:0;
    if(!c)return 0;
    s++;
    for(int i=0;i<extra;i++){if((*s&0xC0)!=0x80){*cursor=(const char*)s;return '?';}c=(c<<6)|(*s++&0x3F);}
    if(extra)c&=(1u<<(5*extra+6))-1;
    *cursor=(const char*)s;return c;
}
static unsigned font_glyph(unsigned c){return stbtt_FindGlyphIndex(&ui_font,(int)c)?c:'?';}
static float font_scale(float size){return size/ui_cap_units;}
static float text_width(const char *text,float size){
    if(!font_ready())return (float)strlen(text)*size;
    float scale=font_scale(size),w=0;unsigned prev=0,c;const char *cursor=text;
    while((c=utf8_next(&cursor))){c=font_glyph(c);int advance,bearing;stbtt_GetCodepointHMetrics(&ui_font,(int)c,&advance,&bearing);
        if(prev)w+=scale*stbtt_GetCodepointKernAdvance(&ui_font,(int)prev,(int)c);
        w+=scale*advance;prev=c;}
    return w;
}
typedef struct{char text[128];int size;SDL_Texture *texture;int w,h,baseline;Uint64 used;} text_entry;
static text_entry text_cache[48];
static void text_cache_clear(void){for(unsigned i=0;i<sizeof(text_cache)/sizeof(text_cache[0]);i++){if(text_cache[i].texture)p_SDL_DestroyTexture(text_cache[i].texture);memset(&text_cache[i],0,sizeof(text_cache[i]));}}
static text_entry *text_bake(const char *text,float size){
    if(!renderer||!font_ready()||!*text||strlen(text)>=sizeof(text_cache[0].text))return NULL;
    int key=(int)lroundf(size*4);text_entry *slot=&text_cache[0];static Uint64 clock;clock++;
    for(unsigned i=0;i<sizeof(text_cache)/sizeof(text_cache[0]);i++){
        text_entry *e=&text_cache[i];if(e->texture&&e->size==key&&!strcmp(e->text,text)){e->used=clock;return e;}
        if(e->used<slot->used)slot=e;
    }
    if(slot->texture)p_SDL_DestroyTexture(slot->texture);
    memset(slot,0,sizeof(*slot));
    float scale=font_scale(key/4.0f);int ascent,descent,gap;stbtt_GetFontVMetrics(&ui_font,&ascent,&descent,&gap);
    int baseline=(int)ceilf(ascent*scale)+1,h=baseline+(int)ceilf(-descent*scale)+2,w=(int)ceilf(text_width(text,key/4.0f))+4;
    if(w<=0||w>4096||h<=0||h>1024)return NULL;
    unsigned char *alpha=calloc((size_t)w*h,1);uint32_t *pixels=malloc((size_t)w*h*4);
    if(!alpha||!pixels){free(alpha);free(pixels);return NULL;}
    float x=2;unsigned prev=0,c;const char *cursor=text;
    while((c=utf8_next(&cursor))){
        c=font_glyph(c);if(prev)x+=scale*stbtt_GetCodepointKernAdvance(&ui_font,(int)prev,(int)c);
        float shift=x-floorf(x);int x0,y0,x1,y1;stbtt_GetCodepointBitmapBoxSubpixel(&ui_font,(int)c,scale,scale,shift,0,&x0,&y0,&x1,&y1);
        int gw=x1-x0,gh=y1-y0;
        if(gw>0&&gh>0&&gw<1024&&gh<1024){
            unsigned char *glyph=malloc((size_t)gw*gh);
            if(glyph){stbtt_MakeCodepointBitmapSubpixel(&ui_font,glyph,gw,gh,gw,scale,scale,shift,0,(int)c);
                /* Neighbouring boxes overlap: keep the stronger coverage. */
                for(int gy=0;gy<gh;gy++)for(int gx=0;gx<gw;gx++){int px=(int)floorf(x)+x0+gx,py=baseline+y0+gy;
                    if(px>=0&&px<w&&py>=0&&py<h){unsigned char *d=&alpha[py*w+px];if(glyph[gy*gw+gx]>*d)*d=glyph[gy*gw+gx];}}
                free(glyph);}
        }
        int advance,bearing;stbtt_GetCodepointHMetrics(&ui_font,(int)c,&advance,&bearing);x+=scale*advance;prev=c;
    }
    for(int i=0;i<w*h;i++)pixels[i]=((uint32_t)alpha[i]<<24)|0xFFFFFFu;
    SDL_Texture *texture=p_SDL_CreateTexture(renderer,SDL_PIXELFORMAT_ARGB8888,SDL_TEXTUREACCESS_STATIC,w,h);
    if(texture&&p_SDL_UpdateTexture(texture,NULL,pixels,w*4)){p_SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_BLEND);p_SDL_SetTextureScaleMode(texture,SDL_SCALEMODE_LINEAR);}
    else if(texture){p_SDL_DestroyTexture(texture);texture=NULL;}
    free(alpha);free(pixels);if(!texture)return NULL;
    snprintf(slot->text,sizeof(slot->text),"%s",text);slot->size=key;slot->texture=texture;slot->w=w;slot->h=h;slot->baseline=baseline;slot->used=clock;
    return slot;
}
/* Text with its capitals' top at y, starting at x. */
static void draw_text(const char *text,float x,float y,float size,Uint8 r,Uint8 g,Uint8 b,float alpha){
    text_entry *e=text_bake(text,size);
    if(!e){float scale=size/8.0f;p_SDL_SetRenderScale(renderer,scale,scale);p_SDL_SetRenderDrawColor(renderer,r,g,b,(Uint8)(alpha*255));
        p_SDL_RenderDebugText(renderer,x/scale,y/scale,text);p_SDL_SetRenderScale(renderer,1,1);return;}
    p_SDL_SetTextureColorMod(e->texture,r,g,b);p_SDL_SetTextureAlphaModFloat(e->texture,alpha);
    SDL_FRect place={x-2,y+size-(float)e->baseline,(float)e->w,(float)e->h};p_SDL_RenderTexture(renderer,e->texture,NULL,&place);
}
/* `text` cut to fit `width` pixels at `size`, ending in "..." when cut. */
static void fit_text(char *out,size_t cap,const char *text,float width,float size){
    snprintf(out,cap,"%s",text);if(text_width(out,size)<=width)return;
    size_t n=strlen(out);
    while(n>0){
        do n--;while(n>0&&((unsigned char)out[n]&0xC0)==0x80);
        if(n+4>cap)continue;
        memcpy(out+n,"...",4);if(text_width(out,size)<=width)return;
    }
    out[0]=0;
}
/* RetroAchievements pop-up (game identified, achievement unlocked, game mastered) for the SDL presenter, the
   counterpart of the Windows GDI overlay. */
static SDL_Texture *badge_texture;
static SDL_Texture *challenge_textures[EH_RA_MAX_CHALLENGES],*progress_texture;
/* On-screen controls for phones and tablets: a d-pad on the left and the console's own buttons on the right (a
   Game Boy shows B and A, a PlayStation its four shapes, a Mega Drive A B C), shoulders only where the console has
   them, and its own Select/Start names. The face buttons wear the console's own colours (the controller pictures in
   ConsoleController.tsx). Four small buttons save and load states in slots 1 and 2 on a tap. Fingers are tracked by
   id, so several buttons can be held at once and a thumb can slide across the d-pad. Shown on Android while no
   controller is connected. */
enum{SHAPE_PILL,SHAPE_ROUND};
enum{GLYPH_TEXT,GLYPH_CROSS,GLYPH_CIRCLE,GLYPH_SQUARE,GLYPH_TRIANGLE};
enum{FACE_DIAMOND,FACE_TWO,FACE_THREE,FACE_ONE};
/* fill and ink: 0xRRGGBB; ink is the label's (or the PlayStation shape's) colour. */
typedef struct{int button;const char *label;int glyph;uint32_t fill,ink;} touch_face;
typedef struct{const char *systems;int face;touch_face keys[4];const char *l,*r,*l2,*r2,*select,*start;int stick,second;} touch_profile;
/* stick: the console has a left analog stick: STICK_DPAD shows the d-pad first (most of its games read it), STICK_FIRST
   the stick (the console's games are played with it). A button by the pad switches between them during a game.
   second: a second, smaller stick above and left of the face buttons (the right analog stick; N64 C buttons,
   GameCube C stick). */
enum{STICK_NONE,STICK_DPAD,STICK_FIRST};
#define NO_FACE {-1,NULL,0,0,0}
#define WHITE 0xF3F5FB
/* Face keys: diamond = top, right, bottom, left; two = left, right; three = left to right. Labels follow the console
   (PlatformControls.tsx shows the same assignments). */
static const touch_profile touch_profiles[]={
    {" nes fds ",FACE_TWO,{{EH_B,"B",0,0xB83846,WHITE},{EH_A,"A",0,0xB83846,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,"SELECT","START",STICK_NONE,0},
    {" gb ",FACE_TWO,{{EH_B,"B",0,0x88415F,WHITE},{EH_A,"A",0,0x88415F,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,"SELECT","START",STICK_NONE,0},
    {" gbc ",FACE_TWO,{{EH_B,"B",0,0x343848,WHITE},{EH_A,"A",0,0x343848,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,"SELECT","START",STICK_NONE,0},
    {" gba ",FACE_TWO,{{EH_B,"B",0,0x585D70,WHITE},{EH_A,"A",0,0x585D70,WHITE},NO_FACE,NO_FACE},"L","R",NULL,NULL,"SELECT","START",STICK_NONE,0},
    {" vb ",FACE_TWO,{{EH_B,"B",0,0x7A3440,WHITE},{EH_A,"A",0,0x7A3440,WHITE},NO_FACE,NO_FACE},"L","R",NULL,NULL,"SELECT","START",STICK_NONE,0},
    {" snes ",FACE_DIAMOND,{{EH_X,"X",0,0xAAA3DB,0x3E3866},{EH_A,"A",0,0x625D9E,WHITE},{EH_B,"B",0,0x625D9E,WHITE},{EH_Y,"Y",0,0xAAA3DB,0x3E3866}},"L","R",NULL,NULL,"SELECT","START",STICK_NONE,0},
    {" nds ",FACE_DIAMOND,{{EH_X,"X",0,0x3E4859,WHITE},{EH_A,"A",0,0x3E4859,WHITE},{EH_B,"B",0,0x3E4859,WHITE},{EH_Y,"Y",0,0x3E4859,WHITE}},"L","R",NULL,NULL,"SELECT","START",STICK_NONE,0},
    {" 3ds ",FACE_DIAMOND,{{EH_X,"X",0,0x3E4859,WHITE},{EH_A,"A",0,0x3E4859,WHITE},{EH_B,"B",0,0x3E4859,WHITE},{EH_Y,"Y",0,0x3E4859,WHITE}},"L","R","ZL","ZR","SELECT","START",STICK_FIRST,1},
    {" ps1 ps2 ",FACE_DIAMOND,{{EH_X,"",GLYPH_TRIANGLE,0x273244,0x79CEBA},{EH_A,"",GLYPH_CIRCLE,0x273244,0xF18A9C},{EH_B,"",GLYPH_CROSS,0x273244,0x87BEF4},{EH_Y,"",GLYPH_SQUARE,0x273244,0xE4A0CC}},"L1","R1","L2","R2","SELECT","START",STICK_DPAD,1},
    {" psp ",FACE_DIAMOND,{{EH_X,"",GLYPH_TRIANGLE,0x273244,0x79CEBA},{EH_A,"",GLYPH_CIRCLE,0x273244,0xF18A9C},{EH_B,"",GLYPH_CROSS,0x273244,0x87BEF4},{EH_Y,"",GLYPH_SQUARE,0x273244,0xE4A0CC}},"L","R",NULL,NULL,"SELECT","START",STICK_DPAD,0},
    {" megadrive segacd ",FACE_THREE,{{EH_Y,"A",0,0x343D4D,WHITE},{EH_B,"B",0,0x343D4D,WHITE},{EH_A,"C",0,0x343D4D,WHITE},NO_FACE},NULL,NULL,NULL,NULL,"MODE","START",STICK_NONE,0},
    {" sms ",FACE_TWO,{{EH_B,"1",0,0x853A4A,WHITE},{EH_A,"2",0,0x853A4A,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,NULL,"PAUSE",STICK_NONE,0},
    {" gg ",FACE_TWO,{{EH_B,"1",0,0x435D99,WHITE},{EH_A,"2",0,0x435D99,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,NULL,"START",STICK_NONE,0},
    {" pce pcecd ",FACE_TWO,{{EH_B,"II",0,0x2A3140,WHITE},{EH_A,"I",0,0x2A3140,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,"SELECT","RUN",STICK_NONE,0},
    {" ngp ngpc ",FACE_TWO,{{EH_B,"A",0,0x2C3343,WHITE},{EH_A,"B",0,0x2C3343,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,NULL,"OPTION",STICK_NONE,0},
    {" ws wsc ",FACE_TWO,{{EH_B,"B",0,0x2C3343,WHITE},{EH_A,"A",0,0x2C3343,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,NULL,"START",STICK_NONE,0},
    {" a2600 ",FACE_ONE,{{EH_B,"FIRE",0,0xA43B42,WHITE},NO_FACE,NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,"SELECT","RESET",STICK_NONE,0},
    {" a7800 ",FACE_TWO,{{EH_B,"1",0,0xA43B42,WHITE},{EH_A,"2",0,0xA43B42,WHITE},NO_FACE,NO_FACE},NULL,NULL,NULL,NULL,"SELECT","PAUSE",STICK_NONE,0},
    {" n64 ",FACE_TWO,{{EH_Y,"B",0,0x328A71,WHITE},{EH_B,"A",0,0x416CBD,WHITE},NO_FACE,NO_FACE},"L","R","Z",NULL,NULL,"START",STICK_FIRST,1},
    /* Dolphin: GameCube L and R are its analog triggers (L2/R2), Z is R; a Wii game gets an upright Wii Remote. */
    {" gamecube ",FACE_DIAMOND,{{EH_Y,"Y",0,0xA7ADB8,0x2B3140},{EH_X,"X",0,0xA7ADB8,0x2B3140},{EH_A,"A",0,0x3FA36B,WHITE},{EH_B,"B",0,0xC8434F,WHITE}},NULL,"Z","L","R",NULL,"START",STICK_FIRST,1},
    {" wii ",FACE_DIAMOND,{{EH_X,"1",0,0xC9CED6,0x2B3140},{EH_A,"A",0,0xC9CED6,0x2B3140},{EH_B,"B",0,0xC9CED6,0x2B3140},{EH_Y,"2",0,0xC9CED6,0x2B3140}},NULL,NULL,NULL,"SHAKE","-","+",STICK_DPAD,0},
};
static const touch_profile touch_generic={"",FACE_DIAMOND,{{EH_X,"X",0,0x424858,WHITE},{EH_A,"A",0,0x424858,WHITE},{EH_B,"B",0,0x424858,WHITE},{EH_Y,"Y",0,0x424858,WHITE}},"L","R","L2","R2","SELECT","START",STICK_NONE,0};
/* "set touch-3ds classic|new": a 3DS shows the original console's buttons (L, R, circle pad) unless the New 3DS's
   ZL, ZR and C-stick are chosen. */
static int touch_n3ds;
void eh_desktop_touch_n3ds(int on){touch_n3ds=!!on;}
static const touch_profile *touch_current(void){
    static const touch_profile *chosen;static touch_profile classic;
    if(!chosen){
        const char *system=getenv("EMUHALL_SYSTEM");chosen=&touch_generic;
        if(system&&*system&&strlen(system)<16){
            char needle[20];snprintf(needle,sizeof(needle)," %s ",system);
            for(unsigned i=0;i<sizeof(touch_profiles)/sizeof(touch_profiles[0]);i++)if(strstr(touch_profiles[i].systems,needle)){chosen=&touch_profiles[i];break;}
        }
        classic=*chosen;classic.l2=classic.r2=NULL;classic.second=0;
    }
    return !touch_n3ds&&strstr(chosen->systems," 3ds ")?&classic:chosen;
}
/* A short click from the phone's motor when a touch button goes down ("set tap on|off", Android). */
static int touch_vibrate=1;
void eh_desktop_touch_vibrate(int on){touch_vibrate=!!on;}
#ifdef __ANDROID__
static void android_activity_call(const char *method);
#endif
static void touch_tap(void){
#ifdef __ANDROID__
    if(touch_vibrate)android_activity_call("emuhallTap");
#endif
}
/* action: a save/load/shortcut button (1..6), the stick/d-pad switch (FINGER_SWITCH), the stick (FINGER_STICK) or the
   right stick (FINGER_RSTICK). */
enum{FINGER_RSTICK=-2,FINGER_STICK=-1,FINGER_SWITCH=100};
/* ox, oy: where the finger landed, the centre of a floating stick. */
static struct{SDL_FingerID id;float x,y,ox,oy;int down,action;} fingers[10];
/* "set stick auto|stick|dpad": the left control of a console with an analog stick; the switch by the pad overrides
   it for the rest of the game. */
static int touch_stick_setting,touch_stick_session=-1;
void eh_desktop_touch_stick_mode(const char *value){touch_stick_setting=!strcmp(value,"stick")?1:!strcmp(value,"dpad")?2:0;touch_stick_session=-1;}
static int touch_stick_on(void){
    const touch_profile *p=touch_current();if(!p->stick)return 0;
    if(touch_stick_session>=0)return touch_stick_session;
    return touch_stick_setting==1?1:touch_stick_setting==2?0:p->stick==STICK_FIRST;
}
/* The stick/d-pad switch: a small round button off the pad's upper-left edge (it moves and scales with the pad). */
static SDL_FRect stick_switch(float px,float py,float pr){float s=pr*0.4f;return (SDL_FRect){px-pr*1.0f-s/2,py-pr*1.0f-s/2,s,s};}
static int in_rect(SDL_FRect r,float x,float y,float margin){float m=r.w*margin;return x>=r.x-m&&x<=r.x+r.w+m&&y>=r.y-m&&y<=r.y+r.h+m;}
static void fingers_release(int slot){fingers[slot].down=0;fingers[slot].action=0;}
static int touch_pending_action,touch_pending_shortcut;
void eh_desktop_touch_visible(int visible){touch_visible=!!visible;}
/* EmuHall's own shortcuts on screen (fast forward, pause menu). Unlike the console's buttons they stay while a
   controller is connected: a phone has no keyboard for them. "set shortcuts on|off" (Android only). */
#ifdef __ANDROID__
static int touch_shortcuts=1;
#else
static int touch_shortcuts;
#endif
void eh_desktop_touch_shortcuts(int on){
#ifdef __ANDROID__
    touch_shortcuts=!!on;
#else
    (void)on;
#endif
}
/* Groups the person can move and resize (the launcher's touch-button editor, TouchLayoutEditor.tsx). */
enum{TG_DPAD,TG_FACE,TG_LEFT,TG_RIGHT,TG_MENU,TG_SAVES,TG_LOADS,TG_SHORTCUTS,TG_COUNT};
typedef struct{float x,y,w,h;int button;const char *label;int shape,glyph,group;uint32_t fill,ink;} touch_key;
/* Actions (each on a tap): 1..4 = save 1, load 1, save 2, load 2; 5 = fast forward, 6 = pause menu. */
enum{TOUCH_ACTIONS=6,ACTION_FAST=5,ACTION_PAUSE=6};
static const char *const action_labels[TOUCH_ACTIONS]={"SAVE 1","LOAD 1","SAVE 2","LOAD 2","FAST","MENU"};
/* The right stick travels as a key (so it moves and scales with the face buttons) with this button number. */
#define KEY_RSTICK 30
static int key_group(int button){
    switch(button){case EH_L:case EH_L2:return TG_LEFT;case EH_R:case EH_R2:return TG_RIGHT;case EH_SELECT:case EH_START:return TG_MENU;default:return TG_FACE;}
}
/* The default arrangement for a w x h screen, before the person's adjustments. */
static unsigned touch_layout_base(float w,float h,touch_key *keys,touch_key *actions,float *pad_x,float *pad_y,float *pad_r){
    const touch_profile *p=touch_current();
    /* u sizes the console's buttons (smaller than a thumb's whole pad: the picture stays clear); a sizes the
       save/load and shortcut bar. */
    float u=fminf(w,h)/8.4f,a=fminf(w,h)/7.0f;unsigned n=0;int upright=h>w*1.15f;
    /* Upright, from the bottom: Select/Start, then the d-pad and face buttons, then the shoulders; nothing overlaps.
       The d-pad keeps a thumb's width from the screen's edge (its left arm was hard to reach in the corner). */
    float cy=upright?h-2.9f*u:h-2.3f*u,menu_y=upright?h-0.85f*u:h-0.8f*u;
    *pad_x=(upright?2.1f:2.5f)*u;*pad_y=cy;*pad_r=1.3f*u;
    float fx=w-(upright?2.1f:2.5f)*u,fy=cy,s=1.0f*u,o=0.98f*u;
    if(p->face==FACE_DIAMOND){
        const float dx[4]={0,o,0,-o},dy[4]={-o,0,o,0};
        for(int i=0;i<4;i++)if(p->keys[i].button>=0)keys[n++]=(touch_key){fx+dx[i]-s/2,fy+dy[i]-s/2,s,s,p->keys[i].button,p->keys[i].label,SHAPE_ROUND,p->keys[i].glyph,0,p->keys[i].fill,p->keys[i].ink};
    }else if(p->face==FACE_TWO){
        /* Like a handheld: the left button lower, the right one higher. */
        float b=1.2f*u;
        keys[n++]=(touch_key){fx-0.75f*u-b/2,fy+0.35f*u-b/2,b,b,p->keys[0].button,p->keys[0].label,SHAPE_ROUND,p->keys[0].glyph,0,p->keys[0].fill,p->keys[0].ink};
        keys[n++]=(touch_key){fx+0.75f*u-b/2,fy-0.35f*u-b/2,b,b,p->keys[1].button,p->keys[1].label,SHAPE_ROUND,p->keys[1].glyph,0,p->keys[1].fill,p->keys[1].ink};
    }else if(p->face==FACE_THREE){
        float b=1.0f*u;
        for(int i=0;i<3;i++)keys[n++]=(touch_key){fx+(i-1)*1.1f*u-b/2,fy+(1-i)*0.3f*u-b/2,b,b,p->keys[i].button,p->keys[i].label,SHAPE_ROUND,0,0,p->keys[i].fill,p->keys[i].ink};
    }else{
        float b=1.4f*u;keys[n++]=(touch_key){fx-b/2,fy-b/2,b,b,p->keys[0].button,p->keys[0].label,SHAPE_ROUND,0,0,p->keys[0].fill,p->keys[0].ink};
    }
    if(p->second){
        /* Sideways: above and left of the face buttons, clear of the save/load row. Upright: between the d-pad and the
           face buttons, below the shoulders. */
        float rr=upright?0.5f*u:0.6f*u,rx=upright?w/2:fx-1.6f*u,ry=upright?cy-1.05f*u:fy-1.75f*u;
        keys[n++]=(touch_key){rx-rr,ry-rr,2*rr,2*rr,KEY_RSTICK,"",SHAPE_ROUND,0,0,0,0};
    }
    /* Select and Start: small, bottom middle; a console with only Start keeps it centred. */
    float mw=1.15f*u,mh=0.48f*u;
    if(p->select&&p->start){
        keys[n++]=(touch_key){w/2-mw-0.12f*u,menu_y,mw,mh,EH_SELECT,p->select,SHAPE_PILL,0,0,0,0};
        keys[n++]=(touch_key){w/2+0.12f*u,menu_y,mw,mh,EH_START,p->start,SHAPE_PILL,0,0,0,0};
    }else if(p->start)keys[n++]=(touch_key){w/2-mw/2,menu_y,mw,mh,EH_START,p->start,SHAPE_PILL,0,0,0,0};
    float bw=1.6f*u,bh=0.62f*u;
    if(upright){
        /* Shoulders just above the d-pad and the face buttons, from the screen's edges inwards. */
        float y=cy-*pad_r-0.4f*u-bh;
        if(p->l)keys[n++]=(touch_key){0.2f*u,y,bw,bh,EH_L,p->l,SHAPE_PILL,0,0,0,0};
        if(p->l2)keys[n++]=(touch_key){0.32f*u+bw,y,bw,bh,EH_L2,p->l2,SHAPE_PILL,0,0,0,0};
        if(p->r)keys[n++]=(touch_key){w-0.2f*u-bw,y,bw,bh,EH_R,p->r,SHAPE_PILL,0,0,0,0};
        if(p->r2)keys[n++]=(touch_key){w-0.32f*u-2*bw,y,bw,bh,EH_R2,p->r2,SHAPE_PILL,0,0,0,0};
        /* Saves and loads in one row in the top-left corner, level with the shortcut buttons in the top-right, over
           the bar above the picture (each pair moves as a group). */
        float aw=0.95f*a,gap=0.1f*a,ax=0.3f*a,ay=0.3f*a+(0.78f*a-0.5f*a)/2;const int column[4]={0,2,1,3};
        for(int i=0;i<4;i++)actions[i]=(touch_key){ax+column[i]*(aw+gap),ay,aw,0.5f*a,-1,action_labels[i],SHAPE_PILL,0,0,0,0};
    }else{
        /* Shoulders in the top corners, like a handheld's. */
        if(p->l)keys[n++]=(touch_key){0.2f*u,0.2f*u,bw,bh,EH_L,p->l,SHAPE_PILL,0,0,0,0};
        if(p->r)keys[n++]=(touch_key){w-0.2f*u-bw,0.2f*u,bw,bh,EH_R,p->r,SHAPE_PILL,0,0,0,0};
        if(p->l2)keys[n++]=(touch_key){0.32f*u+bw,0.2f*u,bw*0.8f,bh,EH_L2,p->l2,SHAPE_PILL,0,0,0,0};
        if(p->r2)keys[n++]=(touch_key){w-0.32f*u-bw-bw*0.8f,0.2f*u,bw*0.8f,bh,EH_R2,p->r2,SHAPE_PILL,0,0,0,0};
        /* Saves on the left, loads on the right, below the shoulders. */
        float top=p->l||p->r||p->l2||p->r2?0.2f*u+bh+0.25f*u:0.3f*a,aw=1.0f*a,ah=0.55f*a;
        actions[0]=(touch_key){0.25f*a,top,aw,ah,-1,action_labels[0],SHAPE_PILL,0,0,0,0};
        actions[2]=(touch_key){0.35f*a+aw,top,aw,ah,-1,action_labels[2],SHAPE_PILL,0,0,0,0};
        actions[1]=(touch_key){w-0.35f*a-2*aw,top,aw,ah,-1,action_labels[1],SHAPE_PILL,0,0,0,0};
        actions[3]=(touch_key){w-0.25f*a-aw,top,aw,ah,-1,action_labels[3],SHAPE_PILL,0,0,0,0};
    }
    /* Shortcuts: sideways between the shoulders at the top; upright in the top-right corner, over the bar above the
       picture. */
    float sb=0.78f*a,sg=0.2f*a,sx=upright?w-0.3f*a-2*sb-sg:w/2-sb-sg/2,sy=0.3f*a;
    actions[4]=(touch_key){sx,sy,sb,sb,-1,action_labels[4],SHAPE_ROUND,0,0,0,0};
    actions[5]=(touch_key){sx+sb+sg,sy,sb,sb,-1,action_labels[5],SHAPE_ROUND,0,0,0,0};
    for(unsigned k=0;k<n;k++)keys[k].group=key_group(keys[k].button);
    for(int i=0;i<TOUCH_ACTIONS;i++)actions[i].group=i>=4?TG_SHORTCUTS:i%2?TG_LOADS:TG_SAVES;
    return n;
}
/* The person's adjustments per group, sideways [0] and upright [1]: a move (fractions of the screen) and a size. */
static struct{float dx,dy,s;} touch_adjust[2][TG_COUNT];
static int touch_adjust_ready;
static void touch_adjust_reset(void){for(int o=0;o<2;o++)for(int g=0;g<TG_COUNT;g++){touch_adjust[o][g].dx=touch_adjust[o][g].dy=0;touch_adjust[o][g].s=1;}touch_adjust_ready=1;}
/* "L|P": per orientation, eight "dx,dy,size" groups separated by ';' (dx, dy in thousandths of the screen, size in
   percent). An empty orientation keeps the defaults; anything malformed resets both (the launcher validates first). */
void eh_desktop_touch_layout(const char *value){
    touch_adjust_reset();if(!value)return;
    const char *cursor=value;
    for(int o=0;o<2&&*cursor;o++){
        if(*cursor=='|'){cursor++;continue;}
        for(int g=0;g<TG_COUNT;g++){
            int dx,dy,s,used=0;
            if(sscanf(cursor,"%d,%d,%d%n",&dx,&dy,&s,&used)!=3||dx<-1000||dx>1000||dy<-1000||dy>1000||s<40||s>250){touch_adjust_reset();return;}
            touch_adjust[o][g].dx=dx/1000.0f;touch_adjust[o][g].dy=dy/1000.0f;touch_adjust[o][g].s=s/100.0f;cursor+=used;
            if(g<TG_COUNT-1){if(*cursor!=';'){touch_adjust_reset();return;}cursor++;}
        }
        if(*cursor=='|')cursor++;
    }
}
static void touch_adjust_apply(float w,float h,touch_key *keys,unsigned n,touch_key *actions,float *px,float *py,float *pr){
    if(!touch_adjust_ready)touch_adjust_reset();
    int o=h>w*1.15f;
    for(int g=0;g<TG_COUNT;g++){
        float dx=touch_adjust[o][g].dx*w,dy=touch_adjust[o][g].dy*h,s=touch_adjust[o][g].s;
        if(dx==0&&dy==0&&s==1)continue;
        float x0=1e9f,y0=1e9f,x1=-1e9f,y1=-1e9f;
        if(g==TG_DPAD){x0=*px-*pr;x1=*px+*pr;y0=*py-*pr;y1=*py+*pr;}
        for(unsigned k=0;k<n+TOUCH_ACTIONS;k++){touch_key *key=k<n?&keys[k]:&actions[k-n];if(key->group!=g)continue;
            x0=fminf(x0,key->x);y0=fminf(y0,key->y);x1=fmaxf(x1,key->x+key->w);y1=fmaxf(y1,key->y+key->h);}
        if(x1<x0)continue;
        float cx=(x0+x1)/2,cy=(y0+y1)/2,nx=cx+dx,ny=cy+dy;
        if(g==TG_DPAD){*px=nx+(*px-cx)*s;*py=ny+(*py-cy)*s;*pr*=s;continue;}
        for(unsigned k=0;k<n+TOUCH_ACTIONS;k++){touch_key *key=k<n?&keys[k]:&actions[k-n];if(key->group!=g)continue;
            key->x=nx+(key->x-cx)*s;key->y=ny+(key->y-cy)*s;key->w*=s;key->h*=s;}
    }
}
static unsigned touch_layout(touch_key *keys,touch_key *actions,float *pad_x,float *pad_y,float *pad_r){
    float w=(float)output_w,h=(float)output_h;unsigned n=touch_layout_base(w,h,keys,actions,pad_x,pad_y,pad_r);
    touch_adjust_apply(w,h,keys,n,actions,pad_x,pad_y,pad_r);return n;
}
/* The default arrangement in both orientations, as fractions of the screen, for the launcher's editor:
   {"landscape":{"aspect":w/h,"pad":[x,y,r/w],"keys":[[group,x,y,w,h,shape,glyph,"label"],...]},"portrait":{...}}.
   0 when the screen size is not known yet. */
int eh_desktop_touch_describe(char *out,size_t cap){
    if(output_w<=0||output_h<=0||cap<64)return 0;
    float big=fmaxf((float)output_w,(float)output_h),small=fminf((float)output_w,(float)output_h);size_t used=0;
#define PUT(...) do{int put=snprintf(out+used,cap-used,__VA_ARGS__);if(put<0||(size_t)put>=cap-used)return 0;used+=(size_t)put;}while(0)
    PUT("{");
    for(int o=0;o<2;o++){
        float w=o?small:big,h=o?big:small;touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;unsigned n=touch_layout_base(w,h,keys,actions,&px,&py,&pr);
        PUT("%s\"%s\":{\"aspect\":%.4f,\"pad\":[%.4f,%.4f,%.4f],\"keys\":[",o?",":"",o?"portrait":"landscape",w/h,px/w,py/h,pr/w);
        for(unsigned k=0;k<n+TOUCH_ACTIONS;k++){const touch_key *key=k<n?&keys[k]:&actions[k-n];
            PUT("%s[%d,%.4f,%.4f,%.4f,%.4f,%d,%d,\"%s\"]",k?",":"",key->group,key->x/w,key->y/h,key->w/w,key->h/h,key->shape,key->glyph,key->label?key->label:"");}
        PUT("]}");
    }
    PUT("}");
#undef PUT
    return 1;
}
static int touch_hit(const touch_key *k,float x,float y,float margin){float m=k->w*margin;return x>=k->x-m&&x<=k->x+k->w+m&&y>=k->y-m&&y<=k->y+k->h+m;}
uint32_t eh_desktop_touch_buttons(void){
    if(!touch_visible||output_w<=0||output_h<=0)return 0;
    touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;unsigned n=touch_layout(keys,actions,&px,&py,&pr);uint32_t buttons=0;
    int stick=touch_stick_on();
    for(unsigned f=0;f<10;f++){
        if(!fingers[f].down||fingers[f].action)continue;float x=fingers[f].x*output_w,y=fingers[f].y*output_h;
        float dx=x-px,dy=y-py;
        if(!stick&&dx*dx+dy*dy<=(pr*1.3f)*(pr*1.3f)&&dx*dx+dy*dy>=(pr*0.15f)*(pr*0.15f)){
            /* Eight directions: a diagonal when the finger is well off both axes. */
            float ax=fabsf(dx),ay=fabsf(dy);
            if(ax>ay*0.45f)buttons|=1u<<(dx<0?EH_LEFT:EH_RIGHT);
            if(ay>ax*0.45f)buttons|=1u<<(dy<0?EH_UP:EH_DOWN);
            continue;
        }
        for(unsigned k=0;k<n;k++)if(keys[k].button!=KEY_RSTICK&&touch_hit(&keys[k],x,y,0.15f))buttons|=1u<<keys[k].button;
    }
    /* A button that just went down (a d-pad direction too, as the thumb slides) clicks once. */
    static uint32_t before;if(buttons&~before)touch_tap();before=buttons;
    return buttons;
}
/* The touch stick (left analog, -32767..32767, up and left negative): 1 while it is the left control. It floats: its
   centre is where the thumb landed (anywhere around its place), and the thumb steers it from there wherever it
   slides; full tilt is 80% of the pad's radius away. */
int eh_desktop_touch_stick(int16_t *x,int16_t *y){
    *x=*y=0;if(!touch_visible||output_w<=0||output_h<=0||!touch_stick_on())return 0;
    touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;touch_layout(keys,actions,&px,&py,&pr);
    for(unsigned f=0;f<10;f++)if(fingers[f].down&&fingers[f].action==FINGER_STICK){
        float dx=(fingers[f].x-fingers[f].ox)*output_w/(pr*0.8f),dy=(fingers[f].y-fingers[f].oy)*output_h/(pr*0.8f),d=sqrtf(dx*dx+dy*dy);
        if(d>1){dx/=d;dy/=d;}
        *x=(int16_t)(dx*32767);*y=(int16_t)(dy*32767);break;
    }
    return 1;
}
/* The right touch stick, as the left one: centred where the thumb landed; full tilt at 80% of its radius. */
int eh_desktop_touch_rstick(int16_t *x,int16_t *y){
    *x=*y=0;if(!touch_visible||output_w<=0||output_h<=0||!touch_current()->second)return 0;
    touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;unsigned n=touch_layout(keys,actions,&px,&py,&pr);
    for(unsigned k=0;k<n;k++)if(keys[k].button==KEY_RSTICK){
        float r=keys[k].w/2*0.8f;
        for(unsigned f=0;f<10;f++)if(fingers[f].down&&fingers[f].action==FINGER_RSTICK){
            float dx=(fingers[f].x-fingers[f].ox)*output_w/r,dy=(fingers[f].y-fingers[f].oy)*output_h/r,d=sqrtf(dx*dx+dy*dy);if(d>1){dx/=d;dy/=d;}
            *x=(int16_t)(dx*32767);*y=(int16_t)(dy*32767);break;
        }
    }
    return 1;
}
/* A save/load button tapped: 1 save slot 1, 2 load slot 1, 3 save slot 2, 4 load slot 2; 0 when none. */
int eh_desktop_touch_action(void){int action=touch_visible?touch_pending_action:0;touch_pending_action=0;return action;}
/* A shortcut tapped: 1 fast forward, 2 pause menu; 0 when none. */
int eh_desktop_touch_shortcut(void){int shortcut=touch_pending_shortcut;touch_pending_shortcut=0;return shortcut;}
static void touch_event(const SDL_Event *e){
    if(e->type!=SDL_EVENT_FINGER_DOWN&&e->type!=SDL_EVENT_FINGER_MOTION&&e->type!=SDL_EVENT_FINGER_UP&&e->type!=SDL_EVENT_FINGER_CANCELED)return;
    int slot=-1;for(int i=0;i<10;i++)if(fingers[i].down&&fingers[i].id==e->tfinger.fingerID){slot=i;break;}
    if(e->type==SDL_EVENT_FINGER_UP||e->type==SDL_EVENT_FINGER_CANCELED){
        if(slot<0)return;
        int a=fingers[slot].action;fingers_release(slot);
        if(a==FINGER_SWITCH&&e->type==SDL_EVENT_FINGER_UP&&touch_visible&&output_w>0&&output_h>0){
            touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;touch_layout(keys,actions,&px,&py,&pr);
            if(in_rect(stick_switch(px,py,pr),e->tfinger.x*output_w,e->tfinger.y*output_h,0.3f))touch_stick_session=!touch_stick_on();
            return;
        }
        if(a<0||a>TOUCH_ACTIONS)return;
        /* A tap acts when the finger lifts on its button (sliding off cancels it). */
        if(e->type==SDL_EVENT_FINGER_UP&&a&&output_w>0&&output_h>0&&(a>4?touch_shortcuts:touch_visible)){
            touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;touch_layout(keys,actions,&px,&py,&pr);
            if(touch_hit(&actions[a-1],e->tfinger.x*output_w,e->tfinger.y*output_h,0.2f)){if(a>4)touch_pending_shortcut=a-4;else touch_pending_action=a;}
        }
        return;
    }
    int fresh=slot<0;
    if(slot<0)for(int i=0;i<10;i++)if(!fingers[i].down){slot=i;break;}
    if(slot<0)return;
    fingers[slot].id=e->tfinger.fingerID;fingers[slot].x=e->tfinger.x;fingers[slot].y=e->tfinger.y;fingers[slot].down=1;
    if(fresh){fingers[slot].ox=e->tfinger.x;fingers[slot].oy=e->tfinger.y;}
    if(fresh){
        /* A save/load press must start on its button; a thumb sliding in from the d-pad never triggers one. */
        fingers[slot].action=0;
        if((touch_visible||touch_shortcuts)&&output_w>0&&output_h>0){
            touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;unsigned n=touch_layout(keys,actions,&px,&py,&pr);
            float x=e->tfinger.x*output_w,y=e->tfinger.y*output_h;
            for(int a=touch_visible?0:4;a<(touch_shortcuts?TOUCH_ACTIONS:4);a++)
                if(touch_hit(&actions[a],x,y,a>=4?0.15f:0.05f)){fingers[slot].action=a+1;break;}
            /* A stick takes a thumb landing anywhere around its place, except on another button. */
            int on_key=0;for(unsigned k=0;k<n;k++)if(keys[k].button!=KEY_RSTICK&&touch_hit(&keys[k],x,y,0))on_key=1;
            if(!fingers[slot].action&&!on_key&&touch_visible&&touch_current()->second)
                for(unsigned k=0;k<n;k++)if(keys[k].button==KEY_RSTICK){float cx=keys[k].x+keys[k].w/2,cy=keys[k].y+keys[k].h/2,r=keys[k].w/2*1.5f;
                    if((x-cx)*(x-cx)+(y-cy)*(y-cy)<=r*r)fingers[slot].action=FINGER_RSTICK;}
            if(!fingers[slot].action&&touch_visible&&touch_current()->stick){
                if(in_rect(stick_switch(px,py,pr),x,y,0.3f))fingers[slot].action=FINGER_SWITCH;
                else if(!on_key&&touch_stick_on()&&(x-px)*(x-px)+(y-py)*(y-py)<=(pr*1.7f)*(pr*1.7f))fingers[slot].action=FINGER_STICK;
            }
            if(fingers[slot].action)touch_tap();
        }
    }
}
/* The person's button transparency ("set opacity"), applied to everything drawn while fade is set: the touch
   buttons, not the cards over the game. */
static float touch_opacity=1.0f,fade=1.0f;
void eh_desktop_touch_opacity(int percent){touch_opacity=percent<10?0.1f:percent>100?1.0f:percent/100.0f;}
static SDL_FColor rgb(uint32_t c,float alpha){return (SDL_FColor){((c>>16)&255)/255.0f,((c>>8)&255)/255.0f,(c&255)/255.0f,alpha*fade};}
/* A shape drawn as a fan from a centre it can see all of its edge from (circles, capsules, the d-pad's cross): each
   pixel is covered once, so a translucent fill stays even. */
static void fill_fan(const SDL_FPoint *ring,int count,SDL_FPoint centre,SDL_FColor c){
    enum{MOST=72};SDL_Vertex v[MOST+1];int index[MOST*3];if(count>MOST||count<3)return;
    v[0].position=centre;for(int i=0;i<count;i++)v[i+1].position=ring[i];
    for(int i=0;i<=count;i++){v[i].color=c;v[i].tex_coord=(SDL_FPoint){0,0};}
    for(int i=0;i<count;i++){index[i*3]=0;index[i*3+1]=i+1;index[i*3+2]=i+1<count?i+2:1;}
    p_SDL_RenderGeometry(renderer,NULL,v,count+1,index,count*3);
}
static void fill_circle(float cx,float cy,float r,SDL_FColor c){
    SDL_FPoint ring[48];for(int i=0;i<48;i++){float t=(float)i/48*6.2831853f;ring[i]=(SDL_FPoint){cx+cosf(t)*r,cy+sinf(t)*r};}
    fill_fan(ring,48,(SDL_FPoint){cx,cy},c);
}
/* A capsule: half circles at both ends of a rectangle. */
static void fill_capsule(SDL_FRect r,SDL_FColor c){
    float radius=fminf(r.w,r.h)/2,cy=r.y+r.h/2;SDL_FPoint ring[50];int n=0;
    for(int i=0;i<=24;i++){float t=-1.5707963f+(float)i/24*3.1415927f;ring[n++]=(SDL_FPoint){r.x+r.w-radius+cosf(t)*radius,cy+sinf(t)*radius};}
    for(int i=0;i<=24;i++){float t=1.5707963f+(float)i/24*3.1415927f;ring[n++]=(SDL_FPoint){r.x+radius+cosf(t)*radius,cy+sinf(t)*radius};}
    fill_fan(ring,n,(SDL_FPoint){r.x+r.w/2,cy},c);
}
static void fill_triangle(SDL_FPoint a,SDL_FPoint b,SDL_FPoint c,SDL_FColor color){
    SDL_Vertex v[3]={{a,color,{0,0}},{b,color,{0,0}},{c,color,{0,0}}};p_SDL_RenderGeometry(renderer,NULL,v,3,NULL,0);
}
/* PlayStation shapes, drawn as thick outlines in the shape's colour. */
static void stroke(const SDL_FPoint *points,int count,float width){
    SDL_FPoint shifted[40];if(count>40)return;
    for(float d=-width/2;d<=width/2;d+=1.0f){
        for(int i=0;i<count;i++)shifted[i]=(SDL_FPoint){points[i].x+d,points[i].y};p_SDL_RenderLines(renderer,shifted,count);
        for(int i=0;i<count;i++)shifted[i]=(SDL_FPoint){points[i].x,points[i].y+d};p_SDL_RenderLines(renderer,shifted,count);
    }
}
static void draw_glyph(int glyph,float cx,float cy,float size,uint32_t ink){
    float r=size*0.22f,width=fmaxf(2.0f,size*0.055f);SDL_FPoint p[40];
    p_SDL_SetRenderDrawColor(renderer,(Uint8)(ink>>16),(Uint8)(ink>>8),(Uint8)ink,(Uint8)(235*fade));
    switch(glyph){
    case GLYPH_CROSS:p[0]=(SDL_FPoint){cx-r,cy-r};p[1]=(SDL_FPoint){cx+r,cy+r};stroke(p,2,width);p[0]=(SDL_FPoint){cx+r,cy-r};p[1]=(SDL_FPoint){cx-r,cy+r};stroke(p,2,width);break;
    case GLYPH_CIRCLE:for(int i=0;i<=32;i++){float t=(float)i/32*6.2831853f;p[i]=(SDL_FPoint){cx+cosf(t)*r,cy+sinf(t)*r};}stroke(p,33,width);break;
    case GLYPH_SQUARE:p[0]=(SDL_FPoint){cx-r,cy-r};p[1]=(SDL_FPoint){cx+r,cy-r};p[2]=(SDL_FPoint){cx+r,cy+r};p[3]=(SDL_FPoint){cx-r,cy+r};p[4]=p[0];stroke(p,5,width);break;
    case GLYPH_TRIANGLE:p[0]=(SDL_FPoint){cx,cy-r*1.1f};p[1]=(SDL_FPoint){cx+r*1.1f,cy+r*0.8f};p[2]=(SDL_FPoint){cx-r*1.1f,cy+r*0.8f};p[3]=p[0];stroke(p,4,width);break;
    }
}
/* A label centred on (cx, cy): capitals `size` px tall, never wider than max_w. */
static void draw_label(const char *label,float cx,float cy,float size,float max_w,uint32_t ink,float alpha){
    if(!label||!*label)return;
    float w=text_width(label,size);if(w>max_w&&w>0){size*=max_w/w;w=max_w;}
    draw_text(label,cx-w/2,cy-size/2,size,(Uint8)(ink>>16),(Uint8)(ink>>8),(Uint8)ink,alpha*fade);
}
#define KEY_EDGE 0x111B29
#define KEY_DARK 0x1B2330
#define KEY_LIGHT 0xDCE3EC
/* The console's own controls (d-pad, sticks, shoulders, Select/Start): a neutral slate, translucent over the game. */
#define PAD_FILL 0x4A515E
#define PAD_LIT 0x6A7384
static void stroke_circle(float cx,float cy,float r,float alpha){
    SDL_FPoint ring[49];for(int i=0;i<=48;i++){float t=(float)i/48*6.2831853f;ring[i]=(SDL_FPoint){cx+cosf(t)*r,cy+sinf(t)*r};}
    p_SDL_SetRenderDrawColorFloat(renderer,1,1,1,alpha*fade);p_SDL_RenderLines(renderer,ring,49);
}
/* A rounded rectangle with a radius per corner (top-left, top-right, bottom-right, bottom-left), as one fan. */
static void fill_round_rect4(SDL_FRect r,const float radius[4],SDL_FColor c){
    SDL_FPoint ring[56];int n=0;float most=fminf(r.w,r.h)/2,rad[4];for(int k=0;k<4;k++)rad[k]=fminf(radius[k],most);
    const float cx[4]={r.x+rad[0],r.x+r.w-rad[1],r.x+r.w-rad[2],r.x+rad[3]},cy[4]={r.y+rad[0],r.y+rad[1],r.y+r.h-rad[2],r.y+r.h-rad[3]};
    for(int k=0;k<4;k++){float start=3.14159265f+k*1.5707963f;for(int i=0;i<=12;i++){float t=start+(float)i/12*1.5707963f;ring[n++]=(SDL_FPoint){cx[k]+cosf(t)*rad[k],cy[k]+sinf(t)*rad[k]};}}
    fill_fan(ring,n,(SDL_FPoint){r.x+r.w/2,r.y+r.h/2},c);
}
/* A round console button, raised: a soft shadow below, the console's colour, a sheen on its upper part and a fine
   light rim. Held, it sinks (no shadow) and lights. */
static void draw_round_key(const touch_key *k,int on){
    float cx=k->x+k->w/2,cy=k->y+k->h/2,r=k->w/2;
    uint32_t fill=k->fill?k->fill:PAD_FILL,ink=k->ink?k->ink:0xF3F5FB;
    if(!on)fill_circle(cx,cy+r*0.08f,r,(SDL_FColor){0,0,0,0.30f*fade});
    fill_circle(cx,cy,r,rgb(fill,on?0.95f:0.74f));
    fill_circle(cx,cy-r*0.12f,r*0.78f,(SDL_FColor){1,1,1,(on?0.04f:0.09f)*fade});
    if(on)fill_circle(cx,cy,r,(SDL_FColor){1,1,1,0.16f*fade});
    stroke_circle(cx,cy,r,0.22f);
    if(k->glyph)draw_glyph(k->glyph,cx,cy,k->w,ink);
    else draw_label(k->label,cx,cy,fminf(k->h*0.38f,fminf((float)output_w,(float)output_h)/8.4f*0.42f),k->w*0.72f,ink,0.95f);
}
/* A shoulder button: a tab whose outer top corner is round, like the shoulder of a handheld. */
static void draw_shoulder_key(const touch_key *k,int on,int right){
    SDL_FRect r={k->x,k->y,k->w,k->h};float big=r.h*0.62f,small=r.h*0.2f;
    const float radius[4]={right?small:big,right?big:small,small,small};
    if(!on)fill_round_rect4((SDL_FRect){r.x,r.y+r.h*0.08f,r.w,r.h},radius,(SDL_FColor){0,0,0,0.30f*fade});
    fill_round_rect4(r,radius,rgb(on?PAD_LIT:PAD_FILL,on?0.92f:0.70f));
    fill_round_rect4((SDL_FRect){r.x+r.h*0.08f,r.y+r.h*0.06f,r.w-r.h*0.16f,r.h*0.42f},radius,(SDL_FColor){1,1,1,(on?0.04f:0.08f)*fade});
    draw_label(k->label,r.x+r.w/2,r.y+r.h/2,r.h*0.4f,r.w*0.78f,0xF3F5FB,0.95f);
}
/* A stick: a round well and a knob that follows the thumb, both centred where the thumb landed while it is held. */
static void draw_stick(float cx,float cy,float r,int16_t sx,int16_t sy,int held){
    float kx=cx+sx/32767.0f*r*0.62f,ky=cy+sy/32767.0f*r*0.62f,kr=r*0.48f;
    fill_circle(cx,cy,r,rgb(0x141820,held?0.42f:0.26f));
    stroke_circle(cx,cy,r,held?0.30f:0.20f);
    fill_circle(kx,ky+kr*0.10f,kr,(SDL_FColor){0,0,0,0.30f*fade});
    fill_circle(kx,ky,kr,rgb(held?PAD_LIT:PAD_FILL,0.92f));
    fill_circle(kx,ky-kr*0.12f,kr*0.74f,(SDL_FColor){1,1,1,0.10f*fade});
    stroke_circle(kx,ky,kr,0.25f);
}
/* A capsule button (Select, Start, shoulders, save/load). */
static void draw_capsule_key(const touch_key *k,int on,float strength){
    SDL_FRect r={k->x,k->y,k->w,k->h};float rim=fmaxf(1.5f,k->h*0.05f);
    fill_capsule((SDL_FRect){r.x-rim,r.y-rim,r.w+2*rim,r.h+2*rim},(SDL_FColor){1,1,1,0.10f*strength*fade});
    fill_capsule(r,rgb(on?0x3A4659:KEY_DARK,(on?0.85f:0.62f)*strength));
    draw_label(k->label,r.x+r.w/2,r.y+r.h/2,r.h*0.36f,r.w*0.78f,KEY_LIGHT,0.92f);
}
/* Fast forward (two arrowheads, lit while on) and the pause menu (three bars). */
static void draw_shortcuts(const touch_key *actions){
    extern int eh_fast_forward_on(void);
    for(int a=4;a<TOUCH_ACTIONS;a++){
        const touch_key *k=&actions[a];float cx=k->x+k->w/2,cy=k->y+k->h/2,r=k->w/2;int pressed=0;
        for(unsigned f=0;f<10;f++)if(fingers[f].down&&fingers[f].action==a+1)pressed=1;
        int on=a+1==ACTION_FAST&&eh_fast_forward_on();
        fill_circle(cx,cy,r,on?(SDL_FColor){.25f,.72f,.91f,.75f*fade}:rgb(pressed?0x3A4659:KEY_DARK,pressed?0.85f:0.62f));
        SDL_FColor ink=rgb(0xF3F5FB,.92f);float s=r*0.42f;
        if(a+1==ACTION_FAST){
            fill_triangle((SDL_FPoint){cx-s,cy-s*.8f},(SDL_FPoint){cx,cy},(SDL_FPoint){cx-s,cy+s*.8f},ink);
            fill_triangle((SDL_FPoint){cx,cy-s*.8f},(SDL_FPoint){cx+s,cy},(SDL_FPoint){cx,cy+s*.8f},ink);
        }else{
            p_SDL_SetRenderDrawColor(renderer,243,245,251,(Uint8)(235*fade));
            for(int i=-1;i<=1;i++){SDL_FRect bar={cx-s,cy+i*s*0.6f-s*0.11f,2*s,s*0.22f};p_SDL_RenderFillRect(renderer,&bar);}
        }
    }
}
static void draw_touch_controls(void){
    if(!renderer||(!touch_visible&&!touch_shortcuts))return;
    touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;unsigned n=touch_layout(keys,actions,&px,&py,&pr);
    p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND);fade=touch_opacity;
    if(touch_shortcuts)draw_shortcuts(actions);
    if(!touch_visible){fade=1.0f;p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_NONE);return;}
    uint32_t held=eh_desktop_touch_buttons();
    int stick=touch_stick_on();
    if(touch_current()->stick){
        /* The switch names what it switches to. */
        SDL_FRect s=stick_switch(px,py,pr);int pressed=0;for(unsigned f=0;f<10;f++)if(fingers[f].down&&fingers[f].action==FINGER_SWITCH)pressed=1;
        touch_key k={s.x,s.y,s.w,s.h,-1,stick?"D-PAD":"STICK",SHAPE_ROUND,0,0,KEY_DARK,KEY_LIGHT};draw_round_key(&k,pressed);
    }
    if(stick){
        /* The stick floats: drawn where the thumb landed while held, at its place otherwise. */
        int16_t sx,sy;eh_desktop_touch_stick(&sx,&sy);float cx=px,cy=py;int touching=0;
        for(unsigned f=0;f<10;f++)if(fingers[f].down&&fingers[f].action==FINGER_STICK){cx=fingers[f].ox*output_w;cy=fingers[f].oy*output_h;touching=1;}
        draw_stick(cx,cy,pr*0.95f,sx,sy,touching);
    }else{
    /* D-pad: a raised cross (a soft shadow below, a sheen along its upper arms), a dimple in the middle and an arrow on
       each arm; a held arm lights. */
    float t=pr*0.34f,e=pr;
    const SDL_FPoint cross[12]={{px-t,py-e},{px+t,py-e},{px+t,py-t},{px+e,py-t},{px+e,py+t},{px+t,py+t},{px+t,py+e},{px-t,py+e},{px-t,py+t},{px-e,py+t},{px-e,py-t},{px-t,py-t}};
    SDL_FPoint shadow[12];for(int i=0;i<12;i++)shadow[i]=(SDL_FPoint){cross[i].x,cross[i].y+pr*0.07f};
    fill_fan(shadow,12,(SDL_FPoint){px,py+pr*0.07f},(SDL_FColor){0,0,0,0.30f*fade});
    fill_fan(cross,12,(SDL_FPoint){px,py},rgb(PAD_FILL,0.74f));
    p_SDL_SetRenderDrawColorFloat(renderer,1,1,1,0.22f*fade);{SDL_FPoint edge[13];for(int i=0;i<12;i++)edge[i]=cross[i];edge[12]=cross[0];p_SDL_RenderLines(renderer,edge,13);}
    fill_circle(px,py,t*0.62f,(SDL_FColor){0,0,0,0.16f*fade});
    const int dirs[4]={EH_UP,EH_RIGHT,EH_DOWN,EH_LEFT};
    for(int i=0;i<4;i++){
        float ax=i==1?1.0f:i==3?-1.0f:0,ay=i==0?-1.0f:i==2?1.0f:0,bx=-ay,by=ax; /* along the arm, across it */
        if((held>>dirs[i])&1){SDL_FRect arm=ax?(SDL_FRect){ax>0?px+t:px-e,py-t,e-t,2*t}:(SDL_FRect){px-t,ay>0?py+t:py-e,2*t,e-t};
            p_SDL_SetRenderDrawColorFloat(renderer,1,1,1,0.20f*fade);p_SDL_RenderFillRect(renderer,&arm);}
        float tip=e*0.84f,back=e*0.6f,half=t*0.48f;
        fill_triangle((SDL_FPoint){px+ax*tip,py+ay*tip},(SDL_FPoint){px+ax*back+bx*half,py+ay*back+by*half},(SDL_FPoint){px+ax*back-bx*half,py+ay*back-by*half},rgb(0xE6EAF0,0.85f));
    }
    }
    for(unsigned k=0;k<n;k++){
        if(keys[k].button==KEY_RSTICK){
            /* The right stick: a smaller well and knob, like the left one. */
            int16_t sx,sy;eh_desktop_touch_rstick(&sx,&sy);float r=keys[k].w/2,cx=keys[k].x+r,cy=keys[k].y+r;int touching=0;
            for(unsigned f=0;f<10;f++)if(fingers[f].down&&fingers[f].action==FINGER_RSTICK){cx=fingers[f].ox*output_w;cy=fingers[f].oy*output_h;touching=1;}
            draw_stick(cx,cy,r,sx,sy,touching);
            continue;
        }
        int on=(held>>keys[k].button)&1,b=keys[k].button;
        if(keys[k].shape==SHAPE_ROUND)draw_round_key(&keys[k],on);
        else if(b==EH_L||b==EH_L2||b==EH_R||b==EH_R2)draw_shoulder_key(&keys[k],on,b==EH_R||b==EH_R2);
        else draw_capsule_key(&keys[k],on,1.0f);
    }
    /* Save/load: a little fainter than the console's own buttons. */
    for(int a=0;a<4;a++){
        int pressed=0;for(unsigned f=0;f<10;f++)if(fingers[f].down&&fingers[f].action==a+1)pressed=1;
        draw_capsule_key(&actions[a],pressed,0.8f);
    }
    fade=1.0f;p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_NONE);
}
/* ---- Cards over the game (pause hint, RetroAchievements): rounded, centred at the top, sized to the screen's
   density so they read the same on a phone as on a monitor, and they slide in and fade out. ---- */
/* One interface unit: 1 px on a 360 px-high (or wide) screen, 3 px on a 1080p phone. */
static float card_unit(void){return fmaxf(1.0f,fminf((float)output_w,(float)output_h)/360.0f);}
/* Where a card spanning x0..x1 starts: below the on-screen buttons above it at the top of the screen (shortcuts,
   upright saves), else near the top. */
static float cards_top(float u,float x0,float x1){
    float top=14*u;if(output_w<=0||output_h<=0||(!touch_visible&&!touch_shortcuts))return top;
    touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;touch_layout(keys,actions,&px,&py,&pr);
    for(int a=touch_visible?0:4;a<(touch_shortcuts?TOUCH_ACTIONS:4);a++)if(actions[a].y+actions[a].h<output_h*0.3f&&actions[a].x<x1&&actions[a].x+actions[a].w>x0)top=fmaxf(top,actions[a].y+actions[a].h+8*u);
    return top;
}
/* A rounded rectangle in one colour (corners are quarter circles; the straight parts are rectangles). */
static void fill_rounded(SDL_FRect r,float radius,SDL_FColor c){
    radius=fminf(radius,fminf(r.w,r.h)/2);
    p_SDL_SetRenderDrawColorFloat(renderer,c.r,c.g,c.b,c.a);
    SDL_FRect middle={r.x+radius,r.y,r.w-2*radius,r.h},left={r.x,r.y+radius,radius,r.h-2*radius},right={r.x+r.w-radius,r.y+radius,radius,r.h-2*radius};
    p_SDL_RenderFillRect(renderer,&middle);p_SDL_RenderFillRect(renderer,&left);p_SDL_RenderFillRect(renderer,&right);
    /* Each corner is a quarter fan, so no pixel is covered twice and a translucent card stays even. */
    const float cx[4]={r.x+radius,r.x+r.w-radius,r.x+r.w-radius,r.x+radius},cy[4]={r.y+radius,r.y+radius,r.y+r.h-radius,r.y+r.h-radius};
    for(int k=0;k<4;k++){
        enum{STEPS=8};SDL_Vertex v[STEPS+2];int index[STEPS*3];float start=3.14159265f+k*1.5707963f;
        v[0].position=(SDL_FPoint){cx[k],cy[k]};
        for(int i=0;i<=STEPS;i++){float t=start+(float)i/STEPS*1.5707963f;v[i+1].position=(SDL_FPoint){cx[k]+cosf(t)*radius,cy[k]+sinf(t)*radius};}
        for(int i=0;i<STEPS+2;i++){v[i].color=c;v[i].tex_coord=(SDL_FPoint){0,0};}
        for(int i=0;i<STEPS;i++){index[i*3]=0;index[i*3+1]=i+1;index[i*3+2]=i+2;}
        p_SDL_RenderGeometry(renderer,NULL,v,STEPS+2,index,STEPS*3);
    }
}
/* Slide down over 220 ms after `shown`, fade over the last 400 ms of `left_ms`. Returns the opacity; *offset is the
   slide's remaining distance (as a fraction of the card's height). */
static float card_motion(Uint64 shown,long left_ms,float *offset){
    float in=fminf(1.0f,(float)(p_SDL_GetTicksNS()-shown)/220e6f),ease=1-(1-in)*(1-in)*(1-in);*offset=1-ease;
    float out=left_ms>=0?fminf(1.0f,(float)left_ms/400.0f):1.0f;return fminf(ease,out);
}
#if defined(__GNUC__)&&!defined(__ANDROID__)
#define PHONE_ONLY __attribute__((unused)) /* computers draw the Windows player's cards instead (draw_pc_overlay) */
#else
#define PHONE_ONLY
#endif
/* `extra`: one more line under the card's text (the pause-menu hint, so the start of a game shows one card, not two).
   Returns whether a card was drawn. */
PHONE_ONLY static int draw_achievement_notice(const char *extra){
    static eh_ra_notification_t notice;static char shown_heading[sizeof(notice.heading)];static int shown_kind;static Uint64 shown_at;
    if(!eh_ra_notification(&notice)){shown_heading[0]=0;return 0;}
    if(notice.kind!=shown_kind||strcmp(notice.heading,shown_heading)){shown_kind=notice.kind;snprintf(shown_heading,sizeof(shown_heading),"%s",notice.heading);shown_at=p_SDL_GetTicksNS();}
    float u=card_unit(),pad=12*u,badge_size=44*u,small=7*u,big=10.5f*u,gap=6*u;
    float width=fminf((float)output_w-24*u,400*u),height=pad*2+small+big+small+2*gap+(extra?small+gap:0);
    if(width<160)return 0;
    float offset;float alpha=card_motion(shown_at,-1,&offset);
    float x=((float)output_w-width)/2,base=cards_top(u,x,x+width),y=base-offset*(height+base);
    int hard=notice.hardcore;SDL_FColor accent=hard?(SDL_FColor){.91f,.72f,.36f,alpha}:(SDL_FColor){.25f,.72f,.91f,alpha};
    p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND);
    fill_rounded((SDL_FRect){x,y+2*u,width,height},14*u,(SDL_FColor){0,0,0,.35f*alpha});         /* shadow */
    fill_rounded((SDL_FRect){x,y,width,height},14*u,(SDL_FColor){.04f,.09f,.15f,.96f*alpha});
    fill_rounded((SDL_FRect){x+6*u,y+pad,3*u,height-2*pad},1.5f*u,accent);                         /* accent bar */
    float text_x=x+18*u;
    if(notice.badge_ready){
        if(!badge_texture)badge_texture=p_SDL_CreateTexture(renderer,SDL_PIXELFORMAT_XRGB8888,SDL_TEXTUREACCESS_STREAMING,EH_RA_BADGE_SIZE,EH_RA_BADGE_SIZE);
        if(badge_texture&&p_SDL_UpdateTexture(badge_texture,NULL,notice.badge_pixels,EH_RA_BADGE_SIZE*4)){
            p_SDL_SetTextureScaleMode(badge_texture,SDL_SCALEMODE_LINEAR);p_SDL_SetTextureAlphaModFloat(badge_texture,alpha);
            SDL_FRect badge={text_x,y+(height-badge_size)/2,badge_size,badge_size};p_SDL_RenderTexture(renderer,badge_texture,NULL,&badge);text_x+=badge_size+12*u;
        }
    }
    float room=x+width-pad-text_x;char line[128];
    const char *label=notice.kind==2?"ACHIEVEMENT UNLOCKED":notice.kind==3?"GAME MASTERED":hard?"RETROACHIEVEMENTS  HARDCORE":"RETROACHIEVEMENTS";
    float ty=y+pad;
    fit_text(line,sizeof(line),label,room,small);draw_text(line,text_x,ty,small,hard?232:110,hard?184:200,hard?92:240,alpha);ty+=small+gap;
    fit_text(line,sizeof(line),notice.heading,room,big);draw_text(line,text_x,ty,big,240,246,252,alpha);ty+=big+gap;
    fit_text(line,sizeof(line),notice.detail,room,small);draw_text(line,text_x,ty,small,165,182,204,alpha);
    if(extra){ty+=small+gap;fit_text(line,sizeof(line),extra,room,small);draw_text(line,text_x,ty,small,110,200,240,alpha);}
    return 1;
}
/* ---- The RetroAchievements indicators at the picture's bottom right, as on Windows (host.c overlay_achievements): a
   badge for each challenge under way, and above them the progress of a measured achievement. The achievements client
   decides when each appears and goes. ---- */
/* How far right something between y0 and y1 may reach, and how far left (*left), clear of the touch buttons there. */
static float indicators_clear(float y0,float y1,float right,float gap,float *left){
    if(!touch_visible)return right;
    touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;unsigned n=touch_layout(keys,actions,&px,&py,&pr);float middle=output_w*0.5f;
    for(unsigned k=0;k<=n+4;k++){
        SDL_FRect b;if(k==n+4)b=(SDL_FRect){px-pr*1.16f,py-pr*1.16f,pr*2.32f,pr*2.32f};
        else{const touch_key *key=k<n?&keys[k]:&actions[k-n];if(key->group==TG_MENU)continue;b=(SDL_FRect){key->x,key->y,key->w,key->h};}
        if(b.y>=y1||b.y+b.h<=y0)continue;
        if(b.x+b.w/2>middle)right=fminf(right,b.x-gap);else *left=fmaxf(*left,b.x+b.w+gap);
    }
    return right;
}
static void draw_badge(SDL_Texture **slot,const uint32_t *pixels,SDL_FRect at){
    if(!*slot)*slot=p_SDL_CreateTexture(renderer,SDL_PIXELFORMAT_XRGB8888,SDL_TEXTUREACCESS_STREAMING,EH_RA_BADGE_SIZE,EH_RA_BADGE_SIZE);
    if(!*slot||!p_SDL_UpdateTexture(*slot,NULL,pixels,EH_RA_BADGE_SIZE*4))return;
    p_SDL_SetTextureScaleMode(*slot,SDL_SCALEMODE_LINEAR);p_SDL_RenderTexture(renderer,*slot,NULL,&at);
}
PHONE_ONLY static void draw_indicators(void){
    static eh_ra_challenge_t challenges[EH_RA_MAX_CHALLENGES];static eh_ra_progress_t progress;
    size_t count=eh_ra_challenges(challenges,EH_RA_MAX_CHALLENGES);int measured=eh_ra_progress(&progress);
    if(!count&&!measured)return;
    float u=card_unit(),margin=8*u,gap=4*u,frame=1.5f*u,size=26*u,outer=size+2*frame;
    float bottom=fminf(picture.y+picture.h,(float)output_h)-margin,edge=fminf(picture.x+picture.w,(float)output_w)-margin,start=fmaxf(picture.x,0)+margin;
    if(touch_visible){
        /* Above Select and Start, which sit at the bottom of the picture when the phone is sideways. */
        touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;unsigned n=touch_layout(keys,actions,&px,&py,&pr);
        for(unsigned k=0;k<n;k++)if(keys[k].group==TG_MENU&&keys[k].y>output_h*0.5f&&keys[k].y<bottom&&keys[k].y+keys[k].h>bottom-outer)bottom=keys[k].y-gap;
    }
    p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND);
    float left=start,right=indicators_clear(bottom-outer,bottom,edge,gap,&left);int drawn=0;
    for(size_t i=0;i<count;i++){
        if(!challenges[i].badge_ready)continue;
        float x=right-outer;if(x<left)break;
        fill_rounded((SDL_FRect){x,bottom-outer,outer,outer},3*u,(SDL_FColor){0,.68f,1,1});
        draw_badge(&challenge_textures[i],challenges[i].badge_pixels,(SDL_FRect){x+frame,bottom-outer+frame,size,size});
        right=x-gap;drawn=1;
    }
    if(!measured)return;
    float pad=8*u,small=7*u,big=9*u,line_gap=4*u,height=2*pad+2*small+big+2*line_gap+5*u;
    float y1=bottom-(drawn?outer+gap:0),y0=y1-height;left=start;right=indicators_clear(y0,y1,edge,gap,&left);
    float width=fminf(right-left,190*u);if(width<90*u||y0<0)return;
    float x=right-width,text_x=x+pad;char line[128];
    fill_rounded((SDL_FRect){x,y0,width,height},10*u,(SDL_FColor){.04f,.09f,.15f,.94f});
    if(progress.badge_ready&&width>=130*u){
        float badge=2*big+small;draw_badge(&progress_texture,progress.badge_pixels,(SDL_FRect){text_x,y0+pad,badge,badge});text_x+=badge+8*u;
    }
    float room=x+width-pad-text_x,ty=y0+pad;
    fit_text(line,sizeof(line),progress.pinned?"TRACKING":"ACHIEVEMENT PROGRESS",room,small);draw_text(line,text_x,ty,small,110,200,240,1);ty+=small+line_gap;
    fit_text(line,sizeof(line),progress.title,room,big);draw_text(line,text_x,ty,big,240,246,252,1);ty+=big+line_gap;
    char value[96];if(progress.has_counts)snprintf(value,sizeof(value),"%u / %u",progress.current,progress.target);else snprintf(value,sizeof(value),"%s",progress.progress);
    fit_text(line,sizeof(line),value,room,small);draw_text(line,text_x,ty,small,165,182,204,1);
    if(progress.progress[0]&&isfinite(progress.percent)){
        SDL_FRect track={x+pad,y0+height-pad+1*u,width-2*pad,2*u};p_SDL_SetRenderDrawColor(renderer,30,48,70,255);p_SDL_RenderFillRect(renderer,&track);
        track.w*=fminf(100,fmaxf(0,progress.percent))/100;p_SDL_SetRenderDrawColor(renderer,0,174,255,255);p_SDL_RenderFillRect(renderer,&track);
    }
}
/* The first-game hint: how to reach the pause menu. On a phone showing its touch buttons the menu button is on
   screen, so the hint is only for a controller (the touch buttons hide when one is connected). */
static int pause_hint_wanted(void){
#ifdef __ANDROID__
    return !touch_visible;
#else
    return 1;
#endif
}
PHONE_ONLY static const char *pause_hint_line(void){
#ifdef __ANDROID__
    return "Hold SELECT for the pause menu";
#else
    return "Hold SELECT or press Esc for the pause menu";
#endif
}
PHONE_ONLY static void draw_pause_hint(long left_ms){
    static Uint64 shown_at;static long last_left=-1;if(last_left<0||left_ms>last_left)shown_at=p_SDL_GetTicksNS();last_left=left_ms;
    float u=card_unit(),pad=12*u,small=7*u,big=10.5f*u,gap=6*u;
    const char *label="PAUSE MENU",*main_line="Hold SELECT";
#ifdef __ANDROID__
    const char *detail="or press the phone's Back button";
#else
    const char *detail="or press Esc";
#endif
    float content=fmaxf(text_width(main_line,big),fmaxf(text_width(label,small),text_width(detail,small)));
    float width=fminf((float)output_w-24*u,content+2*pad+18*u),height=pad*2+small+big+small+2*gap;
    float offset;float alpha=card_motion(shown_at,left_ms,&offset);
    float x=((float)output_w-width)/2,base=cards_top(u,x,x+width),y=base-offset*(height+base);
    p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND);
    fill_rounded((SDL_FRect){x,y+2*u,width,height},14*u,(SDL_FColor){0,0,0,.35f*alpha});
    fill_rounded((SDL_FRect){x,y,width,height},14*u,(SDL_FColor){.04f,.09f,.15f,.94f*alpha});
    fill_rounded((SDL_FRect){x+6*u,y+pad,3*u,height-2*pad},1.5f*u,(SDL_FColor){.25f,.72f,.91f,alpha});
    float tx=x+18*u,ty=y+pad;
    draw_text(label,tx,ty,small,110,200,240,alpha);ty+=small+gap;
    draw_text(main_line,tx,ty,big,240,246,252,alpha);ty+=big+gap;
    draw_text(detail,tx,ty,small,165,182,204,alpha);
}
#ifndef __ANDROID__
/* ---- Computers: the Windows player's cards (host.c overlay_achievements), ported: the same places over the picture
   and the same pixel sizes, so a game on Linux looks as it does on Windows. Phones keep the density-scaled cards above.
   Windows' fonts are sized by cell height; this font by its capitals, so one Windows text height `h` is a capital
   of 0.6 h (this font is condensed, so a little taller than Segoe UI's) whose top sits 0.27 h into the line. ---- */
static void pc_box(SDL_FRect r,float radius,SDL_FColor border,SDL_FColor fill){
    fill_rounded(r,radius,border);fill_rounded((SDL_FRect){r.x+1,r.y+1,r.w-2,r.h-2},fmaxf(0,radius-1),fill);
}
static void pc_text(const char *text,float left,float top,float right,float h,Uint8 r,Uint8 g,Uint8 b,float alpha){
    char line[160];float cap=h*0.6f;if(right-left<=cap)return;
    fit_text(line,sizeof(line),text,right-left,cap);draw_text(line,left,top+h*0.27f,cap,r,g,b,alpha);
}
static SDL_FColor pc_rgb(int r,int g,int b,float a){return (SDL_FColor){r/255.0f,g/255.0f,b/255.0f,a};}
static char notice_text[128];static Uint64 notice_at;
void eh_desktop_notice(const char *text){if(!renderer||!text)return;snprintf(notice_text,sizeof(notice_text),"%s",text);notice_at=p_SDL_GetTicksNS();}
static void draw_pc_overlay(long hint_left_ms){
    float x=fmaxf(picture.x,0),y=fmaxf(picture.y,0),width=fminf(picture.x+picture.w,(float)output_w)-x,height=fminf(picture.y+picture.h,(float)output_h)-y;
    if(width<160||height<120)return;
    float margin=width<640?12:24,notification_y=y+margin;
    SDL_FColor panel=pc_rgb(8,18,32,1),edge=pc_rgb(42,75,111,1),blue=pc_rgb(0,174,255,1);
    p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND);
    extern int eh_fps_overlay(void);int fps=eh_fps_overlay();
    if(fps>=0){char value[40];snprintf(value,sizeof(value),"%.1f FPS",fps/1000.0);SDL_FRect box={x+width-margin-100,y+margin,100,30};
        pc_box(box,3.5f,pc_rgb(45,140,205,1),panel);pc_text(value,box.x+10,box.y+5,box.x+box.w,17,225,241,255,1);}
    if(hint_left_ms>0){
        /* Fades over its last 400 ms, as the other cards leave. */
        float alpha=fminf(1.0f,hint_left_ms/400.0f),card_width=fminf(width-2*margin-(fps>=0?110:0),600),font=width<640?15:18;
        SDL_FRect hint={x+margin,y+margin,card_width,62};
        pc_box(hint,5,pc_rgb(45,140,205,alpha),pc_rgb(8,18,32,alpha));
        pc_text("Hold SELECT or press Esc",hint.x+14,hint.y+10,hint.x+hint.w-12,font,225,241,255,alpha);
        pc_text("to open the pause menu.",hint.x+14,hint.y+33,hint.x+hint.w-12,font,225,241,255,alpha);
        notification_y=hint.y+hint.h+10;
    }
    static eh_ra_notification_t notification;
    if(eh_ra_notification(&notification)){
        float th=fminf(24,fmaxf(16,floorf(height/36))),card_width=fminf(width-2*margin,540),card_height=th*4+24;
        SDL_FRect card={x+margin,notification_y,card_width,card_height};
        pc_box(card,6,edge,panel);
        fill_rounded((SDL_FRect){card.x+1,card.y+14,3,card.h-28},0,blue);
        float icon=th*2,left=card.x+18,right=card.x+card.w-18;
        if(notification.badge_ready&&card_width>300){draw_badge(&badge_texture,notification.badge_pixels,(SDL_FRect){left,card.y+18,icon,icon});left+=icon+14;}
        float line=card.y+16;
        pc_text(notification.heading,left,line,right,th,238,246,255,1);line+=th+7;
        pc_text(notification.detail,left,line,right,th-2,168,190,215,1);
        if(notification.kind==1&&notification.total){
            char progress[160];snprintf(progress,sizeof(progress),"%u / %u achievements  ·  %u / %u points%s",notification.unlocked,notification.total,notification.points,notification.points_total,notification.hardcore?"  ·  Hardcore":"");
            pc_text(progress,left,card.y+card.h-th-19,right,th-2,136,166,198,1);
            SDL_FRect track={left,card.y+card.h-11,right-left,3};fill_rounded(track,0,pc_rgb(30,48,70,1));
            if(notification.unlocked){track.w=track.w*notification.unlocked/notification.total;fill_rounded(track,0,blue);}
        }
    }
    static eh_ra_challenge_t challenges[EH_RA_MAX_CHALLENGES];size_t count=eh_ra_challenges(challenges,EH_RA_MAX_CHALLENGES);
    float size=fminf(64,fmaxf(32,floorf(height/14))),gap=8,right=x+width-margin,bottom=y+height-margin;
    static eh_ra_progress_t progress;
    if(eh_ra_progress(&progress)){
        float card_width=fminf(width-2*margin,380),th=fminf(20,fmaxf(14,floorf(height/42)));
        float card_bottom=bottom-(count?size+20:0),card_height=th*3+34;
        SDL_FRect card={right-card_width,card_bottom-card_height,card_width,card_height};
        pc_box(card,5,edge,panel);
        float badge=th*2,left=card.x+14,end=card.x+card.w-14;
        if(progress.badge_ready&&card_width>=270){draw_badge(&progress_texture,progress.badge_pixels,(SDL_FRect){left,card.y+15,badge,badge});left+=badge+12;}
        float line=card.y+12;
        pc_text(progress.pinned?"Tracking":"Achievement progress",left,line,end,th-2,136,176,212,1);line+=th+3;
        pc_text(progress.title,left,line,end,th,238,246,255,1);line+=th+5;
        char measured[96];if(progress.has_counts)snprintf(measured,sizeof(measured),"%u / %u",progress.current,progress.target);else snprintf(measured,sizeof(measured),"%s",progress.progress);
        pc_text(measured,left,line,end,th-2,168,190,215,1);
        if(progress.progress[0]&&isfinite(progress.percent)){
            SDL_FRect track={card.x+14,card.y+card.h-10,card.w-28,3};fill_rounded(track,0,pc_rgb(30,48,70,1));
            track.w*=fminf(100,fmaxf(0,progress.percent))/100;fill_rounded(track,0,blue);
        }
    }
    for(size_t i=0;i<count;i++){
        if(!challenges[i].badge_ready)continue;
        float left=right-size-8;if(left<x+margin)break;
        pc_box((SDL_FRect){left,bottom-size-8,size+8,size+8},4,blue,panel);
        draw_badge(&challenge_textures[i],challenges[i].badge_pixels,(SDL_FRect){left+4,bottom-size-4,size,size});
        right=left-gap;
    }
    if(notice_at){
        long left_ms=2500-(long)((p_SDL_GetTicksNS()-notice_at)/1000000);
        if(left_ms<=0)notice_at=0;
        else{
            float alpha=fminf(1.0f,left_ms/400.0f),font=fminf(24,fmaxf(16,floorf(height/40))),card_width=fminf(width-2*margin,340);
            SDL_FRect card={x+margin,y+height-margin-font-28,card_width,font+28};
            pc_box(card,4,pc_rgb(42,75,111,alpha),pc_rgb(8,18,32,alpha));
            pc_text(notice_text,card.x+14,card.y+12,card.x+card.w-12,font,230,242,255,alpha);
        }
    }
}
#else
/* A one-line confirmation (saved, loaded, fast forward) for 1.6 s; where the launcher's own window can't show it. */
static char notice_text[96];static Uint64 notice_at;
void eh_desktop_notice(const char *text){if(!renderer||!text)return;snprintf(notice_text,sizeof(notice_text),"%s",text);notice_at=p_SDL_GetTicksNS();}
static void draw_notice(void){
    if(!notice_at)return;
    long left=1600-(long)((p_SDL_GetTicksNS()-notice_at)/1000000);if(left<=0){notice_at=0;return;}
    /* Room for the whole line plus a margin: a width computed to the exact text width rounded below it and cut the
       message short ("Saved to slot 2" lost its end). */
    float u=card_unit(),pad=12*u,big=9.5f*u,width=fminf((float)output_w-24*u,text_width(notice_text,big)+2*pad+12*u+10*u),height=pad*2+big;
    float offset;float alpha=card_motion(notice_at,left,&offset);
    float x=((float)output_w-width)/2,base=cards_top(u,x,x+width),y=base-offset*(height+base);
    p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND);
    fill_rounded((SDL_FRect){x,y+2*u,width,height},12*u,(SDL_FColor){0,0,0,.35f*alpha});
    fill_rounded((SDL_FRect){x,y,width,height},12*u,(SDL_FColor){.04f,.09f,.15f,.94f*alpha});
    fill_rounded((SDL_FRect){x+6*u,y+pad,3*u,height-2*pad},1.5f*u,(SDL_FColor){.25f,.72f,.91f,alpha});
    char line[96];fit_text(line,sizeof(line),notice_text,width-2*pad-12*u,big);draw_text(line,x+pad+12*u,y+pad,big,240,246,252,alpha);
}
#endif
/* A save state being restored: the engine holds the main thread until it is done, so the player draws this over the
   last picture first (host.c show_held). NULL takes it away with the next frame. */
static char loading_text[64];
void eh_desktop_loading(const char *text){snprintf(loading_text,sizeof(loading_text),"%s",text?text:"");}
static void draw_loading(void){
    if(!loading_text[0])return;
    float u=card_unit(),pad=16*u,big=11*u,ring=9*u,gap=12*u;
    float width=fminf((float)output_w-24*u,2*pad+2*ring+gap+text_width(loading_text,big)+6*u),height=ceilf(2*pad+2*ring),radius=roundf(14*u);
    width=ceilf(width); /* Whole pixels: the card's pieces would show a seam between them. */
    float x=floorf(((float)output_w-width)/2),y=floorf(((float)output_h-height)/2),cx=x+pad+ring,cy=y+height/2;
    p_SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND);
    p_SDL_SetRenderDrawColorFloat(renderer,0,0,0,.55f);SDL_FRect all={0,0,(float)output_w,(float)output_h};p_SDL_RenderFillRect(renderer,&all);
    fill_rounded((SDL_FRect){x,y+roundf(2*u),width,height},radius,(SDL_FColor){0,0,0,.35f});
    fill_rounded((SDL_FRect){x,y,width,height},radius,(SDL_FColor){.04f,.09f,.15f,.97f});
    /* Eight dots in a ring, fading round: the usual sign for "working". It turns whenever the player can draw. */
    int turn=(int)(p_SDL_GetTicksNS()/110000000u%8);
    for(int n=0;n<8;n++){int i=(n+8-turn)%8;float t=n*.7853982f-1.5707963f;fill_circle(cx+cosf(t)*ring*.78f,cy+sinf(t)*ring*.78f,ring*.2f,(SDL_FColor){.25f,.72f,.91f,.25f+.75f*i/7});}
    char line[64];float left=cx+ring+gap;fit_text(line,sizeof(line),loading_text,x+width-pad-left+6*u,big);
    draw_text(line,left,cy-big/2,big,240,246,252,1);
}
int eh_desktop_video(const uint32_t *pixels,unsigned w,unsigned h,int integer,int smooth){
    if(!renderer||!pixels||!w||!h||w>4096||h>4096)return 0;
    if(w!=texture_w||h!=texture_h){if(texture)p_SDL_DestroyTexture(texture);texture=p_SDL_CreateTexture(renderer,SDL_PIXELFORMAT_XRGB8888,SDL_TEXTUREACCESS_STREAMING,(int)w,(int)h);texture_w=w;texture_h=h;}
    if(!texture||!p_SDL_UpdateTexture(texture,NULL,pixels,(int)w*4))return 0;
    p_SDL_SetTextureScaleMode(texture,smooth?SDL_SCALEMODE_LINEAR:SDL_SCALEMODE_NEAREST);
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    /* A launcher that went away is not a fault: the next poll reports it as a close, and the game saves as on any exit. */
    if(wl.active){if(!wl_begin()){core_current();return 1;}}else
#endif
    if(!p_SDL_GetRenderOutputSize(renderer,&output_w,&output_h)||output_w<=0||output_h<=0)return 0;
    /* Upright with the touch buttons on, the picture takes the space between the shortcut buttons and the console's
       buttons (a DS or 3DS's stacked screens otherwise ran under them), if that space is a fair share of the screen. */
    float area_y=0,area_h=(float)output_h;
    if(touch_visible&&output_h>output_w*1.15f){
        touch_key keys[16],actions[TOUCH_ACTIONS];float px,py,pr;unsigned n=touch_layout(keys,actions,&px,&py,&pr);
        /* Buttons in the top half bound the picture from above, the rest from below. */
        float gap=fminf((float)output_w,(float)output_h)/60.0f,top=0,bottom=py-pr*1.16f,half=output_h*0.5f;
        for(unsigned k=0;k<n+TOUCH_ACTIONS;k++){const touch_key *key=k<n?&keys[k]:&actions[k-n];
            if(k>=n+4&&!touch_shortcuts)continue;
            if(key->y+key->h/2<half)top=fmaxf(top,key->y+key->h+gap);else bottom=fminf(bottom,key->y);}
        bottom-=gap;if(bottom-top>=output_h*0.4f){area_y=top;area_h=bottom-top;}
    }
    float scale=fminf((float)output_w/w,area_h/h);if(integer&&scale>=1)scale=floorf(scale);
    picture.w=w*scale;picture.h=h*scale;picture.x=(output_w-picture.w)/2;picture.y=area_y+(area_h-picture.h)/2;
    extern int eh_bezel_style(void);int bezel=eh_bezel_style();
    int ok=p_SDL_SetRenderDrawColor(renderer,bezel==2?22:0,bezel==1?17:0,bezel?30:0,255)&&p_SDL_RenderClear(renderer)&&p_SDL_RenderTexture(renderer,texture,NULL,&picture);
    if(bezel){SDL_FRect left={picture.x-4,picture.y,2,picture.h},right={picture.x+picture.w+2,picture.y,2,picture.h};p_SDL_SetRenderDrawColor(renderer,bezel==2?135:30,bezel==2?50:100,190,255);if(picture.x>=6){p_SDL_RenderFillRect(renderer,&left);p_SDL_RenderFillRect(renderer,&right);}}
    extern long eh_pause_hint_left_ms(void);
    /* While a RetroAchievements card is up, the hint is a line on it; once it has been, it does not come back as a
       card of its own when the achievements card leaves (a new hint period starts over). */
    long hint_left=pause_hint_wanted()?eh_pause_hint_left_ms():0;
    static long hint_last=-1;static int hint_merged;
    if(hint_left>0&&(hint_last<0||hint_left>hint_last))hint_merged=0;
    hint_last=hint_left>0?hint_left:-1;
    draw_touch_controls();
#ifdef __ANDROID__
    extern int eh_fps_overlay(void);int measured=eh_fps_overlay();if(measured>=0){char label[40];snprintf(label,sizeof(label),"%.1f FPS",measured/1000.0);SDL_FRect card={(float)output_w-112,16,96,28};p_SDL_SetRenderDrawColor(renderer,8,18,32,255);p_SDL_RenderFillRect(renderer,&card);p_SDL_SetRenderDrawColor(renderer,225,241,255,255);p_SDL_RenderDebugText(renderer,card.x+8,card.y+9,label);}
    draw_indicators();
    if(draw_achievement_notice(hint_left>0?pause_hint_line():NULL)&&hint_left>0)hint_merged=1;
    else if(hint_left>0&&!hint_merged)draw_pause_hint(hint_left);
    draw_notice();
#else
    (void)hint_merged;draw_pc_overlay(hint_left);
#endif
    draw_loading();
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    if(wl.active)ok=(wl_present()&&ok)||wl.closed;else
#endif
    ok=ok&&p_SDL_RenderPresent(renderer);
    core_current();
    return ok;
}
void eh_desktop_audio(const int16_t *samples,size_t frames,int volume,int mute,unsigned speed){
    if(!audio||!samples||frames>1024*1024)return;
    // Bound queued input to 100 ms. A stalled device must not grow memory forever.
    p_SDL_SetAudioStreamFrequencyRatio(audio,speed/100.0f);
    int queued=p_SDL_GetAudioStreamQueued(audio);if(queued>(int)(source_rate*4*speed/100/10)){p_SDL_ClearAudioStream(audio);}
    if(mute)return;
    if(volume>=100){p_SDL_PutAudioStreamData(audio,samples,(int)frames*4);return;}
    int16_t block[2048];size_t offset=0;
    while(offset<frames){size_t count=frames-offset;if(count>1024)count=1024;for(size_t i=0;i<count*2;i++)block[i]=eh_audio_scale(samples[offset*2+i],volume);p_SDL_PutAudioStreamData(audio,block,(int)count*4);offset+=count;}
}
/* The engine changed its audio rate while running (SET_SYSTEM_AV_INFO): SDL resamples from the new rate. */
void eh_desktop_audio_rate(double rate){
    if(!(rate>=8000&&rate<=192000))return;
    source_rate=(unsigned)rate;
    if(audio){SDL_AudioSpec spec;memset(&spec,0,sizeof(spec));spec.format=SDL_AUDIO_S16;spec.channels=2;spec.freq=(int)rate;p_SDL_SetAudioStreamFormat(audio,&spec,NULL);}
}
#ifdef __ANDROID__
/* The pause menu is the launcher's: the player's task steps behind it and comes back on resume (PlayerActivity). */
#include <jni.h>
static void android_activity_call(const char *method){
    void *(SDLCALL *get_env)(void)=NULL;void *(SDLCALL *get_activity)(void)=NULL;
    void *e=symbol(library,"SDL_GetAndroidJNIEnv"),*a=symbol(library,"SDL_GetAndroidActivity");memcpy(&get_env,&e,sizeof(e));memcpy(&get_activity,&a,sizeof(a));
    if(!get_env||!get_activity)return;
    JNIEnv *env=(JNIEnv*)get_env();jobject activity=(jobject)get_activity();if(!env||!activity)return;
    jclass type=(*env)->GetObjectClass(env,activity);jmethodID call=(*env)->GetMethodID(env,type,method,"()V");
    if(call)(*env)->CallVoidMethod(env,activity,call);
    if((*env)->ExceptionCheck(env))(*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env,type);(*env)->DeleteLocalRef(env,activity);
}
/* The pause menu's Rotate: the game turns now; the next game starts this way too (EMUHALL_ORIENTATION). */
void eh_desktop_orientation(const char *mode){
    if(strcmp(mode,"landscape")&&strcmp(mode,"portrait")&&strcmp(mode,"auto"))return;
    setenv("EMUHALL_ORIENTATION",mode,1);
    if(library)p_SDL_SetHint("SDL_ORIENTATIONS",!strcmp(mode,"portrait")?"Portrait PortraitUpsideDown":!strcmp(mode,"auto")?"LandscapeLeft LandscapeRight Portrait PortraitUpsideDown":"LandscapeLeft LandscapeRight");
    void *(SDLCALL *get_env)(void)=NULL;void *(SDLCALL *get_activity)(void)=NULL;
    void *e=library?symbol(library,"SDL_GetAndroidJNIEnv"):NULL,*a=library?symbol(library,"SDL_GetAndroidActivity"):NULL;memcpy(&get_env,&e,sizeof(e));memcpy(&get_activity,&a,sizeof(a));
    if(!get_env||!get_activity)return;
    JNIEnv *env=(JNIEnv*)get_env();jobject activity=(jobject)get_activity();if(!env||!activity)return;
    jclass type=(*env)->GetObjectClass(env,activity);jmethodID call=(*env)->GetMethodID(env,type,"emuhallOrientation","(Ljava/lang/String;)V");
    jstring text=(*env)->NewStringUTF(env,mode);
    if(call&&text)(*env)->CallVoidMethod(env,activity,call,text);
    if((*env)->ExceptionCheck(env))(*env)->ExceptionClear(env);
    if(text)(*env)->DeleteLocalRef(env,text);(*env)->DeleteLocalRef(env,type);(*env)->DeleteLocalRef(env,activity);
}
#endif
void eh_desktop_pause(int paused){if(audio){p_SDL_ClearAudioStream(audio);if(paused)p_SDL_PauseAudioStreamDevice(audio);else p_SDL_ResumeAudioStreamDevice(audio);}
#ifdef __ANDROID__
    menu_handoff=paused;if(window&&library)android_activity_call(paused?"emuhallToBack":"emuhallToFront");return;
#endif
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    if(window&&x11.active){x11_show(!paused);return;}
    if(window&&wl.active){wl_show(!paused);return;}
#endif
    if(window){if(paused)p_SDL_HideWindow(window);else{p_SDL_ShowWindow(window);p_SDL_RaiseWindow(window);}}}
#ifdef __ANDROID__
/* Android allows one window, and SDL's renderer owns its context. The engine gets its own OpenGL ES 3 context on a
   small off-screen surface instead (it only ever draws into the player's framebuffer object). SDL tracks which context
   is current; it is told "none" before ours is bound, so its renderer binds its own again when it next draws. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
static EGLDisplay egl_display=EGL_NO_DISPLAY;static EGLSurface egl_surface=EGL_NO_SURFACE;static EGLContext egl_context=EGL_NO_CONTEXT;static void *gles_library;
static void android_core_current(void){if(egl_context==EGL_NO_CONTEXT||eglGetCurrentContext()==egl_context)return;if(library)p_SDL_GL_MakeCurrent(NULL,NULL);eglMakeCurrent(egl_display,egl_surface,egl_surface,egl_context);}
int eh_desktop_gl_create(int core,unsigned major,unsigned minor){
    (void)core;
    if(egl_context!=EGL_NO_CONTEXT){return 1;}
    if(!video_init())return 0;
    egl_display=eglGetDisplay(EGL_DEFAULT_DISPLAY);if(egl_display==EGL_NO_DISPLAY||!eglInitialize(egl_display,NULL,NULL)){fprintf(stderr,"OpenGL ES: no display\n");return 0;}
    const EGLint config_attribs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT_KHR,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_DEPTH_SIZE,24,EGL_STENCIL_SIZE,8,EGL_NONE};
    EGLConfig config;EGLint count=0;
    if(!eglChooseConfig(egl_display,config_attribs,&config,1,&count)||count<1){fprintf(stderr,"OpenGL ES 3: no configuration\n");return 0;}
    const EGLint surface_attribs[]={EGL_WIDTH,16,EGL_HEIGHT,16,EGL_NONE};
    egl_surface=eglCreatePbufferSurface(egl_display,config,surface_attribs);if(egl_surface==EGL_NO_SURFACE){fprintf(stderr,"OpenGL ES: no surface\n");return 0;}
    /* The newest OpenGL ES the driver offers, at least 3.0 (what the player's frame copies need). */
    static const EGLint versions[][2]={{3,2},{3,1},{3,0}};
    for(unsigned i=0;i<3&&egl_context==EGL_NO_CONTEXT;i++){
        if(major>3||(major==3&&(EGLint)minor>versions[i][1]))break;
        const EGLint context_attribs[]={EGL_CONTEXT_MAJOR_VERSION_KHR,versions[i][0],EGL_CONTEXT_MINOR_VERSION_KHR,versions[i][1],EGL_NONE};
        egl_context=eglCreateContext(egl_display,config,EGL_NO_CONTEXT,context_attribs);
    }
    if(egl_context==EGL_NO_CONTEXT){fprintf(stderr,"OpenGL ES %u.%u is not available on this graphics chip\n",major,minor);eglDestroySurface(egl_display,egl_surface);egl_surface=EGL_NO_SURFACE;return 0;}
    gles_library=dlopen("libGLESv3.so",RTLD_NOW|RTLD_LOCAL);if(!gles_library)gles_library=dlopen("libGLESv2.so",RTLD_NOW|RTLD_LOCAL);
    android_core_current();return 1;
}
void *eh_desktop_gl_proc(const char *name){void *p=gles_library?dlsym(gles_library,name):NULL;if(!p){__eglMustCastToProperFunctionPointerType f=eglGetProcAddress(name);memcpy(&p,&f,sizeof(p));}return p;}
void eh_desktop_gl_close(void){
    if(egl_display!=EGL_NO_DISPLAY)eglMakeCurrent(egl_display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    if(egl_context!=EGL_NO_CONTEXT)eglDestroyContext(egl_display,egl_context);if(egl_surface!=EGL_NO_SURFACE)eglDestroySurface(egl_display,egl_surface);
    egl_context=EGL_NO_CONTEXT;egl_surface=EGL_NO_SURFACE;if(gles_library)dlclose(gles_library);gles_library=NULL;
}
#else
int eh_desktop_gl_create(int core,unsigned major,unsigned minor){
    if(gl_context){return 1;}
    if(!video_init())return 0;
#ifdef __APPLE__
    if(core&&(major<4||(major==4&&minor<=1))){major=4;minor=1;}
#endif
    p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION,(int)major);p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION,(int)minor);
    p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,core?SDL_GL_CONTEXT_PROFILE_CORE:SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
#ifdef __APPLE__
    p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS,SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
    gl_window=p_SDL_CreateWindow("EmuHall graphics",16,16,SDL_WINDOW_OPENGL|SDL_WINDOW_HIDDEN);if(!gl_window)return 0;
    gl_context=p_SDL_GL_CreateContext(gl_window);if(!gl_context){fprintf(stderr,"SDL OpenGL %u.%u unavailable: %s\n",major,minor,p_SDL_GetError());p_SDL_DestroyWindow(gl_window);gl_window=NULL;return 0;}return 1;
}
void *eh_desktop_gl_proc(const char *name){if(!library)return NULL;SDL_FunctionPointer fn=p_SDL_GL_GetProcAddress(name);void *out=NULL;memcpy(&out,&fn,sizeof(out));return out;}
void eh_desktop_gl_close(void){if(gl_context)p_SDL_GL_DestroyContext(gl_context);gl_context=NULL;if(gl_window)p_SDL_DestroyWindow(gl_window);gl_window=NULL;}
#endif
void eh_desktop_close(void){
    if(audio){p_SDL_DestroyAudioStream(audio);}audio=NULL;
    if(texture){p_SDL_DestroyTexture(texture);}texture=NULL;
    if(badge_texture){p_SDL_DestroyTexture(badge_texture);}badge_texture=NULL;
    if(progress_texture){p_SDL_DestroyTexture(progress_texture);}progress_texture=NULL;
    for(int i=0;i<EH_RA_MAX_CHALLENGES;i++){if(challenge_textures[i])p_SDL_DestroyTexture(challenge_textures[i]);challenge_textures[i]=NULL;}
    if(renderer)text_cache_clear();
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    wl_close();
#endif
    if(renderer){p_SDL_DestroyRenderer(renderer);}renderer=NULL;
    if(window){p_SDL_DestroyWindow(window);}window=NULL;
#if !defined(_WIN32)&&!defined(__APPLE__)&&!defined(__ANDROID__)
    x11.active=x11.shown=0;x11.display=NULL;
#endif
    if(audio_ready){p_SDL_QuitSubSystem(SDL_INIT_AUDIO);}
    if(video_ready){p_SDL_QuitSubSystem(SDL_INIT_VIDEO);}audio_ready=video_ready=0;
    if(library){close_library(library);}library=NULL;
}
static SDL_Window *shader_window,*shader_previous_window;static SDL_GLContext shader_context,shader_previous_context;
int eh_desktop_shader_begin(void){
#ifdef __ANDROID__
 return 0; /* Picture filters need a second window; Android has one. */
#endif
 if(!video_init()){return 0;}
 shader_previous_window=p_SDL_GL_GetCurrentWindow();shader_previous_context=p_SDL_GL_GetCurrentContext();
 if(!shader_context){p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,SDL_GL_CONTEXT_PROFILE_CORE);
#ifdef __APPLE__
 p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION,4);p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION,1);
#else
 p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION,3);p_SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION,3);
#endif
 p_SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT,0);shader_window=p_SDL_CreateWindow("EmuHall shaders",16,16,SDL_WINDOW_OPENGL|SDL_WINDOW_HIDDEN);if(!shader_window)return 0;shader_context=p_SDL_GL_CreateContext(shader_window);if(!shader_context)return 0;
 }return p_SDL_GL_MakeCurrent(shader_window,shader_context);
}
void eh_desktop_shader_end(void){if(library)p_SDL_GL_MakeCurrent(shader_previous_window,shader_previous_context);}
void eh_desktop_shader_close(void){if(shader_context)p_SDL_GL_DestroyContext(shader_context);shader_context=NULL;if(shader_window)p_SDL_DestroyWindow(shader_window);shader_window=NULL;}
int eh_desktop_smoke(void){
    if(!eh_desktop_open(48000,1)){eh_desktop_close();return 0;}
    uint32_t pixels[16];for(int i=0;i<16;i++)pixels[i]=(i%2)?0x289eff:0x102844;
    int ok=eh_desktop_video(pixels,4,4,1,0);int16_t samples[128]={0};eh_desktop_audio(samples,64,100,0,100);eh_desktop_close();return ok;
}
