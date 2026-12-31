/* Linux, Wayland: the game inside the launcher's window (docs/architecture/0015-linux-presentation.md). Included by
   desktop.c.
   Wayland has no windows inside another program's window, so the launcher owns the surface the game is seen on (a
   subsurface of its own window) and this player gives it pictures: every frame is drawn into one of three textures,
   which are shared as DMA-BUFs (GPU memory, never copied through the CPU) over a Unix socket. The launcher sends back
   the size to draw at, the keyboard, the mouse, the focus, and when the compositor is done with a picture.
   EGL is loaded at run time (SDL loads it too) with only the calls used here, as with Xlib above. */
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>
#include <poll.h>
#define WL_SLOTS 3
/* The messages; apps/desktop/src-tauri/src/wayland_game.rs has the same list. One packet each, all of one size. */
enum{WL_BUFFER=1,WL_FRAME,WL_HIDE,WL_SHOW,WL_SIZE=10,WL_KEY,WL_POINTER,WL_DOUBLE_CLICK,WL_FOCUS,WL_RELEASE,WL_FAILED,WL_READY};
typedef struct{uint32_t type;int32_t v[19];} wl_msg;
static struct{
    int fd,active,shown,closed,w,h,gen,focus,toggles,menu,ready,failed;
    float x,y;unsigned buttons;bool keys[SDL_SCANCODE_COUNT];
    struct{SDL_Texture *texture;void *image;int busy,gen;} slot[WL_SLOTS];int drawing;
    void *egl;
    void *(*GetProcAddress)(const char*);void *(*GetCurrentDisplay)(void);void *(*GetCurrentContext)(void);
    void *(*CreateImage)(void*,void*,unsigned,void*,const int*);unsigned (*DestroyImage)(void*,void*);
    unsigned (*ExportQuery)(void*,void*,int*,int*,uint64_t*);unsigned (*Export)(void*,void*,int*,int*,int*);
}wl={.fd=-1,.drawing=-1};
/* Linux key codes (linux/input-event-codes.h, what Wayland sends) to SDL scancodes: positions, not letters. */
static const unsigned short wl_scancode[]={
    [1]=SDL_SCANCODE_ESCAPE,[2]=SDL_SCANCODE_1,SDL_SCANCODE_2,SDL_SCANCODE_3,SDL_SCANCODE_4,SDL_SCANCODE_5,SDL_SCANCODE_6,SDL_SCANCODE_7,SDL_SCANCODE_8,SDL_SCANCODE_9,SDL_SCANCODE_0,SDL_SCANCODE_MINUS,SDL_SCANCODE_EQUALS,SDL_SCANCODE_BACKSPACE,SDL_SCANCODE_TAB,
    [16]=SDL_SCANCODE_Q,SDL_SCANCODE_W,SDL_SCANCODE_E,SDL_SCANCODE_R,SDL_SCANCODE_T,SDL_SCANCODE_Y,SDL_SCANCODE_U,SDL_SCANCODE_I,SDL_SCANCODE_O,SDL_SCANCODE_P,SDL_SCANCODE_LEFTBRACKET,SDL_SCANCODE_RIGHTBRACKET,SDL_SCANCODE_RETURN,SDL_SCANCODE_LCTRL,
    [30]=SDL_SCANCODE_A,SDL_SCANCODE_S,SDL_SCANCODE_D,SDL_SCANCODE_F,SDL_SCANCODE_G,SDL_SCANCODE_H,SDL_SCANCODE_J,SDL_SCANCODE_K,SDL_SCANCODE_L,SDL_SCANCODE_SEMICOLON,SDL_SCANCODE_APOSTROPHE,SDL_SCANCODE_GRAVE,SDL_SCANCODE_LSHIFT,SDL_SCANCODE_BACKSLASH,
    [44]=SDL_SCANCODE_Z,SDL_SCANCODE_X,SDL_SCANCODE_C,SDL_SCANCODE_V,SDL_SCANCODE_B,SDL_SCANCODE_N,SDL_SCANCODE_M,SDL_SCANCODE_COMMA,SDL_SCANCODE_PERIOD,SDL_SCANCODE_SLASH,SDL_SCANCODE_RSHIFT,SDL_SCANCODE_KP_MULTIPLY,SDL_SCANCODE_LALT,SDL_SCANCODE_SPACE,SDL_SCANCODE_CAPSLOCK,
    [59]=SDL_SCANCODE_F1,SDL_SCANCODE_F2,SDL_SCANCODE_F3,SDL_SCANCODE_F4,SDL_SCANCODE_F5,SDL_SCANCODE_F6,SDL_SCANCODE_F7,SDL_SCANCODE_F8,SDL_SCANCODE_F9,SDL_SCANCODE_F10,SDL_SCANCODE_NUMLOCKCLEAR,SDL_SCANCODE_SCROLLLOCK,
    [71]=SDL_SCANCODE_KP_7,SDL_SCANCODE_KP_8,SDL_SCANCODE_KP_9,SDL_SCANCODE_KP_MINUS,SDL_SCANCODE_KP_4,SDL_SCANCODE_KP_5,SDL_SCANCODE_KP_6,SDL_SCANCODE_KP_PLUS,SDL_SCANCODE_KP_1,SDL_SCANCODE_KP_2,SDL_SCANCODE_KP_3,SDL_SCANCODE_KP_0,SDL_SCANCODE_KP_PERIOD,
    [86]=SDL_SCANCODE_NONUSBACKSLASH,SDL_SCANCODE_F11,SDL_SCANCODE_F12,[96]=SDL_SCANCODE_KP_ENTER,SDL_SCANCODE_RCTRL,SDL_SCANCODE_KP_DIVIDE,SDL_SCANCODE_PRINTSCREEN,SDL_SCANCODE_RALT,
    [102]=SDL_SCANCODE_HOME,SDL_SCANCODE_UP,SDL_SCANCODE_PAGEUP,SDL_SCANCODE_LEFT,SDL_SCANCODE_RIGHT,SDL_SCANCODE_END,SDL_SCANCODE_DOWN,SDL_SCANCODE_PAGEDOWN,SDL_SCANCODE_INSERT,SDL_SCANCODE_DELETE,
};
static const char *wl_socket(void){const char *path=getenv("EMUHALL_EMBED_SOCKET");return path&&*path?path:NULL;}
static int wl_send(const wl_msg *m,const int *fds,int count){
    struct iovec io={(void*)m,sizeof(*m)};struct msghdr h;memset(&h,0,sizeof(h));h.msg_iov=&io;h.msg_iovlen=1;
    union{struct cmsghdr align;char room[CMSG_SPACE(sizeof(int)*4)];}control;
    if(count>0){
        memset(&control,0,sizeof(control));h.msg_control=control.room;h.msg_controllen=CMSG_SPACE(sizeof(int)*(size_t)count);
        struct cmsghdr *c=CMSG_FIRSTHDR(&h);c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(int)*(size_t)count);
        memcpy(CMSG_DATA(c),fds,sizeof(int)*(size_t)count);
    }
    ssize_t n;do n=sendmsg(wl.fd,&h,MSG_NOSIGNAL);while(n<0&&errno==EINTR);
    if(n!=(ssize_t)sizeof(*m)){wl.closed=1;return 0;}
    return 1;
}
static void wl_say(uint32_t type,int a,int b){wl_msg m;memset(&m,0,sizeof(m));m.type=type;m.v[0]=a;m.v[1]=b;wl_send(&m,NULL,0);}
static void wl_forget_keys(void){memset(wl.keys,0,sizeof(wl.keys));wl.buttons=0;}
/* Takes everything the launcher has sent; never waits. */
static void wl_receive(void){
    wl_msg m;
    while(!wl.closed){
        ssize_t n=recv(wl.fd,&m,sizeof(m),MSG_DONTWAIT);
        if(n<0&&errno==EINTR)continue;
        if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return;
        if(n!=(ssize_t)sizeof(m)){wl.closed=1;return;}
        switch(m.type){
        case WL_SIZE:if(m.v[0]>0&&m.v[1]>0&&m.v[0]<=16384&&m.v[1]<=16384){wl.w=m.v[0];wl.h=m.v[1];}break;
        case WL_KEY:{
            unsigned code=(unsigned)m.v[0],sc=code<sizeof(wl_scancode)/sizeof(wl_scancode[0])?wl_scancode[code]:0;if(!sc)break;
            if(m.v[1]&&!wl.keys[sc]){
                if(sc==SDL_SCANCODE_ESCAPE||sc==SDL_SCANCODE_SPACE)wl.menu=1;
                if(sc==SDL_SCANCODE_F11)wl.toggles=1;
            }
            wl.keys[sc]=m.v[1]!=0;break;}
        case WL_POINTER:wl.x=(float)m.v[0];wl.y=(float)m.v[1];wl.buttons=(unsigned)m.v[2];break;
        case WL_DOUBLE_CLICK:if(!touch_system&&!over_rewind_button(wl.x,wl.y))wl.toggles=1;break;
        case WL_FOCUS:wl.focus=m.v[0];if(!wl.focus)wl_forget_keys();break;
        case WL_RELEASE:if(m.v[0]>=0&&m.v[0]<WL_SLOTS&&wl.slot[m.v[0]].gen==m.v[1])wl.slot[m.v[0]].busy=0;break;
        case WL_FAILED:wl.failed=1;break;
        case WL_READY:wl.ready=1;break;
        }
    }
}
static int wl_wait(const int *what,double limit_ms){
    double end=p_SDL_GetTicksNS()/1e6+limit_ms;
    for(;;){
        wl_receive();if(*what)return 1;
        if(wl.closed||wl.failed)return 0;
        double left=end-p_SDL_GetTicksNS()/1e6;if(left<=0)return 0;
        struct pollfd p={wl.fd,POLLIN,0};poll(&p,1,(int)left+1);
    }
}
static int wl_egl_load(void){
    if(wl.Export)return 1;
    if(!wl.egl)wl.egl=dlopen("libEGL.so.1",RTLD_NOW|RTLD_LOCAL);
    if(!wl.egl)return 0;
#define WL_EGL(field,name) {void *f=dlsym(wl.egl,name);if(!f&&wl.GetProcAddress)f=wl.GetProcAddress(name);memcpy(&wl.field,&f,sizeof(f));}
    WL_EGL(GetProcAddress,"eglGetProcAddress")WL_EGL(GetCurrentDisplay,"eglGetCurrentDisplay")WL_EGL(GetCurrentContext,"eglGetCurrentContext")
    WL_EGL(CreateImage,"eglCreateImageKHR")WL_EGL(DestroyImage,"eglDestroyImageKHR")
    WL_EGL(ExportQuery,"eglExportDMABUFImageQueryMESA")WL_EGL(Export,"eglExportDMABUFImageMESA")
    return wl.GetCurrentDisplay&&wl.GetCurrentContext&&wl.CreateImage&&wl.DestroyImage&&wl.ExportQuery&&wl.Export;
}
static void wl_slot_free(int i){
    if(wl.slot[i].image&&wl.GetCurrentDisplay()&&renderer)wl.DestroyImage(wl.GetCurrentDisplay(),wl.slot[i].image);
    if(wl.slot[i].texture)p_SDL_DestroyTexture(wl.slot[i].texture);
    wl.slot[i].image=NULL;wl.slot[i].texture=NULL;wl.slot[i].busy=0;
}
/* A texture of the current size, shared with the launcher. Leaves it as the render target. */
static int wl_slot_make(int i){
    /* Something of ours must be drawn first: it makes SDL's context current, which the EGL calls need. */
    p_SDL_SetRenderTarget(renderer,NULL);p_SDL_SetRenderDrawColor(renderer,0,0,0,255);p_SDL_RenderClear(renderer);p_SDL_FlushRenderer(renderer);
    wl_slot_free(i);
    SDL_Texture *t=p_SDL_CreateTexture(renderer,SDL_PIXELFORMAT_ARGB8888,SDL_TEXTUREACCESS_TARGET,wl.w,wl.h);if(!t)return 0;
    wl.slot[i].texture=t;
    if(!p_SDL_SetRenderTarget(renderer,t)||!p_SDL_RenderClear(renderer)||!p_SDL_FlushRenderer(renderer))return 0;
    SDL_PropertiesID props=p_SDL_GetTextureProperties(t);
    Sint64 name=p_SDL_GetNumberProperty(props,"SDL.texture.opengl.texture",0);if(!name)name=p_SDL_GetNumberProperty(props,"SDL.texture.opengles2.texture",0);
    void *display=wl.GetCurrentDisplay(),*context=wl.GetCurrentContext();if(!name||!display||!context)return 0;
    const int none[]={0x3038};
    void *image=wl.CreateImage(display,context,0x30B1/*EGL_GL_TEXTURE_2D*/,(void*)(uintptr_t)name,none);if(!image)return 0;
    wl.slot[i].image=image;
    int fourcc=0,planes=0;uint64_t modifiers[4]={0};int fds[4]={-1,-1,-1,-1},stride[4]={0},offset[4]={0};
    if(!wl.ExportQuery(display,image,&fourcc,&planes,NULL)||planes<1||planes>4||!wl.ExportQuery(display,image,&fourcc,&planes,modifiers)
        ||!wl.Export(display,image,fds,stride,offset))return 0;
    wl_msg m;memset(&m,0,sizeof(m));m.type=WL_BUFFER;wl.slot[i].gen=++wl.gen;
    m.v[0]=i;m.v[1]=wl.slot[i].gen;m.v[2]=wl.w;m.v[3]=wl.h;m.v[4]=fourcc;m.v[5]=planes;m.v[6]=(int32_t)(modifiers[0]>>32);m.v[7]=(int32_t)(uint32_t)modifiers[0];
    int sent[4]={-1,-1,-1,-1},own[4]={-1,-1,-1,-1};
    for(int p=0;p<planes;p++){
        m.v[8+p]=stride[p];m.v[12+p]=offset[p];own[p]=fds[p];
        sent[p]=fds[p]>=0?fds[p]:fds[0]; /* Planes in one buffer may come with one descriptor. */
    }
    int ok=sent[0]>=0&&wl_send(&m,sent,planes);
    for(int p=0;p<planes;p++)if(own[p]>=0)close(own[p]);
    return ok;
}
/* The picture to draw the next frame into: 1 with the render target set; 0 when the compositor still holds all of them
   (the frame is then skipped, as a compositor would). */
