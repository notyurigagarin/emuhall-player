/* Copyright 2026 Braza IO Capital Holding. SPDX-License-Identifier: MIT */
#ifndef EMUHALL_AUDIO_PACING_H
#define EMUHALL_AUDIO_PACING_H
#include <stdint.h>
/* Measure supply before the player deliberately waits for the queue to drain.
   A healthy producer must not be mistaken for a slow core after that wait. */
static inline double eh_audio_sync_tempo(double current,double produced_queue_ms,double target_ms,double work_ratio){
    double want=1.0+0.6*(produced_queue_ms-target_ms)/target_ms;
    /* With measured spare time, ordinary queue jitter must not hold a fast
       core at a permanently reduced tempo. Keep half a buffer as a guard;
       real shortages still use the gradual pitch-preserving slowdown. */
    if(work_ratio<0.9&&produced_queue_ms>target_ms*0.5)want=1.0;
    if(want>1.0)want=1.0;
    if(want<0.6)want=0.6;
    current+=(want-current)*(want<current?0.08:0.03);
    return current>0.998?1.0:current;
}
/* The same where the clock paces the game (Linux, Android). reserve_ms is the sound still waiting when a frame's sound
   arrives, work_ratio the time a frame takes over the time it lasts. A game that takes longer than it lasts makes
   1/work_ratio of the sound needed, so that is the tempo; the reserve corrects what is left. */
static inline double eh_audio_clock_tempo(double current,double reserve_ms,double target_ms,double work_ratio){
    double want=work_ratio>1.02?1.0/work_ratio:1.0;
    /* A game with time to spare is never slowed: a short reserve there is one late frame, not a slow game. */
    if(work_ratio>1.02||(work_ratio>=0.9&&(current<1.0||reserve_ms<target_ms*0.5)))want*=1.0+0.5*(reserve_ms-target_ms)/target_ms;
    if(want>0.99)want=1.0;
    if(want<0.5)want=0.5;
    current+=(want-current)*(want<current?0.2:0.05);
    return current>0.995?1.0:current;
}
/* The clock and the sound card never agree exactly: play up to 0.5% faster or slower, which cannot be heard, to hold the
   reserve. Nothing while it is close. */
static inline double eh_audio_clock_rate(double reserve_ms,double target_ms){
    double error=(reserve_ms-target_ms)/target_ms;
    if(error>-0.15&&error<0.15)return 1.0;
    if(error>1)error=1;
    if(error<-1)error=-1;
    return 1.0+0.005*error;
}
/* The clock counts calls to the engine, and some engines run more than one console frame in a call (skipped frames,
   repeated pictures): the game then runs faster than the console. Its sound tells, whatever the engine. ahead_ms is how
   much more sound than time the calls made so far; the answer is how long to wait besides the frame. An odd sample more
   or less (2%), a frame's worth of unevenness and one large burst while loading are not speed. */
static inline double eh_speed_brake(double *ahead_ms,double sound_ms,double frame_ms){
    if(sound_ms>frame_ms*8)return 0;
    *ahead_ms+=sound_ms-frame_ms*1.02;
    if(*ahead_ms<0)*ahead_ms=0;
    if(*ahead_ms<=50)return 0;
    double wait=*ahead_ms-50;*ahead_ms=50;return wait;
}
/* One sample at a volume from 0 to 100, in signed arithmetic. With an unsigned volume, C turned negative samples into
   huge numbers, so lowering the volume on Linux and Android distorted the sound instead of making it quieter.
   Hearing is not linear: half the amplitude (-6 dB) is barely noticed, and "50%" seemed to do nothing. The square of the
   volume makes 50% sound about half as loud (-12 dB); 0 and 100 stay silence and the untouched sound. */
static inline int16_t eh_audio_scale(int16_t sample,int volume){
    if(volume<=0)return 0;
    if(volume>=100)return sample;
    return (int16_t)((int)sample*volume*volume/10000);
}
#endif
