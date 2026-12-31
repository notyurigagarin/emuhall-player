#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
/* EmuHall's own host; the Libretro ABI is defined only by the pinned upstream header. */
#include "libretro.h"
#include "gamepad.h"
#include "shaders.h"
#include "runtime.h"
#include "desktop.h"
#include "glhost.h"
#include "d3dhost.h"
#include "vkhost.h"
#include "timestretch.h"
#include "audio_pacing.h"
#include "picture_layout.h"
#include "perf_hint.h"
#include "engine_log.h"
#include "achievements.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
static atomic_uint_fast64_t pause_hint_until;
static int pause_hint_offered;
static const char *hw_renderer_error;
static atomic_int fps_visible,fps_milli,bezel_style;
static int max_pending=2;
int eh_bezel_style(void){return atomic_load(&bezel_style);}
int eh_fps_overlay(void){return atomic_load(&fps_visible)?atomic_load(&fps_milli):-1;}
static eh_pad pad;
static int frame_ready;
static unsigned repeat_reset=1;
static unsigned hitches,underruns,audio_gaps;static double worst_frame_ms,emulate_total_ms,emulate_worst_ms,audio_api_total_ms;
static int pad_map[16]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
static uint16_t mapped_pad_value(const eh_pad *input){uint16_t result=0;for(unsigned i=0;i<16;i++)if(input->buttons&(1u<<pad_map[i]))result|=1u<<i;return result;}
static uint16_t mapped_pad(void){return mapped_pad_value(&pad);}
static int key_map[16]={'Z','A',16,13,38,40,37,39,'X','S','Q','W','E','R','D','F'};
static const char *const key_names[16]={"b","y","select","start","up","down","left","right","a","x","l","r","l2","r2","l3","r3"};
static int system_keys[21]={9,'1','2','3','4','5','6','7','8','9','0',112,113,114,115,116,117,118,119,120,121};
static const char *system_names[21]={"fast-forward","save.1","save.2","save.3","save.4","save.5","save.6","save.7","save.8","save.9","save.10","load.1","load.2","load.3","load.4","load.5","load.6","load.7","load.8","load.9","load.10"};
static int rewind_key=8; /* "set sys.rewind": held, not pressed (rewind.h) */
static int system_key(int key){for(unsigned i=0;i<21;i++)if(system_keys[i]==key)return 1;return key==27||key==32;}
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <io.h>
#include <dwmapi.h>
static HWND window,parent_window;
static HWAVEOUT wave;
/* Audio is resampled to 48 kHz into a ring and handed to waveOut in small blocks. The sound card's play position
   is the session's clock: see pace_frame(). */
#define OUT_RATE 48000
#define BLOCK_FRAMES 256
#define BLOCKS 32
#define RING_FRAMES 32768
#define AUDIO_TARGET_MS 96.0
static int16_t audio_ring[RING_FRAMES*2],audio_blocks[BLOCKS][BLOCK_FRAMES*2];
static size_t ring_read,ring_count;
static WAVEHDR audio_headers[BLOCKS];
static uint64_t frames_submitted,position_base;
static uint32_t last_position;
/* Blocks go to the sound card from a thread of their own: waveOut calls cost about 1 ms a frame, and inside the engine's
   frame that time is taken from emulation. The ring and counters are shared under audio_lock. */
static CRITICAL_SECTION audio_lock;static HANDLE audio_wake,audio_thread;static volatile LONG audio_stop;
static double core_rate,resample_pos,rate_ratio=1.0;
/* Below 1 when emulation falls behind real time: the sound is stretched (timestretch.c) instead of running dry. */
static double audio_tempo=1.0;
static double audio_work_ratio=1.0;
static int audio_prime_enabled,audio_priming;
static int16_t prev_l,prev_r;
static int vsync_mode,vsync_fits; /* vsync_fits: the display matches the game; vsync_mode: and paces it */
/* The display's real vertical blank, via the kernel graphics thunks in gdi32. DwmFlush is only a fallback: the
   compositor skips passes when nothing changes, which makes it an unreliable clock. */
typedef struct{HDC hDc;UINT hAdapter;LUID AdapterLuid;UINT VidPnSourceId;}EhOpenAdapterFromHdc;
typedef struct{UINT hAdapter;UINT hDevice;UINT VidPnSourceId;}EhWaitForVblank;
typedef LONG (APIENTRY *OpenAdapterFn)(EhOpenAdapterFromHdc*);
typedef LONG (APIENTRY *WaitVblankFn)(const EhWaitForVblank*);
static WaitVblankFn wait_vblank;static EhWaitForVblank vblank;
static double refresh_ms;
/* Interactive playback must not be treated as background work. The worker never owns the foreground window when
   embedded, so without this Windows may power-throttle it on battery, and ordinary threads can preempt a frame. */
static void prefer_realtime_scheduling(void){
    typedef struct{ULONG Version,ControlMask,StateMask;}EhPowerThrottling;
    typedef BOOL (WINAPI *SetProcessInformationFn)(HANDLE,int,LPVOID,DWORD);
    FARPROC symbol=GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"SetProcessInformation");
    if(symbol){SetProcessInformationFn set_info;memcpy(&set_info,&symbol,sizeof(set_info));
        EhPowerThrottling state={1,1,0}; /* Execution-speed throttling: controlled by us, and off. */
        if(!set_info(GetCurrentProcess(),4 /* ProcessPowerThrottling */,&state,sizeof(state)))fprintf(stderr,"Power throttling opt-out failed: %lu\n",GetLastError());}
    SetPriorityClass(GetCurrentProcess(),ABOVE_NORMAL_PRIORITY_CLASS);
    HMODULE avrt=LoadLibraryExW(L"avrt.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(avrt){typedef HANDLE (WINAPI *AvSetFn)(LPCWSTR,LPDWORD);FARPROC av_symbol=GetProcAddress(avrt,"AvSetMmThreadCharacteristicsW");
        if(av_symbol){AvSetFn av_set;memcpy(&av_set,&av_symbol,sizeof(av_set));DWORD task=0;av_set(L"Games",&task);}}
}
static void open_vblank(HWND nearby){
    HMODULE gdi=GetModuleHandleW(L"gdi32.dll");if(!gdi)return;
    FARPROC open_symbol=GetProcAddress(gdi,"D3DKMTOpenAdapterFromHdc"),wait_symbol=GetProcAddress(gdi,"D3DKMTWaitForVerticalBlankEvent");if(!open_symbol||!wait_symbol)return;
    OpenAdapterFn open_adapter;memcpy(&open_adapter,&open_symbol,sizeof(open_adapter));
    MONITORINFOEXW monitor;memset(&monitor,0,sizeof(monitor));monitor.cbSize=sizeof(monitor);
    if(!GetMonitorInfoW(MonitorFromWindow(nearby,MONITOR_DEFAULTTOPRIMARY),(MONITORINFO*)&monitor))return;
    HDC dc=CreateDCW(L"DISPLAY",monitor.szDevice,NULL,NULL);if(!dc)return;
    EhOpenAdapterFromHdc request;memset(&request,0,sizeof(request));request.hDc=dc;
    if(open_adapter(&request)==0){vblank.hAdapter=request.hAdapter;vblank.VidPnSourceId=request.VidPnSourceId;memcpy(&wait_vblank,&wait_symbol,sizeof(wait_vblank));}
    DeleteDC(dc);
}
/* Smoothness measurements reported when the session ends. */

static double ms_vblank,ms_audio_wait,ms_run,ms_present,ms_input;static char hitch_log[16][160]; /* Where the last frame's time went, for hitch reports on stderr. */
static double now_ms(void){LARGE_INTEGER f,t;QueryPerformanceFrequency(&f);QueryPerformanceCounter(&t);return (double)t.QuadPart*1000.0/f.QuadPart;}

/* Where the picture was last drawn in the game window (client pixels), so the mouse can touch the DS screen. */
static volatile LONG view_x,view_y,view_w,view_h,view_nds_layout;
/* Keyboard keys (Windows virtual-key codes) for the RetroPad buttons, in RetroPad order: B Y Select Start Up Down
   Left Right A X L R L2 R2 L3 R3. "set key.<button> <code>" changes one. */
static CRITICAL_SECTION paint_lock;
static char system_notice[128];static double system_notice_until;
static int overlay_rewind_held(void);
static CRITICAL_SECTION queue_lock;
#define LOCK() EnterCriticalSection(&queue_lock)
#define UNLOCK() LeaveCriticalSection(&queue_lock)
static void nap(unsigned ms){Sleep(ms);}
#define SEP "\\"
static wchar_t *wide(const char *s){int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s,-1,NULL,0);if(!n)return NULL;wchar_t *p=calloc(n,sizeof(wchar_t));if(p)MultiByteToWideChar(CP_UTF8,0,s,-1,p,n);return p;}
static FILE *open_file(const char *path,const char *mode){wchar_t *p=wide(path),*m=wide(mode);FILE *f=p&&m?_wfopen(p,m):NULL;free(p);free(m);return f;}
#else
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
static pthread_mutex_t queue_lock=PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&queue_lock)
#define UNLOCK() pthread_mutex_unlock(&queue_lock)
static void nap(unsigned ms){struct timespec t={(time_t)(ms/1000),(long)(ms%1000)*1000000L};while(nanosleep(&t,&t)&&errno==EINTR){}}
/* Frame pacing sleeps until the frame's deadline on CLOCK_MONOTONIC, the clock now_ms() reads. Not whole milliseconds
   (truncating 16.7 ms to 16 made frames uneven), and not SDL's clock: SDL reads CLOCK_MONOTONIC_RAW, which the kernel
   does not correct, and on machines with a poorly calibrated timer (measured in WSL: 5.6% fast) games ran too fast. */
/* EMUHALL_PACE_DEBUG=1: once a second, where each frame's time went (stderr). */
static int pace_debug;static unsigned pace_frames,pace_late,pace_resets,pace_held;static double pace_present_ms,pace_sleep_ms,pace_since,pace_ended,pace_longest;
static double now_ms(void);
static void sleep_until_ms(double deadline_ms){
    if(deadline_ms<=now_ms())return;
    struct timespec t;t.tv_sec=(time_t)(deadline_ms/1000.0);t.tv_nsec=(long)((deadline_ms-t.tv_sec*1000.0)*1000000.0);
    if(t.tv_nsec<0)t.tv_nsec=0;if(t.tv_nsec>999999999L)t.tv_nsec=999999999L;
    while(clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,NULL)==EINTR){}
}
/* The system's monotonic clock, so timing works headless and before (or without) SDL. */
static double now_ms(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1000.0+t.tv_nsec/1e6;}
#define SEP "/"
#define open_file fopen
#endif
#ifdef __ANDROID__
/* Crash locator (Android). Engines that die from a fault (ARMSX2 prints only "Aborting application.") leave nothing to
   go on in the session log. Installed before the engine loads: engines with their own handler (memory tricks, crash
   reports) hand on only the faults they cannot fix. It writes the signal, the faulting thread's name, the fault
   address and the code address as module+offset (or "generated code" for a recompiler's), then passes the signal to
   the handler that was there before it (Android's crash reporter). */
#include <signal.h>
#include <sys/prctl.h>
#include <sys/ucontext.h>
static struct sigaction crash_previous[32];
static void crash_write(const char *s){if(s)(void)!write(2,s,strlen(s));}
static void crash_hex(uintptr_t v){char b[19]="0x";int n=0;char t[16];do{t[n++]="0123456789abcdef"[v&15];v>>=4;}while(v&&n<16);for(int i=0;i<n;i++)b[2+i]=t[n-1-i];b[2+n]=0;crash_write(b);}
static void crash_where(const char *what,uintptr_t address){
    Dl_info info;crash_write(what);
    if(address&&dladdr((void*)address,&info)&&info.dli_fname){const char *name=strrchr(info.dli_fname,'/');crash_write(name?name+1:info.dli_fname);crash_write("+");crash_hex(address-(uintptr_t)info.dli_fbase);if(info.dli_sname){crash_write(" (");crash_write(info.dli_sname);crash_write(")");}}
    else{crash_hex(address);crash_write(address?" (generated code)":"");}
}
static void crash_locate(int signal,siginfo_t *details,void *context){
    static volatile sig_atomic_t busy;
    if(!busy){
        busy=1;char thread[17]={0};prctl(PR_GET_NAME,thread,0,0,0);
        crash_write("Engine fault: ");crash_write(signal==SIGSEGV?"SIGSEGV":signal==SIGBUS?"SIGBUS":signal==SIGILL?"SIGILL":signal==SIGFPE?"SIGFPE":signal==SIGABRT?"SIGABRT":"signal");
        crash_write(" on thread \"");crash_write(thread);crash_write("\", address ");crash_hex((uintptr_t)(details?details->si_addr:0));
#if defined(__aarch64__)
        const ucontext_t *uc=context;
        crash_where(", code ",(uintptr_t)uc->uc_mcontext.pc);crash_where(", called from ",(uintptr_t)uc->uc_mcontext.regs[30]);
#else
        (void)context;
#endif
        crash_write("\n");
    }
    struct sigaction *before=&crash_previous[signal];
    if(before->sa_flags&SA_SIGINFO){if(before->sa_sigaction){before->sa_sigaction(signal,details,context);return;}}
    else if(before->sa_handler!=SIG_DFL&&before->sa_handler!=SIG_IGN){before->sa_handler(signal);return;}
    sigaction(signal,before,NULL);raise(signal);
}
static void crash_locator_install(void){
    static const int signals[]={SIGSEGV,SIGBUS,SIGILL,SIGFPE,SIGABRT};
    struct sigaction action;memset(&action,0,sizeof(action));action.sa_sigaction=crash_locate;action.sa_flags=SA_SIGINFO|SA_ONSTACK;sigemptyset(&action.sa_mask);
    for(unsigned i=0;i<sizeof(signals)/sizeof(*signals);i++)sigaction(signals[i],&action,&crash_previous[signals[i]]);
}
#endif
/* Modes: 0 headless, 1 standalone window, 2 window embedded in the launcher, 3 headless with controls. */
enum{MODE_HEADLESS,MODE_WINDOW,MODE_EMBED,MODE_CONTROL,MODE_INSPECT};
static unsigned pixel_format,video_frames,polls;
static size_t audio_frames;
static uint32_t frame_hash=2166136261u;
static int quit,fault,show_window,controlled,embedded,paused,fast_forward;
static int diagnostic_mode,diagnostic_mask=-1;
static int variable_states;
static unsigned controller_ports=1,controller_devices[4]={RETRO_DEVICE_JOYPAD,RETRO_DEVICE_NONE,RETRO_DEVICE_NONE,RETRO_DEVICE_NONE};
static int temporal_supported,runahead_supported,rewind_enabled,runahead_enabled,speculating;
/* Rewind (rewind.h). rewinding: the game is going back now; its frames are drawn, but not heard, counted or felt. */
static int rewinding,rewind_wanted,rewind_armed,rewind_hold_command,rewind_resync; /* armed: wanted, and neither online nor hardcore */
static const char *rewind_reason(void);
/* "set fps-limit 30": only every limit_every-th picture is shown, while the game and its sound run at full speed.
   show_turn: this frame is one of them. */
static int fps_limit=60;static unsigned limit_every=1,limit_count;static int show_turn=1;
static unsigned presented; /* pictures that reached the screen */
static void eventf(const char*,...);
static unsigned screen_filter;static int shader_failed;
static void presentation_filter(uint32_t *pixels,unsigned width,unsigned height){
#ifndef _WIN32
    if(eh_desktop_effects())return; /* The window draws them at the screen's resolution (present.c). */
#endif
    if(screen_filter<3)eh_video_filter(pixels,width,height,screen_filter);else if(!shader_failed&&!eh_shader_apply(pixels,width,height,screen_filter-2)){shader_failed=1;eventf("{\"event\":\"error\",\"message\":\"This graphics device could not run the shader preset. Showing the original picture.\"}");}}
static int cached_keys[16];
static int netplay_active;static uint16_t netplay_inputs[2];
extern int eh_netplay_start(void);
extern void eh_netplay_finish(void);
extern int64_t eh_netplay_frame(unsigned frame,uint16_t input,uint32_t picture);
static unsigned fast_forward_speed=200;
static int fast_forward_mute=1;
static volatile int menu_requested;
static uint32_t *framebuffer;
/* Frame buffers hold the largest frame the engine declares (at least 3840x2880, at most 4096 a side): PCEE2 declares
   2560x1920 for its 4x upscale. */
#define FRAME_LIMIT 4096
/* What a running game can be set to: a PS1 game's 640x480 screens at 6x are 3840x2880. It was 2400x2048, and raising a
   PS1 game's resolution while playing stopped its picture and then the game (2026-12-24). Pages nobody writes cost no
   memory. */
static unsigned frame_cap_w=3840,frame_cap_h=2880;
static unsigned frame_width,frame_height;
static const char *system_dir=".";
/* Engines such as PCSX2 lay states out differently per renderer; say so instead of a generic failure. */
#ifdef _WIN32
#define WINDOWS_RENDERERS ", Vulkan, Direct3D 11 or Direct3D 12"
#else
#define WINDOWS_RENDERERS " or Vulkan"
#endif
#define SETTINGS_STATE_MESSAGE "This state was saved with different emulator settings (the renderer, for example). Switch them back in Settings, Consoles, to load it."
static char profile_dir[4096];
static char option_keys[128][128],option_values[128][256];
/* Engines that draw with the graphics card (OpenGL, glhost.c). */
static void *resume_state;static size_t resume_size;static char resume_path[4300]; /* a verified state applied after the first frame */
/* Direct3D 11 frames shown on the graphics card (d3dhost.c) instead of copied back: see gpu_frame(). */
static int gpu_present;static int gpu_frame(unsigned width,unsigned height);
static const char *callback_error;
#ifndef _WIN32
static int gpu_frame(unsigned width,unsigned height){(void)width;(void)height;return 0;}
#endif
static char engine_name[64]; /* retro_get_system_info name, known before the game is loaded */
static struct retro_hw_render_callback hw;static int hw_active,hw_vk;static unsigned hw_d3d; /* RETRO_HW_CONTEXT_D3D11/_D3D12 when Direct3D draws */
static uintptr_t RETRO_CALLCONV hw_framebuffer(void){return eh_gl_current_framebuffer();}
static unsigned option_count;
static char option_labels[128][256],choice_values[128][128][256],choice_labels[128][128][256];
static unsigned choice_counts[128];
/* SwanStation offers up to 16x, 10240x7680 for a 640x480 screen: more than a frame can hold here (FRAME_LIMIT), and a
   game saved with 5x or more did not even start. 6x fills a 4K screen's height with such a screen. */
#define PS1_SCALE_KEY "swanstation_GPU_ResolutionScale"
#define PS1_SCALE_MAX 6
static const char *allowed_value(const char *key,const char *value){return !strcmp(key,PS1_SCALE_KEY)&&atoi(value)>PS1_SCALE_MAX?"6":value;}
/* What an engine declares as its largest picture can be far more than it draws (SwanStation: the console's whole video
   memory, scaled). Past what a frame can hold, start from the picture it draws now; a larger one grows it (hw_frame). */
static void bound_geometry(struct retro_game_geometry *g,unsigned w,unsigned h){
    if(g->max_width<g->base_width||g->max_width>w)g->max_width=g->base_width;
    if(g->max_height<g->base_height||g->max_height>h)g->max_height=g->base_height;
}
static void copy_choices(unsigned index,const char *label,const struct retro_core_option_value *values){
    snprintf(option_labels[index],256,"%s",label?label:option_keys[index]);choice_counts[index]=0;
    for(unsigned j=0;j<128&&values[j].value;j++){
        if(allowed_value(option_keys[index],values[j].value)!=values[j].value)break; /* the rest is larger still */
        snprintf(choice_values[index][j],256,"%s",values[j].value);
        snprintf(choice_labels[index][j],256,"%s",values[j].label?values[j].label:values[j].value);choice_counts[index]++;
    }
}
static struct retro_game_geometry current_geometry;static int geometry_reported;
static _Atomic float display_aspect;
/* The picture's shape: display.aspect. "auto" is the console's own (what the engine reports), "pixels" square pixels. */
static _Atomic float chosen_aspect; /* 0: the console's own */
static float picture_aspect(void){float chosen=atomic_load(&chosen_aspect);return chosen<0?0:chosen>0?chosen:atomic_load(&display_aspect);}
float eh_picture_aspect(void){return picture_aspect();}
static struct retro_disk_control_callback disks;
static int audio_volume=100,audio_muted;
typedef void (RETRO_CALLCONV *cheat_set_fn)(unsigned,bool,const char*);
typedef void (RETRO_CALLCONV *cheat_reset_fn)(void);
typedef bool (*typed_cheat_fn)(unsigned,bool,unsigned,const char*);
static typed_cheat_fn typed_cheat;
static cheat_set_fn set_cheat;static cheat_reset_fn reset_cheats;
/* Cheats sent before the first frame are replayed once after it: some engines create their console only on the first
   frame (melonDS DS with a graphics-card renderer) and silently drop earlier cheats. Replaying is safe because engines
   replace cheats by index. */
static char *early_cheat[32];static unsigned char early_enabled[32];static int early_cheats_pending;
static char *copy_text(const char *text){size_t n=strlen(text)+1;char *copy=malloc(n);if(copy)memcpy(copy,text,n);return copy;}
static void early_cheats_clear(void){for(unsigned i=0;i<32;i++){free(early_cheat[i]);early_cheat[i]=NULL;}early_cheats_pending=0;}
/* Engine settings the launcher chose, in RetroArch's format (key = "value"), from core-options.cfg in the profile
   folder. They win over the engine's defaults. */
static char override_keys[256][128],override_values[256][256];
static unsigned override_count;
#ifdef _WIN32 /* read only by the Windows presenter's screen layouts so far */
static const char *core_option(const char *key,const char *fallback){
    for(unsigned i=0;i<override_count;i++)if(!strcmp(key,override_keys[i]))return override_values[i];
    for(unsigned i=0;i<option_count;i++)if(!strcmp(key,option_keys[i]))return option_values[i];
    return fallback;
}
#endif
/* Set by "core-option KEY VALUE" while playing; the engine reads it through GET_VARIABLE_UPDATE and re-reads its options. */
static int options_changed;
static void set_option_override(const char *key,const char *value){
    if(!key[0]||strlen(key)>=128||strlen(value)>=256)return;
    value=allowed_value(key,value);
    for(unsigned i=0;i<override_count;i++)if(!strcmp(key,override_keys[i])){
        if(strcmp(override_values[i],value)){snprintf(override_values[i],256,"%s",value);options_changed=1;}
        return;
    }
    if(override_count<256){snprintf(override_keys[override_count],128,"%s",key);snprintf(override_values[override_count],256,"%s",value);override_count++;options_changed=1;}
}
static void load_option_overrides(void){
    char path[4200];snprintf(path,sizeof(path),"%s" SEP "core-options.cfg",system_dir);
    FILE *f=open_file(path,"rb");if(!f)return;char line[512];
    while(override_count<256&&fgets(line,sizeof(line),f)){
        char key[128],value[256];
        if(sscanf(line," %127[^= \t] = \"%255[^\"]\"",key,value)==2){
            snprintf(override_keys[override_count],128,"%s",key);snprintf(override_values[override_count],256,"%s",allowed_value(key,value));override_count++;}
    }
    fclose(f);
}

/* Commands arrive on stdin from the launcher, one per line, and run between frames on this thread. */
static char queue[128][8192];
static unsigned queue_head,queue_tail;
static void queue_push(const char *line){LOCK();if((queue_tail+1)%128!=queue_head){snprintf(queue[queue_tail],sizeof(queue[0]),"%s",line);queue_tail=(queue_tail+1)%128;}UNLOCK();}
static int queue_pop(char *out){LOCK();int ok=queue_head!=queue_tail;if(ok){memcpy(out,queue[queue_head],sizeof(queue[0]));queue_head=(queue_head+1)%128;}UNLOCK();return ok;}
/* Watchdog: the engine runs on the main thread, which also drives the window. If a frame never returns (a graphics
   driver fault inside the engine, for one) or quitting does not finish, the window would freeze and outlive Alt+F4 and
   the launcher's quit. The watchdog ends the process instead; the launcher then reports the session as ended. */
static volatile int quit_asked,in_size_move,watchdog_armed;
/* What the main loop is doing, so a watchdog report names where it stopped (a frame, a window call, a command). */
static const char *volatile loop_phase="starting";static char phase_command[48];
#define STALL_MS 15000 /* one frame this long is a hang; shader compiles and loads take far less */
/* Restoring a state is not a frame: Azahar (3DS) rebuilds its whole renderer and every cached pipeline before
   retro_unserialize returns, which took a phone more than 15 seconds. A restore gets a minute; a real hang still ends. */
#define RESTORE_MS 60000
static volatile int restoring_state;
static volatile unsigned heartbeat;
static int restore_state(bool (RETRO_CALLCONV *unserialize)(const void*,size_t),const void *data,size_t size){
    restoring_state=1;heartbeat++;int ok=unserialize(data,size);heartbeat++;restoring_state=0;return ok;
}
#define QUIT_MS 8000
static void watchdog_end(int code,const char *why){
    fprintf(stderr,"%s (the player was %s)\n",why,loop_phase);fflush(stderr);fflush(stdout);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(),(UINT)code);
#else
    _exit(code);
#endif
}
/* A game save being written (the battery save at the end, or a save state in the background) is waited for, up to a
   minute, however slow the drive: ending the process then would lose it. */
static volatile int writing_files;unsigned eh_write_pending(void);
#define WRITE_GRACE_MS 60000
static void watchdog_loop(void){
    unsigned seen=heartbeat;double still=0,quitting=0,quit_began=0;
    for(;;){
#ifdef _WIN32
        Sleep(250);
#else
        nap(250);
#endif
        double now=now_ms();
        if(!watchdog_armed){still=quitting=quit_began=0;continue;}
        int saving=writing_files||eh_write_pending()>0;
        if(quit||quit_asked){
            if(!quit_began)quit_began=now;
            if(!quitting||(saving&&now-quit_began<WRITE_GRACE_MS))quitting=now;
            else if(now-quitting>QUIT_MS)watchdog_end(fault||eh_vk_lost()?1:0,"The engine did not stop within 8 seconds; the player was closed");
        }
        /* Paused (the menu is open) no frame runs, so there is no frame to hang: a slow window or command there is
           waited out rather than ending a game the person may not have saved. Quitting stays covered above. */
        if(heartbeat!=seen||in_size_move||writing_files||paused){seen=heartbeat;still=now;continue;}
        if(!still)still=now;
        else if(restoring_state){if(now-still>RESTORE_MS)watchdog_end(1,"Restoring the state did not finish within a minute; the game was stopped");}
        else if(now-still>STALL_MS)watchdog_end(1,"The engine stopped responding for 15 seconds (often a graphics driver fault); the game was stopped");
    }
}
#ifdef _WIN32
/* Program code stays in memory. Windows reads a program's code from its file as it runs and may drop pages it has
   not used lately; when the drive then fails a read (a portable copy on an external drive that pauses or drops a
   request), Windows ends the program at once (STATUS_IN_PAGE_ERROR), mid-game. Locking the player's, SDL's and the
   engine's code in memory removes that read: once locked, nothing is read from the drive again for them. System
   libraries (in the Windows folder) are left alone. Runs on its own thread, after the game started, so reading the
   files never delays the start; failures only mean the old behaviour. */
