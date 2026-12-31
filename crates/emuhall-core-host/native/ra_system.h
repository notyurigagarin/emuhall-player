/* SPDX-License-Identifier: MIT */
#ifndef EMUHALL_RA_SYSTEM_H
#define EMUHALL_RA_SYSTEM_H
#include <string.h>
#include "rc_consoles.h"
static unsigned console_for(const char *system){
    if(!strcmp(system,"gb"))return RC_CONSOLE_GAMEBOY;
    if(!strcmp(system,"gbc"))return RC_CONSOLE_GAMEBOY_COLOR;
    if(!strcmp(system,"gba"))return RC_CONSOLE_GAMEBOY_ADVANCE;
    if(!strcmp(system,"nes"))return RC_CONSOLE_NINTENDO;
    if(!strcmp(system,"snes"))return RC_CONSOLE_SUPER_NINTENDO;
    if(!strcmp(system,"ps1"))return RC_CONSOLE_PLAYSTATION;
    if(!strcmp(system,"nds"))return RC_CONSOLE_NINTENDO_DS;
    /* RA's Mupen sets use the exposed little-endian RDRAM layout directly. */
    if(!strcmp(system,"n64"))return RC_CONSOLE_NINTENDO_64;
    if(!strcmp(system,"ps2"))return RC_CONSOLE_PLAYSTATION_2;
    /* Checked by tools/test-ra-memory.ps1: each engine exposes the RAM RetroAchievements reads for the console. */
    if(!strcmp(system,"megadrive"))return RC_CONSOLE_MEGA_DRIVE;
    if(!strcmp(system,"sms"))return RC_CONSOLE_MASTER_SYSTEM;
    if(!strcmp(system,"gg"))return RC_CONSOLE_GAME_GEAR;
    if(!strcmp(system,"pce"))return RC_CONSOLE_PC_ENGINE;
    if(!strcmp(system,"fds"))return RC_CONSOLE_FAMICOM_DISK_SYSTEM;
    if(!strcmp(system,"pcecd"))return RC_CONSOLE_PC_ENGINE_CD;
    if(!strcmp(system,"segacd"))return RC_CONSOLE_SEGA_CD;
    if(!strcmp(system,"ngp")||!strcmp(system,"ngpc"))return RC_CONSOLE_NEOGEO_POCKET;
    if(!strcmp(system,"ws")||!strcmp(system,"wsc"))return RC_CONSOLE_WONDERSWAN;
    if(!strcmp(system,"vb"))return RC_CONSOLE_VIRTUAL_BOY;
    if(!strcmp(system,"a2600"))return RC_CONSOLE_ATARI_2600;
    if(!strcmp(system,"a7800"))return RC_CONSOLE_ATARI_7800;
    if(!strcmp(system,"psp"))return RC_CONSOLE_PSP;
    if(!strcmp(system,"gamecube"))return RC_CONSOLE_GAMECUBE;
    if(!strcmp(system,"wii"))return RC_CONSOLE_WII;
    /* Neo Geo cartridges are arcade sets to RetroAchievements (hashed by MAME set name), which .neo files do not carry. */
    if(!strcmp(system,"neogeocd"))return RC_CONSOLE_NEO_GEO_CD;
    if(!strcmp(system,"dreamcast"))return RC_CONSOLE_DREAMCAST;
    return 0;
}
#endif
