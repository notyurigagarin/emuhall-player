/* The session log keeps what engines say, but not the same thing thousands of times. mGBA writes two lines a frame, and
   one 3DS session left a 12 MB file that was mostly a few lines repeated: a disk write each, on the game's own thread.
   Lines are of one kind when they differ only in their numbers and addresses. The first ones of each kind are written
   (more of warnings and errors), then the 32nd or 128th, 256th, 512th..., with how many there have been. */
#ifndef EH_ENGINE_LOG_H
#define EH_ENGINE_LOG_H
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define EH_LOG_KINDS 2048 /* a power of two; a 3DS game writes several hundred */
static struct{uint32_t kind,count;}eh_log_seen[EH_LOG_KINDS];
static atomic_flag eh_log_busy=ATOMIC_FLAG_INIT; /* engines log from several threads */
static int eh_log_word(unsigned char c){return (c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_';}
/* The text with every word that holds a digit read as '#', and runs of spaces as one. Never 0 (an empty slot). */
static uint32_t eh_log_kind(const char *text){
    uint32_t hash=2166136261u;const unsigned char *p=(const unsigned char*)text;
    while(*p){
        if(eh_log_word(*p)){
            const unsigned char *end=p;int number=0;
            for(;eh_log_word(*end);end++)if(*end>='0'&&*end<='9')number=1;
            if(number)hash=(hash^'#')*16777619u;else for(;p<end;p++)hash=(hash^*p)*16777619u;
            p=end;
        }else{
            if(*p!=' '||p[1]!=' ')hash=(hash^*p)*16777619u;
            p++;
        }
    }
    return hash?hash:1;
}
/* How many lines of this kind there have been, this one included; 1 when the table is full (the line is written). */
static uint32_t eh_log_count(const char *text){
    uint32_t kind=eh_log_kind(text),count=1;
    while(atomic_flag_test_and_set_explicit(&eh_log_busy,memory_order_acquire)){}
    for(unsigned i=0;i<EH_LOG_KINDS;i++){
        unsigned at=(kind+i)&(EH_LOG_KINDS-1);
        if(!eh_log_seen[at].kind)eh_log_seen[at].kind=kind;
        if(eh_log_seen[at].kind==kind){count=++eh_log_seen[at].count;break;}
    }
    atomic_flag_clear_explicit(&eh_log_busy,memory_order_release);
    return count;
}
static void eh_log_line(int serious,const char *text){
    uint32_t count=eh_log_count(text);
    if(count<=(serious?100u:20u)){fputs(text,stderr);return;}
    if(count&(count-1))return;
    size_t length=strlen(text);while(length&&(text[length-1]=='\n'||text[length-1]=='\r'))length--;
    fprintf(stderr,"%.*s [%u lines like this so far; most are left out]\n",(int)length,text,count);
}
#endif