static void keep_module_resident(HMODULE module){
    const IMAGE_DOS_HEADER *dos=(const IMAGE_DOS_HEADER*)module;if(!dos||dos->e_magic!=IMAGE_DOS_SIGNATURE)return;
    const IMAGE_NT_HEADERS *nt=(const IMAGE_NT_HEADERS*)((const uint8_t*)module+dos->e_lfanew);if(nt->Signature!=IMAGE_NT_SIGNATURE)return;
    SIZE_T size=nt->OptionalHeader.SizeOfImage,low=0,high=0;
    /* Locked pages count against the working set's minimum: raise it by the module's size first. */
    if(GetProcessWorkingSetSize(GetCurrentProcess(),&low,&high))SetProcessWorkingSetSize(GetCurrentProcess(),low+size+(1u<<20),(high>low+size?high:low+size)+size+(1u<<20));
    for(const uint8_t *at=(const uint8_t*)module,*end=at+size;at<end;){
        MEMORY_BASIC_INFORMATION region;if(!VirtualQuery(at,&region,sizeof(region))||!region.RegionSize)break;
        const uint8_t *next=(const uint8_t*)region.BaseAddress+region.RegionSize;
        if(region.State==MEM_COMMIT&&!(region.Protect&(PAGE_NOACCESS|PAGE_GUARD)))VirtualLock((void*)at,(SIZE_T)((next<end?next:end)-at));
        at=next;
    }
}
static DWORD WINAPI keep_resident_thread(LPVOID unused){
    (void)unused;
    typedef BOOL (WINAPI *enum_modules_fn)(HANDLE,HMODULE*,DWORD,LPDWORD);
    FARPROC symbol=GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"K32EnumProcessModules");if(!symbol)return 0;
    enum_modules_fn enum_modules;memcpy(&enum_modules,&symbol,sizeof(enum_modules));
    HMODULE modules[512];DWORD bytes=0;if(!enum_modules(GetCurrentProcess(),modules,sizeof(modules),&bytes))return 0;
    wchar_t windows[MAX_PATH]={0};UINT windows_len=GetWindowsDirectoryW(windows,MAX_PATH);
    for(DWORD i=0;i<bytes/sizeof(HMODULE)&&i<512;i++){
        wchar_t name[MAX_PATH*2];DWORD len=GetModuleFileNameW(modules[i],name,MAX_PATH*2);if(!len)continue;
        if(windows_len&&len>windows_len&&!_wcsnicmp(name,windows,windows_len))continue;
        keep_module_resident(modules[i]);
    }
    return 0;
}
static void keep_program_resident(void){HANDLE thread=CreateThread(NULL,0,keep_resident_thread,NULL,0,NULL);if(thread){SetThreadPriority(thread,THREAD_PRIORITY_LOWEST);CloseHandle(thread);}}
static DWORD WINAPI watchdog_thread(LPVOID unused){(void)unused;watchdog_loop();return 0;}
#else
static void *watchdog_thread(void *unused){(void)unused;watchdog_loop();return NULL;}
#endif
/* Who ends the game: the person ("quit" or "quit 1" from the launcher), or the launcher's end of the pipe closing. */
static volatile int person_quit,launcher_gone;
static void take_command(char *line){line[strcspn(line,"\r\n")]=0;char *text=line;if(!memcmp(text,"\xEF\xBB\xBF",3))text+=3; /* Tolerate a UTF-8 byte order mark. */if(text[0]){if(!strcmp(text,"quit"))quit_asked=1;if(!strcmp(text,"quit")||!strncmp(text,"quit ",5))person_quit=1;queue_push(text);}}
static void read_commands(void){
    char line[8192];
#ifdef _WIN32
    while(fgets(line,sizeof(line),stdin))take_command(line);
#else
    /* read(2), not stdio: a thread waiting in fgets holds stdin's lock, and exit() on glibc 2.36 and later flushes every
       stream under its lock, so every game's player hung at exit until the watchdog closed it (all but Ubuntu 22.04). */
    char chunk[4096];size_t used=0;
    for(;;){
        ssize_t n=read(0,chunk,sizeof(chunk));
        if(n<0&&errno==EINTR)continue;
        if(n<=0)break;
        for(ssize_t i=0;i<n;i++){
            if(chunk[i]=='\n'){line[used]=0;take_command(line);used=0;}
            else if(used<sizeof(line)-1)line[used++]=chunk[i];
        }
    }
    if(used){line[used]=0;take_command(line);}
#endif
    launcher_gone=!person_quit;quit_asked=1;queue_push("quit"); /* The launcher went away. */
}
#ifdef _WIN32
static DWORD WINAPI command_reader(LPVOID unused){(void)unused;read_commands();return 0;}
#else
static void *command_reader(void *unused){(void)unused;read_commands();return NULL;}
#endif
/* Events go to stdout as one JSON object per line; the final statistics line has no "event" key. */
/* RetroAchievements (achievements.c). */
void eh_ra_set_core(const char *name,const char *version);
int eh_ra_start(const char *args,const char *path,const void *data,size_t size,void *(*memory_data)(unsigned),size_t (*memory_size)(unsigned));
void eh_ra_memory_map(const struct retro_memory_map *map);
int eh_ra_temporal_safe(void);
size_t eh_ra_rewind_size(void);int eh_ra_rewind_write(void *out,size_t size);void eh_ra_rewind_restore(const void *data,size_t size);
void eh_ra_frame(void);void eh_ra_idle(void);void eh_ra_reset(void);int eh_ra_hardcore(void);int eh_ra_setting_allowed(const char *key,const char *value);void eh_ra_list(void);void eh_ra_shutdown(void);
void eh_ra_load_progress(const char *state_path);int eh_ra_toast(char *out,size_t cap);
/* One event line at a time: achievement events can arrive from network threads. */
#ifdef _WIN32
static CRITICAL_SECTION event_lock;static int event_lock_ready;
#define EVENT_LOCK() do{if(event_lock_ready)EnterCriticalSection(&event_lock);}while(0)
#define EVENT_UNLOCK() do{if(event_lock_ready)LeaveCriticalSection(&event_lock);}while(0)
#else
static pthread_mutex_t event_lock=PTHREAD_MUTEX_INITIALIZER;
#define EVENT_LOCK() pthread_mutex_lock(&event_lock)
#define EVENT_UNLOCK() pthread_mutex_unlock(&event_lock)
#endif
void eh_events_begin(void){EVENT_LOCK();}
void eh_events_end(void){fflush(stdout);EVENT_UNLOCK();}
void eh_event(const char *json){EVENT_LOCK();fputs(json,stdout);putchar('\n');fflush(stdout);EVENT_UNLOCK();}
static void eventf(const char *format,...){char line[2048];va_list args;va_start(args,format);vsnprintf(line,sizeof(line),format,args);va_end(args);eh_event(line);}

static void system_message(const char *format,...){
#ifdef _WIN32
    EnterCriticalSection(&paint_lock);va_list args;va_start(args,format);vsnprintf(system_notice,sizeof(system_notice),format,args);va_end(args);system_notice_until=now_ms()+(double)eh_notice_ms(system_notice);LeaveCriticalSection(&paint_lock);
#else
    /* The game window draws it (desktop.c): Android and Linux have no launcher-painted notice. */
    if(!show_window)return;char text[96];va_list args;va_start(args,format);vsnprintf(text,sizeof(text),format,args);va_end(args);eh_desktop_notice(text);
#endif
}

static void RETRO_CALLCONV core_log(enum retro_log_level level,const char *format,...){
    char buffer[2048];va_list args;va_start(args,format);vsnprintf(buffer,sizeof(buffer),format,args);va_end(args);eh_log_line(level>=RETRO_LOG_WARN,buffer);
}

/* Core-owned option definitions remain valid until the next registration. JSON output is escaped,
   and only values advertised by the engine are exposed to the launcher. */
static void json_string(const char *text){
    putchar('"');for(const unsigned char *p=(const unsigned char*)(text?text:"");*p;p++){
        if(*p=='"'||*p=='\\'){putchar('\\');putchar(*p);}else if(*p<32)printf("\\u%04x",*p);else putchar(*p);
    }putchar('"');
}
static void disc_json(void){
    int supported=disks.get_num_images&&disks.get_image_index&&disks.set_eject_state&&disks.get_eject_state&&disks.set_image_index;
    printf("{\"supported\":%s,\"count\":%u,\"index\":%u,\"ejected\":%s}",supported?"true":"false",supported?disks.get_num_images():0,supported?disks.get_image_index():0,supported&&disks.get_eject_state()?"true":"false");
}
static void emit_properties(void){
    EVENT_LOCK();printf("{\"event\":\"properties\",\"discs\":");disc_json();printf(",\"cheatsSupported\":%s,\"typedCheats\":%s,\"options\":[",set_cheat&&reset_cheats?"true":"false",typed_cheat?"true":"false");
    for(unsigned i=0;i<option_count;i++){
        if(i){putchar(',');}
        printf("{\"key\":");json_string(option_keys[i]);printf(",\"label\":");json_string(option_labels[i]);
        printf(",\"value\":");json_string(option_values[i]);printf(",\"options\":[");
        for(unsigned j=0;j<choice_counts[i];j++){if(j)putchar(',');putchar('[');json_string(choice_values[i][j]);putchar(',');json_string(choice_labels[i][j]);putchar(']');}
        printf("]}");
    }
    printf("],\"runtime\":{\"controllerPorts\":%u,\"runaheadSupported\":%s,\"temporalSupported\":%s,\"rewindSupported\":%s,\"rewindReason\":\"%s\",\"rewind\":%s,\"runahead\":%s,\"rewindSteps\":%zu}}\n",controller_ports,runahead_supported&&eh_ra_temporal_safe()?"true":"false",temporal_supported&&eh_ra_temporal_safe()?"true":"false",*rewind_reason()?"false":"true",rewind_reason(),rewind_enabled?"true":"false",runahead_enabled&&eh_ra_temporal_safe()?"true":"false",eh_history_size());fflush(stdout);EVENT_UNLOCK();
}
static int has_input_focus(void);
static int pad_focus(void);
/* Libretro requests answered since 2026-12-08, so more engines run unchanged (docs/research/2026-12-08-core-coverage-and-android.md).
   live_av is the session's audio/video description; engines may change it while running (SET_SYSTEM_AV_INFO). */
static struct retro_system_av_info *live_av;
static char core_path[4300];
static struct retro_frame_time_callback frame_time;static double frame_time_last;
static retro_audio_buffer_status_callback_t audio_status;
static retro_perf_tick_t RETRO_CALLCONV perf_counter(void){return (retro_perf_tick_t)(now_ms()*1000.0);}
static retro_time_t RETRO_CALLCONV perf_usec(void){return (retro_time_t)(now_ms()*1000.0);}
static uint64_t RETRO_CALLCONV perf_cpu_features(void){
    uint64_t features=0;
#if (defined(__x86_64__)||defined(__i386__))&&defined(__GNUC__)
    __builtin_cpu_init();
    if(__builtin_cpu_supports("mmx"))features|=RETRO_SIMD_MMX;
    if(__builtin_cpu_supports("sse"))features|=RETRO_SIMD_SSE;
    if(__builtin_cpu_supports("sse2"))features|=RETRO_SIMD_SSE2;
    if(__builtin_cpu_supports("sse3"))features|=RETRO_SIMD_SSE3;
    if(__builtin_cpu_supports("ssse3"))features|=RETRO_SIMD_SSSE3;
    if(__builtin_cpu_supports("sse4.1"))features|=RETRO_SIMD_SSE4;
    if(__builtin_cpu_supports("sse4.2"))features|=RETRO_SIMD_SSE42;
    if(__builtin_cpu_supports("popcnt"))features|=RETRO_SIMD_POPCNT;
    if(__builtin_cpu_supports("avx"))features|=RETRO_SIMD_AVX;
    if(__builtin_cpu_supports("avx2"))features|=RETRO_SIMD_AVX2;
#elif defined(__aarch64__)
    features|=RETRO_SIMD_NEON;
#endif
    return features;
}
static void RETRO_CALLCONV perf_log(void){}
static void RETRO_CALLCONV perf_register(struct retro_perf_counter *counter){if(counter)counter->registered=true;}
static void RETRO_CALLCONV perf_start(struct retro_perf_counter *counter){if(counter){counter->call_cnt++;counter->start=perf_counter();}}
static void RETRO_CALLCONV perf_stop(struct retro_perf_counter *counter){if(counter)counter->total+=perf_counter()-counter->start;}
static void RETRO_CALLCONV led_state(int led,int state){(void)led;(void)state;}
/* Engine messages ("BIOS not found"…) go to the session log, which the launcher offers when a game fails. */
static void core_message(const char *text){if(text&&*text)fprintf(stderr,"Engine message: %.400s\n",text);}
/* Called before each emulated frame for engines that ask (SET_FRAME_TIME_CALLBACK): real time since the last frame,
   or the engine's reference time while paused, fast-forwarding or speculating ahead. */
static void report_frame_time(void){
    if(!frame_time.callback)return;
    double now=now_ms();retro_usec_t usec=frame_time.reference;
    if(!speculating&&!rewinding&&!fast_forward&&frame_time_last>0){double elapsed=(now-frame_time_last)*1000.0;if(elapsed>0&&elapsed<(double)frame_time.reference*8)usec=(retro_usec_t)elapsed;}
    if(!speculating&&!rewinding)frame_time_last=now;
    frame_time.callback(usec);
}
static int apply_av_info(const struct retro_system_av_info *next){
    if(!live_av||!next)return 0;
    const struct retro_game_geometry *g=&next->geometry;
    if(!isfinite(next->timing.fps)||next->timing.fps<1||next->timing.fps>1000||!isfinite(next->timing.sample_rate)||next->timing.sample_rate<8000||next->timing.sample_rate>192000)return 0;
    /* Frame buffers are sized when the game starts and shared with the presenter thread, so a running engine may not
       grow past them; engines that need more declare it in their first description. */
    if(!g->base_width||!g->base_height||g->base_width>frame_cap_w||g->base_height>frame_cap_h)return 0;
    struct retro_game_geometry geometry=*g;
    bound_geometry(&geometry,frame_cap_w,frame_cap_h);
    if(hw_active&&!hw_d3d&&!hw_vk&&(geometry.max_width!=live_av->geometry.max_width||geometry.max_height!=live_av->geometry.max_height)&&!eh_gl_framebuffer(geometry.max_width,geometry.max_height,hw.depth,hw.stencil))return 0;
    double rate=next->timing.sample_rate;int rate_changed=rate!=live_av->timing.sample_rate;
    live_av->geometry=geometry;live_av->timing=next->timing;
    current_geometry=geometry;atomic_store(&display_aspect,geometry.aspect_ratio);geometry_reported=1;
    if(rate_changed){
#ifdef _WIN32
        core_rate=rate;
#else
        if(show_window)eh_desktop_audio_rate(rate);
#endif
    }
#ifdef _WIN32
    if(refresh_ms>0){vsync_fits=!gpu_present&&fabs(1000.0/refresh_ms/next->timing.fps-1.0)<0.01;vsync_mode=vsync_fits&&limit_every==1;}
#endif
    fprintf(stderr,"Engine changed its picture or timing: %ux%u, %.3f fps, %.0f Hz\n",geometry.base_width,geometry.base_height,next->timing.fps,rate);
    return 1;
}
static bool rumble_callback(unsigned port,enum retro_rumble_effect effect,uint16_t strength){return !speculating&&!rewinding&&pad_focus()&&eh_pad_rumble(port,(unsigned)effect,strength);}
/* SET_CONTENT_INFO_OVERRIDE: an engine may ask for some file types in memory although it reads others itself
   (Beetle PCE: HuCards in memory, CD images by path). Extensions are kept lowercase, "|"-separated. */
static struct{char extensions[128];bool need_fullpath;} content_overrides[16];
static unsigned content_override_count;
static void store_content_overrides(const struct retro_system_content_info_override *list){
    content_override_count=0;
    for(;list&&list->extensions&&content_override_count<16;list++){
        snprintf(content_overrides[content_override_count].extensions,sizeof(content_overrides[0].extensions),"%s",list->extensions);
        for(char *c=content_overrides[content_override_count].extensions;*c;c++)*c=(char)tolower((unsigned char)*c);
        content_overrides[content_override_count++].need_fullpath=list->need_fullpath;
    }
}
static bool needs_fullpath(bool engine_default,const char *path){
    const char *dot=path?strrchr(path,'.'):NULL;const char *slash=path?strrchr(path,'/'):NULL,*back=path?strrchr(path,'\\'):NULL;
    if(!dot||(slash&&dot<slash)||(back&&dot<back))return engine_default;
    char ext[32];size_t n=0;for(const char *c=dot+1;*c&&n+1<sizeof(ext);c++)ext[n++]=(char)tolower((unsigned char)*c);ext[n]=0;
    for(unsigned i=0;i<content_override_count;i++){
        const char *list=content_overrides[i].extensions;
        for(const char *start=list;*start;){
            const char *end=strchr(start,'|');size_t len=end?(size_t)(end-start):strlen(start);
            if(len==n&&!strncmp(start,ext,n))return content_overrides[i].need_fullpath;
            if(!end)break;
            start=end+1;
        }
    }
    return engine_default;
}
/* US TurboGrafx-16 HuCards are wired with their data lines in reverse order, and some dumps keep that order. Bank 0 is
   mapped at $E000 on reset, so its last byte is the reset vector's high byte: $E0-$FF in a normal dump. When it only
   reads so with its bits mirrored, every byte is mirrored back (a 512-byte copier header is left as it is). */
static unsigned char mirrored(unsigned char b){b=(unsigned char)((b&0xF0)>>4|(b&0x0F)<<4);b=(unsigned char)((b&0xCC)>>2|(b&0x33)<<2);return (unsigned char)((b&0xAA)>>1|(b&0x55)<<1);}
static void hucard_bit_order(unsigned char *data,size_t size){
    size_t skip=size%8192==512?512:0;
    if(size<skip+8192)return;
    unsigned char high=data[skip+0x1FFF];
    if(high>=0xE0||mirrored(high)<0xE0)return;
    for(size_t i=skip;i<size;i++)data[i]=mirrored(data[i]);
    fprintf(stderr,"HuCard stored in US bit order; restored for the engine\n");
}
/* GET_GAME_INFO_EXT: the loaded content as the engine should see it. Filled just before load_game; its data is the
   player's own copy (prepared, e.g. a HuCard's bit order), kept until the game is unloaded. */
