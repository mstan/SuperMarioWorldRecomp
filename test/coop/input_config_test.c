#include "config.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

void Die(const char *message) {
    fputs(message,stderr);exit(1);
}

int main(int argc,char **argv) {
    assert(argc==2);
    const char *path=argv[1];FILE *f=fopen(path,"wb");assert(f);
    fputs("[Controller]\nSourceP1=1\nSourceP2=1\n[GamepadMap]\nEnableGamepad1=false\nEnableGamepad2=false\n"
          "[KeyMap]\nPause=p\n",f);fclose(f);
    ParseConfigFile(path);
    assert(g_config.player_src[0]==1 && g_config.player_src[1]==1);
    assert(!g_config.enable_gamepad[0] && !g_config.enable_gamepad[1]);
    /* The launcher changes assignments before it reloads edited hotkeys. */
    g_config.player_src[0]=0;g_config.player_src[1]=1;
    ConfigReloadKeyMap(path);
    assert(g_config.player_src[0]==0 && g_config.player_src[1]==1);
    WriteConfigFile(path);
    g_config.player_src[0]=-1;g_config.player_src[1]=-1;
    ParseConfigFile(path);
    assert(g_config.player_src[0]==0 && g_config.player_src[1]==1);
    f=fopen(path,"rb");assert(f);char text[8192]={0};fread(text,1,sizeof(text)-1,f);fclose(f);
    assert(strstr(text,"Pause=p"));
    assert(strstr(text,"SourceP1 = 0") && strstr(text,"SourceP2 = 1"));
    puts("co-op input: shared keyboard, hotkey reload and assignment persistence passed");
    return 0;
}
