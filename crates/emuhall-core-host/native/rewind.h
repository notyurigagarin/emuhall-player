/* Copyright 2026 Braza IO Capital Holding. SPDX-License-Identifier: MIT */
/* Rewind: holding the key, the controller shortcut or the on-screen button takes the game back in time, and letting go
   plays on from there. Part of host.c (included there once), not a module of its own.
   Every few frames the engine's state goes into the history (src/runtime.rs), with the achievement progress of that
   moment beside it. Going back restores one and runs a single frame, silent and without input, only for its picture.
   How often, and how far back, follows what a moment costs here (emuhall-player-runtime, rewind.rs): a heavy game gets
   fewer and reaches less far, but keeps its rewind. Only one that would stop for three quarters of a second each time goes without,
   and says so when asked. Nothing here ever changes the game's picture: no resolution, renderer or other option. */
#ifndef EMUHALL_REWIND_H
#define EMUHALL_REWIND_H
#define REWIND_SPEED 2.0     /* seconds of play taken back per second held */
#define REWIND_MENU_MS 5000  /* what one "rewind" command (the pause menu) takes back */
#define REWIND_MIN_GAP 2
#define REWIND_RETRY_S 5     /* an engine that could not keep a moment gets another try this often */
#define REWIND_WAIT 8        /* frames an engine's background copy may take before the player waits for it */
#define REWIND_PATIENCE 4    /* frames a moment waits for one with time to spare */
#define REWIND_BIG_STATE ((size_t)24<<20) /* from here on, the usual history has no room for enough moments */
enum{REWIND_OK,REWIND_SIZE,REWIND_ENGINE,REWIND_HEAVY};
static struct{
    size_t (RETRO_CALLCONV *size)(void);bool (RETRO_CALLCONV *save)(void*,size_t);bool (RETRO_CALLCONV *load)(const void*,size_t);
    /* Optional, from EmuHall's engines: begin keeps a state without waiting for the graphics card (it returns the bytes
       used, 0 on failure) and finish completes it (1 done, 0 not yet, -1 lost); quick_load takes back one of this session. One
       that keeps the moments itself (the 3DS) also names the size of what it hands over: a few bytes naming the moment. */
    size_t (RETRO_CALLCONV *begin)(void*,size_t,int*);int (RETRO_CALLCONV *finish)(void*,size_t,int);bool (RETRO_CALLCONV *quick_load)(const void*,size_t);
} rewind_engine;
/* The moment being kept, while the graphics card still copies its part. */
static struct{uint8_t *into;size_t used,total;uint64_t frame;int turns,copying;double cost,hold,run_ms;} rewind_open;
static int auto_changed; /* host.c: the game moved since its last return point */
static int rewind_failed,rewind_bad_saves,rewind_gap,rewind_wait=REWIND_MIN_GAP,rewind_empty,rewind_hint,rewind_denied;
static uint64_t game_clock,rewind_shown; /* emulated frames; goes back with the game */
static unsigned rewind_extra; /* frames run after the restored one, for its picture */
static double rewind_total_ms,rewind_worst_ms,rewind_at,rewind_last_ms,rewind_told_ms;static unsigned rewind_saves;static size_t rewind_bytes;

/* Why this game cannot go back in time now; "" when it can. */
static const char *rewind_reason(void){
    if(netplay_active)return "netplay";
    if(eh_ra_hardcore())return "hardcore";
    return rewind_failed==REWIND_SIZE?"size":rewind_failed==REWIND_ENGINE?"engine":rewind_failed==REWIND_HEAVY?"heavy":"";
}
/* The history's memory: a quarter of what is free now, up to a share of the device's. Consoles with big states (PSP,
   Dreamcast, PS2) need more, which only devices with memory to spare get. A state that fits always gets its room. */