static struct retro_game_info_ext game_info_ext;
static char game_info_dir[4096],game_info_name[512],game_info_ext_name[32];
static bool game_info_ready;
static void describe_content(const char *path,const void *data,size_t size){
    memset(&game_info_ext,0,sizeof(game_info_ext));game_info_ready=false;
    if(!path||!*path)return;
    const char *slash=strrchr(path,'/'),*back=strrchr(path,'\\');const char *sep=slash>back?slash:back;
    const char *file=sep?sep+1:path;const char *dot=strrchr(file,'.');
    size_t dir_len=sep?(size_t)(sep-path):0;if(dir_len>=sizeof(game_info_dir))return;
    memcpy(game_info_dir,path,dir_len);game_info_dir[dir_len]=0;
    size_t name_len=dot?(size_t)(dot-file):strlen(file);if(name_len>=sizeof(game_info_name))return;
    memcpy(game_info_name,file,name_len);game_info_name[name_len]=0;
    size_t n=0;if(dot)for(const char *c=dot+1;*c&&n+1<sizeof(game_info_ext_name);c++)game_info_ext_name[n++]=(char)tolower((unsigned char)*c);
    game_info_ext_name[n]=0;
    game_info_ext.full_path=path;game_info_ext.dir=game_info_dir;game_info_ext.name=game_info_name;game_info_ext.ext=game_info_ext_name;
    game_info_ext.data=data;game_info_ext.size=size;game_info_ext.file_in_archive=false;game_info_ext.persistent_data=false;
    game_info_ready=true;
}
static bool environment(unsigned cmd,void *data){
    switch(cmd){
    case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:store_content_overrides(data);return true;
    case RETRO_ENVIRONMENT_GET_GAME_INFO_EXT:if(!data||!game_info_ready)return false;*(const struct retro_game_info_ext**)data=&game_info_ext;return true;
    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:if(!data)return false;disks=*(struct retro_disk_control_callback*)data;return true;
    case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:*(unsigned*)data=1;return true;
    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:{
        const struct retro_disk_control_ext_callback *d=data;if(!d)return false;
        disks.set_eject_state=d->set_eject_state;disks.get_eject_state=d->get_eject_state;disks.get_image_index=d->get_image_index;disks.set_image_index=d->set_image_index;disks.get_num_images=d->get_num_images;return true;}
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:((struct retro_log_callback*)data)->log=core_log;return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:{unsigned f=*(unsigned*)data;if(f>RETRO_PIXEL_FORMAT_RGB565)return false;pixel_format=f;return true;}
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:*(bool*)data=true;return true;
    /* Bit 0 video, bit 1 audio. Some cores read this without initializing it, so always answer. */
    case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:*(int*)data=speculating?1:3;return true;
    case RETRO_ENVIRONMENT_GET_FASTFORWARDING:*(bool*)data=fast_forward;return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:{
        const char *shared=getenv("EMUHALL_CORE_SYSTEM_DIRECTORY");
        *(const char**)data=shared&&*shared?shared:system_dir;return true;}
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:*(const char**)data=system_dir;return true;
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:*(bool*)data=options_changed!=0;if(options_changed)fprintf(stderr,"Engine options changed while playing; the engine re-reads them now\n");options_changed=0;return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:return true;
    case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS:
    case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS_2:{
        uint64_t *quirks=data;if(!quirks)return false;
        if(*quirks&RETRO_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE){*quirks|=RETRO_SERIALIZATION_QUIRK_FRONT_VARIABLE_SIZE;variable_states=1;}
        return true;
    }
    case RETRO_ENVIRONMENT_GET_LANGUAGE:*(unsigned*)data=RETRO_LANGUAGE_ENGLISH;return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:*(unsigned*)data=2;return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:{
        const struct retro_core_options_v2 *options=cmd==RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2?data:((struct retro_core_options_v2_intl*)data)->us;
        option_count=0;if(!options||!options->definitions)return false;
        const struct retro_core_option_v2_definition *v=options->definitions;
        for(;v->key&&option_count<128;v++){const char *value=v->default_value?v->default_value:v->values[0].value;if(!value)continue;
            snprintf(option_keys[option_count],128,"%s",v->key);snprintf(option_values[option_count],256,"%s",value);copy_choices(option_count,v->desc,v->values);option_count++;}
        return false; /* Defaults accepted; this host does not display option categories yet. */
    }
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:{
        const struct retro_core_option_definition *v=cmd==RETRO_ENVIRONMENT_SET_CORE_OPTIONS?data:((struct retro_core_options_intl*)data)->us;
        option_count=0;if(!v)return false;
        for(;v->key&&option_count<128;v++){const char *value=v->default_value?v->default_value:v->values[0].value;if(!value)continue;
            snprintf(option_keys[option_count],128,"%s",v->key);snprintf(option_values[option_count],256,"%s",value);copy_choices(option_count,v->desc,v->values);option_count++;}return true;
    }
    case RETRO_ENVIRONMENT_SET_VARIABLES:{const struct retro_variable *v=data;option_count=0;for(;v&&v->key&&option_count<128;v++){
        const char *p=v->value?strstr(v->value,"; "):NULL;if(!p)continue;p+=2;size_t n=strcspn(p,"|");if(n>=256)n=255;
        snprintf(option_keys[option_count],128,"%s",v->key);memcpy(option_values[option_count],p,n);option_values[option_count][n]=0;
        snprintf(option_labels[option_count],256,"%s",v->value);char *semi=strchr(option_labels[option_count],';');if(semi)*semi=0;
        choice_counts[option_count]=0;
        while(*p&&choice_counts[option_count]<128){unsigned j=choice_counts[option_count]++;size_t length=strcspn(p,"|");if(length>255)length=255;
            memcpy(choice_values[option_count][j],p,length);choice_values[option_count][j][length]=0;snprintf(choice_labels[option_count][j],256,"%s",choice_values[option_count][j]);p+=strcspn(p,"|");if(*p)p++;}
        option_count++;}return true;}
    case RETRO_ENVIRONMENT_GET_VARIABLE:{struct retro_variable *v=data;if(!v||!v->key)return false;v->value=NULL;int index=-1;
        for(unsigned i=0;i<option_count;i++)if(!strcmp(v->key,option_keys[i])){index=(int)i;v->value=option_values[i];break;}
        for(unsigned i=0;i<override_count;i++)if(!strcmp(v->key,override_keys[i])){v->value=override_values[i];break;}
        if(!v->value)return false;
        /* Hardcore achievements: a forbidden choice (cheat device, forced region...) is replaced by the first allowed one. */
        if(index>=0&&!eh_ra_setting_allowed(v->key,v->value))for(unsigned j=0;j<choice_counts[index];j++)
            if(eh_ra_setting_allowed(v->key,choice_values[index][j])){fprintf(stderr,"Hardcore achievements: engine option %s uses %s instead of %s\n",v->key,choice_values[index][j],v->value);v->value=choice_values[index][j];break;}
        return true;}
    case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:if(!data)return false;((struct retro_rumble_interface*)data)->set_rumble_state=rumble_callback;return true;
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:return true;
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:{
        if(!data)return false;
        const struct retro_controller_info *ports=(const struct retro_controller_info*)data;unsigned count=0;
        for(unsigned i=0;i<4&&ports[i].types&&ports[i].num_types;i++){
            unsigned selected=RETRO_DEVICE_NONE,dualshock=RETRO_DEVICE_NONE;
            for(unsigned j=0;j<ports[i].num_types&&j<64;j++){
                unsigned type=ports[i].types[j].id;const char *desc=ports[i].types[j].desc;
                /* A DualShock keeps digital games working (the engine switches analog mode on per game, or the player
                   toggles it like the real Analog button) while a plain pad would ignore the sticks entirely. */
                if(desc&&(strstr(desc,"DualShock")||strstr(desc,"dualshock"))&&((type&RETRO_DEVICE_MASK)==RETRO_DEVICE_ANALOG||(type&RETRO_DEVICE_MASK)==RETRO_DEVICE_JOYPAD))dualshock=type;
                if(type==RETRO_DEVICE_JOYPAD){selected=type;continue;}
                if(selected==RETRO_DEVICE_NONE&&(type&RETRO_DEVICE_MASK)==RETRO_DEVICE_JOYPAD)selected=type;
            }
            controller_devices[i]=dualshock!=RETRO_DEVICE_NONE?dualshock:selected;count++;
        }
        if(count)controller_ports=count;
        return true;
    }
    case RETRO_ENVIRONMENT_SET_GEOMETRY:{
        struct retro_game_geometry *g=data;
        if(!g||!g->base_width||!g->base_height||g->base_width>frame_cap_w||g->base_height>frame_cap_h||g->max_width<g->base_width||g->max_height<g->base_height||g->max_width>8192||g->max_height>8192)return false;
        /* The picture only ever grows: a PS2 game going from a 512-wide menu to a 640-wide screen, then back, kept a
           512-wide buffer and every later 640-wide frame failed (2026-12-11). */
        if(hw_active&&!hw_d3d&&!hw_vk&&geometry_reported&&!eh_gl_fit(g->base_width,g->base_height,hw.depth,hw.stencil))return false;
        current_geometry=*g;atomic_store(&display_aspect,g->aspect_ratio);geometry_reported=1;return true;
    }
    case RETRO_ENVIRONMENT_SHUTDOWN:quit=1;return true;
    case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:eh_ra_memory_map(data);return true;
    /* Android has only OpenGL ES; engines that ask first (Dolphin, Citra) then request it instead of desktop OpenGL. */
#ifdef __ANDROID__
    /* PPSSPP knows only the plain ES 3 name; with the versioned one its "auto" quietly draws in software. */
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:*(unsigned*)data=!strcmp(engine_name,"PPSSPP")?RETRO_HW_CONTEXT_OPENGLES3:RETRO_HW_CONTEXT_OPENGLES_VERSION;return true;
#else
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:*(unsigned*)data=RETRO_HW_CONTEXT_OPENGL_CORE;return true;
#endif
    case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
        if(!data||(!hw_d3d&&!hw_vk)){return false;}
        *(const void**)data=hw_vk?eh_vk_interface():eh_d3d_interface();return *(const void**)data!=NULL;
    /* Context negotiation: version 1 for Vulkan; none for Direct3D, whose version-1 interfaces need no locking here. */
    case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:{
        struct retro_hw_render_context_negotiation_interface *n=data;if(!n)return false;
        n->interface_version=n->interface_type==RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN?1:0;return true;
    }
    case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:{
        const struct retro_hw_render_context_negotiation_interface *n=data;
        if(!n||n->interface_type!=RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN)return false;
        eh_vk_set_negotiation(n);return true;
    }
    case RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT:return true; /* The player never draws in the engine's context. */
    case RETRO_ENVIRONMENT_SET_HW_RENDER:{
        struct retro_hw_render_callback *cb=data;if(!cb)return false;
        if(cb->context_type==RETRO_HW_CONTEXT_VULKAN){
            /* Vulkan (vkhost.c): the device is made once the game is loaded, through the engine's negotiation. */
            if(hw_active&&!hw_vk)return false;
            hw_renderer_error=NULL;cb->get_current_framebuffer=hw_framebuffer;cb->get_proc_address=NULL;hw=*cb;hw_active=1;hw_vk=1;return true;
        }
        if(cb->context_type==RETRO_HW_CONTEXT_D3D11||cb->context_type==RETRO_HW_CONTEXT_D3D12){
            /* Direct3D (Windows): the engine draws with our device; frames are copied back like OpenGL's. */
            if(hw_active&&hw_d3d!=cb->context_type)return false;
            if(!hw_active&&!eh_d3d_create(cb->context_type)){hw_renderer_error="Direct3D is not available on this graphics card. Choose OpenGL or Software in the game's console options.";return false;}
            hw_renderer_error=NULL;cb->get_current_framebuffer=hw_framebuffer;cb->get_proc_address=NULL;hw=*cb;hw_active=1;hw_d3d=cb->context_type;return true;
        }
#ifdef __ANDROID__
        /* Android: OpenGL ES only. An ES 3 context also serves engines written for ES 2. */
        if(cb->context_type!=RETRO_HW_CONTEXT_OPENGLES2&&cb->context_type!=RETRO_HW_CONTEXT_OPENGLES3&&cb->context_type!=RETRO_HW_CONTEXT_OPENGLES_VERSION){hw_renderer_error="This renderer is unavailable on Android. Choose OpenGL ES or Software in the game's console options.";return false;}
        {unsigned es_major=cb->context_type==RETRO_HW_CONTEXT_OPENGLES_VERSION?cb->version_major:3,es_minor=cb->context_type==RETRO_HW_CONTEXT_OPENGLES_VERSION?cb->version_minor:0;
         if(es_major<3){es_major=3;es_minor=0;}
         if(!hw_active&&!eh_gl_create(0,es_major,es_minor))return false;}
        hw_renderer_error=NULL;cb->get_current_framebuffer=hw_framebuffer;cb->get_proc_address=eh_gl_proc;hw=*cb;hw_active=1;return true;
#endif
        int core_profile=cb->context_type==RETRO_HW_CONTEXT_OPENGL_CORE;
        if(!core_profile&&cb->context_type!=RETRO_HW_CONTEXT_OPENGL){hw_renderer_error="This renderer is unavailable in EmuHall. Choose OpenGL" WINDOWS_RENDERERS " in the game's console options.";return false;}
        if(!hw_active&&!eh_gl_create(core_profile,core_profile?cb->version_major:2,core_profile?cb->version_minor:0))return false;
        hw_renderer_error=NULL;cb->get_current_framebuffer=hw_framebuffer;cb->get_proc_address=eh_gl_proc;hw=*cb;hw_active=1;return true;
    }
    /* Before the game is loaded there is no session description yet: the engine's first one is read after load_game. */
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:return live_av?apply_av_info(data)!=0:data!=NULL;
    case RETRO_ENVIRONMENT_GET_PERF_INTERFACE:{
        struct retro_perf_callback *perf=data;if(!perf)return false;
        perf->get_time_usec=perf_usec;perf->get_cpu_features=perf_cpu_features;perf->get_perf_counter=perf_counter;
        perf->perf_register=perf_register;perf->perf_start=perf_start;perf->perf_stop=perf_stop;perf->perf_log=perf_log;return true;
    }
    case RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK:{
        const struct retro_frame_time_callback *callback=data;if(!callback)return false;
        frame_time=*callback;if(frame_time.reference<=0)frame_time.reference=16667;frame_time_last=0;return true;
    }
    case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:{
        const struct retro_audio_buffer_status_callback *callback=data;audio_status=callback?callback->callback:NULL;return true;
    }
    case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:return true; /* EmuHall keeps about 96 ms queued, above what engines ask. */
    case RETRO_ENVIRONMENT_GET_INPUT_DEVICE_CAPABILITIES:if(!data)return false;
        *(uint64_t*)data=(1u<<RETRO_DEVICE_JOYPAD)|(1u<<RETRO_DEVICE_ANALOG)|(1u<<RETRO_DEVICE_POINTER)|(1u<<RETRO_DEVICE_MOUSE);return true;
    case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:{
        if(!data){return false;}
        const char *shared=getenv("EMUHALL_CORE_SYSTEM_DIRECTORY");
        *(const char**)data=shared&&*shared?shared:system_dir;return true;}
    case RETRO_ENVIRONMENT_GET_LIBRETRO_PATH:if(!data||!*core_path)return false;*(const char**)data=core_path;return true;
    case RETRO_ENVIRONMENT_SET_MESSAGE:{const struct retro_message *message=data;if(message)core_message(message->msg);return true;}
    case RETRO_ENVIRONMENT_SET_MESSAGE_EXT:{const struct retro_message_ext *message=data;if(message)core_message(message->msg);return true;}
    case RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION:if(!data)return false;*(unsigned*)data=1;return true;
    case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
    case RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS:
    case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO: /* Accepted; EmuHall starts every game as a single piece of content. */
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:return true;
    case RETRO_ENVIRONMENT_SET_VARIABLE:{
        const struct retro_variable *v=data;if(!v)return true;
        if(!v->key||!v->value||!*v->value)return false;
        for(unsigned i=0;i<option_count;i++){
            if(strcmp(v->key,option_keys[i]))continue;
            int allowed=choice_counts[i]==0;for(unsigned j=0;j<choice_counts[i]&&!allowed;j++)allowed=!strcmp(choice_values[i][j],v->value);
            if(!allowed)return false;
            snprintf(option_values[i],256,"%s",v->value);return true;
        }
        return false;
    }
    case RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE:{
        if(!data){return false;}
        float hz=live_av?(float)live_av->timing.fps:60.0f;
#ifdef _WIN32
        if(refresh_ms>0)hz=(float)(1000.0/refresh_ms);
#endif
        *(float*)data=hz;return true;}
    case RETRO_ENVIRONMENT_GET_THROTTLE_STATE:{
        struct retro_throttle_state *state=data;if(!state)return false;
        if(paused){state->mode=RETRO_THROTTLE_FRAME_STEPPING;state->rate=0;}
        else if(fast_forward){state->mode=RETRO_THROTTLE_FAST_FORWARD;state->rate=live_av?(float)(live_av->timing.fps*fast_forward_speed/100.0):0;}
        else{state->mode=RETRO_THROTTLE_NONE;state->rate=live_av?(float)live_av->timing.fps:0;}
        return true;}
    case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:if(!data)return false;
        *(int*)data=speculating?RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE:RETRO_SAVESTATE_CONTEXT_NORMAL;return true;
    case RETRO_ENVIRONMENT_GET_JIT_CAPABLE:if(!data)return false;*(bool*)data=true;return true;
    case RETRO_ENVIRONMENT_GET_LED_INTERFACE:{struct retro_led_interface *led=data;if(!led)return false;led->set_led_state=led_state;return true;}
    default:return false;
    }
}
/* A frame the engine drew on the graphics card: shown there (gpu_present) or read back into the frame buffer. */
static int vk_pending;static unsigned vk_pending_w,vk_pending_h;
#ifndef _WIN32
/* Linux and Android: an OpenGL or Vulkan engine's frames stay on the graphics card (gpu_share) and the window draws them. The
   newest is shared_frame while frame_on_gpu is set; picture_fetch brings its pixels into the frame buffer for what
   needs them (the pause menu's picture, state previews, the loading card). */
static int gpu_share,frame_on_gpu;static eh_shared_frame shared_frame;
static void picture_fetch(void){
    unsigned w=0,h=0;if(!frame_on_gpu)return;
    if(hw_vk?eh_vk_capture(framebuffer,&w,&h):eh_gl_capture(framebuffer,&w,&h)){frame_width=w;frame_height=h;}
}
#else
static void picture_fetch(void){}
#endif
static void hw_frame(unsigned width,unsigned height){
    if(!hw_active)return;
    if(gpu_present){
        if(width&&height&&width<=frame_cap_w&&height<=frame_cap_h&&gpu_frame(width,height)<0){callback_error="Graphics presentation failed; see renderer details above";fault=1;quit=1;}
        return;
    }
    /* A frame larger than the engine declared: grow the picture, so the next ones fit (this one is skipped). */
    if(!hw_vk&&!hw_d3d&&width&&height&&width<=4096&&height<=4096)eh_gl_fit(width,height,hw.depth,hw.stencil);
#ifndef _WIN32
    if(gpu_share&&width&&height&&width<=frame_cap_w&&height<=frame_cap_h){
        if(!hw_vk)eh_desktop_share_unused(&shared_frame); /* eh_vk_share does it itself, once there is a new picture */
        int shared=hw_vk?eh_vk_share(width,height,&shared_frame):eh_gl_share(width,height,hw.bottom_left_origin,&shared_frame);
        if(!shared&&hw_vk)return; /* no new picture this time */
        if(shared>0){
            frame_width=width;frame_height=height;frame_on_gpu=1;frame_ready=1;if(!speculating&&!rewinding)video_frames++;return;
        }
        eh_desktop_share_unused(&shared_frame);
        gpu_share=0;frame_on_gpu=0;fprintf(stderr,"The engine's picture could not be shared with the window; frames are read back\n");
    }
#endif
    /* A frame drawn by the graphics card: read it back into the frame buffer every other engine uses. */
    /* The copy runs one frame behind, so the CPU never waits for the graphics card. */
    unsigned w=0,h=0;int got=width&&height&&width<=frame_cap_w&&height<=frame_cap_h?(hw_vk?eh_vk_read(width,height,framebuffer,&w,&h):hw_d3d?eh_d3d_read(width,height,framebuffer,&w,&h):eh_gl_read(width,height,hw.bottom_left_origin,framebuffer,&w,&h)):-1;
    /* A frame the graphics card could not hand back (a read-back that failed while Android moved the app's surface,
       a frame larger than the engine declared) is skipped; only a run of them ends the game, with the reason. One
       failed read-back used to end an N64 game with "Engine returned invalid callback data" (2026-12-10). */
    static unsigned read_failures;
    if(got<0){
        static char reason[160];
        if(!read_failures)fprintf(stderr,"Graphics read-back failed for a %ux%u frame (picture limit %ux%u); skipping it\n",width,height,frame_cap_w,frame_cap_h);
        if(++read_failures>=120){snprintf(reason,sizeof(reason),"The graphics card stopped returning this engine's %ux%u picture",width,height);callback_error=reason;fault=1;quit=1;}
        return;
    }
    read_failures=0;
    if(!got)return;
    frame_width=w;frame_height=h;
    for(size_t i=0,n=(size_t)w*h;i<n;i+=97)if(!speculating&&!rewinding)frame_hash=(frame_hash^framebuffer[i])*16777619u; /* Sampled. */
    if(!speculating&&!rewinding)video_frames++;
    frame_ready=1;
#ifndef _WIN32
    frame_on_gpu=0;
#endif
}
/* One engine frame; a Vulkan picture it delivered is taken once its drawing has been submitted. */
static void (RETRO_CALLCONV *engine_run)(void); /* the engine's retro_run, set once it is loaded */
static void RETRO_CALLCONV run_engine(void){
    vk_pending=0;
    engine_run();
    if(vk_pending){vk_pending=0;hw_frame(vk_pending_w,vk_pending_h);}
}
/* One row of an engine's picture as 0x00RRGGBB. Plain loops, one a format, that compilers turn into vector code. The
   multiplications give exactly x*255/31 and x*255/63 (rounded down) for every 5 and 6 bit value. */
static void row_xrgb8888(uint32_t *restrict out,const uint8_t *restrict in,unsigned width){
    for(unsigned x=0;x<width;x++){uint32_t v;memcpy(&v,in+(size_t)x*4,4);out[x]=v&0xffffffu;}
}
static void row_rgb565(uint32_t *restrict out,const uint8_t *restrict in,unsigned width){
    for(unsigned x=0;x<width;x++){uint16_t v;memcpy(&v,in+(size_t)x*2,2);uint32_t p=v;
        out[x]=((((p>>11)&31)*1053u>>7)<<16)|((((p>>5)&63)*4145u>>10)<<8)|((p&31)*1053u>>7);}
}
static void row_rgb1555(uint32_t *restrict out,const uint8_t *restrict in,unsigned width){
    for(unsigned x=0;x<width;x++){uint16_t v;memcpy(&v,in+(size_t)x*2,2);uint32_t p=v;
        out[x]=((((p>>10)&31)*1053u>>7)<<16)|((((p>>5)&31)*1053u>>7)<<8)|((p&31)*1053u>>7);}
}
static void video(const void *data,unsigned width,unsigned height,size_t pitch){
    /* Duplicate of the previous frame: show it again, so pacing stays one frame per frame. */
    if(!data){
        if(video_frames)frame_ready=1;
        return;
    }
    size_t bpp=pixel_format==RETRO_PIXEL_FORMAT_XRGB8888?4:2;
    /* An empty hardware frame while the engine's output starts (the PS2 engine's first frame on OpenGL is 0x0): nothing
       to show yet. It ended the game whenever it arrived. */
    if(data==RETRO_HW_FRAME_BUFFER_VALID&&hw_active&&(!width||!height)){
        if(video_frames)frame_ready=1;
        return;
    }
    if(data==RETRO_HW_FRAME_BUFFER_VALID&&hw_active&&hw_vk){
        /* Vulkan engines may submit the frame's drawing only after this call returns (Azahar: set_image, this
           callback, then its submit), as RetroArch uses the image after the engine's frame: the copy or presentation
           waits until then (run_engine), or it shows a half-drawn picture. */
        vk_pending=1;vk_pending_w=width;vk_pending_h=height;
        return;
    }
    if(data==RETRO_HW_FRAME_BUFFER_VALID&&hw_active){hw_frame(width,height);return;}
    if(data==RETRO_HW_FRAME_BUFFER_VALID||!width||!height||width>frame_cap_w||height>frame_cap_h||pitch<width*bpp||pitch>1024*1024){
        static char reason[200];
        snprintf(reason,sizeof(reason),"The engine sent an unusable picture: %s%ux%u, %zu bytes a row (limit %ux%u)",data==RETRO_HW_FRAME_BUFFER_VALID?"a graphics-card frame without a graphics context, ":"",width,height,pitch,frame_cap_w,frame_cap_h);
        callback_error=reason;fault=1;quit=1;return;}
    frame_width=width;frame_height=height;
    void (*convert)(uint32_t *restrict,const uint8_t *restrict,unsigned)=bpp==4?row_xrgb8888:pixel_format==RETRO_PIXEL_FORMAT_RGB565?row_rgb565:row_rgb1555;
    for(unsigned y=0;y<height;y++)convert(framebuffer+(size_t)y*width,(const uint8_t*)data+y*pitch,width);
    /* The checksum compares two players' pictures online, and runs without a window (tests). Nothing reads it in an
       ordinary game, where it cost a multiplication a pixel that no compiler can do in parallel. */
    if(!speculating&&!rewinding&&(!show_window||netplay_active))for(size_t i=0,n=(size_t)width*height;i<n;i++)frame_hash=(frame_hash^framebuffer[i])*16777619u;
    if(!speculating&&!rewinding)video_frames++;
    frame_ready=1;
#ifndef _WIN32
    frame_on_gpu=0;
#endif
}
#ifdef _WIN32
static void ring_put(int16_t l,int16_t r){if(ring_count>=RING_FRAMES)return;size_t i=(ring_read+ring_count)%RING_FRAMES;audio_ring[i*2]=l;audio_ring[i*2+1]=r;ring_count++;}
/* Moves whole blocks from the ring to free waveOut headers, in order. */
static double now_ms(void);
/* Evidence for choppy sound in the session log. A gap is a moment the sound card had nothing left to play; it is noticed
   at the next write, so its length is a lower bound. */
static unsigned window_gaps,window_frames;static double window_start,window_gap_ms,gap_started,queue_min=1e9,queue_max;
static void audio_submit(void){double started=now_ms();
    if(frames_submitted&&!gap_started&&!fast_forward&&!rewinding&&!paused&&!audio_priming){
        int playing=0;for(unsigned k=0;k<BLOCKS;k++)if(audio_headers[k].dwFlags&WHDR_INQUEUE){playing=1;break;}
        if(!playing){gap_started=started;audio_gaps++;window_gaps++;}
    }
    uint64_t before=frames_submitted;
    for(unsigned k=0;k<BLOCKS&&ring_count>=BLOCK_FRAMES;k++){
        WAVEHDR *h=&audio_headers[k];if(h->dwFlags&WHDR_INQUEUE)continue;
        for(unsigned i=0;i<BLOCK_FRAMES;i++){size_t j=(ring_read+i)%RING_FRAMES;audio_blocks[k][i*2]=audio_ring[j*2];audio_blocks[k][i*2+1]=audio_ring[j*2+1];}
        ring_read=(ring_read+BLOCK_FRAMES)%RING_FRAMES;ring_count-=BLOCK_FRAMES;
        /* Reuse prepared fixed buffers. Locking/unlocking driver memory for
           every 5 ms block added work and jitter under the audio lock. */
        MMRESULT result=waveOutWrite(wave,h,sizeof(*h));
        if(result!=MMSYSERR_NOERROR){fprintf(stderr,"Audio output submission failed (%u)\n",(unsigned)result);callback_error="Audio output submission failed";fault=1;quit=1;return;}
        frames_submitted+=BLOCK_FRAMES;
    }
    if(gap_started&&frames_submitted>before){window_gap_ms+=now_ms()-gap_started;gap_started=0;}
    /* PS2 startup/state restoration can compile shaders for hundreds of ms.
       Start its device clock only after a normal queue is ready, rather than
       playing tiny BIOS fragments followed by repeated empty-buffer gaps. */
    if(audio_priming&&!paused&&frames_submitted*1000.0/OUT_RATE>=(max_pending==1?64.0:AUDIO_TARGET_MS)){
        MMRESULT result=waveOutRestart(wave);
        if(result!=MMSYSERR_NOERROR){callback_error="Audio output could not start";fault=1;quit=1;return;}
        audio_priming=0;
        if(getenv("EMUHALL_AUDIO_DIAGNOSTICS"))fprintf(stderr,"Audio: playback started with %.0f ms buffered\n",frames_submitted*1000.0/OUT_RATE);
    }
    audio_api_total_ms+=now_ms()-started;
}
/* Every 5 s with gaps or slow emulation: how many, how long silent, and whether emulation kept up. */
static void audio_window(double fps){
    /* Speed from the sound produced, not frames run: an engine may emulate two console frames in one (PCEE2 skips
       presenting duplicates), and every emulated second makes a second of sound. */
    static size_t window_audio;(void)fps;
    double now=now_ms();if(!window_start){window_start=now;window_frames=0;window_audio=audio_frames;return;}
    window_frames++;double elapsed=now-window_start;if(elapsed<5000)return;
    double speed=core_rate>0?(double)(audio_frames-window_audio)/core_rate*1000.0/elapsed*100.0:0.0;window_audio=audio_frames;
    if((window_gaps||speed<97.0||getenv("EMUHALL_AUDIO_DIAGNOSTICS"))&&!fast_forward&&!paused)fprintf(stderr,"Audio: %u gaps (at least %.0f ms silent) in %.0f s; emulation at %.0f%% of full speed; sound queue %.0f-%.0f ms; sound at %.0f%% tempo; core work %.0f%% of guest budget\n",
        window_gaps,window_gap_ms,elapsed/1000.0,speed,queue_min<1e9?queue_min:0.0,queue_max,audio_tempo*100.0,audio_work_ratio*100.0);
    window_start=now;window_frames=0;window_gaps=0;window_gap_ms=0;queue_min=1e9;queue_max=0;
}
/* Pause duration is not emulation work and must not pollute the next speed window. */
static void audio_reset_window(void){window_start=0;window_frames=0;window_gaps=0;window_gap_ms=0;queue_min=1e9;queue_max=0;}
static void audio_reprime(void){
    if(!wave||!audio_prime_enabled)return;
    EnterCriticalSection(&audio_lock);
    waveOutReset(wave);audio_priming=waveOutPause(wave)==MMSYSERR_NOERROR;
    ring_count=ring_read=0;frames_submitted=position_base=last_position=0;gap_started=0;
    resample_pos=0;eh_stretch_reset();audio_tempo=1.0;
    LeaveCriticalSection(&audio_lock);audio_reset_window();
}
/* Forgets the sound not heard yet: the game jumped to another moment. */
static void audio_flush(void){
    if(!wave)return;
    if(audio_prime_enabled){audio_reprime();return;}
    EnterCriticalSection(&audio_lock);
    waveOutReset(wave);ring_count=ring_read=0;frames_submitted=position_base=last_position=0;gap_started=0;resample_pos=0;eh_stretch_reset();audio_tempo=1.0;
    LeaveCriticalSection(&audio_lock);audio_reset_window();
}
/* Milliseconds of sound written but not yet heard, from the device's own play position. */
static double audio_queued_ms(void){
    MMTIME t;memset(&t,0,sizeof(t));t.wType=TIME_SAMPLES;waveOutGetPosition(wave,&t,sizeof(t));
    uint32_t p=t.wType==TIME_SAMPLES?t.u.sample:t.wType==TIME_BYTES?t.u.cb/4:0;
    if(p<last_position){position_base+=(uint64_t)1<<32;}
    last_position=p;
    uint64_t played=position_base+p,queued=frames_submitted>played?frames_submitted-played:0;
    return (double)(queued+ring_count)*1000.0/OUT_RATE;
}
#endif
#ifdef _WIN32
static DWORD WINAPI audio_loop(LPVOID unused){
    (void)unused;SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_HIGHEST);
    /* MMCSS registration belongs to the thread doing the work: registering
       the emulation thread as Games does not prioritize audio submissions.
       Keep the ordinary priority fallback when the service is unavailable. */
    typedef HANDLE (WINAPI *AudioTaskFn)(LPCWSTR,LPDWORD);
    typedef BOOL (WINAPI *AudioRevertFn)(HANDLE);
    HMODULE avrt=LoadLibraryExW(L"avrt.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    HANDLE task=NULL;AudioRevertFn revert=NULL;
    if(avrt){
        FARPROC set_symbol=GetProcAddress(avrt,"AvSetMmThreadCharacteristicsW");
        FARPROC revert_symbol=GetProcAddress(avrt,"AvRevertMmThreadCharacteristics");
        if(set_symbol&&revert_symbol){AudioTaskFn set_task;memcpy(&set_task,&set_symbol,sizeof(set_task));memcpy(&revert,&revert_symbol,sizeof(revert));DWORD index=0;task=set_task(L"Audio",&index);}
    }
    if(getenv("EMUHALL_AUDIO_DIAGNOSTICS"))fprintf(stderr,"Audio scheduling: %s\n",task?"MMCSS Audio":"thread-priority fallback");
    while(!audio_stop){
        WaitForSingleObject(audio_wake,4);
        EnterCriticalSection(&audio_lock);audio_submit();LeaveCriticalSection(&audio_lock);
    }
    if(task&&revert)revert(task);
    if(avrt)FreeLibrary(avrt);
    return 0;
}
#endif
static int settling; /* finishing a battery save before closing (settle_save): no sound, no input */
static size_t audio_batch(const int16_t *data,size_t frames){
    if(speculating||settling||rewinding)return frames;
    if(!data||frames>1024*1024){callback_error="The engine sent unusable sound data";fault=1;quit=1;return 0;}
    audio_frames+=frames;
#ifdef _WIN32
    if(wave&&(!fast_forward||!fast_forward_mute)){
        /* Linear resampling; rate_ratio nudges the output rate by at most 0.5% to hold the queue at its target. */
        double speed=fast_forward?fast_forward_speed/100.0:1.0;
        double step=core_rate*speed/(OUT_RATE*(fast_forward?1.0:rate_ratio));
        EnterCriticalSection(&audio_lock);
        for(size_t i=0;i<frames;i++){int16_t l=audio_muted?0:eh_audio_scale(data[i*2],audio_volume),r=audio_muted?0:eh_audio_scale(data[i*2+1],audio_volume);
            while(resample_pos<1.0){eh_stretch_push((int16_t)(prev_l+(l-prev_l)*resample_pos),(int16_t)(prev_r+(r-prev_r)*resample_pos),fast_forward?1.0:audio_tempo,ring_put);resample_pos+=step;}
            resample_pos-=1.0;prev_l=l;prev_r=r;}
        LeaveCriticalSection(&audio_lock);
        SetEvent(audio_wake);
    }
#else
    if(show_window)eh_desktop_audio(data,frames,audio_volume,audio_muted||(fast_forward&&fast_forward_mute));
#endif
    return frames;
}
static void audio_sample(int16_t l,int16_t r){int16_t data[2]={l,r};audio_batch(data,1);}
/* The engine's functions are the player's locals (FUNCTIONS(DECLARE) in run_core): passed in. */
static void settle_save(void (RETRO_CALLCONV *run)(void),void *(RETRO_CALLCONV *memory_data)(unsigned),size_t (RETRO_CALLCONV *memory_size)(unsigned)){
    size_t size=memory_size(RETRO_MEMORY_SAVE_RAM);const uint8_t *memory=memory_data(RETRO_MEMORY_SAVE_RAM);
    if(!size||!memory||size>16*1024*1024)return;
    uint8_t *seen=malloc(size);if(!seen)return;
    memcpy(seen,memory,size);
    double start=now_ms(),still_since=start;int changed=0;
    /* Settling must never cost the save: a picture that can't be read back any more (Android took the window away)
       or another callback complaint ends it, and the close goes on as it would have without it. */
    const char *error_before=callback_error;
    /* Like run-ahead's frames: no sound, no statistics, no rumble, and the frame clock does not move. */
    settling=1;speculating=1;
    while(now_ms()-start<3000&&now_ms()-still_since<500&&!fault){
        heartbeat++;run();
        memory=memory_data(RETRO_MEMORY_SAVE_RAM);
        if(!memory||memory_size(RETRO_MEMORY_SAVE_RAM)!=size)break;
        if(memcmp(seen,memory,size)){memcpy(seen,memory,size);still_since=now_ms();changed=1;}
    }
    settling=0;speculating=0;
    if(fault){fault=0;callback_error=error_before;fprintf(stderr,"Stopped finishing the save: the engine reported a problem\n");}
    if(changed)fprintf(stderr,"The game was still writing its save when it closed; waited %.0f ms for it to finish\n",now_ms()-start);
    free(seen);
}
#ifdef _WIN32
/* melonDS declares the screens' layout through its core options. R3 cycles that declared sequence.
   Keep the gesture exclusion in the same coordinate space as pointer_state(), including letterboxing.
   Rotation is deliberately unsupported by this renderer; those layouts remain a vertical pair. */