static int wl_begin(void){
    wl_receive();wl.drawing=-1;
    if(wl.closed||wl.w<1||wl.h<1)return 0;
    for(int i=0;i<WL_SLOTS;i++)if(!wl.slot[i].busy){wl.drawing=i;break;}
    if(wl.drawing<0)return 0;
    int i=wl.drawing;float w=0,h=0;SDL_Texture *t=wl.slot[i].texture;
    if(t&&p_SDL_GetTextureSize(t,&w,&h)&&(int)w==wl.w&&(int)h==wl.h){if(!p_SDL_SetRenderTarget(renderer,t))return 0;}
    else if(!wl_slot_make(i)){static int told;if(!told){told=1;fprintf(stderr,"A picture could not be shared with the launcher\n");}wl_slot_free(i);return 0;}
    output_w=wl.w;output_h=wl.h;return 1;
}
static int wl_present(void){
    int i=wl.drawing;if(i<0)return 0;
    /* SDL's flush hands the commands to OpenGL; leaving the target and glFlush hand them to the GPU. The compositor
       waits for the picture through the buffer's own fence. */
    static void (*gl_flush)(void);if(!gl_flush){SDL_FunctionPointer f=p_SDL_GL_GetProcAddress("glFlush");memcpy(&gl_flush,&f,sizeof(f));}
    int ok=p_SDL_FlushRenderer(renderer);if(gl_flush)gl_flush();
    p_SDL_SetRenderTarget(renderer,NULL);
    if(ok){wl.slot[i].busy=1;wl_say(WL_FRAME,i,wl.slot[i].gen);}
    return ok;
}
static void wl_show(int shown){wl.shown=shown;wl_forget_keys();wl_say(shown?WL_SHOW:WL_HIDE,0,0);}
static void wl_close(void){
    for(int i=0;i<WL_SLOTS;i++){if(renderer&&wl.active)wl_slot_free(i);memset(&wl.slot[i],0,sizeof(wl.slot[i]));}
    if(wl.fd>=0)close(wl.fd);
    wl.fd=-1;wl.active=wl.shown=wl.closed=wl.ready=wl.failed=wl.focus=0;wl.drawing=-1;
}
/* Connects to the launcher, creates the hidden window that carries the renderer, and checks that the compositor takes
   its pictures. 0: the caller opens an ordinary window. */
