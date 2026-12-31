/* Android's performance hints (ADPF, Android 13 and later): the player tells the system how long each frame's work took
   and how long it may take, and the system sets the processor's speed for those threads from that. Without it the
   scheduler guesses from load averages: it raises the clock late (the first heavy frames of a scene are slow) and
   keeps it high through light ones (heat, then throttling). Older phones and phones without support: nothing happens. */
#ifndef EH_PERF_HINT_H
#define EH_PERF_HINT_H
#ifdef __ANDROID__
#include <dirent.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define EH_PERF_THREADS 8
static struct{
    int tried;void *manager,*session;unsigned frames;int64_t target;
    int32_t threads[EH_PERF_THREADS];int thread_count;
    struct{int32_t tid;unsigned long ticks;}seen[256];int seen_count;
    void *(*create)(void*,const int32_t*,size_t,int64_t);int (*set_target)(void*,int64_t);int (*report)(void*,int64_t);void (*close)(void*);
}eh_perf;
/* The game's own thread and the engine's threads that did real work since the last look (PS2, GameCube and 3DS engines
   emulate on several), at most eight. */
static int eh_perf_pick(int32_t *out){
    int count=0,seen=0;out[count++]=gettid();
    static struct{int32_t tid;unsigned long ticks;}now[256];unsigned long spent[EH_PERF_THREADS]={0};
    DIR *tasks=opendir("/proc/self/task");if(!tasks)return count;
    struct dirent *entry;
    while((entry=readdir(tasks))&&seen<256){
        int32_t tid=(int32_t)atoi(entry->d_name);if(tid<=0)continue;
        char path[64],line[512];snprintf(path,sizeof(path),"/proc/self/task/%d/stat",tid);FILE *file=fopen(path,"r");if(!file)continue;
        size_t length=fread(line,1,sizeof(line)-1,file);fclose(file);line[length]=0;
        /* The name in brackets may hold spaces and brackets: fields count from the last one. utime and stime are 14 and 15. */
        char *rest=strrchr(line,')');unsigned long user=0,kernel=0;
        if(!rest||sscanf(rest+1," %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu",&user,&kernel)!=2)continue;
        now[seen].tid=tid;now[seen].ticks=user+kernel;unsigned long before=user+kernel;
        for(int i=0;i<eh_perf.seen_count;i++)if(eh_perf.seen[i].tid==tid){before=eh_perf.seen[i].ticks;break;}
        unsigned long used=now[seen].ticks-before;seen++;
        if(tid==out[0]||used<20)continue; /* 20 ticks: 0.2 s of processor time */
        int at=count<EH_PERF_THREADS?count++:0;
        if(!at){at=1;for(int i=2;i<count;i++)if(spent[i]<spent[at])at=i;if(spent[at]>=used)continue;}
        out[at]=tid;spent[at]=used;
    }
    closedir(tasks);
    memcpy(eh_perf.seen,now,sizeof(now[0])*(size_t)seen);eh_perf.seen_count=seen;return count;
}
static int eh_perf_same(const int32_t *threads,int count){
    if(count!=eh_perf.thread_count)return 0;
    for(int i=0;i<count;i++){int found=0;for(int j=0;j<count;j++)found|=threads[i]==eh_perf.threads[j];if(!found)return 0;}
    return 1;
}
/* The person chose the phone's own Performance game mode (PlayerActivity): frames are asked for in four fifths of the
   time there is, so the processor keeps a higher clock with room for a heavy scene, for more battery. */
static double eh_perf_share(void){
    static double share;if(!share){const char *mode=getenv("EMUHALL_GAME_MODE");share=mode&&!strcmp(mode,"performance")?0.8:1.0;}
    return share;
}
/* After each frame, on the game's thread: the time its work took and the time there was for it. */
static void eh_perf_frame(double work_ms,double target_ms){
    target_ms*=eh_perf_share();
    if(!eh_perf.tried){
        eh_perf.tried=1;void *library=dlopen("libandroid.so",RTLD_NOW);
        void *(*manager)(void)=library?(void*(*)(void))dlsym(library,"APerformanceHint_getManager"):NULL;
        if(manager){
            eh_perf.create=(void*(*)(void*,const int32_t*,size_t,int64_t))dlsym(library,"APerformanceHint_createSession");
            eh_perf.set_target=(int(*)(void*,int64_t))dlsym(library,"APerformanceHint_updateTargetWorkDuration");
            eh_perf.report=(int(*)(void*,int64_t))dlsym(library,"APerformanceHint_reportActualWorkDuration");
            eh_perf.close=(void(*)(void*))dlsym(library,"APerformanceHint_closeSession");
            if(eh_perf.create&&eh_perf.set_target&&eh_perf.report&&eh_perf.close)eh_perf.manager=manager();
        }
        if(!eh_perf.manager)fprintf(stderr,"Performance hints: not available on this phone\n");
    }
    if(!eh_perf.manager||!(work_ms>0)||!(target_ms>0))return;
    int64_t target=(int64_t)(target_ms*1e6);unsigned frame=eh_perf.frames++;
    /* The threads: first after two seconds of play, then every ten or so, as engines start and stop workers. */
    if(frame==0||frame==120||frame%600==599){
        int32_t threads[EH_PERF_THREADS];int count=eh_perf_pick(threads);
        if(frame&&(!eh_perf.session||!eh_perf_same(threads,count))){
            if(eh_perf.session)eh_perf.close(eh_perf.session);
            eh_perf.session=eh_perf.create(eh_perf.manager,threads,(size_t)count,target);eh_perf.target=target;
            memcpy(eh_perf.threads,threads,sizeof(threads));eh_perf.thread_count=count;
            if(frame==120)fprintf(stderr,"Performance hints: %s, %d threads, %.1f ms a frame\n",eh_perf.session?"on":"refused by this phone",count,target_ms);
            if(!eh_perf.session){eh_perf.manager=NULL;return;}
        }
    }
    if(!eh_perf.session)return;
    if(target!=eh_perf.target){eh_perf.set_target(eh_perf.session,target);eh_perf.target=target;}
    eh_perf.report(eh_perf.session,(int64_t)(work_ms*1e6));
}
static void eh_perf_end(void){if(eh_perf.session)eh_perf.close(eh_perf.session);eh_perf.session=NULL;eh_perf.manager=NULL;}
#else
static inline void eh_perf_frame(double work_ms,double target_ms){(void)work_ms;(void)target_ms;}
static inline void eh_perf_end(void){}
#endif
#endif