static int nds_pointer_layout,nds_cycle_down;
static unsigned nds_layout_index;
static unsigned nds_layout_count(void){unsigned n=(unsigned)atoi(core_option("melonds_number_of_screen_layouts","2"));return n>=1&&n<=8?n:2;}
static const char *nds_layout(unsigned layout_index){
    static const char *defaults[]={"top-bottom","left-right","largescreen-top","largescreen-bottom","hybrid-top","hybrid-bottom","top","bottom"};
    char key[40];unsigned index=layout_index%nds_layout_count();snprintf(key,sizeof(key),"melonds_screen_layout%u",index+1);
    return core_option(key,defaults[index]);
}
/* "set detach-bottom on": the DS bottom (touch) screen in a window of its own, for example on another monitor. The
   engine keeps drawing both screens stacked with no gap (the launcher chooses that layout first); the game window
   shows the top half, this one the bottom half, and the mouse on it is the stylus. */
static HWND bottom_window;static volatile LONG detach_bottom,bottom_view_x,bottom_view_y,bottom_view_w,bottom_view_h;
static int split_frame(unsigned layout_index){return detach_bottom&&bottom_window&&nds_pointer_layout&&!strcmp(nds_layout(layout_index),"top-bottom");}
static int in_screen(double x,double y,double left,double top,double width,double height){return x>=left&&y>=top&&x<left+width&&y<top+height;}
static int nds_touch_at(int client_x,int client_y){
    LONG width=view_w,height=view_h;if(!nds_pointer_layout||width<=0||height<=0)return 0;
    if(split_frame((unsigned)view_nds_layout))return 0; /* The touch screen is in its own window. */
    double x=(double)(client_x-view_x)/width,y=(double)(client_y-view_y)/height;
    if(x<0||y<0||x>=1||y>=1)return 0;
    const char *layout=nds_layout((unsigned)view_nds_layout);
    double gap=atoi(core_option("melonds_screen_gap","0")),scale=atoi(core_option("melonds_secondary_screen_scale","100"))/100.0;
    if(gap<0||gap>126)gap=0;
    if(scale<0.5||scale>1)scale=1;
    double bw=256,bh=384+gap,tx=0,ty=192+gap,tw=256,th=192;
    if(!strcmp(layout,"top"))return 0;
    if(!strcmp(layout,"bottom"))return 1;
    if(!strcmp(layout,"left-right")||!strcmp(layout,"right-left")){
        bw=512;bh=192;tx=!strcmp(layout,"left-right")?256:0;ty=0;
    }else if(strstr(layout,"largescreen")||strstr(layout,"hybrid")){
        unsigned ratio=(unsigned)atoi(core_option("melonds_hybrid_ratio","2"));if(ratio<2||ratio>3)ratio=2;
        int flipped=!strncmp(layout,"flipped-",8),large_touch=strstr(layout,"bottom")!=NULL,hybrid=strstr(layout,"hybrid")!=NULL;
        bw=256*(ratio+1);bh=192*ratio;tx=flipped?0:256*ratio;ty=hybrid?192*(ratio-1):192*(ratio-1)/2.0;
        if(large_touch){
            double large_x=flipped?256:0;
            if(in_screen(x*bw,y*bh,large_x,0,256*ratio,192*ratio))return 1;
            if(!hybrid||!strcmp(core_option("melonds_hybrid_small_screen","both"),"one"))return 0;
        }
    }else if(!strcmp(layout,"bottom-top")){
        bh=192+gap+192*scale;tx=ty=0;
    }else if(!strcmp(layout,"top-bottom")){
        bh=192+gap+192*scale;tw=256*scale;th=192*scale;tx=(256-tw)/2;
    }else return 1; /* Unknown DS layout: preserve touch input until its geometry is known. */
    return in_screen(x*bw,y*bh,tx,ty,tw,th);
}
/* Input counts while the person is using EmuHall: any window of the launcher's process or of this player is in
   front. (Comparing against one exact window was too strict: the launcher's web view and its popups are other
   windows of the same program.) Changes are written to the session log. */
static int has_input_focus(void){
    if(!show_window||paused||!window)return 0;
    static DWORD launcher_pid;static HWND last_front;static int last_answer=-1;
    if(!launcher_pid&&embedded)GetWindowThreadProcessId(parent_window,&launcher_pid);
    HWND front=GetForegroundWindow();DWORD pid=0;if(front)GetWindowThreadProcessId(front,&pid);
    int answer=front==window||front==parent_window||(pid&&(pid==GetCurrentProcessId()||(embedded&&pid==launcher_pid)));
    if(answer!=last_answer||(!answer&&front!=last_front)){
        wchar_t cls[64]=L"";if(front)GetClassNameW(front,cls,64);
        fprintf(stderr,"Input %s (window in front: %ls)\n",answer?"on":"off: another program is in front",cls);
        last_answer=answer;last_front=front;}
    return answer;
}
#else
static int has_input_focus(void){return show_window&&!paused&&eh_desktop_focus();}
#endif
/* "set background on": controllers keep playing while another window is in front. The keyboard never does, so typing
   elsewhere cannot press game buttons. */
static int background_input;
static int pad_focus(void){return has_input_focus()||(background_input&&show_window&&!paused);}
static int physical_key(int code){
#ifdef _WIN32
    return code&&(GetAsyncKeyState(code)&0x8000);
#else
    return eh_desktop_key(code);
#endif
}
static uint64_t hint_now(void){return (uint64_t)now_ms();}
int eh_pause_hint_visible(void){return hint_now()<atomic_load(&pause_hint_until);}
/* For the on-screen fast-forward shortcut, lit while on (desktop.c). */
int eh_fast_forward_on(void){return fast_forward;}
/* Milliseconds the hint stays on screen (0 when hidden), for the SDL presenter's fade-out. */
long eh_pause_hint_left_ms(void){uint64_t now=hint_now(),until=atomic_load(&pause_hint_until);return until>now?(long)(until-now):0;}
static void read_inputs(void);
static void input_poll(void){if(speculating||rewinding)return;polls++;read_inputs();}
static void read_inputs(void){
#ifdef _WIN32
    double t0=now_ms();eh_pad_read(&pad);ms_input=now_ms()-t0;
#else
    eh_pad_read(&pad);
#endif
    if(!pause_hint_offered&&controlled&&has_input_focus()&&getenv("EMUHALL_PAUSE_HINT")&&!strcmp(getenv("EMUHALL_PAUSE_HINT"),"1")){
        int activity=0;for(unsigned port=0;port<4;port++){eh_pad input;eh_pad_read_port(port,&input);if(input.buttons||abs(input.lx)>8000||abs(input.ly)>8000||abs(input.rx)>8000||abs(input.ry)>8000)activity=1;}
        if(activity){pause_hint_offered=1;atomic_store(&pause_hint_until,hint_now()+5000);eventf("{\"event\":\"pause-hint\"}");}
    }
    /* Select + R2 runs the game fast for as long as it is held. */
    static int fast_held;int fast=controlled&&!paused&&pad_focus()&&(eh_pad_gestures()&16);
    if(fast!=fast_held){fast_held=fast;queue_push(fast?"fast-forward-hold 1":"fast-forward-hold 0");}
    static int previous_keys[21];
    for(unsigned i=0;i<21;i++){
        int down=system_keys[i]&&physical_key(system_keys[i]);
        if(controlled&&!paused&&has_input_focus()&&down&&!previous_keys[i]){
            char command[64];if(i==0)snprintf(command,sizeof(command),"fast-forward");
            else snprintf(command,sizeof(command),"%s %u",i<=10?"save-state":"load-state",i<=10?i:i-10);
            queue_push(command);
        }
        previous_keys[i]=down;
    }
#ifdef __ANDROID__
    /* On-screen save/load buttons (desktop.c): the same commands as the keyboard's save and load keys. */
    if(show_window){int action=eh_desktop_touch_action();if(action&&controlled&&!paused){char command[32];snprintf(command,sizeof(command),"%s %d",action%2?"save-state":"load-state",action<=2?1:2);queue_push(command);}}
    /* On-screen shortcuts: fast forward toggles as its keyboard key does; the menu button opens the pause menu. */
    if(show_window){int shortcut=eh_desktop_touch_shortcut();if(shortcut==1&&controlled&&!paused)queue_push("fast-forward");else if(shortcut==2&&controlled)menu_requested=1;}
#endif
    static int keyboard_seen;
    if(!keyboard_seen&&has_input_focus())for(unsigned i=0;i<16;i++)if(key_map[i]&&physical_key(key_map[i])){fprintf(stderr,"Keyboard input seen\n");keyboard_seen=1;break;}
    /* Holding Select for about a second opens the menu from a controller (no game needs a long Select press); the
       Guide (PS, Xbox, Home) button opens it at once. Select+Start stays the games' own (some use it). */
    static int guide_down;unsigned gestures=eh_pad_gestures();
    static unsigned select_held;select_held=has_input_focus()&&(gestures&4)?select_held+1:0;if(select_held==60&&controlled){menu_requested=1;atomic_store(&pause_hint_until,0);if(!netplay_active)eventf("{\"event\":\"pause-shortcut-learned\"}");}
    if((gestures&1)&&!guide_down&&has_input_focus()&&controlled)menu_requested=1;
    guide_down=gestures&1;
    #ifdef _WIN32
    if(nds_pointer_layout){
        int cycle=has_input_focus()&&((pad.buttons&(1u<<EH_R3))||(key_map[15]&&(GetAsyncKeyState(key_map[15])&0x8000)));
        if(cycle&&!nds_cycle_down)nds_layout_index=(nds_layout_index+1)%nds_layout_count();
        nds_cycle_down=cycle;
    }
#endif
}
static int key_down(unsigned id){if(speculating)return id<16?cached_keys[id]:0;return id<16&&key_map[id]&&!system_key(key_map[id])&&physical_key(key_map[id]);}
#ifdef _WIN32
/* The mouse on the picture, as a Libretro pointer: -32767..32767 across the frame, pressed with the left button. */
static int rewind_pressed;static int over_rewind_button(int client_x,int client_y);
static int16_t pointer_state(unsigned id){
    POINT p;
    if(split_frame((unsigned)view_nds_layout)){
        /* The detached bottom screen is the lower half of the frame. */
        LONG w=bottom_view_w,h=bottom_view_h;HWND other=bottom_window;
        if(id==RETRO_DEVICE_ID_POINTER_COUNT)return 1;
        if(!other||w<=0||h<=0||!GetCursorPos(&p)||!ScreenToClient(other,&p))return id==RETRO_DEVICE_ID_POINTER_PRESSED?0:-32768;
        LONG x=p.x-bottom_view_x,y=p.y-bottom_view_y;int inside=x>=0&&y>=0&&x<w&&y<h;
        if(id==RETRO_DEVICE_ID_POINTER_X)return inside?(int16_t)(x*65534/w-32767):-32768;
        if(id==RETRO_DEVICE_ID_POINTER_Y)return inside?(int16_t)((h+y)*65534/(2*h)-32767):-32768;
        if(id==RETRO_DEVICE_ID_POINTER_PRESSED)return inside&&(GetAsyncKeyState(VK_LBUTTON)&0x8000)?1:0;
        return 0;
    }
    LONG w=view_w,h=view_h;if(!window||w<=0||h<=0||!GetCursorPos(&p)||!ScreenToClient(window,&p))return 0;
    LONG x=p.x-view_x,y=p.y-view_y;int inside=x>=0&&y>=0&&x<w&&y<h;
    switch(id){
    case RETRO_DEVICE_ID_POINTER_X:return inside?(int16_t)(x*65534/w-32767):-32768;
    case RETRO_DEVICE_ID_POINTER_Y:return inside?(int16_t)(y*65534/h-32767):-32768;
    case RETRO_DEVICE_ID_POINTER_PRESSED:return inside&&!rewind_pressed&&!over_rewind_button(p.x,p.y)&&(GetAsyncKeyState(VK_LBUTTON)&0x8000)?1:0;
    case RETRO_DEVICE_ID_POINTER_COUNT:return 1;
    default:return 0;}
}
#else
static int16_t pointer_state(unsigned id){return eh_desktop_pointer(id);}
#endif
/* Network waits remain cancellable and keep the player window responsive. */
int eh_netplay_cancelled(void){
#ifdef _WIN32
    if(show_window){MSG msg;while(PeekMessageW(&msg,NULL,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}}
#endif
    if(controlled){LOCK();for(unsigned i=queue_head;i!=queue_tail;i=(i+1)%128)if(!strcmp(queue[i],"quit"))quit=1;UNLOCK();}
    return quit;
}
static int16_t input_state(unsigned port,unsigned device,unsigned index,unsigned id){
    if(settling||rewinding)return device==RETRO_DEVICE_POINTER&&id!=RETRO_DEVICE_ID_POINTER_PRESSED&&id!=RETRO_DEVICE_ID_POINTER_COUNT?-32768:0;
    if(netplay_active){if(port>1||device!=RETRO_DEVICE_JOYPAD||index)return 0;return id==RETRO_DEVICE_ID_JOYPAD_MASK?(int16_t)netplay_inputs[port]:id<16&&(netplay_inputs[port]>>id&1);}
    if(diagnostic_mode&&diagnostic_mask>=0&&!port&&device==RETRO_DEVICE_JOYPAD&&!index)
        return id==RETRO_DEVICE_ID_JOYPAD_MASK?(int16_t)diagnostic_mask:id<16&&(diagnostic_mask>>id&1);
    if(port>=4||!pad_focus())return 0;
    eh_pad input;eh_pad_read_port(port,&input);int keys=has_input_focus();
    switch(device){
    case RETRO_DEVICE_POINTER:return port||index||!keys?0:pointer_state(id);
    case RETRO_DEVICE_MOUSE:
        // Citra combines absolute pointer position with the mouse button for its touch screen.
        return !port&&!index&&keys&&id==RETRO_DEVICE_ID_MOUSE_LEFT?pointer_state(RETRO_DEVICE_ID_POINTER_PRESSED):0;
    case RETRO_DEVICE_ANALOG:
        /* Sticks and pressure-sensitive buttons (PS1 DualShock, PS2). Only triggers are analog here; other buttons
           read 0 so engines fall back to the digital state. */
        if(index==RETRO_DEVICE_INDEX_ANALOG_LEFT&&id<=RETRO_DEVICE_ID_ANALOG_Y)return (id==RETRO_DEVICE_ID_ANALOG_Y?input.ly:input.lx);
        if(index==RETRO_DEVICE_INDEX_ANALOG_RIGHT&&id<=RETRO_DEVICE_ID_ANALOG_Y)return (id==RETRO_DEVICE_ID_ANALOG_Y?input.ry:input.rx);
        if(index==RETRO_DEVICE_INDEX_ANALOG_BUTTON&&id==RETRO_DEVICE_ID_JOYPAD_L2)return pad_map[id]==12&&input.lt>3855?input.lt:pad_map[id]==13&&input.rt>3855?input.rt:((mapped_pad_value(&input)&(1u<<id))||(!port&&keys&&key_down(id))?32767:0);
        if(index==RETRO_DEVICE_INDEX_ANALOG_BUTTON&&id==RETRO_DEVICE_ID_JOYPAD_R2)return pad_map[id]==13&&input.rt>3855?input.rt:pad_map[id]==12&&input.lt>3855?input.lt:((mapped_pad_value(&input)&(1u<<id))||(!port&&keys&&key_down(id))?32767:0);
        return 0;
    case RETRO_DEVICE_JOYPAD:{
        if(index)return 0;
        uint32_t pressed=mapped_pad_value(&input);for(unsigned i=0;i<16;i++)if(!port&&keys&&key_down(i))pressed|=1u<<i;
        if(id==RETRO_DEVICE_ID_JOYPAD_MASK)return (int16_t)pressed; /* All sixteen buttons at once. */
        return id<16&&(pressed>>id&1);}
    default:return 0;}
}
/* Player settings the launcher sends with "set <name> <value>" before the first frame (or at any time). */
static int integer_scaling,smooth_scaling;
static int scale_mode; /* EH_SCALE_* (present.h); smooth_scaling where only two ways exist */
#ifdef _WIN32
static void overlay_box(HDC dc,const RECT *box,COLORREF background,COLORREF border,int radius){
    HGDIOBJ brush=SelectObject(dc,GetStockObject(DC_BRUSH)),pen=SelectObject(dc,GetStockObject(DC_PEN));
    SetDCBrushColor(dc,background);SetDCPenColor(dc,border);RoundRect(dc,box->left,box->top,box->right,box->bottom,radius,radius);
    SelectObject(dc,brush);SelectObject(dc,pen);
}
static void overlay_badge(HDC dc,const uint32_t *pixels,int x,int y,int size){
    BITMAPINFO bi;memset(&bi,0,sizeof(bi));bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bi.bmiHeader.biWidth=EH_RA_BADGE_SIZE;bi.bmiHeader.biHeight=-EH_RA_BADGE_SIZE;bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;bi.bmiHeader.biCompression=BI_RGB;
    SetStretchBltMode(dc,HALFTONE);SetBrushOrgEx(dc,0,0,NULL);
    StretchDIBits(dc,x,y,size,size,0,0,EH_RA_BADGE_SIZE,EH_RA_BADGE_SIZE,pixels,&bi,DIB_RGB_COLORS,SRCCOPY);
}
static void overlay_text(HDC dc,const char *text,RECT bounds,HFONT font,COLORREF color){
    wchar_t wide_text[512];MultiByteToWideChar(CP_UTF8,0,text,-1,wide_text,512);
    HGDIOBJ old=SelectObject(dc,font);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);
    DrawTextW(dc,wide_text,-1,&bounds,DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);SelectObject(dc,old);
}
/* RA snapshots contain only copied bytes. The renderer never evaluates memory, fetches images or calls the
   achievements client. Challenge badges disappear as soon as its official evaluator clears the challenge. */
