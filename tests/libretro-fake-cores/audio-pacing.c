/* Copyright 2026 Braza IO Capital Holding. SPDX-License-Identifier: MIT */
/* Original synthetic queue traces, without a game, sound card or timing sleeps. */
#include "../../crates/emuhall-core-host/native/audio_pacing.h"
#include "../../crates/emuhall-core-host/native/timestretch.h"
#include <math.h>
#include <stdio.h>
static unsigned samples,crossings;static int16_t previous;
static void collect(int16_t left,int16_t right){(void)right;if(previous<0&&left>=0)crossings++;previous=left;samples++;}
/* A game paced by the clock at `speed` of real time, for `seconds`, with a card that takes sound continuously. Returns the
   milliseconds the card had nothing to play; the tempo reached and the reserve left come back too. */
static double clocked(double speed,double seconds,double *tempo,double *reserve,double target){
    const double frame=1000.0/60;double work=speed<1?1/speed:0.4,missing=0;
    for(double t=0;t<seconds*1000;){
        *tempo=eh_audio_clock_tempo(*tempo,*reserve,target,work);
        *reserve+=frame/(*tempo<1?*tempo:eh_audio_clock_rate(*reserve,target));
        double took=speed<1?frame/speed:frame*1.001; /* the clock and the card differ a little */
        *reserve-=took;t+=took;
        if(*reserve<0){missing-=*reserve;*reserve=0;}
    }
    return missing;
}
int main(void){
    double tempo=1.0;
    /* A fast core refills to 90 ms; the player's wait drains it to 60 ms.
       Feeding that post-wait depth to the controller used to slow healthy play. */
    for(unsigned i=0;i<600;i++)tempo=eh_audio_sync_tempo(tempo,90.0,64.0,1.0);
    if(tempo!=1.0){puts("FAIL healthy producer was slowed");return 1;}
    double wrong=1.0;
    for(unsigned i=0;i<600;i++)wrong=eh_audio_sync_tempo(wrong,60.0,64.0,1.0);
    if(wrong>0.97){puts("FAIL fixture did not reproduce post-wait feedback bias");return 2;}
    for(unsigned i=0;i<300;i++)tempo=eh_audio_sync_tempo(tempo,32.0,64.0,1.25);
    if(tempo<0.69||tempo>0.71){puts("FAIL sustained shortage was ignored");return 3;}
    for(unsigned i=0;i<300;i++)tempo=eh_audio_sync_tempo(tempo,54.0,64.0,0.75);
    if(tempo!=1.0){puts("FAIL recovery did not return to normal speed");return 4;}
    tempo=eh_audio_sync_tempo(tempo,0.0,64.0,0.75);
    if(tempo<0.96||tempo>=1.0){puts("FAIL transient shortage was not smoothed");return 5;}
    eh_stretch_reset();
    for(unsigned i=0;i<48000;i++){int16_t tone=(int16_t)(12000*sin(i*6.283185307179586*440/48000));eh_stretch_push(tone,tone,0.8,collect);}
    if(samples<55000||samples>61000){puts("FAIL time stretch did not extend the audio duration");return 6;}
    double pitch=(double)crossings*48000/samples;
    if(pitch<430||pitch>450){puts("FAIL time stretch changed the test tone's pitch");return 7;}
    for(unsigned i=0;i<4800;i++)eh_stretch_push(1000,1000,1.0,collect);
    unsigned before=samples;for(unsigned i=0;i<4800;i++)eh_stretch_push(1000,1000,1.0,collect);
    if(samples-before!=4800){puts("FAIL time stretch did not return to direct playback");return 8;}
    /* Volume: quieter, never louder or distorted, for negative samples too (the Linux and Android bug of 2.0.0). */
    const int16_t wave[]={-32768,-20000,-1,0,1,20000,32767};
    for(int volume=0;volume<=100;volume+=5)for(unsigned i=0;i<sizeof wave/sizeof *wave;i++){
        int scaled=eh_audio_scale(wave[i],volume),expected=wave[i]*volume*volume/10000;
        if(scaled!=expected){printf("FAIL volume %d turned %d into %d\n",volume,wave[i],scaled);return 9;}
    }
    if(eh_audio_scale(-20000,50)!=-5000||eh_audio_scale(-32768,99)!=-32115||eh_audio_scale(12345,100)!=12345||eh_audio_scale(-5,0)!=0){puts("FAIL volume ends");return 10;}
    {
        double pace=1,reserve=76,missing=clocked(0.68,20,&pace,&reserve,76);
        if(missing>0||pace<0.64||pace>0.72){printf("FAIL a game at 68%%: %.0f ms of holes, tempo %.2f\n",missing,pace);return 11;}
        missing=clocked(1,20,&pace,&reserve,76);
        if(missing>0||pace!=1.0){printf("FAIL back at full speed: %.0f ms of holes, tempo %.2f\n",missing,pace);return 12;}
        pace=1;reserve=28;missing=clocked(1,120,&pace,&reserve,28);
        if(missing>0||pace!=1.0||reserve<14||reserve>42){printf("FAIL clock drift: %.0f ms of holes, reserve %.0f ms\n",missing,reserve);return 13;}
        if(eh_audio_clock_tempo(1,2,28,0.4)!=1.0){puts("FAIL one late frame slowed a fast game");return 14;}
    }
    /* The 3DS's own rate: the same lengths of time, the same pitch. */
    eh_stretch_rate(32728);samples=crossings=0;previous=0;
    if(!eh_stretch_idle()){puts("FAIL a new rate did not start idle");return 15;}
    for(unsigned i=0;i<32728;i++){int16_t tone=(int16_t)(12000*sin(i*6.283185307179586*440/32728));eh_stretch_push(tone,tone,0.68,collect);}
    pitch=(double)crossings*32728/samples;
    if(samples<44000||samples>48500||pitch<430||pitch>450){printf("FAIL 32728 Hz: %u samples, %.0f Hz\n",samples,pitch);return 16;}
    /* An engine that runs one, two or four console frames a call keeps the console's speed; ordinary unevenness waits for nothing. */
    for(int each=1;each<=4;each*=2){
        double ahead=0,clock=0,sound=0;
        for(unsigned i=0;i<3600;i++){double ms=each*1000/59.94;clock+=1000/59.94+eh_speed_brake(&ahead,ms,1000/59.94);sound+=ms;}
        if(sound/clock>1.03||sound/clock<0.97){printf("FAIL %d frames a call ran at %.0f%%\n",each,sound/clock*100);return 17;}
    }
    {
        double ahead=0,wait=0;
        for(unsigned i=0;i<3600;i++)wait+=eh_speed_brake(&ahead,i%2?33.6:0,1000/59.94);
        wait+=eh_speed_brake(&ahead,900,1000/59.94);
        if(wait>0){printf("FAIL uneven sound waited %.0f ms\n",wait);return 18;}
    }
    puts("PASS healthy refill, feedback regression, sustained shortage, recovery, jitter and volume");
    return 0;
}