static int wl_open(void){
    struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;const char *path=wl_socket();
    if(!path||strlen(path)>=sizeof(a.sun_path))return 0;
    memcpy(a.sun_path,path,strlen(path));
    wl.fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
    if(wl.fd<0||connect(wl.fd,(struct sockaddr*)&a,sizeof(a))){fprintf(stderr,"The launcher's game socket is not reachable: %s\n",strerror(errno));wl_close();return 0;}
    if(!wl_wait(&wl.w,2000)){fprintf(stderr,"The launcher did not answer on its game socket\n");wl_close();return 0;}
    window=p_SDL_CreateWindow("EmuHall game",64,64,SDL_WINDOW_HIDDEN|SDL_WINDOW_BORDERLESS);
    if(window)renderer=make_renderer(window,"opengl");
    if(window&&!renderer)renderer=p_SDL_CreateRenderer(window,"opengles2");
    if(renderer&&wl_egl_load()&&wl_slot_make(0)&&wl_wait(&wl.ready,2000)){
        p_SDL_SetRenderTarget(renderer,NULL);wl.active=1;
        fprintf(stderr,"The game is shown in the launcher's window (Wayland, %dx%d)\n",wl.w,wl.h);return 1;
    }
    fprintf(stderr,"The compositor did not take the game's pictures%s; the game opens in its own window\n",wl.failed?" (format refused)":"");
    wl.active=renderer&&wl.Export;wl_close();
    if(renderer)p_SDL_DestroyRenderer(renderer);
    if(window)p_SDL_DestroyWindow(window);
    renderer=NULL;window=NULL;sharing=0;return 0;
}