static void overlay_achievements(HDC dc,int x,int y,int width,int height){
    if(width<160||height<120)return;
    int saved=SaveDC(dc);
    /* Everything below is measured for a picture up to 1080 lines high and drawn larger on 2K, 4K and larger screens. */
    float grow=eh_overlay_scale((float)height);
    if(grow>1.0f&&SetGraphicsMode(dc,GM_ADVANCED)){XFORM larger={grow,0,0,grow,(FLOAT)x,(FLOAT)y};if(SetWorldTransform(dc,&larger)){width=(int)(width/grow);height=(int)(height/grow);x=y=0;}}
    int margin=width<640?12:24;
    int notification_y=y+margin;
    int measured=eh_fps_overlay();if(measured>=0){char value[40];snprintf(value,sizeof(value),"%.1f FPS",measured/1000.0);RECT bounds={x+width-margin-100,y+margin,x+width-margin,y+margin+30};overlay_box(dc,&bounds,RGB(8,18,32),RGB(45,140,205),7);HFONT font=CreateFontW(17,0,0,0,FW_MEDIUM,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");bounds.left+=10;bounds.top+=5;overlay_text(dc,value,bounds,font,RGB(225,241,255));DeleteObject(font);}

    if(eh_pause_hint_visible()){
        int card_width=width-2*margin;if(card_width>600)card_width=600;
        RECT hint={x+margin,y+margin,x+margin+card_width,y+margin+62};
        overlay_box(dc,&hint,RGB(8,18,32),RGB(45,140,205),10);
        HFONT font=CreateFontW(width<640?15:18,0,0,0,FW_MEDIUM,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        RECT text={hint.left+14,hint.top+10,hint.right-12,hint.top+30};
        overlay_text(dc,"Hold SELECT or press Esc",text,font,RGB(225,241,255));text.top+=23;text.bottom+=23;overlay_text(dc,"to open the pause menu.",text,font,RGB(225,241,255));DeleteObject(font);
        notification_y=hint.bottom+10;
    }
    if(rewind_armed&&!paused){
        float bx,by,bw,bh;eh_rewind_button((float)width,(float)height,&bx,&by,&bw,&bh);
        RECT box={x+(int)bx,y+(int)by,x+(int)(bx+bw),y+(int)(by+bh)};
        overlay_box(dc,&box,rewinding?RGB(0,96,160):RGB(8,18,32),rewinding?RGB(0,174,255):RGB(45,140,205),8);
        HBRUSH arrow=CreateSolidBrush(RGB(225,241,255));HGDIOBJ old_brush=SelectObject(dc,arrow),old_pen=SelectObject(dc,GetStockObject(NULL_PEN));
        int middle=(box.top+box.bottom)/2;
        for(int i=0;i<2;i++){POINT p[3]={{box.left+12+i*10,middle},{box.left+22+i*10,middle-7},{box.left+22+i*10,middle+7}};Polygon(dc,p,3);}
        SelectObject(dc,old_pen);SelectObject(dc,old_brush);DeleteObject(arrow);
        HFONT font=CreateFontW(17,0,0,0,FW_SEMIBOLD,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        RECT text={box.left+40,middle-9,box.right-6,middle+11};overlay_text(dc,"REWIND",text,font,RGB(225,241,255));DeleteObject(font);
    }
    eh_ra_notification_t notification;
    if(eh_ra_notification(&notification)){
        int text_height=height/36;if(text_height<16)text_height=16;if(text_height>24)text_height=24;
        int card_width=width-2*margin;if(card_width>540)card_width=540;
        int card_height=text_height*4+24;
        RECT card={x+margin,notification_y,x+margin+card_width,notification_y+card_height};
        overlay_box(dc,&card,RGB(8,18,32),RGB(42,75,111),12);
        RECT accent={card.left+1,card.top+14,card.left+4,card.bottom-14};
        HBRUSH blue=CreateSolidBrush(RGB(0,174,255));FillRect(dc,&accent,blue);DeleteObject(blue);
        int icon=text_height*2,left=card.left+18;
        if(notification.badge_ready&&card_width>300){overlay_badge(dc,notification.badge_pixels,left,card.top+18,icon);left+=icon+14;}
        HFONT bold=CreateFontW(text_height,0,0,0,FW_SEMIBOLD,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        HFONT regular=CreateFontW(text_height-2,0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        RECT line={left,card.top+16,card.right-18,card.top+16+text_height+4};
        overlay_text(dc,notification.heading,line,bold,RGB(238,246,255));
        line.top+=text_height+7;line.bottom+=text_height+7;
        overlay_text(dc,notification.detail,line,regular,RGB(168,190,215));
        if(notification.kind==1&&notification.total){
            char progress[160];snprintf(progress,sizeof(progress),"%u / %u achievements  ·  %u / %u points%s",notification.unlocked,notification.total,notification.points,notification.points_total,notification.hardcore?"  ·  Hardcore":"");
            line.top=card.bottom-text_height-19;line.bottom=card.bottom-15;
            overlay_text(dc,progress,line,regular,RGB(136,166,198));
            RECT track={left,card.bottom-11,card.right-18,card.bottom-8};
            HBRUSH track_brush=CreateSolidBrush(RGB(30,48,70));FillRect(dc,&track,track_brush);DeleteObject(track_brush);
            if(notification.unlocked){track.right=track.left+(int)((uint64_t)(track.right-track.left)*notification.unlocked/notification.total);HBRUSH fill=CreateSolidBrush(RGB(0,174,255));FillRect(dc,&track,fill);DeleteObject(fill);}
        }
        DeleteObject(bold);DeleteObject(regular);
    }
    eh_ra_challenge_t challenges[EH_RA_MAX_CHALLENGES];size_t count=eh_ra_challenges(challenges,EH_RA_MAX_CHALLENGES);
    int size=height/14;if(size<32)size=32;if(size>64)size=64;
    int gap=8,right=x+width-margin,bottom=y+height-margin;
    eh_ra_progress_t progress;
    if(eh_ra_progress(&progress)){
        int card_width=width-2*margin;if(card_width>380)card_width=380;
        int text_height=height/42;if(text_height<14)text_height=14;if(text_height>20)text_height=20;
        int card_bottom=bottom-(count?size+20:0),card_height=text_height*3+34;
        RECT card={right-card_width,card_bottom-card_height,right,card_bottom};
        overlay_box(dc,&card,RGB(8,18,32),RGB(42,75,111),10);
        int badge_size=text_height*2,left=card.left+14;
        if(progress.badge_ready&&card_width>=270){overlay_badge(dc,progress.badge_pixels,left,card.top+15,badge_size);left+=badge_size+12;}
        HFONT bold=CreateFontW(text_height,0,0,0,FW_SEMIBOLD,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        HFONT regular=CreateFontW(text_height-2,0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        RECT line={left,card.top+12,card.right-14,card.top+12+text_height};
        overlay_text(dc,progress.pinned?"Tracking":"Achievement progress",line,regular,RGB(136,176,212));
        line.top+=text_height+3;line.bottom+=text_height+3;
        overlay_text(dc,progress.title,line,bold,RGB(238,246,255));
        line.top+=text_height+5;line.bottom+=text_height+5;
        char measured[96];if(progress.has_counts)snprintf(measured,sizeof(measured),"%u / %u",progress.current,progress.target);
        else snprintf(measured,sizeof(measured),"%s",progress.progress);
        overlay_text(dc,measured,line,regular,RGB(168,190,215));
        if(progress.progress[0]&&isfinite(progress.percent)){
            float percent=progress.percent;if(percent<0)percent=0;if(percent>100)percent=100;
            RECT track={card.left+14,card.bottom-10,card.right-14,card.bottom-7};
            HBRUSH brush=CreateSolidBrush(RGB(30,48,70));FillRect(dc,&track,brush);DeleteObject(brush);
            track.right=track.left+(int)((track.right-track.left)*percent/100.0f);
            brush=CreateSolidBrush(RGB(0,174,255));FillRect(dc,&track,brush);DeleteObject(brush);
        }
        DeleteObject(bold);DeleteObject(regular);
    }
    for(size_t i=0;i<count;i++){
        if(!challenges[i].badge_ready)continue;
        int left=right-size-8;if(left<x+margin)break;
        RECT badge={left,bottom-size-8,right,bottom};
        overlay_box(dc,&badge,RGB(8,18,32),RGB(0,174,255),8);
        overlay_badge(dc,challenges[i].badge_pixels,left+4,bottom-size-4,size);
        right=left-gap;
    }
    if(system_notice[0]&&now_ms()<system_notice_until){
        int font_height=height/40;if(font_height<16)font_height=16;if(font_height>24)font_height=24;
        int most=strlen(system_notice)>30?560:340,card_width=width-2*margin;if(card_width>most)card_width=most;
        RECT card={x+margin,y+height-margin-font_height-28,x+margin+card_width,y+height-margin};
        overlay_box(dc,&card,RGB(8,18,32),RGB(42,75,111),8);
        HFONT font=CreateFontW(font_height,0,0,0,FW_SEMIBOLD,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        RECT line={card.left+14,card.top+12,card.right-12,card.bottom-8};overlay_text(dc,system_notice,line,font,RGB(230,242,255));DeleteObject(font);
    }
    RestoreDC(dc,saved);
}
/* The rewind button drawn above: under the mouse (client pixels), and held down. A press counts from where it began. */
static int over_rewind_button(int client_x,int client_y){
    LONG width=view_w,height=view_h;if(!rewind_armed||width<160||height<120)return 0;
    float x,y,w,h;eh_rewind_button((float)width,(float)height,&x,&y,&w,&h);
    float px=(float)(client_x-view_x),py=(float)(client_y-view_y);return px>=x&&py>=y&&px<x+w&&py<y+h;
}
static int overlay_rewind_held(void){
    static int was_down;POINT p;int down=(GetAsyncKeyState(VK_LBUTTON)&0x8000)!=0;
    if(!down||!has_input_focus())rewind_pressed=0;
    else if(!was_down)rewind_pressed=window&&GetCursorPos(&p)&&ScreenToClient(window,&p)&&over_rewind_button(p.x,p.y);
    was_down=down;return rewind_pressed;
}
/* Draws a frame aspect-correct and fills only the bars around it. */
/* aspect 0: the frame's own shape (a detached DS screen). bottom: the detached bottom-screen window, which has no
   overlays and its own picture position. */
static void present_frame(HWND hwnd,HDC dc,const uint32_t *pixels,unsigned frame_width,unsigned frame_height,unsigned layout_index,float aspect,int bottom){
    RECT rect;GetClientRect(hwnd,&rect);HBRUSH black=(HBRUSH)GetStockObject(BLACK_BRUSH);
    if(!pixels||!frame_width||!frame_height){FillRect(dc,&rect,black);return;}
    int dw,dh;eh_picture_fit(rect.right,rect.bottom,frame_width,frame_height,aspect,integer_scaling,&dw,&dh);
    int x=(rect.right-dw)/2,y=(rect.bottom-dh)/2;
    if(bottom){bottom_view_x=x;bottom_view_y=y;bottom_view_w=dw;bottom_view_h=dh;}
    else{view_x=x;view_y=y;view_w=dw;view_h=dh;view_nds_layout=(LONG)layout_index;}
    RECT bars[4]={{0,0,rect.right,y},{0,y+dh,rect.right,rect.bottom},{0,y,x,y+dh},{x+dw,y,rect.right,y+dh}};
    int bezel=bottom?0:eh_bezel_style();HBRUSH frame_brush=bezel?CreateSolidBrush(bezel==2?RGB(22,10,28):RGB(5,17,30)):black;
    for(int i=0;i<4;i++)if(bars[i].right>bars[i].left&&bars[i].bottom>bars[i].top)FillRect(dc,&bars[i],frame_brush);
    if(bezel){DeleteObject(frame_brush);if(x>=6){HBRUSH accent=CreateSolidBrush(bezel==2?RGB(135,50,190):RGB(30,100,190));RECT left={x-4,y,x-2,y+dh},right={x+dw+2,y,x+dw+4,y+dh};FillRect(dc,&left,accent);FillRect(dc,&right,accent);DeleteObject(accent);}}

    BITMAPINFO bi;memset(&bi,0,sizeof(bi));bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bi.bmiHeader.biWidth=frame_width;bi.bmiHeader.biHeight=-(int)frame_height;bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;bi.bmiHeader.biCompression=BI_RGB;
    unsigned row=0;const uint32_t *enlarged=scale_mode>EH_SCALE_SMOOTH&&dw>0&&dh>0?eh_d3d_scale(bottom,pixels,frame_width,frame_height,scale_mode,(unsigned)dw,(unsigned)dh,&row):NULL;
    if(enlarged){
        bi.bmiHeader.biWidth=(LONG)row;bi.bmiHeader.biHeight=-(LONG)dh;SetDIBitsToDevice(dc,x,y,(DWORD)dw,(DWORD)dh,0,0,0,(UINT)dh,enlarged,&bi,DIB_RGB_COLORS);eh_d3d_scale_done();
    }else{
        SetStretchBltMode(dc,smooth_scaling?HALFTONE:COLORONCOLOR);if(smooth_scaling)SetBrushOrgEx(dc,0,0,NULL);
        StretchDIBits(dc,x,y,dw,dh,0,0,frame_width,frame_height,pixels,&bi,DIB_RGB_COLORS,SRCCOPY);
    }
    if(!bottom)overlay_achievements(dc,x,y,dw,dh);
}
/* Compose game and achievements offscreen, then commit once. Drawing the game directly to
   the window first exposed a bare frame between overlay draws on every refresh. */
struct canvas{HDC dc;HBITMAP bitmap;HGDIOBJ original;int w,h;};
static void present_into(struct canvas *c,HWND hwnd,HDC dc,const uint32_t *pixels,unsigned width,unsigned height,unsigned layout,float aspect,int bottom){
    RECT rect;GetClientRect(hwnd,&rect);int w=rect.right,h=rect.bottom;
    if(w<=0||h<=0)return;
    if(!c->dc)c->dc=CreateCompatibleDC(dc);
    if(c->dc&&(c->w!=w||c->h!=h)){
        if(c->bitmap){SelectObject(c->dc,c->original);DeleteObject(c->bitmap);c->bitmap=NULL;}
        c->bitmap=CreateCompatibleBitmap(dc,w,h);
        if(c->bitmap){c->original=SelectObject(c->dc,c->bitmap);c->w=w;c->h=h;}
    }
    if(c->dc&&c->bitmap){present_frame(hwnd,c->dc,pixels,width,height,layout,aspect,bottom);BitBlt(dc,0,0,w,h,c->dc,0,0,SRCCOPY);}
}
static void present(HWND hwnd,HDC dc,const uint32_t *pixels,unsigned width,unsigned height,unsigned layout){
    static struct canvas game_canvas,bottom_canvas;
    EnterCriticalSection(&paint_lock);
    if(pixels&&height>=2&&split_frame(layout)){
        unsigned half=height/2;
        present_into(&game_canvas,hwnd,dc,pixels,width,half,layout,0,0);
        HDC other=GetDC(bottom_window);
        if(other){present_into(&bottom_canvas,bottom_window,other,pixels+(size_t)half*width,width,half,layout,0,1);ReleaseDC(bottom_window,other);}
    }else present_into(&game_canvas,hwnd,dc,pixels,width,height,layout,picture_aspect(),0);
    LeaveCriticalSection(&paint_lock);
}
/* Opens or closes the detached bottom-screen window; called on the thread that owns the game window. */
static void set_detached_bottom(int on){
    if(on&&!bottom_window&&show_window&&nds_pointer_layout){
        HDC screen=GetDC(NULL);int dpi=screen?GetDeviceCaps(screen,LOGPIXELSX):96;if(screen)ReleaseDC(NULL,screen);if(dpi<96)dpi=96;
        bottom_window=CreateWindowExW(0,L"EmuHallPlay",L"EmuHall: bottom screen",WS_OVERLAPPEDWINDOW|WS_VISIBLE,CW_USEDEFAULT,CW_USEDEFAULT,512*dpi/96,400*dpi/96,NULL,NULL,GetModuleHandleW(NULL),NULL);
    }
    if(!on&&bottom_window){
        EnterCriticalSection(&paint_lock);HWND closing=bottom_window;bottom_window=NULL;LeaveCriticalSection(&paint_lock);
        DestroyWindow(closing);
    }
    detach_bottom=bottom_window!=NULL;
    if(window)InvalidateRect(window,NULL,FALSE);
}
/* Frame queue between emulation (this thread) and the presenter thread. Up to two finished frames wait while a
   third is on screen, so one slow frame (a laptop CPU ramping its clock, the OS preempting us) is absorbed instead of
   showing as a stutter. Costs one frame of latency; RetroArch's "max swapchain images = 3" makes the same trade. */
#define QUEUE_SLOTS 3
static uint32_t *slots[QUEUE_SLOTS];static unsigned slot_w[QUEUE_SLOTS],slot_h[QUEUE_SLOTS],slot_layout[QUEUE_SLOTS];
static unsigned q_read,q_count,shown=QUEUE_SLOTS;
static CRITICAL_SECTION frame_lock;static HANDLE frame_taken,presenter;static volatile LONG presenter_stop;
static double last_fresh_ms;
static unsigned queued_frames(void){EnterCriticalSection(&frame_lock);unsigned c=q_count;LeaveCriticalSection(&frame_lock);return c;}
/* Copies the newest frame into a free slot; never touches the slot on screen. Returns 0 when the queue is full. */
static int queue_frame(void){
    EnterCriticalSection(&frame_lock);
    if(q_count>=(unsigned)max_pending){LeaveCriticalSection(&frame_lock);return 0;}
    unsigned i=(q_read+q_count)%QUEUE_SLOTS;LeaveCriticalSection(&frame_lock);
    memcpy(slots[i],framebuffer,(size_t)frame_width*frame_height*4);presentation_filter(slots[i],frame_width,frame_height);slot_w[i]=frame_width;slot_h[i]=frame_height;slot_layout[i]=nds_layout_index;
    EnterCriticalSection(&frame_lock);q_count++;LeaveCriticalSection(&frame_lock);
    return 1;
}
/* With GPU presentation the achievements, notices and FPS overlay are drawn here with GDI into a bitmap the size of the
   picture, magenta where nothing is drawn, and handed to the graphics card with alpha. Only an actual change is uploaded. */
#define OVERLAY_KEY 0xff00ffu
static CRITICAL_SECTION overlay_lock;static uint32_t *overlay_pixels;static unsigned overlay_w,overlay_h;static int overlay_has,overlay_changed;
static void render_overlay(void){
    static HDC dc;static HBITMAP bitmap;static HGDIOBJ original;static uint32_t *bits;static unsigned bw,bh;
    unsigned w=(unsigned)view_w,h=(unsigned)view_h;if(w<160||h<120||w>7680||h>4320)return;
    if(!dc){HDC screen=GetDC(NULL);dc=CreateCompatibleDC(screen);ReleaseDC(NULL,screen);if(!dc)return;}
    if(bw!=w||bh!=h){
        if(bitmap){SelectObject(dc,original);DeleteObject(bitmap);bitmap=NULL;bits=NULL;}
        BITMAPINFO bi;memset(&bi,0,sizeof(bi));bi.bmiHeader.biSize=sizeof(bi.bmiHeader);bi.bmiHeader.biWidth=(LONG)w;bi.bmiHeader.biHeight=-(LONG)h;
        bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;bi.bmiHeader.biCompression=BI_RGB;
        void *pixels=NULL;bitmap=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&pixels,NULL,0);if(!bitmap)return;
        original=SelectObject(dc,bitmap);bits=pixels;bw=w;bh=h;
    }
    size_t n=(size_t)w*h;for(size_t i=0;i<n;i++)bits[i]=OVERLAY_KEY;
    EnterCriticalSection(&paint_lock);overlay_achievements(dc,0,0,(int)w,(int)h);LeaveCriticalSection(&paint_lock);GdiFlush();
    int any=0;for(size_t i=0;i<n;i++){uint32_t v=bits[i]&0xffffff;if(v==OVERLAY_KEY)bits[i]=0;else{bits[i]=v|0xff000000u;any=1;}}
    EnterCriticalSection(&overlay_lock);
    if(!any){overlay_has=0;}
    else{
        if(!overlay_pixels||overlay_w!=w||overlay_h!=h){free(overlay_pixels);overlay_pixels=malloc(n*4);overlay_w=w;overlay_h=h;overlay_changed=1;}
        if(overlay_pixels&&(overlay_changed||!overlay_has||memcmp(overlay_pixels,bits,n*4))){memcpy(overlay_pixels,bits,n*4);overlay_changed=1;}
        overlay_has=overlay_pixels!=NULL;
    }
    LeaveCriticalSection(&overlay_lock);
}
/* Shows one frame per display refresh: the oldest waiting frame, or keeps the current one if none is ready. */
static DWORD WINAPI present_loop(LPVOID unused){
    (void)unused;SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_TIME_CRITICAL);
    while(!presenter_stop){
        if(gpu_present){Sleep(100);render_overlay();continue;}
        if(!wait_vblank||wait_vblank(&vblank)!=0){if(DwmFlush()!=S_OK)Sleep(8);}
        int fresh=0;unsigned i=0;
        EnterCriticalSection(&frame_lock);if(q_count){i=q_read;q_read=(q_read+1)%QUEUE_SLOTS;q_count--;shown=i;fresh=1;}LeaveCriticalSection(&frame_lock);
        if(!fresh){
            /* A refresh with no new frame is a visible stutter, unless the game is paused or between modes. */
            double now=now_ms();
            if(!paused&&!fast_forward&&!repeat_reset&&last_fresh_ms>0&&now-last_fresh_ms>1.5*refresh_ms*limit_every&&presented>30){
                double gap=now-last_fresh_ms;if(gap>worst_frame_ms)worst_frame_ms=gap;
                if(hitches<16)snprintf(hitch_log[hitches],sizeof(hitch_log[0]),"repeated frame after %u: %.1f ms without a new frame (emulate %.1f, audio wait %.1f)",presented,gap,ms_run,ms_audio_wait);
                hitches++;last_fresh_ms=now; /* Count each stall once. */
            }
            continue;
        }
        SetEvent(frame_taken);
        HDC dc=GetDC(window);if(dc){present(window,dc,slots[i],slot_w[i],slot_h[i],slot_layout[i]);ReleaseDC(window,dc);}
        double now=now_ms();if(repeat_reset)repeat_reset=0;else if(presented>30&&now-last_fresh_ms>worst_frame_ms&&!paused&&!fast_forward)worst_frame_ms=now-last_fresh_ms;
        last_fresh_ms=now;presented++;
    }
    return 0;
}
static int gpu_frame(unsigned width,unsigned height){
    int vx=0,vy=0,vw=0,vh=0;
    EnterCriticalSection(&overlay_lock);
    /* Never wait for the display here: this runs inside the engine's frame, and the PS2 CPU waits with it. The flip
       model shows the newest frame at each refresh without tearing; the sound card paces emulation. */
    /* Achievements and notices are drawn over the picture on both GPU paths. */
    int shown=hw_vk?eh_vk_present(width,height,picture_aspect(),scale_mode,integer_scaling,overlay_has?overlay_pixels:NULL,overlay_w,overlay_h,overlay_changed,&vx,&vy,&vw,&vh)
        :eh_d3d_present(width,height,picture_aspect(),0,scale_mode,integer_scaling,overlay_has?overlay_pixels:NULL,overlay_w,overlay_h,overlay_changed,&vx,&vy,&vw,&vh);
    if(show_turn)overlay_changed=0;
    LeaveCriticalSection(&overlay_lock);
    if(shown<0)return -1;
    if(vw&&vh){view_x=vx;view_y=vy;view_w=vw;view_h=vh;}
    frame_width=width;frame_height=height;
    if(speculating||rewinding)return 1;
    video_frames++;
    if(!show_turn)return 1; /* kept for a screenshot, not shown (the FPS limit) */
    double now=now_ms();
    if(!paused&&!fast_forward&&!repeat_reset&&last_fresh_ms>0&&presented>30&&now-last_fresh_ms>1.5*refresh_ms*limit_every){
        double gap=now-last_fresh_ms;if(gap>worst_frame_ms)worst_frame_ms=gap;hitches++;
    }
    if(repeat_reset)repeat_reset=0;
    last_fresh_ms=now;presented++;
    return 1;
}
/* Waits until it is time to emulate the next frame.
   vsync (display refresh within 1% of the game's rate): emulation runs as far ahead as the frame queue allows and the
   presenter releases one frame per refresh, so the game runs at the display's pace with no judder; the audio output
   rate follows the sound queue (by at most 0.5%) so sound never drifts. This is RetroArch's approach.
   Otherwise the sound card's clock paces emulation and the presenter shows the newest frame at each refresh.
   Either way the sound queue is capped, so a stalled display cannot let audio run away. */
static void pace_frame(void){
    if(!wave)return;
    /* WSOLA can need 55 ms of input before its first stretched block. Smooth
       playback reserves enough supply for that startup plus a guest frame. */
    double target=max_pending==1?64.0:AUDIO_TARGET_MS;
    double t0=now_ms();
    if(vsync_mode){
        while(!quit&&queued_frames()>=(unsigned)max_pending){
            MsgWaitForMultipleObjects(1,&frame_taken,FALSE,20,QS_ALLINPUT);
            MSG msg;while(PeekMessageW(&msg,NULL,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}
        }
    }
    double t1=now_ms();EnterCriticalSection(&audio_lock);double queued=audio_queued_ms();LeaveCriticalSection(&audio_lock);
    if(queued<queue_min){queue_min=queued;}
    if(queued>queue_max){queue_max=queued;}
    const double produced_queue=queued;
    while(queued>(vsync_mode?target*2:target)&&!quit){Sleep(1);EnterCriticalSection(&audio_lock);queued=audio_queued_ms();LeaveCriticalSection(&audio_lock);}
    ms_vblank=t1-t0;ms_audio_wait=now_ms()-t1;
    if(queued<4.0)underruns++;
    if(vsync_mode){double error=(queued-target)/target;if(error>1)error=1;if(error<-1)error=-1;rate_ratio=1.0-0.005*error;}
    /* Stretch tempo, as PCSX2's TimeStretch sync does: a queue falling below its target means the game makes less sound
       than the card plays, so slow the sound until both match. Proportional, smoothed so changes are not heard, and back
       to exactly 1 (stretcher idle) once the queue recovers. */
    audio_tempo=eh_audio_sync_tempo(audio_tempo,produced_queue,target,audio_work_ratio);
}
static LRESULT CALLBACK wnd_proc(HWND hwnd,UINT msg,WPARAM w,LPARAM l){
    if(hwnd==bottom_window&&bottom_window){
        /* The detached bottom screen: closing it puts the screen back in the game window. */
        if(msg==WM_CLOSE){set_detached_bottom(0);eventf("{\"event\":\"detach-bottom\",\"on\":false}");return 0;}
        if(msg==WM_LBUTTONDBLCLK){ShowWindow(hwnd,IsZoomed(hwnd)?SW_RESTORE:SW_MAXIMIZE);return 0;}
        if(msg==WM_KEYDOWN&&(w==VK_ESCAPE||w==VK_SPACE)){if(!(l&((LPARAM)1<<30))&&controlled)menu_requested=1;return 0;}
        if(msg==WM_ERASEBKGND)return 1;
        if(msg==WM_PAINT){PAINTSTRUCT ps;BeginPaint(hwnd,&ps);EndPaint(hwnd,&ps);if(window)InvalidateRect(window,NULL,FALSE);return 0;}
        return DefWindowProcW(hwnd,msg,w,l);
    }
    if(msg==WM_CLOSE){quit=1;return 0;}
    if(msg==WM_ENTERSIZEMOVE)in_size_move=1;
    if(msg==WM_EXITSIZEMOVE)in_size_move=0;
    if(msg==WM_DESTROY&&embedded){quit=1;return 0;} /* The launcher window closed; owned windows go with it. */
    if(msg==WM_KEYDOWN&&(w==VK_ESCAPE||w==VK_SPACE)){
        if(!(l&((LPARAM)1<<30))){if(controlled)menu_requested=1;else if(w==VK_ESCAPE)quit=1;}
        return 0;
    }
    if(msg==WM_LBUTTONDBLCLK){
        int x=(short)LOWORD(l),y=(short)HIWORD(l);
        if(!paused&&x>=view_x&&y>=view_y&&x<view_x+view_w&&y<view_y+view_h&&!nds_touch_at(x,y)&&!over_rewind_button(x,y)){
            if(embedded)eventf("{\"event\":\"fullscreen-toggle\"}");
            else{
                static WINDOWPLACEMENT placement;static LONG_PTR style;static int fullscreen;
                if(!fullscreen){
                    MONITORINFO monitor;memset(&monitor,0,sizeof(monitor));monitor.cbSize=sizeof(monitor);placement.length=sizeof(placement);style=GetWindowLongPtrW(hwnd,GWL_STYLE);
                    if(GetWindowPlacement(hwnd,&placement)&&GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)){
                        SetWindowLongPtrW(hwnd,GWL_STYLE,style&~WS_OVERLAPPEDWINDOW);
                        SetWindowPos(hwnd,HWND_TOP,monitor.rcMonitor.left,monitor.rcMonitor.top,monitor.rcMonitor.right-monitor.rcMonitor.left,monitor.rcMonitor.bottom-monitor.rcMonitor.top,SWP_NOOWNERZORDER|SWP_FRAMECHANGED);fullscreen=1;
                    }
                }else{
                    SetWindowLongPtrW(hwnd,GWL_STYLE,style);SetWindowPlacement(hwnd,&placement);
                    SetWindowPos(hwnd,NULL,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOOWNERZORDER|SWP_FRAMECHANGED);fullscreen=0;
                }
            }
        }
        return 0;
    }
    if(msg==WM_MOUSEACTIVATE&&embedded){
        /* The picture never takes activation itself, but a click on it means the player wants EmuHall back (after
           using another monitor or program): the launcher window it sits on comes to the front. Windows lets the
           process that received the click do this, and hides the taskbar over a fullscreen launcher only while it
           is the foreground window. */
        if(parent_window&&GetForegroundWindow()!=parent_window)SetForegroundWindow(parent_window);
        return MA_NOACTIVATE;
    }
    if(msg==WM_ERASEBKGND)return 1; /* present() paints every pixel; erasing first would flicker. */
    if(msg==WM_PAINT){PAINTSTRUCT ps;HDC dc=BeginPaint(hwnd,&ps);
        if(gpu_present){EndPaint(hwnd,&ps);return 0;}
        if(shown<QUEUE_SLOTS)present(hwnd,dc,slots[shown],slot_w[shown],slot_h[shown],slot_layout[shown]);else present(hwnd,dc,framebuffer,frame_width,frame_height,nds_layout_index);
        EndPaint(hwnd,&ps);return 0;}
    return DefWindowProcW(hwnd,msg,w,l);
}
#endif

/* Writes a complete file next to the target, flushes it, then swaps it in; optionally keeps the old file as .bak. */
static int write_atomic(const char *path,const void *data,size_t size,int keep_backup){return eh_atomic_write(path,data,size,keep_backup);}
static void put32(uint8_t *p,uint32_t v){p[0]=v;p[1]=v>>8;p[2]=v>>16;p[3]=v>>24;}
/* The current frame as a 24-bit BMP, at the core's native resolution. */
static uint8_t *capture_bmp(size_t *out_size){
    *out_size=0;picture_fetch();
    if(gpu_present){unsigned w=0,h=0;if(hw_vk?eh_vk_capture(framebuffer,&w,&h):eh_d3d_capture(framebuffer,&w,&h)){frame_width=w;frame_height=h;}}
    if(!frame_width||!frame_height)return NULL;
    size_t row=((size_t)frame_width*3+3)&~(size_t)3,size=54+row*frame_height;uint8_t *bmp=calloc(1,size);if(!bmp)return NULL;
    bmp[0]='B';bmp[1]='M';put32(bmp+2,(uint32_t)size);put32(bmp+10,54);put32(bmp+14,40);put32(bmp+18,frame_width);put32(bmp+22,frame_height);bmp[26]=1;bmp[28]=24;put32(bmp+34,(uint32_t)(row*frame_height));
    for(unsigned y=0;y<frame_height;y++)for(unsigned x=0;x<frame_width;x++){uint32_t rgb=framebuffer[(frame_height-1-y)*frame_width+x];uint8_t *p=bmp+54+y*row+x*3;p[0]=rgb;p[1]=rgb>>8;p[2]=rgb>>16;}
    *out_size=size;return bmp;
}
static int write_bmp(const char *path){
    size_t size;uint8_t *bmp=capture_bmp(&size);if(!bmp)return 0;
    int ok=write_atomic(path,bmp,size,0);free(bmp);return ok;
}
#include "rewind.h"
/* Before each frame: whether its picture is shown (the FPS limit). Going back in time shows every picture. */
static void limit_turn(double fps){
    unsigned every=1;
    if(fps_limit<60&&!rewinding){int n=(int)ceil(fps*(fast_forward?fast_forward_speed/100.0:1.0)/fps_limit-0.05);if(n>1)every=(unsigned)n;}
    if(every!=limit_every){
        limit_every=every;limit_count=every;
#ifdef _WIN32
        /* Half the pictures cannot fill the display's queue, so the sound card paces the game. */
        vsync_mode=vsync_fits&&every==1;if(!vsync_mode)rate_ratio=1.0;
#endif
    }
    show_turn=++limit_count>=every;if(show_turn)limit_count=0;
    eh_vk_hold(!show_turn);eh_d3d_hold(!show_turn);
}

/* Files written in the background (src/writer.rs): the game's thread copies the bytes and asks for the outcome between
   frames, so a slow drive never freezes the game (and never trips the watchdog). */
void *eh_write_begin(void);int eh_write_add(void *job,int kind,const char *path,const void *bytes,size_t size,int required);
unsigned eh_write_submit(void *job);int eh_write_status(unsigned ticket);unsigned eh_write_pending(void);int eh_write_wait(unsigned ms);
int eh_ra_progress_bytes(uint8_t **out,size_t *size);
/* What a finished background write still has to announce. */
enum {WRITE_STATE,WRITE_RESUME,WRITE_SCREENSHOT,WRITE_UNDO,WRITE_AUTO};
static struct{unsigned ticket,slot;int what;}writes[32];static unsigned write_count;
static void write_track(unsigned ticket,int what,unsigned slot){
    if(write_count<32){writes[write_count].ticket=ticket;writes[write_count].what=what;writes[write_count].slot=slot;write_count++;}
}
/* A save state (already taken from the engine), its achievement progress and its preview (NULL: none), as one job: the
   preview only after the state. */
static void save_state_async(const void *state,size_t size,const char *path,const char *preview,int what,unsigned slot){
    void *job=eh_write_begin();
    eh_write_add(job,1,path,state,size,1);
    char progress_path[4400];snprintf(progress_path,sizeof(progress_path),"%s.achievements",path);
    uint8_t *progress=NULL;size_t progress_size=0;
    if(!eh_ra_progress_bytes(&progress,&progress_size))eh_write_add(job,3,NULL,NULL,0,1); /* fails the job, as before */
    else if(progress){eh_write_add(job,0,progress_path,progress,progress_size,1);free(progress);}
    else eh_write_add(job,2,progress_path,NULL,0,0); /* no progress now: an older file must not come back with this state */
    size_t bmp_size;uint8_t *bmp=preview?capture_bmp(&bmp_size):NULL;
    /* Never show an older picture beside a newly saved state; the state stays usable without its preview. */
    if(!preview)(void)0;else if(bmp){eh_write_add(job,0,preview,bmp,bmp_size,0);free(bmp);}else eh_write_add(job,2,preview,NULL,0,0);
    write_track(eh_write_submit(job),what,slot);
}
/* Undo load state: the moment before the last load, as a state file of this session (a file, because a PS2 or 3DS state
   is 40 to 130 MB of memory). Removed when the game closes and, after a crash, when it next starts. */
static int undo_ready;
static void undo_path(char *out,size_t size){snprintf(out,size,"%s" SEP "undo.state",system_dir);}
static void undo_forget(void){
    char path[4300],progress[4400];undo_path(path,sizeof(path));snprintf(progress,sizeof(progress),"%s.achievements",path);undo_ready=0;
    void *job=eh_write_begin();eh_write_add(job,2,path,NULL,0,0);eh_write_add(job,2,progress,NULL,0,0);eh_write_submit(job);
}
/* The automatic point (docs/architecture/0020-automatic-return-point.md): the game as it was when the person left the
   app, in a file of its own beside the ten slots and resume.state. It stays only when the game ends without the person
   closing it, so the launcher can offer to continue there.
   auto_changed: the game has run (or changed) since the last one. auto_ours: the file holds this session's game, so
   closing it makes the file useless; before that it may be an earlier session's, kept through a short visit. */
#define AUTO_KEEP_FRAMES 3600 /* about a minute of play: older, it could take back a save made inside the game since */
static int auto_changed,auto_ours,auto_kept=1;static unsigned auto_since;static double auto_began;static size_t auto_size;
static void auto_path(char *out,size_t size){snprintf(out,size,"%s" SEP "auto.state",system_dir);}
static void auto_forget(void){
    char path[4300],progress[4400];auto_path(path,sizeof(path));snprintf(progress,sizeof(progress),"%s.achievements",path);auto_ours=auto_kept=0;
    void *job=eh_write_begin();eh_write_add(job,2,path,NULL,0,0);eh_write_add(job,2,progress,NULL,0,0);eh_write_submit(job);
}
static int quit_after_writes;
static void finish_writes(void){
    for(unsigned i=0;i<write_count;){
        int outcome=eh_write_status(writes[i].ticket);
        if(!outcome){i++;continue;}
        int what=writes[i].what;unsigned slot=writes[i].slot;
        memmove(&writes[i],&writes[i+1],(write_count-i-1)*sizeof(writes[0]));write_count--;
        if(what==WRITE_UNDO){undo_ready=outcome>0;eventf("{\"event\":\"undo-load\",\"available\":%s}",undo_ready?"true":"false");continue;}
        /* Nobody asked for this one: it is only logged, with what it cost. */
        if(what==WRITE_AUTO){if(outcome>0)fprintf(stderr,"Return point: %zu KB kept in %.0f ms\n",auto_size/1024,now_ms()-auto_began);else{fprintf(stderr,"Return point: it could not be written\n");auto_changed=1;}continue;}
        if(what==WRITE_SCREENSHOT){if(outcome>0)eventf("{\"event\":\"screenshot\"}");else eventf("{\"event\":\"error\",\"message\":\"The screenshot could not be saved.\"}");continue;}
        if(outcome<0){eventf("{\"event\":\"error\",\"message\":\"This game could not save a state right now.\"}");continue;}
        if(outcome==2)fprintf(stderr,"State %u saved, but its preview could not be written\n",slot);
        if(what==WRITE_RESUME){eventf("{\"event\":\"resume-saved\"}");quit_after_writes=1;}
        else {system_message("Saved to slot %u",slot);eventf("{\"event\":\"state-saved\",\"slot\":%u}",slot);}
    }
}

/* Every dynamically resolved function uses the canonical prototype's signature. */
#define FUNCTIONS(X) \
 X(unsigned,retro_api_version,(void)) X(void,retro_init,(void)) X(void,retro_deinit,(void)) \
 X(void,retro_set_environment,(retro_environment_t)) X(void,retro_set_video_refresh,(retro_video_refresh_t)) \
 X(void,retro_set_audio_sample,(retro_audio_sample_t)) X(void,retro_set_audio_sample_batch,(retro_audio_sample_batch_t)) \
 X(void,retro_set_input_poll,(retro_input_poll_t)) X(void,retro_set_input_state,(retro_input_state_t)) \
 X(void,retro_get_system_info,(struct retro_system_info*)) X(void,retro_get_system_av_info,(struct retro_system_av_info*)) \
 X(bool,retro_load_game,(const struct retro_game_info*)) X(void,retro_unload_game,(void)) X(void,retro_run,(void)) \
 X(void,retro_reset,(void)) X(size_t,retro_serialize_size,(void)) X(bool,retro_serialize,(void*,size_t)) X(bool,retro_unserialize,(const void*,size_t)) \
 X(void,retro_set_controller_port_device,(unsigned,unsigned)) X(void*,retro_get_memory_data,(unsigned)) X(size_t,retro_get_memory_size,(unsigned))
#define DECLARE(ret,name,args) typedef ret (RETRO_CALLCONV *name##_fn) args; name##_fn p_##name;

/* Where an engine's frame spends time inside the player's callbacks (reported per frame at the end of a session). */
static double cb_video_ms,cb_audio_ms,cb_input_ms;
static double cb_now(void){
#ifdef _WIN32
    return now_ms();
#else
    return 0;
#endif
}
static void timed_video(const void *data,unsigned width,unsigned height,size_t pitch){double t=cb_now();video(data,width,height,pitch);cb_video_ms+=cb_now()-t;}
static size_t timed_audio(const int16_t *data,size_t frames){double t=cb_now();size_t n=audio_batch(data,frames);cb_audio_ms+=cb_now()-t;return n;}
static void timed_poll(void){double t=cb_now();input_poll();cb_input_ms+=cb_now()-t;}
static int16_t timed_state(unsigned port,unsigned device,unsigned index,unsigned id){double t=cb_now();int16_t v=input_state(port,device,index,id);cb_input_ms+=cb_now()-t;return v;}

/* Start-up milestones in the session log, so a slow start says where it waited (loading the engine from a slow drive,
   the engine opening the game, achievements, the first picture). */
static double run_started;
static void milestone(const char *what){if(run_started>0)fprintf(stderr,"Start-up: %s after %.0f ms\n",what,now_ms()-run_started);}
#ifndef _WIN32
/* The last picture with "Loading" over it, drawn before an engine restores a state: Azahar takes a second or more, and
   nothing else can be drawn meanwhile. It stays until the engine draws the restored game: a renderer that starts over
   delivers black first (4 s at most), or the picture from before the load once or twice more. Small states restore within a frame; no card for them. */
#define LOADING_CARD_BYTES (4u*1024*1024)
static uint32_t *held_frame;static unsigned held_w,held_h,held_stale;static uint64_t held_hash;static double held_until;static char held_text[32],held_notice[32];
static uint64_t picture_hash(void){
    uint64_t h=1469598103934665603u;for(size_t i=0,n=(size_t)frame_width*frame_height;i<n;i++)h=(h^(framebuffer[i]&0xffffffu))*1099511628211u;return h;
}
static int show_held(void){
    eh_desktop_loading(held_text);int ok=eh_desktop_video(held_frame,held_w,held_h,integer_scaling,smooth_scaling);eh_desktop_loading(NULL);return ok;
}
static void held_end(void){free(held_frame);held_frame=NULL;if(held_notice[0])system_message("%s",held_notice);held_notice[0]=0;}
static void show_loading(const char *text,size_t state_size){
    held_end();
    if(!show_window||!frame_width||!frame_height||state_size<LOADING_CARD_BYTES)return;
    size_t bytes=(size_t)frame_width*frame_height*4;held_frame=malloc(bytes);if(!held_frame)return;
    picture_fetch();held_hash=picture_hash();held_stale=3;
    memcpy(held_frame,framebuffer,bytes);presentation_filter(held_frame,frame_width,frame_height);
    held_w=frame_width;held_h=frame_height;snprintf(held_text,sizeof(held_text),"%s",text);
#ifdef __ANDROID__
    if(eh_desktop_background())return; /* No surface to draw on yet: behind the launcher's menu, which shows the load. */
#endif
    show_held();
}
/* The restore is over: the card waits for the first picture, or goes at once when nothing was restored. */
static void loading_done(int restored,const char *notice){
    if(!held_frame){if(restored&&notice[0])system_message("%s",notice);return;}
    held_until=now_ms()+4000;snprintf(held_notice,sizeof(held_notice),"%s",restored?notice:"");
    if(!restored){held_end();frame_ready=1;}
}
static int held_on_screen(void){
    if(!held_frame)return 0;
    if(now_ms()<held_until){
        picture_fetch();
        size_t n=(size_t)frame_width*frame_height,i=0;while(i<n&&!(framebuffer[i]&0xffffffu))i++;
        if(i==n)return 1;
        if(held_stale&&held_w==frame_width&&held_h==frame_height&&picture_hash()==held_hash){held_stale--;return 1;}
    }
    held_end();return 0;
}
#endif
/* Restores a state, with the card around it and the time it took in the session log. */
static int load_with_card(bool (RETRO_CALLCONV *unserialize)(const void*,size_t),const void *state,size_t size,const char *text,const char *notice){
#ifndef _WIN32
    show_loading(text,size);
#else
    (void)text;
#endif
    double began=now_ms();int ok=restore_state(unserialize,state,size);
    fprintf(stderr,"State %s in %.0f ms\n",ok?"restored":"refused",now_ms()-began);
#ifndef _WIN32
    loading_done(ok,notice);
#else
    if(ok&&notice[0])system_message("%s",notice);
#endif
    return ok;
}
/* Keeps the present for "Undo load state". A game that cannot save right now still loads, without an undo. */
static int undo_keep(size_t (RETRO_CALLCONV *serialize_size)(void),bool (RETRO_CALLCONV *serialize)(void*,size_t)){
    char path[4300];undo_path(path,sizeof(path));
    size_t size=serialize_size();void *state=size&&size<=256u*1024*1024?malloc(size):NULL;
    if(state&&serialize(state,size))save_state_async(state,size,path,NULL,WRITE_UNDO,0);
    else{undo_forget();eventf("{\"event\":\"undo-load\",\"available\":false}");}
    free(state);return 1;
}
/* Keeps the automatic point. The caller has the game paused, or ended by the launcher going away. */
static void auto_keep(size_t (RETRO_CALLCONV *serialize_size)(void),bool (RETRO_CALLCONV *serialize)(void*,size_t),unsigned frames){
    if(!controlled||!auto_changed||netplay_active||eh_ra_hardcore()||resume_state||!video_frames||fault)return;
    char path[4300];auto_path(path,sizeof(path));auto_began=now_ms();
    size_t size=serialize_size();void *state=size&&size<=256u*1024*1024?malloc(size):NULL;
    if(state&&serialize(state,size)){
        fprintf(stderr,"Return point: taken in %.0f ms\n",now_ms()-auto_began);
        save_state_async(state,size,path,NULL,WRITE_AUTO,0);auto_size=size;auto_changed=0;auto_ours=auto_kept=1;auto_since=frames;
    }else fprintf(stderr,"Return point: this game could not save a state right now\n");
    free(state);
}
int eh_run(const char *core,const char *content,const char *save,unsigned limit,int mode,uintptr_t parent){
    run_started=now_ms();
    const char *diagnostic=getenv("EMUHALL_DIAGNOSTICS");diagnostic_mode=diagnostic&&!strcmp(diagnostic,"1");
#ifndef _WIN32
    uint32_t *display_frame=NULL;
#endif

    int result=1,initialized=0,loaded=0;void *rom=NULL;FILE *file=NULL;size_t rom_size=0;unsigned frames=0,paced=0;
    variable_states=getenv("EMUHALL_VARIABLE_STATES")&&!strcmp(getenv("EMUHALL_VARIABLE_STATES"),"1");
    show_window=mode==MODE_WINDOW||mode==MODE_EMBED;embedded=mode==MODE_EMBED;controlled=mode==MODE_EMBED||mode==MODE_CONTROL||getenv("EMUHALL_WAIT_FOR_LAUNCHER");
    FUNCTIONS(DECLARE)
#ifdef _WIN32
    InitializeCriticalSection(&queue_lock);InitializeCriticalSection(&paint_lock);InitializeCriticalSection(&event_lock);event_lock_ready=1;
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
    wchar_t *core_w=wide(core);HMODULE library=core_w?LoadLibraryExW(core_w,NULL,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS):NULL;free(core_w);
#define LOAD(ret,name,args) { FARPROC symbol=GetProcAddress(library,#name); if(sizeof(symbol)!=sizeof(p_##name))goto cleanup; memcpy(&p_##name,&symbol,sizeof(p_##name)); if(!p_##name){fprintf(stderr,"Missing required core symbol: %s\n",#name);goto cleanup;} }
#else
    eh_desktop_embed(embedded?parent:0);
#ifdef __ANDROID__
    /* Before the engine: an engine that keeps its own handler (ARMSX2, Dolphin) hands the faults it cannot fix to the one that was there first. */
    crash_locator_install();
#endif
    void *library=dlopen(core,RTLD_NOW|RTLD_LOCAL);
    if(!library){const char *why=dlerror();fprintf(stderr,"Engine library: %s\n",why?why:"unknown error");}
#define LOAD(ret,name,args) p_##name=(name##_fn)dlsym(library,#name);if(!p_##name){fprintf(stderr,"Missing required core symbol: %s\n",#name);goto cleanup;}

#endif
    if(!library){fprintf(stderr,"Cannot load this emulator build\n");goto cleanup;}
    /* Engines get the managed per-game profile folder, never the launcher's working directory. */
    /* The launcher names the profile (save states, the engine's files) when the in-game save lives elsewhere (its own
       file in the console's folder); otherwise it is the save's folder. */
    {const char *named=getenv("EMUHALL_PROFILE_DIR");
    if(named&&*named){if(snprintf(profile_dir,sizeof(profile_dir),"%s",named)>=(int)sizeof(profile_dir))goto cleanup;system_dir=profile_dir;}
    else{
    if(snprintf(profile_dir,sizeof(profile_dir),"%s",save)>=(int)sizeof(profile_dir))goto cleanup;
    {char *slash=strrchr(profile_dir,'/'),*back=strrchr(profile_dir,'\\');if(back>slash)slash=back;if(slash){*slash=0;system_dir=profile_dir;}}}}
    load_option_overrides();
    FUNCTIONS(LOAD)
    engine_run=p_retro_run;
#ifdef _WIN32
    FARPROC cheat_symbol=GetProcAddress(library,"retro_cheat_set"),reset_symbol=GetProcAddress(library,"retro_cheat_reset");memcpy(&set_cheat,&cheat_symbol,sizeof(set_cheat));memcpy(&reset_cheats,&reset_symbol,sizeof(reset_cheats));FARPROC typed_symbol=GetProcAddress(library,"emuhall_cheat_set_v1");memcpy(&typed_cheat,&typed_symbol,sizeof(typed_cheat));
#else
    set_cheat=(cheat_set_fn)dlsym(library,"retro_cheat_set");reset_cheats=(cheat_reset_fn)dlsym(library,"retro_cheat_reset");typed_cheat=(typed_cheat_fn)dlsym(library,"emuhall_cheat_set_v1");
#endif
    milestone("engine loaded");
    if(p_retro_api_version()!=RETRO_API_VERSION){fprintf(stderr,"Unsupported Libretro API version\n");goto cleanup;}
    snprintf(core_path,sizeof(core_path),"%s",core);
    framebuffer=calloc((size_t)frame_cap_w*frame_cap_h,sizeof(uint32_t));if(!framebuffer)goto cleanup;
    p_retro_set_environment(environment);p_retro_set_video_refresh(timed_video);p_retro_set_audio_sample(audio_sample);p_retro_set_audio_sample_batch(timed_audio);p_retro_set_input_poll(timed_poll);p_retro_set_input_state(timed_state);
    p_retro_init();initialized=1;
    struct retro_system_info info;memset(&info,0,sizeof(info));p_retro_get_system_info(&info);
    fprintf(stderr,"Engine: %s %s\n",info.library_name?info.library_name:"?",info.library_version?info.library_version:"?");
    eh_ra_set_core(info.library_name,info.library_version);
    snprintf(engine_name,sizeof(engine_name),"%s",info.library_name?info.library_name:"");
    struct retro_game_info game;memset(&game,0,sizeof(game));game.path=content;
    if(mode==MODE_INSPECT){
        /* No user content: a short synthetic probe lets engines which register options during
           load_game advertise their definitions. Never run frames or access a user's saves. */
        static const unsigned char probe[65536]="EMUHALL-OPTION-PROBE";
        game.data=probe;game.size=32;
        emit_properties();
        if(p_retro_load_game(&game)){loaded=1;}
        /* The list is complete here. Shutting an engine down can take seconds (some never finish without a game),
           so the launcher reads up to this line and ends the probe instead of waiting for the exit. */
        emit_properties();eventf("{\"event\":\"inspect-done\"}");
        /* A probe keeps nothing (no game, no saves): its process ends here, before the engine's shutdown. */
        watchdog_end(0,"Options listed");
    }
    if(!needs_fullpath(info.need_fullpath,content)){file=open_file(content,"rb");if(!file){fprintf(stderr,"Game file unavailable\n");goto cleanup;}if(fseek(file,0,SEEK_END))goto cleanup;long length=ftell(file);if(length<=0||length>1024L*1024*1024){fprintf(stderr,"Game is larger than 1 GB; this engine would need to stream it\n");goto cleanup;}rewind(file);rom_size=(size_t)length;/* Snes9x checks both LoROM and HiROM header offsets before testing the length.
       Keep a zeroed 64K backing allocation for small homebrew without changing the declared bytes or identity. */
    rom=calloc(rom_size<65536?65536:rom_size,1);if(!rom||fread(rom,1,rom_size,file)!=rom_size)goto cleanup;fclose(file);file=NULL;game.data=rom;game.size=rom_size;
    if(getenv("EMUHALL_SYSTEM")&&!strcmp(getenv("EMUHALL_SYSTEM"),"pce"))hucard_bit_order(rom,rom_size);}
    describe_content(content,game.data,game.size);
    milestone("engine started");
    if(!p_retro_load_game(&game)){fprintf(stderr,"%s\n",hw_renderer_error?hw_renderer_error:"This engine could not load the game");goto cleanup;}loaded=1;
    if(controlled)undo_forget();
    milestone("game opened");
    fprintf(stderr,"Graphics: %s\n",!hw_active?"drawn by the engine on the CPU":hw_vk?"Vulkan":hw_d3d?"Direct3D":"OpenGL");
#ifdef _WIN32
    /* melonDS registers its layout options in load_game, not set_environment. */
    nds_pointer_layout=strcmp(core_option("melonds_screen_layout1",""),"")!=0;
#endif
    for(unsigned port=0;port<controller_ports;port++)p_retro_set_controller_port_device(port,controller_devices[port]);
    struct retro_system_av_info av;memset(&av,0,sizeof(av));p_retro_get_system_av_info(&av);
    /* Some cores publish conservative placeholder maxima, then set their actual layout during load_game. */
    if(geometry_reported)av.geometry=current_geometry;
    bound_geometry(&av.geometry,FRAME_LIMIT,FRAME_LIMIT);
    current_geometry=av.geometry;atomic_store(&display_aspect,av.geometry.aspect_ratio);geometry_reported=1;
    if(!av.geometry.base_width||!av.geometry.base_height||av.geometry.max_width>FRAME_LIMIT||av.geometry.max_height>FRAME_LIMIT||!isfinite(av.timing.fps)||av.timing.fps<1||av.timing.fps>1000||!isfinite(av.timing.sample_rate)||av.timing.sample_rate<8000||av.timing.sample_rate>192000){fprintf(stderr,"Unsupported video or audio geometry\n");goto cleanup;}
    live_av=&av;
    {unsigned w=av.geometry.max_width>av.geometry.base_width?av.geometry.max_width:av.geometry.base_width,h=av.geometry.max_height>av.geometry.base_height?av.geometry.max_height:av.geometry.base_height;
     if(w>frame_cap_w||h>frame_cap_h){
        unsigned cw=w>frame_cap_w?w:frame_cap_w,ch=h>frame_cap_h?h:frame_cap_h;uint32_t *grown=calloc((size_t)cw*ch,sizeof(uint32_t));
        if(!grown){fprintf(stderr,"Not enough memory for this engine's picture\n");goto cleanup;}
        free(framebuffer);framebuffer=grown;frame_cap_w=cw;frame_cap_h=ch;
     }}
    if(hw_active){
        unsigned w=av.geometry.max_width>av.geometry.base_width?av.geometry.max_width:av.geometry.base_width;
        unsigned h=av.geometry.max_height>av.geometry.base_height?av.geometry.max_height:av.geometry.base_height;
        if(hw_vk&&!eh_vk_create()){fprintf(stderr,"Vulkan is not available on this graphics card. Choose another renderer in the game's console options.\n");goto cleanup;}
        if(!hw_d3d&&!hw_vk&&!eh_gl_framebuffer(w,h,hw.depth,hw.stencil)){fprintf(stderr,"The graphics card could not set up this engine's picture\n");goto cleanup;}
        if(hw.context_reset)hw.context_reset();
    }
    size_t save_size=p_retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);void *save_memory=p_retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if(save_size>16*1024*1024||(save_size&&!save_memory)){fprintf(stderr,"Invalid save memory\n");goto cleanup;}
    if(save_size){file=open_file(save,"rb");if(file){
        /* Battery saves are the same bytes in every engine, but engines pad them differently (SkyEmu keeps a fixed
           128 KB Game Boy buffer, mGBA the cartridge's real size). Load the overlapping part; the original file is
           kept as .bak when this session writes its save. */
        if(fseek(file,0,SEEK_END)){goto cleanup;}
        long length=ftell(file);if(length<0){goto cleanup;}
        rewind(file);
        size_t usable=(size_t)length<save_size?(size_t)length:save_size;
        if((size_t)length!=save_size)fprintf(stderr,"Save file is %ld bytes and this engine uses %zu; loading the first %zu\n",length,save_size,usable);
        if(fread(save_memory,1,usable,file)!=usable){goto cleanup;}
        fclose(file);file=NULL;}}
    const char *resume_slot=getenv("EMUHALL_RESUME_SLOT");
    /* "1": the session saved on closing (resume.state); "auto": the automatic point. */
    const char *continuing=getenv("EMUHALL_RESUME_CONTINUE");int from_auto=continuing&&!strcmp(continuing,"auto");
    int continue_session=from_auto||(continuing&&!strcmp(continuing,"1"));
    if(continue_session)resume_slot="0";
    if(resume_slot&&*resume_slot){
        char *end;unsigned long slot=strtoul(resume_slot,&end,10);char path[4300];
        if(*end||(!continue_session&&(slot<1||slot>10))||netplay_active||eh_ra_hardcore())goto cleanup;
        if(from_auto){auto_path(path,sizeof(path));auto_ours=1;}
        else if(continue_session)snprintf(path,sizeof(path),"%s" SEP "resume.state",system_dir);
        else snprintf(path,sizeof(path),"%s" SEP "state%lu.state",system_dir,slot);
        const char *legacy=getenv("EMUHALL_LEGACY_STATE_SLOT");int older=legacy&&!strcmp(legacy,resume_slot);
        size_t size=older?eh_snapshot_legacy_size(path):eh_snapshot_size(path);void *state=size?malloc(size):NULL;
        int ok=state&&(older?eh_snapshot_legacy_load(path,state,size):eh_snapshot_load(path,state,size))==size&&(variable_states||size==p_retro_serialize_size());
        /* Hardware-rendered engines (PS2) finish creating their graphics device in their first frames; a state restored before
           that loses its picture (a flat colour). The verified state is applied once the first picture arrives. */
        if(ok&&hw_active){resume_state=state;resume_size=size;snprintf(resume_path,sizeof(resume_path),"%s",path);state=NULL;}
        else ok=ok&&p_retro_unserialize(state,size);
        free(state);
        if(!ok){fprintf(stderr,"%s Game not started.\n",!older&&eh_snapshot_settings_differ(path)?SETTINGS_STATE_MESSAGE:"The requested state could not be verified and restored.");goto cleanup;}
        if(!resume_state)eh_ra_load_progress(path);
    }
    if(controlled){
#ifdef _WIN32
        HANDLE reader=CreateThread(NULL,0,command_reader,NULL,0,NULL);if(!reader)goto cleanup;CloseHandle(reader);
#else
        pthread_t reader;if(pthread_create(&reader,NULL,command_reader,NULL))goto cleanup;pthread_detach(reader);
#endif
    }
    netplay_active=eh_netplay_start();if(netplay_active<0){if(quit)result=0;goto cleanup;}
    if(netplay_active)p_retro_set_controller_port_device(1,RETRO_DEVICE_JOYPAD);
#ifdef _WIN32
    LARGE_INTEGER frequency,start;QueryPerformanceFrequency(&frequency);QueryPerformanceCounter(&start);
    if(show_window){
        /* Scale frames ourselves instead of Windows blurring the whole window; per-monitor so sizes match the launcher's. */
        typedef BOOL (WINAPI *SetDpiContextFn)(HANDLE);FARPROC dpi_symbol=GetProcAddress(GetModuleHandleW(L"user32.dll"),"SetProcessDpiAwarenessContext");SetDpiContextFn set_dpi_context;memcpy(&set_dpi_context,&dpi_symbol,sizeof(set_dpi_context));
        if(!set_dpi_context||!set_dpi_context((HANDLE)-4))SetProcessDPIAware();
        WNDCLASSW wc;memset(&wc,0,sizeof(wc));wc.style=CS_DBLCLKS;wc.lpfnWndProc=wnd_proc;wc.hInstance=GetModuleHandleW(NULL);wc.lpszClassName=L"EmuHallPlay";wc.hCursor=LoadCursor(NULL,IDC_ARROW);RegisterClassW(&wc);
        if(embedded){
            /* A borderless popup owned by the launcher window and kept over its client area. Owned windows always
               sit above their owner, so the launcher's GPU-composited web view can never cover the game (a child
               window would share the owner's surface and be painted over). It never activates: the launcher stays
               the foreground window and keyboard focus stays in the page. */
            parent_window=(HWND)parent;RECT r;POINT origin={0,0};
            if(!IsWindow(parent_window)||!GetClientRect(parent_window,&r)||!ClientToScreen(parent_window,&origin)){fprintf(stderr,"Launcher window unavailable\n");goto cleanup;}
            window=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,wc.lpszClassName,L"EmuHall game",WS_POPUP|WS_VISIBLE,origin.x,origin.y,r.right,r.bottom,parent_window,NULL,wc.hInstance,NULL);if(!window)goto cleanup;
        }else{
            HDC screen=GetDC(NULL);int dpi=screen?GetDeviceCaps(screen,LOGPIXELSX):96;if(screen)ReleaseDC(NULL,screen);if(dpi<96)dpi=96;
            window=CreateWindowW(wc.lpszClassName,L"EmuHall | Arrows, Z/X, Enter | Esc to return",WS_OVERLAPPEDWINDOW|WS_VISIBLE,CW_USEDEFAULT,CW_USEDEFAULT,960*dpi/96,720*dpi/96,NULL,NULL,wc.hInstance,NULL);if(!window)goto cleanup;
            ShowWindow(window,SW_SHOWNORMAL);
        }
        UpdateWindow(window);
        timeBeginPeriod(1);prefer_realtime_scheduling();core_rate=av.timing.sample_rate;
        DWM_TIMING_INFO timing;memset(&timing,0,sizeof(timing));timing.cbSize=sizeof(timing);
        if(DwmGetCompositionTimingInfo(NULL,&timing)==S_OK&&timing.rateRefresh.uiDenominator){double hz=(double)timing.rateRefresh.uiNumerator/timing.rateRefresh.uiDenominator;vsync_fits=vsync_mode=fabs(hz/av.timing.fps-1.0)<0.01;refresh_ms=1000.0/hz;}
        open_vblank(embedded?parent_window:GetDesktopWindow());
        for(int i=0;i<QUEUE_SLOTS;i++){slots[i]=calloc((size_t)frame_cap_w*frame_cap_h,4);if(!slots[i])goto cleanup;}
        InitializeCriticalSection(&frame_lock);frame_taken=CreateEventW(NULL,FALSE,FALSE,NULL);
        InitializeCriticalSection(&overlay_lock);
        if(hw_d3d==RETRO_HW_CONTEXT_D3D11&&window)gpu_present=eh_d3d_present_attach(window);
        else if(hw_vk&&window)gpu_present=eh_vk_present_attach(window);
        /* The swap chain shows each frame as it comes; the presenter's queue (and the display-paced mode that waits on it)
           is not used, so the sound card paces the game. */
        if(gpu_present)vsync_mode=vsync_fits=0;
        presenter=CreateThread(NULL,0,present_loop,NULL,0,NULL);if(!presenter||!frame_taken)goto cleanup;
        WAVEFORMATEX format;memset(&format,0,sizeof(format));format.wFormatTag=WAVE_FORMAT_PCM;format.nChannels=2;format.nSamplesPerSec=OUT_RATE;format.wBitsPerSample=16;format.nBlockAlign=4;format.nAvgBytesPerSec=format.nSamplesPerSec*4;
        if(waveOutOpen(&wave,WAVE_MAPPER,&format,0,0,CALLBACK_NULL)!=MMSYSERR_NOERROR){fprintf(stderr,"Cannot open audio output\n");goto cleanup;}
        InitializeCriticalSection(&audio_lock);
        for(unsigned i=0;i<BLOCKS;i++){
            WAVEHDR *header=&audio_headers[i];memset(header,0,sizeof(*header));header->lpData=(char*)audio_blocks[i];header->dwBufferLength=BLOCK_FRAMES*4;
            if(waveOutPrepareHeader(wave,header,sizeof(*header))!=MMSYSERR_NOERROR){fprintf(stderr,"Cannot prepare audio output buffers\n");goto cleanup;}
        }
        audio_wake=CreateEventW(NULL,FALSE,FALSE,NULL);
        audio_prime_enabled=getenv("EMUHALL_SYSTEM")&&!strcmp(getenv("EMUHALL_SYSTEM"),"ps2");
        if(audio_prime_enabled)audio_priming=waveOutPause(wave)==MMSYSERR_NOERROR;
        audio_thread=audio_wake?CreateThread(NULL,0,audio_loop,NULL,0,NULL):NULL;if(!audio_thread)goto cleanup;
        if(!eh_pad_init())fprintf(stderr,"SDL3.dll unavailable: only Xbox-style (XInput) controllers will work\n");
    }
#endif
#ifndef _WIN32
    if(show_window){if(!eh_desktop_open(av.timing.sample_rate,0))goto cleanup;eh_pad_init();display_frame=malloc((size_t)frame_cap_w*frame_cap_h*4u);if(!display_frame)goto cleanup;
        eh_desktop_picture(scale_mode,(int)screen_filter);
        if(hw_active&&!hw_d3d&&!netplay_active){gpu_share=hw_vk?eh_desktop_shared_vulkan():eh_desktop_shared();fprintf(stderr,"Frames: %s\n",gpu_share?"shown by the graphics card":"read back from the graphics card");}
    }
    double speed_brake_ms=0;unsigned brakes=0; /* an engine that runs more than a console frame in a call: eh_speed_brake */
    double deadline=show_window?now_ms():0;pace_debug=getenv("EMUHALL_PACE_DEBUG")!=NULL;
#endif
    temporal_supported=getenv("EMUHALL_TEMPORAL_SUPPORTED")&&!strcmp(getenv("EMUHALL_TEMPORAL_SUPPORTED"),"1")&&!hw_active&&!netplay_active;
    runahead_supported=temporal_supported&&(!getenv("EMUHALL_RUNAHEAD_SUPPORTED")||!strcmp(getenv("EMUHALL_RUNAHEAD_SUPPORTED"),"1"));
    rewind_engine.size=p_retro_serialize_size;rewind_engine.save=p_retro_serialize;rewind_engine.load=p_retro_unserialize;
    {
#ifdef _WIN32
        FARPROC begin=GetProcAddress(library,"retro_emuhall_rewind_begin"),finish=GetProcAddress(library,"retro_emuhall_rewind_finish"),load=GetProcAddress(library,"retro_emuhall_rewind_load"),need=GetProcAddress(library,"retro_emuhall_rewind_size");
#else
        void *begin=dlsym(library,"retro_emuhall_rewind_begin"),*finish=dlsym(library,"retro_emuhall_rewind_finish"),*load=dlsym(library,"retro_emuhall_rewind_load"),*need=dlsym(library,"retro_emuhall_rewind_size");
#endif
        if(begin&&finish&&load){memcpy(&rewind_engine.begin,&begin,sizeof(begin));memcpy(&rewind_engine.finish,&finish,sizeof(finish));memcpy(&rewind_engine.quick_load,&load,sizeof(load));if(need)memcpy(&rewind_engine.size,&need,sizeof(need));}
    }
    if(controlled)eventf("{\"event\":\"started\"}");
    int left_app=0; /* Android: the game left the screen while it was played */
    int launch_wait=getenv("EMUHALL_WAIT_FOR_LAUNCHER")&&!strcmp(getenv("EMUHALL_WAIT_FOR_LAUNCHER"),"1");
    double fps_start=0;unsigned fps_frames=0;
    {
#ifdef _WIN32
        HANDLE dog=CreateThread(NULL,0,watchdog_thread,NULL,0,NULL);if(dog)CloseHandle(dog);
#else
        pthread_t dog;if(!pthread_create(&dog,NULL,watchdog_thread,NULL))pthread_detach(dog);
#endif
        /* Netplay waits for the other player inside a frame, with its own timeouts. */
        watchdog_armed=!netplay_active;
    }
    while(!quit&&(!limit||frames<limit)){
        heartbeat++;
        if(write_count)finish_writes();
        if(quit_after_writes){quit_asked=1;quit=1;continue;}
        if(paused||launch_wait){fps_start=0;fps_frames=0;}
#ifdef _WIN32
        loop_phase="handling window messages";
        if(show_window){MSG msg;while(PeekMessageW(&msg,NULL,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}}
        loop_phase="following the launcher's window";
        if(embedded&&!quit){
            /* Follow the launcher window's client area as it moves and resizes; stop if it is gone. */
            RECT pr,wr;POINT origin={0,0};if(!IsWindow(parent_window)){quit=1;break;}
            GetClientRect(parent_window,&pr);ClientToScreen(parent_window,&origin);GetWindowRect(window,&wr);
            if(wr.left!=origin.x||wr.top!=origin.y||wr.right-wr.left!=pr.right||wr.bottom-wr.top!=pr.bottom)SetWindowPos(window,NULL,origin.x,origin.y,pr.right,pr.bottom,SWP_NOZORDER|SWP_NOACTIVATE);
            /* The popup never has focus. Read pause keys on their rising edges, so a held Space cannot reopen
               the menu when the page resumes the session. */
            static int esc_down=1,space_down=1;int esc=(GetAsyncKeyState(VK_ESCAPE)&0x8000)!=0,space=(GetAsyncKeyState(VK_SPACE)&0x8000)!=0;
            if(((esc&&!esc_down)||(space&&!space_down))&&has_input_focus())menu_requested=1;
            esc_down=esc;space_down=space;
        }
#endif
#ifndef _WIN32
        if(show_window){int events=eh_desktop_poll();if(events&8)left_app=1;if(events&2)quit=1;if(events&1){if(controlled)menu_requested=1;else quit=1;}
            if((events&4)&&!paused)eventf("{\"event\":\"fullscreen-toggle\"}");}
#endif
        if(quit)break;
        loop_phase="running a frame of the game";
        rewind_refresh();eh_pad_fast(controlled&&!netplay_active);
        int back=0; /* this turn goes back in time instead of running the game */
        if(!paused&&!launch_wait){
            back=rewind_held();if(!back){rewind_end(0);rewind_empty=0;}
            limit_turn(av.timing.fps);
            auto_changed=1;if(controlled&&auto_kept&&frames-auto_since>AUTO_KEEP_FRAMES)auto_forget();
            double t0=now_ms();
            size_t audio_before_run=audio_frames;
            if(back){
                read_inputs();rewind_back(av.timing.fps);eh_ra_idle();fps_start=0;fps_frames=0;
                back=rewinding; /* nothing kept yet: the game plays on */
            }
            if(!back){
            if(netplay_active){
                uint16_t local=0;
                eh_pad_read(&pad);if(has_input_focus()){local=mapped_pad();for(unsigned i=0;i<16;i++)if(key_down(i))local|=1u<<i;}
                int64_t inputs=eh_netplay_frame(frames,local,frame_hash);if(inputs<0){if(quit)result=0;goto cleanup;}
                netplay_inputs[0]=(uint16_t)inputs;netplay_inputs[1]=(uint16_t)(inputs>>16);
            }
            if(eh_memory_cheat_active()&&!eh_ra_hardcore()&&!netplay_active)eh_memory_cheat_apply(p_retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM),p_retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM));
            report_frame_time();
#ifdef _WIN32
            /* Engines with automatic frame skipping (SET_AUDIO_BUFFER_STATUS_CALLBACK) read how full the sound queue is. */
            if(audio_status&&wave&&!speculating){double queued_ms=(double)ring_count*1000.0/OUT_RATE;unsigned occupancy=(unsigned)fmin(100.0,queued_ms/(AUDIO_TARGET_MS*2.0)*100.0);audio_status(true,occupancy,queued_ms<AUDIO_TARGET_MS/4.0);}
#else
            /* The clock paces the game here, so sound runs short exactly when the game falls behind it: on time reads as half
               full (as a healthy queue does on Windows), two frames behind as empty, and one frame behind asks for a skip. */
            if(audio_status&&show_window&&!speculating){
                double late=now_ms()-deadline;if(late<0||late>250)late=0; /* a pause or a load, not a slow game: the clock starts again */
                double behind=late*av.timing.fps/1000.0;
                audio_status(true,behind>=2?0:(unsigned)(50.0-25.0*behind),behind>=1);
            }
#endif
            run_engine();frames++;paced++;eh_ra_frame();
            if(frames==1){milestone("first frame");
#ifdef _WIN32
                keep_program_resident();
#endif
            }
            if(early_cheats_pending){if(reset_cheats&&set_cheat&&!eh_ra_hardcore()&&!netplay_active){reset_cheats();for(unsigned i=0;i<32;i++)if(early_cheat[i])set_cheat(i,early_enabled[i],early_cheat[i]);}early_cheats_clear();}
#ifdef _WIN32
            if(wave)audio_window(av.timing.fps);
#endif
            if(resume_state&&(video_frames||frames>=600)){ /* once a picture has been delivered: the engine is fully up */
                int restored=load_with_card(p_retro_unserialize,resume_state,resume_size,"Loading your game","");free(resume_state);resume_state=NULL;
                if(!restored){fprintf(stderr,"%s Game not started.\n",eh_snapshot_settings_differ(resume_path)?SETTINGS_STATE_MESSAGE:"The requested state could not be restored.");goto cleanup;}
#ifdef _WIN32
                audio_reprime();
#endif
                eh_ra_load_progress(resume_path);
            }
            {double stamp=(double)hint_now();if(!fps_start)fps_start=stamp;fps_frames++;if(stamp-fps_start>=1000){int measured=(int)(fps_frames*1000000.0/(stamp-fps_start));atomic_store(&fps_milli,measured/(int)limit_every);eventf("{\"event\":\"metrics\",\"fps\":%.2f}",measured/1000.0);fps_start=stamp;fps_frames=0;}}
            rewind_record(now_ms()-t0,av.timing.fps);
            if(temporal_supported&&!eh_ra_temporal_safe())temporal_supported=runahead_enabled=0;
            if(temporal_supported&&runahead_enabled&&!eh_ra_hardcore()&&!fault){
                size_t state_size=p_retro_serialize_size();
                if(state_size&&state_size<=32u*1024*1024){
                    void *state=malloc(state_size);
                    if(state&&p_retro_serialize(state,state_size)){
                        for(unsigned i=0;i<16;i++)cached_keys[i]=key_down(i);
                        speculating=1;report_frame_time();run_engine();speculating=0;
                        if(!p_retro_unserialize(state,state_size)){free(state);fault=1;fprintf(stderr,"Runahead restore failed; previous saves preserved\n");goto cleanup;}
                    }else{runahead_enabled=0;eventf("{\"event\":\"runtime\",\"message\":\"This engine could not run ahead.\"}");}
                    free(state);
                }else{
                    temporal_supported=runahead_enabled=0;
                    eventf("{\"event\":\"runtime\",\"temporalSupported\":false,\"runahead\":false,\"message\":\"This game's states are too large to run ahead.\"}");
                }
            }
            }
#ifndef _WIN32
            /* Emulation time per frame (including a GPU engine's read-back), for the session summary. */
            double run_ms=now_ms()-t0;if(!back){emulate_total_ms+=run_ms;if(run_ms>emulate_worst_ms)emulate_worst_ms=run_ms;}
            static double shown_before;
            if(!back){static double ahead_ms;double wait=eh_speed_brake(&ahead_ms,(double)(audio_frames-audio_before_run)*1000.0/av.timing.sample_rate,1000.0/av.timing.fps);
            if(wait>0)brakes++;speed_brake_ms=fast_forward?wait*100.0/fast_forward_speed:wait;}
            if(show_window&&!back){eh_desktop_audio_frame(run_ms+shown_before,fast_forward?fast_forward_speed:100);eh_desktop_frame_rate(av.timing.fps);}
            {double p0=now_ms();
            int due=show_window&&show_turn,fresh=frame_ready; /* a picture the FPS limit skips waits for the next frame to replace it */
            if(due&&frame_ready&&held_on_screen()){if(!show_held()){fault=1;quit=1;}frame_ready=0;}
            if(due&&frame_ready&&frame_on_gpu){
                if(eh_desktop_video_shared(&shared_frame,integer_scaling))frame_ready=0;
                /* The window could not draw it: this frame's pixels, and reading back from here on. */
                else{picture_fetch();gpu_share=frame_on_gpu=0;fprintf(stderr,"The window could not draw the engine's picture; frames are read back\n");}
            }
            if(due&&frame_ready){
                const uint32_t *shown=framebuffer;
                /* A copy only for effects drawn into the picture itself: screenshots and rewind keep the engine's own. */
                if(screen_filter&&!eh_desktop_effects()){memcpy(display_frame,framebuffer,(size_t)frame_width*frame_height*4);presentation_filter(display_frame,frame_width,frame_height);shown=display_frame;}
                if(!eh_desktop_video(shown,frame_width,frame_height,integer_scaling,smooth_scaling)){fault=1;quit=1;}
                frame_ready=0;
            }
            if(due&&fresh&&!frame_ready&&!back)presented++;
            double shown_ms=now_ms()-p0;pace_present_ms+=shown_ms;shown_before=shown_ms;
            if(show_window&&!held_frame&&!back)eh_perf_frame(run_ms+shown_ms,1000.0/av.timing.fps/(fast_forward?fast_forward_speed/100.0:1.0));
            /* A visible freeze (over 100 ms for one frame) goes to the session log with where its time went, so a report
               can tell an engine stall (shader or pipeline builds, a slow CPU) from the picture's own path. Hitches were
               counted on Windows only; at most 200 lines a session. */
            if(show_window&&frames>30&&!fast_forward&&!back&&run_ms+shown_ms>100.0){
                hitches++;if(run_ms+shown_ms>worst_frame_ms)worst_frame_ms=run_ms+shown_ms;
                if(hitches<=200)fprintf(stderr,"Slow frame %u: %.0f ms (engine %.0f ms, picture %.0f ms)\n",frames,run_ms+shown_ms,run_ms,shown_ms);
            }}
#endif
#ifdef _WIN32
            double t1=now_ms();
            /* Engines drawing on the graphics card can still send a few ordinary frames (PCEE2 around a state load); with a
               swap chain nothing drains the queue, so they are not queued. */
            if(presenter&&frame_ready&&show_turn){if(!gpu_present)queue_frame();frame_ready=0;}
            ms_run=t1-t0;ms_present=now_ms()-t1;if(!back){emulate_total_ms+=ms_run;if(ms_run>emulate_worst_ms)emulate_worst_ms=ms_run;}
            if(wave&&core_rate>0&&audio_frames>audio_before_run){
                /* Audio gives guest duration even when a core advances two
                   console frames per call. Exclude the player's pacing wait. */
                double guest_ms=(double)(audio_frames-audio_before_run)*1000.0/core_rate;
                double ratio=ms_run/guest_ms;if(ratio>3.0)ratio=3.0;
                audio_work_ratio+=(ratio-audio_work_ratio)*0.1;
            }
            /* Development aid: EMUHALL_FRAME_DUMP=<folder> saves the picture and the average emulation time of
               every 500 frames, to check engines without a window. */
            static const char *dump_dir;static int dump_checked;static double dump_total;
            if(!dump_checked){dump_dir=getenv("EMUHALL_FRAME_DUMP");dump_checked=1;}
            if(dump_dir&&!back){dump_total+=ms_run;if(frames%500==0){char path[4300];snprintf(path,sizeof(path),"%s" SEP "frame-%05u.bmp",dump_dir,frames);
                write_bmp(path);fprintf(stderr,"frames %u-%u: %.2f ms per frame\n",frames-499,frames,dump_total/500);dump_total=0;}}
#endif
        }
        if(paused||launch_wait||!pad_focus())eh_pad_stop_rumble();
        int resync=rewind_resync;rewind_resync=0;char command[8192];
        while(controlled&&queue_pop(command)){
            snprintf(phase_command,sizeof(phase_command),"handling the launcher's \"%.*s\" command",(int)strcspn(command," "),command);
            loop_phase=phase_command;
            if(netplay_active&&strcmp(command,"quit")&&strcmp(command,"start")&&strcmp(command,"properties")&&strcmp(command,"controllers")&&strncmp(command,"set ",4)&&strncmp(command,"input-",6))continue;
            if(!strcmp(command,"start")){launch_wait=0;resync=1;continue;}
            /* The launcher left the screen with its pause menu open. A game that already plays again ignores it. */
            if(!strcmp(command,"auto-save")){if(paused&&!quit)auto_keep(p_retro_serialize_size,p_retro_serialize,frames);continue;}
            /* "core-option KEY VALUE": an engine option changed in the launcher while playing (never in netplay, above). */
            if(!strncmp(command,"core-option ",12)){
                char key[128]={0};const char *rest=command+12;size_t n=strcspn(rest," ");
                if(n&&n<sizeof(key)&&rest[n]==' '){memcpy(key,rest,n);set_option_override(key,rest+n+1);auto_changed=1;
#ifdef _WIN32
                    /* A layout chosen in the pause menu restarts the engine's layout sequence; touch follows it. */
                    if(!strncmp(key,"melonds_screen_layout",21)||!strcmp(key,"melonds_number_of_screen_layouts")){nds_layout_index=0;nds_pointer_layout=1;}
#endif
                }
                continue;
            }
            /* "touch-layout L|P": the person's arrangement of the touch buttons (desktop.c eh_desktop_touch_layout). */
            if(!strncmp(command,"touch-layout",12)&&(command[12]==' '||!command[12])){eh_desktop_touch_layout(command[12]?command+13:"");continue;}
            if(!strncmp(command,"set ",4)){
                char name[32]={0},value[32]={0};
                if(sscanf(command+4,"%31s %31s",name,value)==2){
                    if(!strcmp(name,"fps"))atomic_store(&fps_visible,!strcmp(value,"on"));
                    else if(!strcmp(name,"rumble"))eh_pad_rumble_enabled(!strcmp(value,"on"));
                    else if(!strcmp(name,"background"))background_input=!strcmp(value,"on");
                    else if(!strcmp(name,"touch"))eh_pad_touch_mode(!strcmp(value,"on")?1:!strcmp(value,"off")?2:0);
#ifdef __ANDROID__
                    else if(!strcmp(name,"orientation")&&show_window)eh_desktop_orientation(value);
                    else if(!strcmp(name,"shortcuts"))eh_desktop_touch_shortcuts(!strcmp(value,"on"));
                    else if(!strcmp(name,"stick"))eh_desktop_touch_stick_mode(value);
                    else if(!strcmp(name,"opacity"))eh_desktop_touch_opacity(atoi(value));
                    else if(!strcmp(name,"touch-3ds"))eh_desktop_touch_n3ds(!strcmp(value,"new"));
                    else if(!strcmp(name,"tap"))eh_desktop_touch_vibrate(!strcmp(value,"on"));
#endif
#ifdef _WIN32
                    else if(!strcmp(name,"detach-bottom")){set_detached_bottom(!strcmp(value,"on"));
                        if(!strcmp(value,"on")&&!detach_bottom)eventf("{\"event\":\"detach-bottom\",\"on\":false}");}
#endif
                    else if(!strcmp(name,"filter")){screen_filter=!strcmp(value,"crt")?1:!strcmp(value,"lcd")?2:!strcmp(value,"crt-soft")?3:!strcmp(value,"handheld")?4:!strcmp(value,"warm")?5:0;shader_failed=0;
#ifndef _WIN32
                        eh_desktop_picture(scale_mode,(int)screen_filter);
#endif
                    }
                    else if(!strcmp(name,"bezel"))atomic_store(&bezel_style,!strcmp(value,"console")?1:!strcmp(value,"arcade")?2:0);
                    else if(!strcmp(name,"rewind")){int on=!strcmp(value,"on");if(on&&!rewind_wanted)rewind_failed=rewind_bad_saves=0;rewind_wanted=on;if(rewind_refresh())continue;}
                    else if(!strcmp(name,"fps-limit"))fps_limit=!strcmp(value,"30")?30:60;
                    else if(!strcmp(name,"runahead"))runahead_enabled=runahead_supported&&eh_ra_temporal_safe()&&!netplay_active&&!eh_ra_hardcore()&&!strcmp(value,"1");
                    else if(!strcmp(name,"aspect"))atomic_store(&chosen_aspect,!strcmp(value,"4:3")?4.0f/3:!strcmp(value,"16:9")?16.0f/9:!strcmp(value,"pixels")?-1.0f:!strcmp(value,"stretch")?EH_ASPECT_STRETCH:0.0f);
                    else if(!strcmp(name,"scaling"))integer_scaling=!strcmp(value,"integer");
                    else if(!strcmp(name,"smoothing")){
                        smooth_scaling=!strcmp(value,"on")||!strcmp(value,"clean")||!strcmp(value,"fsr"); /* where only two ways exist */
                        scale_mode=!strcmp(value,"on")?EH_SCALE_SMOOTH:!strcmp(value,"clean")?EH_SCALE_CLEAN:!strcmp(value,"fsr")?EH_SCALE_FSR:EH_SCALE_SHARP;
#ifndef _WIN32
                        eh_desktop_picture(scale_mode,(int)screen_filter);
#endif
                    }
                    else if(!strcmp(name,"volume")){int v=atoi(value);if(v>=0&&v<=100)audio_volume=v;}
                    else if(!strcmp(name,"mute"))audio_muted=!strcmp(value,"on");
                    else if(!strcmp(name,"fast-mute"))fast_forward_mute=!strcmp(value,"on");
                    else if(!strcmp(name,"fast-speed")){unsigned speed=(unsigned)atoi(value);if(speed==150||speed==200||speed==300)fast_forward_speed=speed;}
                    else if(!strcmp(name,"latency"))max_pending=!strcmp(value,"low")?1:2;
                    else if(!strcmp(name,"sys.rewind")){int code=atoi(value);if(code>0&&code<256)rewind_key=code;}
                    else if(!strncmp(name,"sys.",4)){int code=atoi(value);for(unsigned i=0;i<21;i++)if(!strcmp(name+4,system_names[i])&&code>0&&code<256)system_keys[i]=code;}
                    else if(!strncmp(name,"pad.",4)){int code=atoi(value);for(int i=0;i<16;i++)if(!strcmp(name+4,key_names[i])&&code>=-1&&code<16)pad_map[i]=code<0?i:code;}
                    else if(!strncmp(name,"key.",4)){int code=atoi(value);for(int i=0;i<16;i++)if(!strcmp(name+4,key_names[i])&&code>0&&code<256)key_map[i]=code;}
                }
#ifdef _WIN32
                if(window)InvalidateRect(window,NULL,FALSE);
#endif
                if(!strcmp(name,"rewind")||!strcmp(name,"runahead"))emit_properties();
                continue;
            }
            if(!strncmp(command,"ra-login ",9)){
                milestone("achievements requested");
                eh_ra_start(command+9,content,rom,rom_size,(void*(*)(unsigned))p_retro_get_memory_data,(size_t(*)(unsigned))p_retro_get_memory_size);if(eh_ra_hardcore())options_changed=1;
                milestone("achievements started"); /* the engine re-reads options under hardcore rules */
                memset(command,0,sizeof(command));continue; /* The token does not linger in this buffer. */
            }
            if(!strcmp(command,"cheat-reset")){if(!eh_ra_hardcore()){eh_memory_cheat_reset();if(reset_cheats)reset_cheats();if(!frames)early_cheats_clear();}continue;}
            if(!strncmp(command,"cheat-memory ",13)){unsigned index,kind;int offset=0;const char *system=getenv("EMUHALL_SYSTEM");if(!eh_ra_hardcore()&&!netplay_active&&system&&sscanf(command+13,"%u %u %n",&index,&kind,&offset)==2&&offset>0&&((kind==10&&!strcmp(system,"n64"))||(kind==11&&!strcmp(system,"ps2")))&&!eh_memory_cheat_set(index,kind,command+13+offset,p_retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM)))eventf("{\"event\":\"error\",\"message\":\"Unsupported data-memory cheat. No code was applied.\"}");continue;}
            if(!strncmp(command,"cheat-typed ",12)){unsigned index,kind;int offset=0;if(!eh_ra_hardcore()&&typed_cheat&&sscanf(command+12,"%u %u %n",&index,&kind,&offset)==2&&index<32&&kind>=1&&kind<=4&&offset>0&&!typed_cheat(index,true,kind,command+12+offset))eventf("{\"event\":\"error\",\"message\":\"The engine rejected this cheat. This code was not applied.\"}");continue;}
            if(!strncmp(command,"cheat ",6)){
                unsigned index,enabled;int offset=0;
                if(!eh_ra_hardcore()&&set_cheat&&sscanf(command+6,"%u %u %n",&index,&enabled,&offset)==2&&index<32&&enabled<=1&&offset>0){
                    set_cheat(index,enabled,command+6+offset);
                    if(!frames){free(early_cheat[index]);early_cheat[index]=copy_text(command+6+offset);early_enabled[index]=(unsigned char)enabled;early_cheats_pending=early_cheat[index]!=NULL;}
                }
                continue;
            }
            if(!strncmp(command,"input-forget ",13)){eh_controller_forget(command+13);eh_pad_list();continue;}
            if(!strncmp(command,"input-profile ",14)){if(!eh_controller_profile(command+14))eventf("{\"event\":\"error\",\"message\":\"Invalid controller profile.\"}");else eh_pad_list();continue;}
            if(!strcmp(command,"controllers")){eh_pad_list();continue;}
            if(!strcmp(command,"properties")){emit_properties();continue;}
            if(!strcmp(command,"rewind-hold 1")||!strcmp(command,"rewind-hold 0")){rewind_hold_command=command[12]=='1';continue;}
            if(!strcmp(command,"rewind")){
                if(!rewind_enabled){eventf("{\"event\":\"error\",\"message\":\"Rewind is unavailable for this session.\"}");continue;}
                if(!rewind_jump(av.timing.fps)){eventf("{\"event\":\"error\",\"message\":\"There is nothing to rewind yet.\"}");continue;}
                resync=1;
#ifndef _WIN32
                if(show_window)eh_desktop_pause(paused);
#endif
                if(paused){char path[4300];snprintf(path,sizeof(path),"%s" SEP "menu-frame.bmp",system_dir);write_bmp(path);}else frame_ready=1;
                eventf("{\"event\":\"rewound\",\"rewindSteps\":%zu}",eh_history_size());continue;
            }
            if(!strncmp(command,"change-disc ",12)){
                char *end;unsigned long index=strtoul(command+12,&end,10);
                if(!command[12]||*end||!disks.get_num_images||!disks.set_image_index||!disks.set_eject_state||!disks.get_image_index||!disks.get_eject_state||index>=disks.get_num_images()){
                    eventf("{\"event\":\"error\",\"message\":\"Disc switching is unavailable.\"}");continue;}
                unsigned previous=disks.get_image_index();int was_ejected=disks.get_eject_state();
                int ok=disks.set_eject_state(true)&&disks.set_image_index((unsigned)index)&&disks.set_eject_state(false);
                if(!ok){disks.set_eject_state(true);disks.set_image_index(previous);disks.set_eject_state(was_ejected);eventf("{\"event\":\"error\",\"message\":\"The engine could not change discs. Try again.\"}");}
                emit_properties();continue;
            }
            if(!strcmp(command,"achievements")){eh_ra_list();continue;}
            if(!strncmp(command,"track-achievement ",18)){
                char *end;unsigned long id=strtoul(command+18,&end,10);
                if(command[18]&&!*end&&id<=0xffffffffUL)eh_ra_track((unsigned)id);
                else eventf("{\"event\":\"error\",\"message\":\"Choose an achievement to track.\"}");
                continue;
            }
            rewind_end(1); /* saving, loading or closing acts on the moment on screen */
            unsigned slot=1;char *arg=strchr(command,' ');if(arg)*arg++=0;
            if(arg&&(!strcmp(command,"save-state")||!strcmp(command,"load-state"))){
                char *end;unsigned long parsed=strtoul(arg,&end,10);
                if(!*arg||*end||parsed<1||parsed>10){eventf("{\"event\":\"error\",\"message\":\"Choose a save slot from 1 to 10.\"}");continue;}
                slot=(unsigned)parsed;
            }
            char path[4300];snprintf(path,sizeof(path),"%s" SEP "state%u.state",system_dir,slot);
            if(!strcmp(command,"quit"))quit=1;
            else if(!strcmp(command,"diagnostic-input")&&diagnostic_mode){
                char *end=NULL;unsigned long mask=arg?strtoul(arg,&end,10):65536;
                if(!arg||!*arg||!end||*end||mask>65535)eventf("{\"event\":\"error\",\"message\":\"Invalid diagnostic input\"}");
                else{diagnostic_mask=(int)mask;eventf("{\"event\":\"diagnostic-input\",\"buttons\":%u}",(unsigned)mask);}
            }
            else if(!strcmp(command,"menu"))menu_requested=1;
            else if(!strcmp(command,"resume")){
                if(paused){paused=0;resync=1;
#ifdef _WIN32
                    audio_reset_window();
                    audio_reprime();
                    if(wave&&!audio_priming)waveOutRestart(wave);
#endif
#ifdef _WIN32
                    if(embedded)ShowWindow(window,SW_SHOWNOACTIVATE);
#else
                    if(show_window)eh_desktop_pause(0);
#endif
                }
                eventf("{\"event\":\"resumed\"}");
            }
            else if(!strcmp(command,"reset")){p_retro_reset();auto_changed=1;eh_ra_reset();rewind_forget();eventf("{\"event\":\"reset\"}");}
            else if(!strcmp(command,"fast-forward")||!strncmp(command,"fast-forward-hold ",18)){
                /* Held: on until let go, unless it was on already. The key or the menu in between has the last word. */
                static int by_hold;int hold=command[12]?atoi(command+18):-1;
                if(hold>=0&&(hold?fast_forward:!by_hold))continue;
                by_hold=hold==1;
                fast_forward=!fast_forward;resync=1;system_message(fast_forward?"Fast forward · %u%%":"Normal speed",fast_forward_speed);eventf("{\"event\":\"fast-forward\",\"on\":%s}",fast_forward?"true":"false");}
            else if(!strcmp(command,"save-state")||!strcmp(command,"save-close")){
                int closing=!strcmp(command,"save-close");
                if(closing&&eh_ra_hardcore()){eventf("{\"event\":\"error\",\"message\":\"Save states are unavailable in Hardcore mode.\"}");continue;}
                if(closing)snprintf(path,sizeof(path),"%s" SEP "resume.state",system_dir);
                char preview[4300];
                if(closing)snprintf(preview,sizeof(preview),"%s" SEP "resume.bmp",system_dir);
                else snprintf(preview,sizeof(preview),"%s" SEP "state%u.bmp",system_dir,slot);
                /* Saved in the background; finish_writes() announces it (and closes the game after save-close). */
                size_t size=p_retro_serialize_size();void *state=size&&size<=256u*1024*1024?malloc(size):NULL;
                if(state&&p_retro_serialize(state,size))save_state_async(state,size,path,preview,closing?WRITE_RESUME:WRITE_STATE,slot);
                else eventf("{\"event\":\"error\",\"message\":\"This game could not save a state right now.\"}");
                free(state);
            }
            else if((!strcmp(command,"load-state")||!strcmp(command,"undo-load"))&&eh_ra_hardcore())eventf("{\"event\":\"error\",\"message\":\"Loading states is turned off in RetroAchievements hardcore mode.\"}");
            else if(!strcmp(command,"load-state")||!strcmp(command,"undo-load")){
                int undoing=!strcmp(command,"undo-load");if(undoing)undo_path(path,sizeof(path));
                /* A state still being written is the one asked for: wait for it (the game is paused meanwhile). */
                while(write_count&&!eh_write_wait(100))heartbeat++;
                finish_writes();
                size_t size=eh_snapshot_size(path);void *state=size?malloc(size):NULL;
                char loading[32],loaded_slot[32];snprintf(loading,sizeof(loading),"Loading slot %u",slot);snprintf(loaded_slot,sizeof(loaded_slot),"Loaded slot %u",slot);
                if(undoing){snprintf(loading,sizeof(loading),"Going back");snprintf(loaded_slot,sizeof(loaded_slot),"Load undone");}
                if(undoing&&!undo_ready){free(state);eventf("{\"event\":\"error\",\"message\":\"There is no loaded state to undo.\"}");continue;}
                if(!size){FILE *check=open_file(path,"rb");if(check){fclose(check);eventf("{\"event\":\"error\",\"message\":\"This state was saved with a different emulator version or game file.\"}");}else eventf("{\"event\":\"error\",\"message\":\"Slot %u is empty.\"}",slot);}
                else if(!variable_states&&size!=p_retro_serialize_size())eventf("{\"event\":\"error\",\"message\":\"%s\"}",eh_snapshot_settings_differ(path)?SETTINGS_STATE_MESSAGE:"This engine cannot restore that state size.");
                else if(state&&eh_snapshot_load(path,state,size)==size&&(undoing||undo_keep(p_retro_serialize_size,p_retro_serialize))&&load_with_card(p_retro_unserialize,state,size,loading,loaded_slot)){
#ifdef _WIN32
                    audio_reprime();
#endif
                    eh_ra_load_progress(path);rewind_forget();auto_changed=1;
                    if(undoing){undo_forget();eventf("{\"event\":\"undo-load\",\"available\":false}");eventf("{\"event\":\"load-undone\"}");}
                    else eventf("{\"event\":\"state-loaded\",\"slot\":%u}",slot);}
                else eventf("{\"event\":\"error\",\"message\":\"%s\"}",eh_snapshot_settings_differ(path)?SETTINGS_STATE_MESSAGE:"This state could not be verified or restored.");
                free(state);
            }
            else if(!strcmp(command,"screenshot")){
                snprintf(path,sizeof(path),"%s" SEP "screenshot-%u.bmp",system_dir,frames);
                size_t bmp_size;uint8_t *bmp=capture_bmp(&bmp_size);
                if(bmp){void *job=eh_write_begin();eh_write_add(job,0,path,bmp,bmp_size,1);free(bmp);write_track(eh_write_submit(job),WRITE_SCREENSHOT,0);}
                else eventf("{\"event\":\"error\",\"message\":\"The screenshot could not be saved.\"}");
            }
            else eventf("{\"event\":\"error\",\"message\":\"Unknown command.\"}");
        }
        if(netplay_active&&menu_requested){quit=1;menu_requested=0;}
        if(menu_requested&&!quit){
            menu_requested=0;rewind_end(1);rewind_hold_command=0;
            if(!paused){
                /* Freeze on this frame; the launcher draws its menu over a copy of it. */
                paused=1;char path[4300];snprintf(path,sizeof(path),"%s" SEP "menu-frame.bmp",system_dir);write_bmp(path);
#ifdef __ANDROID__
                /* The touch buttons' default places, for the pause menu's editor (TouchLayoutEditor.tsx). */
                if(show_window){static char keys[7000];memcpy(keys,"{\"event\":\"touch-keys\",\"layout\":",31);
                    if(eh_desktop_touch_describe(keys+31,sizeof(keys)-33)){strcat(keys,"}");eh_event(keys);}}
#endif
#ifdef _WIN32
                if(wave)waveOutPause(wave);
#endif
#ifdef _WIN32
                if(embedded)ShowWindow(window,SW_HIDE);
#else
                if(show_window)eh_desktop_pause(1);
#endif
                eventf("{\"event\":\"menu\"}");
            }
        }
        /* After the pause, so the menu does not wait for a large state. */
        if(left_app){left_app=0;if(paused&&!quit)auto_keep(p_retro_serialize_size,p_retro_serialize,frames);}
#ifdef __ANDROID__
        /* Off screen the surface is gone: never run or present frames there (the pause above normally covers it). */
        if(show_window&&eh_desktop_background()&&!paused){repeat_reset=1;nap(10);continue;}
#endif
        if(paused||launch_wait){repeat_reset=1;loop_phase="updating achievements while paused";eh_ra_idle();loop_phase="waiting in the menu";nap(10);continue;}
        loop_phase="pacing the next frame";
#ifdef _WIN32
        if(resync){paced=0;QueryPerformanceCounter(&start);}
        if(show_window&&(fast_forward||rewinding)){
            static double deadline;double now=now_ms();
            if(resync||deadline<now-250)deadline=now;
            deadline+=100000.0/(av.timing.fps*(rewinding?100:fast_forward_speed));
            double ahead=deadline-now;if(ahead>=1)Sleep((DWORD)ahead);
        }
        if(show_window&&!fast_forward&&!rewinding&&wave)pace_frame();
        if(resync||fast_forward||rewinding)repeat_reset=1;
        if(!(show_window&&wave)&&show_window&&!fast_forward&&!rewinding){LARGE_INTEGER now;QueryPerformanceCounter(&now);double ahead=paced/av.timing.fps-(double)(now.QuadPart-start.QuadPart)/frequency.QuadPart;
            if(ahead>0.001)Sleep((DWORD)(ahead*1000));else if(ahead<-0.25){paced=0;start=now;} /* Fell far behind: don't sprint to catch up. */}
#else
        (void)paced; /* the Windows timer pacing counts frames; this pacing keeps a deadline */
        if(show_window){double now=now_ms();if(resync||deadline<now-250){deadline=now;pace_resets++;}deadline+=1000.0/av.timing.fps/(fast_forward&&!rewinding?fast_forward_speed/100.0:1.0);deadline+=speed_brake_ms;speed_brake_ms=0;if(deadline<now)pace_late++;sleep_until_ms(deadline);double ended=now_ms();pace_sleep_ms+=ended-now;pace_frames++;
            /* held: pictures that stayed for half a frame more than they should, which is a stutter */
            if(pace_ended&&!fast_forward){double gap=ended-pace_ended;if(gap>pace_longest)pace_longest=gap;if(gap>1500.0/av.timing.fps)pace_held++;}pace_ended=ended;
            if(pace_debug&&now-pace_since>=1000){fprintf(stderr,"pace: %u frames, present %.2f ms, sleep %.2f ms, late %u, resets %u, braked %u, held %u, longest %.1f ms\n",pace_frames,pace_present_ms/pace_frames,pace_sleep_ms/pace_frames,pace_late,pace_resets,brakes,pace_held,pace_longest);brakes=0;pace_held=0;pace_longest=0;pace_since=now;pace_frames=pace_late=pace_resets=0;pace_present_ms=pace_sleep_ms=0;}}
#endif
    }
#ifdef __ANDROID__
    /* Android ended the launcher and the game must close with it: this moment is what the launcher offers next. */
    if(loaded&&launcher_gone&&!paused&&!launch_wait)auto_keep(p_retro_serialize_size,p_retro_serialize,frames);
#endif
    /* A game told to close while it writes its battery save (Pokémon writes for a second or two) kept a half-written
       save: the launcher's process was ended by Android mid-save and the player closed with it (owner's report,
       2026-12-17). Before keeping the save, the game runs on, unseen, silent and without input, until its save memory
       has stayed the same for half a second, for at most three seconds. Only in a game someone plays (not a test or
       diagnostic run with a frame limit), not after an engine fault, nor in netplay. */
    if(loaded&&!fault&&!netplay_active&&show_window&&!limit)settle_save(run_engine,p_retro_get_memory_data,p_retro_get_memory_size);
#ifdef _WIN32
    if(presenter){presenter_stop=1;WaitForSingleObject(presenter,1000);CloseHandle(presenter);presenter=NULL;}
    for(unsigned i=0;i<hitches&&i<16;i++)fprintf(stderr,"%s\n",hitch_log[i]);
#endif
    if(fault){if(!eh_vk_lost())fprintf(stderr,"%s\n",callback_error?callback_error:"Engine returned invalid callback data");goto cleanup;}
    /* Some cores advertise provisional SRAM at load, then report no battery RAM
       after their first frame. Zero is a valid final capability, not a crash.
       Preserve any old save rather than replacing it with an empty file. */
    if(!p_retro_get_memory_size(RETRO_MEMORY_SAVE_RAM))save_size=0;
    if(save_size){
        if(p_retro_get_memory_size(RETRO_MEMORY_SAVE_RAM)!=save_size || !(save_memory=p_retro_get_memory_data(RETRO_MEMORY_SAVE_RAM))){fprintf(stderr,"Save memory changed unexpectedly; previous save preserved\n");goto cleanup;}
        /* Flush a new file first; preserve the previous save before replacing it. */
        writing_files=1;int committed=write_atomic(save,save_memory,save_size,1);writing_files=0;
        if(!committed){fprintf(stderr,"Save could not be committed\n");goto cleanup;}
    }
    bool diagnostic_marker=false;const uint8_t *ram=p_retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);size_t ram_size=p_retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
    if(ram&&ram_size>=4&&ram_size<=16*1024*1024)for(size_t i=0;i<=ram_size-4;i++)if(!memcmp(ram+i,"EHUM",4)){diagnostic_marker=true;break;}
#ifndef _WIN32
    underruns=eh_desktop_audio_dry();
#endif
    printf("{\"frames\":%u,\"video_frames\":%u,\"presented\":%u,\"audio_frames\":%zu,\"input_polls\":%u,\"frame_hash\":%u,\"save_bytes\":%zu,\"diagnostic_marker\":%s,\"pacing\":\"%s\",\"hitches\":%u,\"worst_frame_ms\":%.1f,\"audio_underruns\":%u,\"audio_gaps\":%u,\"emulate_ms_avg\":%.2f,\"emulate_ms_worst\":%.1f,\"audio_api_ms_avg\":%.2f,\"cb_video_ms\":%.2f,\"cb_audio_ms\":%.2f,\"cb_input_ms\":%.2f}\n",
        frames,video_frames,presented,audio_frames,polls,frame_hash,save_size,diagnostic_marker?"true":"false",
#ifdef _WIN32
        !show_window?"none":!wave?"timer":vsync_mode?"vsync":"audio",
#else
        "none",
#endif
        hitches,worst_frame_ms,underruns,audio_gaps,frames?emulate_total_ms/frames:0.0,emulate_worst_ms,frames?audio_api_total_ms/frames:0.0,frames?cb_video_ms/frames:0.0,frames?cb_audio_ms/frames:0.0,frames?cb_input_ms/frames:0.0);fflush(stdout);result=0;
cleanup:
    quit_asked=1; /* the watchdog bounds the teardown too */
    if(loaded&&controlled)undo_forget();
    /* Closed by the person: there is nothing to return to. A crash, a launcher that went away or a screen Android took
       away (SDL's quit event) keeps the point. */
    if(loaded&&controlled&&auto_ours&&!result&&(person_quit||quit_after_writes))auto_forget();
    eh_perf_end();rewind_summary();
    /* Save states and screenshots still being written finish first (the watchdog allows them a minute). */
    writing_files=1;eh_write_wait(WRITE_GRACE_MS);writing_files=0;
    free(resume_state);resume_state=NULL;
    eh_pad_stop_rumble();
    eh_shader_close();
    eh_netplay_finish();
    if(file)fclose(file);
#ifdef _WIN32
    if(audio_thread){audio_stop=1;SetEvent(audio_wake);WaitForSingleObject(audio_thread,1000);CloseHandle(audio_thread);audio_thread=NULL;}
    if(audio_wake){CloseHandle(audio_wake);audio_wake=NULL;}
    if(wave){waveOutReset(wave);for(int i=0;i<BLOCKS;i++)if(audio_headers[i].dwFlags&WHDR_PREPARED)waveOutUnprepareHeader(wave,&audio_headers[i],sizeof(WAVEHDR));waveOutClose(wave);}
    if(presenter){presenter_stop=1;WaitForSingleObject(presenter,1000);CloseHandle(presenter);}
    if(frame_taken)CloseHandle(frame_taken);
    for(int i=0;i<QUEUE_SLOTS;i++)free(slots[i]);
    if(show_window)timeEndPeriod(1);
    if(bottom_window&&IsWindow(bottom_window))DestroyWindow(bottom_window);
    bottom_window=NULL;
    if(window&&IsWindow(window))DestroyWindow(window);
    /* No window is left to paint; the lock covers a presenter that outlived its second. */
    EnterCriticalSection(&paint_lock);eh_d3d_scale_close();LeaveCriticalSection(&paint_lock);
    eh_pad_shutdown();
#else
    eh_pad_shutdown();
    free(display_frame);free(held_frame);held_frame=NULL;
#endif
    eh_ra_shutdown();
    /* The engine's teardown waits on its graphics device; a lost one would hold the process forever. */
    if(eh_vk_lost())watchdog_end(1,"Vulkan: the engine was not shut down because the graphics device was lost");
    /* PPSSPP 2 loads games in the background, and unloading waits for that to end. With OpenGL its context_destroy has
       already freed what the end of the load draws with, so closing a game that was still loading crashed. It is unloaded
       first, with the context still there, and frees everything itself (its context object is gone afterwards). */
    int unload_first=hw_active&&!hw_vk&&!hw_d3d&&!strcmp(engine_name,"PPSSPP");
    if(loaded&&unload_first)p_retro_unload_game();
    else{
        if(hw_active&&hw.context_destroy&&loaded)hw.context_destroy();
        if(loaded)p_retro_unload_game();
    }
    if(initialized)p_retro_deinit();
    eh_gl_destroy();
    eh_d3d_destroy();
    eh_vk_destroy();
#ifndef _WIN32
    eh_desktop_close();
#endif
    free(rom);free(framebuffer);
#ifdef _WIN32
    if(library)FreeLibrary(library);
#else
    if(library)dlclose(library);
#endif
    return result;
}