static uint64_t free_memory(void){
#ifdef _WIN32
    MEMORYSTATUSEX all={sizeof(all)};return GlobalMemoryStatusEx(&all)?all.ullAvailPhys:0;
#else
    unsigned long long kb=0;char line[128];FILE *f=fopen("/proc/meminfo","r");
    if(f){while(fgets(line,sizeof(line),f))if(sscanf(line,"MemAvailable: %llu",&kb)==1)break;fclose(f);}
    return (uint64_t)kb*1024;
#endif
}
static size_t rewind_budget(size_t state){
    static uint64_t memory,available;static double asked_at;
    if(!memory){
#ifdef _WIN32
        MEMORYSTATUSEX all={sizeof(all)};memory=GlobalMemoryStatusEx(&all)?all.ullTotalPhys:1;
#else
        long pages=sysconf(_SC_PHYS_PAGES),page=sysconf(_SC_PAGESIZE);memory=pages>0&&page>0?(uint64_t)pages*(uint64_t)page:1;
#endif
    }
    if(!asked_at||now_ms()-asked_at>10000){available=free_memory();asked_at=now_ms();}
    const uint64_t mb=1<<20;uint64_t most=memory/24,least=(uint64_t)state*5/2+8,upper=state>64*mb?320*mb:state>REWIND_BIG_STATE?256*mb:128*mb; /* PS2: two whole states are 192 MB, and 64 MB beside them lost the third moment */
    if(state>REWIND_BIG_STATE&&memory>=5500000000ull)most=upper;
    if(most>upper)most=upper;
    if(most<64*mb)most=64*mb;
    uint64_t budget=available?available/4:64*mb;
    if(budget<least)budget=least;
    return (size_t)(budget<most?budget:most);
}
static void rewind_forget(void){eh_history_clear();rewind_open.into=NULL;rewind_gap=rewind_empty=0;}
static void rewind_sound(void){
#ifdef _WIN32
    audio_flush();
#else
    if(show_window)eh_desktop_audio_flush();
#endif
}
static const char *key_label(int code){
    static char one[16];
    if((code>='0'&&code<='9')||(code>='A'&&code<='Z')){one[0]=(char)code;one[1]=0;return one;}
    if(code>=112&&code<=135){snprintf(one,sizeof(one),"F%d",code-111);return one;}
    static const struct{int code;const char *name;} names[]={{8,"Backspace"},{9,"Tab"},{13,"Enter"},{16,"Shift"},{17,"Ctrl"},{18,"Alt"},{20,"Caps Lock"},{33,"Page Up"},{34,"Page Down"},{35,"End"},{36,"Home"},{37,"Left"},{38,"Up"},{39,"Right"},{40,"Down"},{45,"Insert"},{46,"Delete"}};
    for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++)if(names[i].code==code)return names[i].name;
    return "the rewind key";
}
/* A key a game button uses stays the game's. */
static int rewind_key_usable(void){for(unsigned i=0;i<16;i++)if(key_map[i]==rewind_key)return 0;return rewind_key>0;}
static void rewind_teach(void){
#ifdef __ANDROID__
    if(eh_desktop_rewind_button()){system_message("Hold the rewind button to go back in time");return;}
    system_message("Hold Select + L2 to go back in time");
#else
    if(rewind_key_usable())system_message("Hold %s or Select + L2 to rewind",key_label(rewind_key));
    else system_message("Hold Select + L2 to rewind");
#endif
}
static void rewind_show(void){
#ifndef _WIN32
    if(show_window)eh_desktop_rewind(rewind_armed,rewinding);
#endif
}
/* Plays on from the moment on screen. */
static void rewind_end(int quiet){
    if(!rewinding)return;
    rewinding=0;
    size_t state=0,total=0;uint64_t frame=0;const uint8_t *data=eh_history_newest(&state,&total,&frame);
    if(data&&frame==rewind_shown){size_t at=(state+7)&~(size_t)7;eh_ra_rewind_restore(total>at?data+at:NULL,total>at?total-at:0);}
    game_clock=rewind_shown+1+rewind_extra;frame_time_last=0;rewind_resync=1;auto_changed=1;rewind_gap=rewind_wait;
    rewind_sound();rewind_show();
    if(!quiet)system_message("Playing from here");
    if(quiet<2)eventf("{\"event\":\"rewind-end\",\"frame\":%llu}",(unsigned long long)game_clock);
}
/* This game cannot go back now. Said when someone asks (rewind_held), not before: rewind is on by default. */
static void rewind_stop(int why){
    int asked=rewinding;if(rewinding)rewind_end(1);
    if(rewind_failed!=why)fprintf(stderr,"Rewind is unavailable: %s (state %zu KB)\n",why==REWIND_SIZE?"the state does not fit in memory":why==REWIND_HEAVY?"keeping a moment stops the game for too long":"the engine could not keep or restore a moment",rewind_bytes/1024);
    rewind_failed=why;rewind_forget();
    if(asked){rewind_denied=1;system_message("This game could not go back");eventf("{\"event\":\"rewind-unavailable\",\"reason\":\"%s\"}",rewind_reason());}
}
/* Returns 1 when it reported a change. Follows what allows and forbids it: the option, hardcore achievements (which can start late) and its own failures. */
static int rewind_refresh(void){
    static const char *reported="";static int taught;const char *reason=rewind_reason();
    int armed=rewind_wanted&&!netplay_active&&!eh_ra_hardcore(),on=armed&&!*reason;
    if(on==rewind_enabled&&armed==rewind_armed&&!strcmp(reason,reported))return 0;
    if(!on&&rewinding)rewind_end(1);
    if(armed!=rewind_armed)rewind_forget();
    if(on&&!taught){taught=1;rewind_hint=90;}
    reported=reason;rewind_enabled=on;rewind_armed=armed;eh_pad_rewind(on?1:rewind_wanted?2:0);rewind_show();emit_properties();return 1;
}
static void rewind_not_kept(double fps){
    rewind_gap=rewind_failed?(int)(REWIND_RETRY_S*fps):10;
    if(!rewind_failed&&++rewind_bad_saves>=30){rewind_stop(REWIND_ENGINE);rewind_gap=(int)(REWIND_RETRY_S*fps);}
}
/* Puts the open moment into the history once it is complete. 0 while it is not, which waiting never answers. */
static int rewind_settle(int wait,double fps){
    if(!rewind_open.into)return 1;
    double started=now_ms();int turns=++rewind_open.turns,got=!rewind_open.copying?1:rewind_engine.finish(rewind_open.into,rewind_open.used,wait||turns>=REWIND_WAIT);
    double took=now_ms()-started;rewind_open.cost+=took;if(took>rewind_open.hold)rewind_open.hold=took;
    if(!got)return 0;
    rewind_open.into=NULL;
    if(got<0){rewind_not_kept(fps);return 1;}
    eh_history_commit(rewind_open.used,rewind_open.total,rewind_open.frame);
    rewind_bad_saves=0;rewind_failed=REWIND_OK;
    rewind_saves++;rewind_total_ms+=rewind_open.cost;if(rewind_open.hold>rewind_worst_ms)rewind_worst_ms=rewind_open.hold;
#ifndef _WIN32 /* pace_debug belongs to the Linux and Android loop (host.c) */
    if(pace_debug)fprintf(stderr,"Rewind moment %u: %.1f ms, %.1f in one frame\n",rewind_saves,rewind_open.cost,rewind_open.hold);
#endif
    unsigned reach=0;rewind_wait=eh_history_cost(rewind_open.cost,rewind_open.hold,rewind_open.run_ms,1000.0/fps,!fast_forward,&reach);
    if(!rewind_wait){fprintf(stderr,"Rewind: %.0f ms to keep a moment, twice in a row\n",rewind_open.hold);rewind_wait=REWIND_MIN_GAP;rewind_stop(REWIND_HEAVY);return 1;}
    if(reach)fprintf(stderr,"Rewind now reaches %u s back, a moment every %d frames (state %zu KB, %.1f ms to keep one, %.1f ms in one frame)\n",reach,rewind_wait,rewind_bytes/1024,rewind_open.cost,rewind_open.hold);
    rewind_gap=(fast_forward?rewind_wait*(int)fast_forward_speed/100:rewind_wait)-(turns-1);
    return 1;
}
/* After each emulated frame: every few of them, the state goes into the history. run_ms is what the frame itself took. */
static void rewind_record(double run_ms,double fps){
    static size_t last_used;static int whole,put_off; /* whole: the next try gets all the room the engine asks for */
    game_clock++;
    if(!rewind_armed||rewind_failed==REWIND_HEAVY||!video_frames||fault||resume_state)return;
    if(rewind_hint&&!--rewind_hint&&controlled&&rewind_enabled)rewind_teach();
    if(rewind_open.into){rewind_settle(0,fps);return;}
    if(--rewind_gap>0)return;
    /* Not on top of a frame that took long by itself: one of the next has time left, and nobody sees the moment kept there. */
    if(show_window&&!fast_forward&&run_ms+rewind_open.hold>800.0/fps&&put_off<REWIND_PATIENCE){put_off++;return;}
    put_off=0;
    double started=now_ms();int fits=1,pending=0,short_buffer=0;
    size_t size=rewind_engine.size(),progress=eh_ra_rewind_size();
    /* What the engine asks for can be far more than it fills: zeros that would be cleared and compared for nothing. */
    if(rewind_engine.begin&&last_used&&!whole&&last_used+((size_t)256<<10)<size){size=last_used+((size_t)256<<10);short_buffer=1;}
    size_t room=progress?((size+7)&~(size_t)7)+progress:size;
    rewind_bytes=size;
    uint8_t *into=size?eh_history_buffer(room,rewind_budget(room),fps,&fits):NULL;
    if(!fits){
        /* PPSSPP names a size no game has until its graphics are up; that answer costs nothing, so ask again soon. */
        rewind_stop(REWIND_SIZE);rewind_gap=(int)((now_ms()-started<1?1:REWIND_RETRY_S)*fps);return;
    }
    if(size&&!into){rewind_gap=1;return;} /* still packing the last one */
    size_t used=!size?0:rewind_engine.begin?rewind_engine.begin(into,size,&pending):rewind_engine.save(into,size)?size:0;
    if(!used&&short_buffer){whole=1;rewind_gap=1;return;}
    if(!used){rewind_not_kept(fps);return;}
    whole=0;last_used=rewind_bytes=used;
    size_t at=(used+7)&~(size_t)7,total=used;
    if(progress){memset(into+used,0,at-used);if(eh_ra_rewind_write(into+at,progress))total=at+progress;}
    rewind_open.into=into;rewind_open.used=used;rewind_open.total=total;rewind_open.frame=game_clock;rewind_open.turns=0;rewind_open.copying=pending;
    rewind_open.run_ms=run_ms;rewind_open.cost=rewind_open.hold=now_ms()-started;
    if(!pending)rewind_settle(0,fps);
}
/* Asked for right now: the keyboard, Select + L2, the button on screen, or the "rewind-hold" command. */
static int rewind_asked(void){
    if(rewind_hold_command)return 1;
    int screen=0;
#ifdef _WIN32
    screen=overlay_rewind_held();
#else
    if(show_window)screen=eh_desktop_rewind_held();
#endif
    if(!pad_focus())return 0;
    return screen||(eh_pad_gestures()&8)||(has_input_focus()&&rewind_key_usable()&&physical_key(rewind_key));
}
/* Going back right now. A press that cannot work says why, once: never silence. */
static int rewind_held(void){
    if(!rewind_wanted||resume_state)return 0;
    if(!rewind_asked()){rewind_denied=0;return 0;}
    if(rewind_enabled)return !rewind_denied;
    if(!rewind_denied){
        const char *why=rewind_reason();rewind_denied=1;
        system_message("%s",!strcmp(why,"netplay")?"No rewind while playing online":!strcmp(why,"hardcore")?"No rewind in Hardcore mode":!strcmp(why,"size")?"This game is too large to rewind here":!strcmp(why,"heavy")?"This game is too heavy to rewind here":"This game cannot be rewound");
        eventf("{\"event\":\"rewind-unavailable\",\"reason\":\"%s\"}",why);
    }
    return 0;
}
/* Restores the newest moment left in the history and draws it. */
static int rewind_restore(void){
    size_t state=0,total=0;uint64_t frame=0;const void *data=eh_history_newest(&state,&total,&frame);
    if(!data)return 0;
    /* One moment the engine refuses is not the end: an older one may do. */
    for(int tries=0;!(rewind_engine.quick_load?rewind_engine.quick_load:rewind_engine.load)(data,state);tries++){
        if(tries==3||!eh_history_step()||!(data=eh_history_newest(&state,&total,&frame))){rewind_stop(REWIND_ENGINE);return 0;}
    }
    rewind_shown=frame;frame_time_last=0;rewind_extra=0;
    report_frame_time();run_engine();
    /* The DS shows a 3D frame one frame after it is drawn, and the state does not hold it: the first picture has no 3D. */
    const char *system=getenv("EMUHALL_SYSTEM");
    if(system&&!strcmp(system,"nds")){report_frame_time();run_engine();rewind_extra=1;}
    return 1;
}
/* One turn of going back, instead of emulating a frame. */
static void rewind_back(double fps){
    double now=now_ms();
    if(!rewinding){
        rewind_settle(1,fps);
        if(!eh_history_size()){if(!rewind_empty){rewind_empty=1;system_message("Nothing to rewind yet");}return;}
        rewinding=1;rewind_last_ms=now;rewind_told_ms=0;rewind_shown=UINT64_MAX;eh_pad_stop_rumble();
        rewind_sound();rewind_show();eventf("{\"event\":\"rewind-start\",\"seconds\":%.2f}",(double)eh_history_span()/fps);
        if(!rewind_restore()){rewinding=0;rewind_show();return;}
        rewind_at=(double)rewind_shown;
    }
    double passed=now-rewind_last_ms;rewind_last_ms=now;if(passed>250)passed=250;
    rewind_at-=passed*REWIND_SPEED*fps/1000.0;
    /* A moment is left only when the one before it is due: where they are seconds apart, the way there counts down. */
    uint64_t before=0;int more,moved=0;
    while((more=eh_history_before(&before))&&(double)before>=rewind_at&&eh_history_step())moved=1;
    if(moved){if(!rewind_restore())return;}
    else frame_ready=video_frames>0;
    if(!more&&(double)rewind_shown>rewind_at)rewind_at=(double)rewind_shown;
    if(now-rewind_told_ms>=250){
        rewind_told_ms=now;double left=(rewind_at-(double)rewind_shown+(double)eh_history_span())/fps;
        if(eh_history_size()<=1)system_message("As far back as it goes");else system_message("Rewinding · %.0f s left",left>1?ceil(left):1);
    }
}
/* The pause menu's step back. Leaves the picture of that moment ready. */
static int rewind_jump(double fps){
    size_t state,total;uint64_t frame;
    if(rewinding)rewind_end(1);
    rewind_settle(1,fps);
    if(!eh_history_newest(&state,&total,&frame))return 0;
    double target=(double)game_clock-REWIND_MENU_MS*fps/1000.0;
    while((double)frame>target&&eh_history_step())eh_history_newest(&state,&total,&frame);
    rewinding=1;int ok=rewind_restore();
#ifndef _WIN32
    /* A picture read back from the graphics card arrives one frame late. */
    if(ok&&hw_active&&!gpu_share&&!rewind_extra){report_frame_time();run_engine();}
#endif
    if(ok)rewind_end(2); /* the menu's jump answers with "rewound" alone */
    rewinding=0;return ok;
}
static void rewind_summary(void){
    if(rewind_saves)fprintf(stderr,"Rewind: %u states of %zu KB kept, %.2f ms each (worst %.1f), %llu frames back in %zu states\n",rewind_saves,rewind_bytes/1024,rewind_total_ms/rewind_saves,rewind_worst_ms,(unsigned long long)eh_history_span(),eh_history_size());
}
#endif
