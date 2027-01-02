/* A picture the launcher has no buffer for is passed over, and may be the one drawn a moment later: what it waits for
   must still be there then (desktop.c, eh_desktop_video_shared). 2.1.0 closed the fence, and games flickered back to a
   picture of three frames before. The player's own source, with a launcher that holds every buffer; no graphics card. */
#define _GNU_SOURCE
#include <fcntl.h>
#include "../../crates/emuhall-core-host/native/desktop.c"
#define CHECK(what) do{if(!(what)){fprintf(stderr,"line %d: %s\n",__LINE__,#what);return 1;}}while(0)
static int is_open(int fd){return fcntl(fd,F_GETFD)!=-1;}
/* A graphics driver that makes marks, or none. */
static int marks=1,flushed,finished,waited,deleted;
static GLsync APIENTRY fake_make(GLenum what,GLbitfield flags){(void)what;(void)flags;return marks?(GLsync)(void*)&marks:NULL;}
static void APIENTRY fake_wait(GLsync s,GLbitfield flags,GLuint64 time){(void)s;(void)flags;(void)time;waited++;}
static void APIENTRY fake_delete(GLsync s){(void)s;deleted++;}
static void APIENTRY fake_flush(void){flushed++;}
static void APIENTRY fake_finish(void){finished++;}
int main(void){
    int ends[2],gate[2];CHECK(!socketpair(AF_UNIX,SOCK_SEQPACKET,0,ends)&&!pipe(gate));
    wl.fd=ends[0];wl.active=1;wl.w=64;wl.h=48;for(int i=0;i<WL_SLOTS;i++)wl.slot[i].busy=1;
    int pretend;renderer=(SDL_Renderer*)(void*)&pretend; /* never reached: no buffer, no drawing */
    eh_shared_frame frame;memset(&frame,0,sizeof(frame));frame.vulkan=1;frame.width=64;frame.height=48;frame.fence=gate[0]+1;
    /* Passed over, twice: not a fault, and still waiting for the graphics card. */
    for(int i=0;i<2;i++){CHECK(eh_desktop_video_shared(&frame,0)==1);CHECK(frame.fence==gate[0]+1);CHECK(is_open(gate[0]));}
    /* Replaced by a newer picture: closed then, not leaked. */
    eh_desktop_share_unused(&frame);CHECK(!frame.fence);CHECK(!is_open(gate[0]));
    /* A picture that cannot be drawn at all is a failure, and is closed at once. */
    frame.width=0;frame.fence=gate[1]+1;CHECK(eh_desktop_video_shared(&frame,0)==0);CHECK(!frame.fence);CHECK(!is_open(gate[1]));
    /* OpenGL: the same picture passed over keeps its mark, and its replacement lets it go. */
    sync_make=fake_make;sync_wait=fake_wait;sync_delete=fake_delete;sync_flush=fake_flush;sync_finish=fake_finish;
    memset(&frame,0,sizeof(frame));frame.texture=1;frame.width=64;frame.height=48;frame.ready=eh_desktop_share_mark();
    void *mark=frame.ready;CHECK(mark);CHECK(flushed==1&&!finished);
    CHECK(eh_desktop_video_shared(&frame,0)==1);CHECK(frame.ready==mark&&!deleted&&!waited);
    eh_desktop_share_unused(&frame);CHECK(!frame.ready&&deleted==1);
    /* A driver out of marks: the commands are finished at once, never shown unfinished. */
    marks=0;CHECK(!eh_desktop_share_mark());CHECK(finished==1);
    puts("ok");return 0;
}
