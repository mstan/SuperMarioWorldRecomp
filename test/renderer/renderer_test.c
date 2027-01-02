#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "cpu_state.h"
#include "snes/interp_bridge.h"
#include "snes/ppu_brightness.h"
#include "snes/saveload.h"
#include "smw_renderer.h"
#include "common_rtl.h"
uint8_t g_ram[0x20000];
static uint8_t rom[0x80000];
const uint8_t *g_rom=rom;
uint8 cpu_read8(CpuState *cpu,uint8 bank,uint16 addr) {
  (void)cpu;
  return bank==0x7e || (bank==0 && addr<0x2000) ? g_ram[addr] : rom[((bank&15)<<15)|(addr&0x7fff)];
}
void cpu_write8(CpuState *cpu,uint8 bank,uint16 addr,uint8 value) { (void)cpu; assert(bank==0x7e); g_ram[addr]=value; }
void interp_bridge_set_pre_opcode_hook(uint32_t pc,InterpPreOpcodeHook hook) { (void)pc;(void)hook; }
static uint32_t redirected_pc;
void interp_bridge_pre_opcode_redirect(uint32_t pc) { redirected_pc=pc; }
extern void SmwRendererGuestHook(CpuState *,uint32_t);
extern void SmwRendererDrawInfo(CpuState *);
static void word(unsigned a,unsigned value) { g_ram[a]=value;g_ram[a+1]=value>>8; }
static void geometry(void) {
  SmwVideoSettings s={true,true,0};
  const int cases[][3]={{800,600,256},{1920,1080,342},{3440,1440,458},{3840,1080,682},{10000,900,2134},{2759,777,682},{600,1000,256}};
  for(unsigned i=0;i<sizeof(cases)/sizeof(*cases);++i) {
    SmwViewport v=SmwCalculateViewport(&s,cases[i][0],cases[i][1],kSnesDisplayAspect_Crt4x3);
    assert(v.width==cases[i][2]);
    int x,y,w,h;SmwDestination(v,cases[i][0],cases[i][1],&x,&y,&w,&h);
    assert(w>0 && h>0 && x>=0 && y>=0 && x+w<=cases[i][0] && y+h<=cases[i][1]);
  }
  assert(SmwCalculateViewport(&s,0,0,kSnesDisplayAspect_Crt4x3).width==256);
  assert(SmwCalculateViewport(&s,2147483647,1,kSnesDisplayAspect_Crt4x3).width==SMW_RENDER_MAX_WIDTH);
  s.aspect=100.0/9;assert(SmwCalculateViewport(&s,640,480,kSnesDisplayAspect_Crt4x3).width==2134);
  s.enabled=false;assert(SmwCalculateViewport(&s,10000,900,kSnesDisplayAspect_Crt4x3).width==256);
  const int widths[] = {342,398,456};
  const double pixel_aspects[] = {7.0/6,1,7.0/8};
  for (int setting=0;setting<kSnesDisplayAspect_Count;++setting) {
    SnesDisplayAspect aspect=(SnesDisplayAspect)setting;
    s.enabled=true;s.aspect=0;
    SmwViewport fit=SmwCalculateViewport(&s,1920,1080,aspect);
    assert(fit.width==widths[setting] && fabs(fit.aspect-16.0/9)<1e-9);
    int x,y,w,h;SmwDestination(fit,1920,1080,&x,&y,&w,&h);
    assert(x==0 && y==0 && w==1920 && h==1080);
    assert(fabs((double)w*224/(h*fit.width)-pixel_aspects[setting])<.006);
    s.aspect=16.0/9;
    assert(SmwCalculateViewport(&s,800,600,aspect).width==widths[setting]);
    s.enabled=false;
    SmwViewport stock=SmwCalculateViewport(&s,1920,1080,aspect);
    assert(stock.width==256 && fabs(stock.aspect-256.0/224*pixel_aspects[setting])<1e-9);
  }
  SmwViewport v={2134,939,100.0/9};
  assert(SmwViewOffset(v,0,8192)==0);
  assert(SmwViewOffset(v,4096,8192)==939);
  assert(SmwViewOffset(v,7936,8192)==1878);
}
static void spawn(void) {
  CpuState cpu={0};cpu.Y=1;
  g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){2134,939,100.0/9};
  memset(g_ram,0,sizeof(g_ram));g_ram[0x100]=20;g_ram[0x5e]=31;
  /* Standing at x=0 must not return before scanning the extended view. */
  cpu._flag_N=1;SmwRendererGuestHook(&cpu,0x02A826);assert(cpu._flag_N==0);
  g_smw_video.adaptive_spawns=false;
  cpu._flag_N=1;SmwRendererGuestHook(&cpu,0x02A826);assert(cpu._flag_N==1);
  g_smw_video.adaptive_spawns=true;
  word(0xce,0x8000);g_ram[0xd0]=2;
  unsigned data=(2<<15)+1;
  /* Enemy at x=2048, beyond every hardware OAM representation. */
  rom[data]=0;rom[data+1]=8;rom[data+2]=4;
  SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==8 && g_ram[0]==0);
  /* 32px lookahead hides entry pop-in; the next column is excluded. */
  rom[data+1]=0x78;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==8);
  rom[data+1]=0x88;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  /* Original policy leaves the native loader's frontier completely alone. */
  g_smw_video.adaptive_spawns=false;g_ram[0]=0x20;g_ram[1]=1;
  SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[0]==0x20 && g_ram[1]==1);
  g_smw_video.adaptive_spawns=true;
  /* Generators/level commands still activate only at their native frontier. */
  rom[data+1]=8;rom[data+2]=0xe7;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  /* DA-E0 are placed shells/groups, not global generator commands. */
  for(unsigned id=0xda;id<=0xe0;++id) {
    rom[data+2]=id;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==8);
  }
  /* Fireballs use their actual host coordinate and honor original lifecycle. */
  cpu.X=0;g_ram[0x171f]=0;g_ram[0x1733]=8;
  SmwRendererGuestHook(&cpu,0x02A1BE);assert(cpu._flag_Z==1);
  g_smw_video.adaptive_spawns=false;
  SmwRendererGuestHook(&cpu,0x02A1BE);assert(cpu._flag_Z==0);
  g_smw_video.adaptive_spawns=true;
  /* Native GetDrawInfo culling cannot hide an object 2048px to the right. */
  g_ram[0xe4]=0;g_ram[0x14e0]=8;cpu.X=0;
  SmwRendererDrawInfo(&cpu);assert(g_ram[0x15c4]==0 && cpu._flag_Z==1);
  g_ram[0x14e0]=9;SmwRendererDrawInfo(&cpu);assert(g_ram[0x15c4]==1);
  /* All three ROM copies must also work when their caller is interpreted. */
  const uint32_t draw_pcs[]={0x01A393,0x02D3A6,0x03B78E};
  for(unsigned i=0;i<sizeof(draw_pcs)/sizeof(*draw_pcs);++i) {
    g_ram[0x14e0]=8;SmwRendererGuestHook(&cpu,draw_pcs[i]);
    assert(g_ram[0x15c4]==0 && cpu._flag_Z==1);
    g_ram[0x14e0]=9;SmwRendererGuestHook(&cpu,draw_pcs[i]);
    assert(g_ram[0x15c4]==1 && cpu._flag_Z==0);
  }
}
static void shooter_continuation(void) {
  CpuState cpu={0};cpu.PB=2;cpu.S=0x1f5;cpu.A=0xca;cpu.X=16;cpu.Y=50;
  memset(g_ram,0,sizeof(g_ram));g_ram[0x100]=20;
  g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){308,26,1.6};
  /* A shooter is a continuation of this sweep, not a nested full-list scan.
   * Its final JMP must eventually return through the existing loader frame. */
  redirected_pc=0;SmwRendererGuestHook(&cpu,0x02A8D8);
  assert(redirected_pc==0x02ab78 && cpu.S==0x1f5);
  assert(cpu.A==0xca && cpu.X==16 && cpu.Y==50 && !g_ram[0x100+1]);
  cpu.PB=0x82;redirected_pc=0;SmwRendererGuestHook(&cpu,0x82A8D8);
  assert(redirected_pc==0x82ab78); /* retain the executing ROM mirror */
  for(int mode=0;mode<5;++mode) {
    g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){308,26,1.6};
    g_ram[0x100]=20;g_ram[0x5b]=0;
    if(mode==0)g_smw_video.adaptive_spawns=false;
    if(mode==1)g_smw_video.enabled=false;
    if(mode==2)g_smw_viewport.width=256,g_smw_viewport.extra=0;
    if(mode==3)g_ram[0x5b]=1; /* vertical uses the original frontier */
    if(mode==4)g_ram[0x100]=0x13;
    redirected_pc=0;SmwRendererGuestHook(&cpu,0x02A8D8);assert(!redirected_pc);
  }
}
typedef struct StateBuffer { SaveLoadInfo base; bool writing; size_t position; uint8_t data[256]; } StateBuffer;
static void state_transfer(SaveLoadInfo *sli,void *data,size_t size) {
  StateBuffer *buffer=(StateBuffer *)sli;
  assert(buffer->position+size<=sizeof(buffer->data));
  if(buffer->writing) memcpy(buffer->data+buffer->position,data,size);
  else memcpy(data,buffer->data+buffer->position,size);
  buffer->position+=size;
}
static void spawn_lifecycle(void) {
  CpuState cpu={0};cpu.Y=1;
  memset(g_ram,0,sizeof(g_ram));memset(rom,0,sizeof(rom));
  g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){1118,431,1118.0/192};
  g_ram[0x100]=20;g_ram[0x5e]=31;word(0xce,0x8000);g_ram[0xd0]=2;
  unsigned data=(2<<15)+1;
  rom[data]=0x71;rom[data+1]=0x43;rom[data+2]=1;rom[data+3]=255; /* Koopa at x=832 */
  SmwRendererStateLoaded(6);
  /* Full pool: the native loader rolls the flag back to zero. Keep retrying. */
  for(int attempt=0;attempt<3;++attempt) {
    cpu.X=0;cpu.Y=1;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==3);
    cpu.X=1;cpu.Y=4;SmwRendererGuestHook(&cpu,0x02A82E);
  }
  cpu.X=0;cpu.Y=1;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==3);
  g_ram[0x1938]=1; /* successful native allocation */
  cpu.X=1;cpu.Y=4;SmwRendererGuestHook(&cpu,0x02A82E);
  g_ram[0x1938]=0; /* consumed by shell entry; source is still in the view */
  cpu.X=0;cpu.Y=1;
  for(int i=0;i<10;++i) { SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255); }
  StateBuffer saved={{state_transfer,NULL},true,0,{0}};
  SmwRendererSaveExtra(&saved.base);assert(saved.position==141);
  /* Leaving the region rearms the source, so a genuine return may respawn. */
  word(0x1a,3000);SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  word(0x1a,0);SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==3);
  /* Rewind to the consumed record with a clear native flag: remain blocked. */
  saved.writing=false;saved.position=0;
  SmwRendererLoadExtra(&saved.base,6);SmwRendererStateLoaded(6);
  SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  /* Legacy saves rebuild from native loaded flags, without inheriting history. */
  SmwRendererStateLoaded(6);g_ram[0x1938]=1;
  SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  g_ram[0x1938]=0;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  /* Same level/list after a death or transition starts a fresh visit. */
  g_ram[0x100]=13;SmwRendererSpawnFrame();g_ram[0x100]=20;
  SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==3);
  /* A different list cannot inherit the old list's record guard either. */
  g_ram[0x1938]=1;SmwRendererGuestHook(&cpu,0x02A82E);
  g_ram[0x1938]=0;word(0xce,0x8100);memcpy(rom+data+256,rom+data,4);
  SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==3);
}
static void ghost_house_capacity(void) {
  CpuState cpu={0};cpu.X=5;
  memset(g_ram,0,sizeof(g_ram));memset(rom,0,sizeof(rom));
  g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){558,151,558.0/192};
  g_ram[0x100]=20;g_ram[0x5e]=14;g_ram[0x1692]=0x11;g_ram[6]=255;g_ram[5]=0x39;
  for(int i=0;i<6;++i)g_ram[0x14c8+i]=8;
  SmwRendererGuestHook(&cpu,0x02A916);assert(cpu.X==8);
  g_ram[0x14c8+8]=8;cpu.X=5;
  SmwRendererGuestHook(&cpu,0x02A916);assert(cpu.X==9);
  g_ram[0x14c8+9]=8;cpu.X=5;
  SmwRendererGuestHook(&cpu,0x02A916);assert(cpu.X==5); /* retain reserved 6/7 */
  g_ram[0x14c8+8]=0;cpu.X=7;g_ram[6]=5;
  SmwRendererGuestHook(&cpu,0x02A916);assert(cpu.X==7); /* Fishin' Boo pool */
  cpu.Y=255;cpu.A=0x12ff;cpu._flag_N=1;
  SmwRendererGuestHook(&cpu,0x02AFB3);
  assert(cpu.Y==8 && cpu.A==0x1208 && !cpu._flag_N && !cpu._flag_Z);
  for(int i=6;i<=11;++i) {
    cpu.X=i;g_ram[0x15ea+i]=0xcc;SmwRendererGuestHook(&cpu,0x0180E5);
    assert(g_ram[0x15ea+i]==(i==8?0xf8:i==9?0xfc:0xcc));
  }
  g_smw_video.adaptive_spawns=false;cpu.X=8;g_ram[0x15ea+8]=0xcc;
  SmwRendererGuestHook(&cpu,0x0180E5);assert(g_ram[0x15ea+8]==0xcc);
  cpu.X=5;g_ram[6]=255;SmwRendererGuestHook(&cpu,0x02A916);assert(cpu.X==5);
  g_smw_video.adaptive_spawns=true;
  /* A free RAM slot is insufficient for a multi-tile hole or Koopa. The
   * two tail allocations each fit exactly one Eerie; never overlap Mario. */
  g_ram[0x14c8+8]=0;g_ram[0x14c8+9]=0;g_ram[6]=255;
  const unsigned ids[]={0x38,0x39,0x52,0x05,0xda};
  for(unsigned i=0;i<sizeof(ids)/sizeof(*ids);++i) {
    cpu.X=5;g_ram[5]=ids[i];SmwRendererGuestHook(&cpu,0x02A916);
    assert(cpu.X==(i<2?8:5));
  }
  /* A blocked ordinary placement must not stop the reserved-pool record
   * after it. These are the ROM's preset-$11 bounds, with distinct pools. */
  word(0xce,0x8000);g_ram[0xd0]=2;SmwRendererStateLoaded(7);
  rom[0x10000+0x2773+17]=5;rom[0x10000+0x27ac+17]=255;
  rom[0x10000+0x27d2+17]=0xae;
  rom[0x10000+0x2786+17]=7;rom[0x10000+0x27bf+17]=5;
  rom[0x10001]=0x71;rom[0x10002]=0x91;rom[0x10003]=0x52;
  rom[0x10004]=0x30;rom[0x10005]=0xa1;rom[0x10006]=0xae;
  cpu.X=0;cpu.Y=1;
  SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  rom[0x10003]=0xda;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  rom[0x10003]=0x39;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==1);
  g_ram[0x14c8+8]=g_ram[0x14c8+9]=8;
  rom[0x10003]=0xde;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==255);
  cpu.X=1;cpu.Y=4;SmwRendererGuestHook(&cpu,0x02A82E);assert(g_ram[1]==1);
  assert(!g_ram[0x1938] && !g_ram[0x1939]); /* native loader still owns allocation */
}
static Ppu test_ppu;
Ppu *g_ppu=&test_ppu;
static uint8_t surface[2134*224*4], native[256*224*4];
static void objects(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  g_ram[0x100]=20;g_ram[0x5e]=31;
  g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){2134,939,100.0/9};
  test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.screenEnabled[0]=16;
  test_ppu.cgram[129]=31;
  for(int y=0;y<8;++y)test_ppu.vram[y]=0x00ff;
  for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
  test_ppu.oam[128]=100*256;test_ppu.oam[129]=0x3000;
  word(0x300,100*256);word(0x302,0x3000);
  SmwRendererRecordSprite(0,2048,100,0,4);
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,2134*4,native);
  const uint32_t *pixel=(const uint32_t *)surface;
  assert(pixel[100*2134+2048]==0xff0000);
  assert(pixel[100*2134]==0); /* Never alias x=2048 into native x=0. */
  /* Reused OAM with different attributes must not retain the far owner. */
  test_ppu.oam[129]=0x3400;test_ppu.cgram[161]=0x03e0;
  SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,2134*4,native);
  assert(pixel[100*2134+2048]==0);
  assert(pixel[100*2134]==0x00ff00);
  /* Yoshi's head and body call GetDrawInfo using the same sprite slot but
   * different draw origins and adjacent OAM pieces. Keep both in a margin. */
  g_smw_viewport=(SmwViewport){568,156,568.0/192};word(0x1a,512);
  test_ppu.oam[128]=100*256+176;test_ppu.oam[129]=0x3000;
  test_ppu.oam[130]=116*256+186;test_ppu.oam[131]=0x3400;
  test_ppu.highOam[16]=5;
  word(0x300,test_ppu.oam[128]);word(0x302,test_ppu.oam[129]);
  word(0x304,test_ppu.oam[130]);word(0x306,test_ppu.oam[131]);
  SmwRendererRecordSprite(0,-80,100,0,8);
  SmwRendererRecordSprite(0,-70,116,4,8);
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,568*4,native);
  assert(pixel[100*568+76]==0xff0000);
  assert(pixel[116*568+86]==0x00ff00);
  /* Two sprites on one spot: rotation puts the one OAMADD selects in front. */
  SmwRendererResetScene();memset(test_ppu.highOam,0,sizeof(test_ppu.highOam));
  test_ppu.oam[128]=test_ppu.oam[130]=0x6410;test_ppu.oamaddl=130;
  for(int rotation=0;rotation<2;++rotation) {
    test_ppu.oamaddh=rotation?0x80:0;
    SmwRendererLatchFrame();SmwRendererBeginFrame();
    for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
    SmwRendererDraw(surface,568*4,native);
    assert(pixel[100*568+SmwRendererNativeOffset()+16]==(rotation?0x00ff00u:0xff0000u));
  }
}
static void sprite_parts(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  g_ram[0x100]=20;g_ram[0x5e]=31;
  g_smw_video=(SmwVideoSettings){true,true,0};
  g_smw_viewport=(SmwViewport){2134,939,100.0/9};word(0x1a,4096);
  CpuState cpu={0};cpu._flag_C=1;cpu._flag_N=1;
  const int positions[]={-1000,-955,-954,-939,-52,0,256,1024,1194,1195};
  for(unsigned policy=0;policy<2;++policy) {
    g_smw_video.adaptive_spawns=policy;
    for(unsigned i=0;i<sizeof(positions)/sizeof(*positions);++i) {
      int x=positions[i];cpu.A=0xa500|(((uint16_t)x>>8)&255);
      cpu.Y=0;word(0x300,100*256+(x&255));
      unsigned a=cpu.A;
      SmwRendererGuestHook(&cpu,0x019E6D);
      assert(cpu._flag_Z==(x+16>-939 && x<1195));
      assert(cpu.A==a && cpu._flag_C==1 && cpu._flag_N==1 && cpu.Y==0);
    }
  }
  test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.screenEnabled[0]=16;
  test_ppu.cgram[129]=31;test_ppu.cgram[161]=0x03e0;
  for(int y=0;y<8;++y)test_ppu.vram[y]=0xff;
  for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
  cpu.A=4;word(0x300,0x6400);word(0x302,0x3000);
  SmwRendererGuestHook(&cpu,0x019E6D);SmwRendererGuestHook(&cpu,0x019E93);
  test_ppu.oam[128]=0x6400;test_ppu.oam[129]=0x3000;
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,2134*4,native);
  const uint32_t *pixel=(const uint32_t *)surface;
  assert(pixel[100*2134+1963]==0xff0000 && pixel[100*2134+939]==0);
  /* Exact head draw survives a later neighbour claiming its allocation span,
   * and uses the caller's FINAL tile/attributes rather than the generic ones. */
  g_smw_viewport=(SmwViewport){558,151,558.0/192};word(0x1a,2284);
  g_ram[0xe4]=2232&255;g_ram[0x14e0]=2232>>8;g_ram[0xd8]=100;
  word(0x300,0x64cc);word(0x302,0x3000);
  SmwRendererRecordSprite(0,-52,100,0,4);
  SmwRendererGuestHook(&cpu,0x019F5A);
  SmwRendererRecordSprite(1,308,100,0,4);
  word(0x302,0x3400);test_ppu.oam[128]=0x64cc;test_ppu.oam[129]=0x3400;
  test_ppu.highOam[16]=1;
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,558*4,native);
  assert(pixel[100*558+99]==0x00ff00 && pixel[100*558+459]==0);
  /* The native vertical culler hides tiles using x=$180, not y=$F0. */
  g_ram[0x186c]=1;word(0x300,0x6480);test_ppu.oam[128]=0x6480;
  SmwRendererGuestHook(&cpu,0x019F5A);
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,558*4,native);
  for(int x=0;x<558;++x)assert(pixel[100*558+x]==0);
  /* Unowned pieces outside the native view must remain hidden, including
   * short negative coordinates that fit within a larger sprite's footprint. */
  SmwRendererResetScene();word(0x300,0x64f0);test_ppu.oam[128]=0x64f0;
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,558*4,native);
  for(int x=0;x<558;++x)assert(pixel[100*558+x]==0);
}
/* Super Mario World #64: CODE_01A3DF parks generic tiles outside the picture's
 * height at X=$180 as 8x8 tiles. Their wrapped Y stays on the picture, so they
 * must keep the original's hidden position wherever the sprite stands. */
static void parked_tiles(void) {
  static const int heights[]={-240,-96,-33,-17,224,240,257,336,480};
  static const int widths[]={256,342,682,2134};
  const uint32_t *pixel=(const uint32_t *)surface;
  for(unsigned w=0;w<4;++w) for(unsigned actors=0;actors<2;++actors) {
    memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
    memset(native,0,sizeof(native));
    SmwRendererResetScene();g_ram[0x100]=20;g_ram[0x5e]=31;word(0x1a,4096);
    int width=widths[w];
    g_smw_video=(SmwVideoSettings){true,true,0};
    g_smw_viewport=(SmwViewport){width,(width-256)/2,width/192.0};
    test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.obsel=0;test_ppu.screenEnabled[0]=16;
    test_ppu.cgram[129]=31;
    for(int y=0;y<8;++y)test_ppu.vram[y]=0xff;
    for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
    /* The tile left beside the parked one by the same actor stays visible. */
    for(int x=-64;x<=320;x+=8) for(unsigned i=0;i<=sizeof(heights)/sizeof(*heights);++i) {
      bool visible=i==sizeof(heights)/sizeof(*heights);
      int y=visible?100:heights[i];
      unsigned pos=((y&255)<<8)|(visible?(unsigned)x&255:0x80);
      unsigned high=visible?(x<0||x>=256):1;
      word(0x300,0xf000);word(0x302,0);
      if(actors)SmwRendererBeginActor(0,5);
      SmwRendererRecordSprite(5,x,y,0,4);
      word(0x300,pos);word(0x302,0x3000);g_ram[0x460]=high;
      if(actors)SmwRendererEndActor();
      test_ppu.oam[128]=(uint16_t)pos;test_ppu.oam[129]=0x3000;test_ppu.highOam[16]=(uint8_t)high;
      /* Displays above 60 Hz compose the 4:3 picture from the same list. */
      for(int pass=0;pass<(width==256?2:1);++pass) {
        SmwRendererLatchFrame();SmwRendererBeginFrame();
        for(int line=1;line<=224;++line)SmwRendererCaptureLine(&test_ppu,line);
        SmwRendererCompleteFrame();
      }
      SmwRendererSetPhase(width==256?.5:1);
      SmwRendererDraw(surface,width*4,native);
      SmwRendererSetPhase(1);
      unsigned drawn=0;
      for(int n=0;n<width*224;++n)drawn+=pixel[n]!=0;
      int left=x+SmwRendererNativeOffset(), columns=0;
      for(int c=0;c<8;++c)columns+=left+c>=0 && left+c<width;
      assert(drawn==(visible?8u*columns:0));
    }
  }
  SmwRendererResetScene();
}
static void completed_draws(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  SmwRendererResetScene();g_ram[0x100]=20;g_ram[0x5e]=31;
  g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){2134,939,100.0/9};
  test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.screenEnabled[0]=16;
  test_ppu.cgram[129]=31;test_ppu.cgram[161]=0x03e0;
  for(int y=0;y<8;++y)test_ppu.vram[y]=0xff;
  for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
  /* More than one hardware OAM's worth of draws reuse the SAME guest tile.
   * Capture the caller's final palette, not the earlier helper's attributes. */
  for(unsigned i=0;i<150;++i) {
    unsigned x=16+i*8,pos=100*256+(x&255);
    SmwRendererBeginActor(0,i%12);
    word(0x300,pos);word(0x302,0x3000);
    SmwRendererRecordOam(64,(int)x,(uint16_t)pos,0x3000);
    word(0x302,0x3400);
    SmwRendererEndActor();
  }
  test_ppu.oam[128]=(uint16_t)(100*256+((16+149*8)&255));test_ppu.oam[129]=0x3400;
  const uint32_t *pixel=(const uint32_t *)surface;
  for(unsigned pass=0;pass<2;++pass) {
    if(pass)g_ram[0x100]=0x0f; /* fade reuses the complete display list */
    SmwRendererLatchFrame();SmwRendererBeginFrame();
    for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
    SmwRendererDraw(surface,2134*4,native);
    for(unsigned i=0;i<150;++i)assert(pixel[100*2134+16+i*8]==0x00ff00);
  }
  SmwRendererResetScene();g_ram[0x100]=20;
  test_ppu.oam[128]=0xf000;word(0x300,0xf000);
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,2134*4,native);
  assert(pixel[100*2134+16]==0 && pixel[100*2134+1208]==0);
}
static void transitions(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  g_smw_video=(SmwVideoSettings){true,true,0};
  g_smw_viewport=(SmwViewport){558,151,558.0/192};g_ram[0x5e]=31;
  test_ppu.bgmode=1;test_ppu.screenEnabled[0]=16;
  test_ppu.cgram[0]=31;test_ppu.cgram[129]=0x03e0;
  for(int y=0;y<8;++y)test_ppu.vram[y]=0xff;
  for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
  for(int i=0;i<256*224;++i)((uint32_t *)native)[i]=0x0000ff;
  word(0x300,0x6490);word(0x302,0x3000);
  test_ppu.oam[128]=0x6490;test_ppu.oam[129]=0x3000;
  const int outgoing[]={0x0b,0x0f,0x15,0x18};
  for(unsigned mode=0;mode<sizeof(outgoing)/sizeof(*outgoing);++mode) {
    SmwRendererResetScene();g_ram[0x100]=0x14;
    SmwRendererRecordOam(64,400,0x6490,0x3000);SmwRendererLatchFrame();
    g_ram[0x100]=outgoing[mode];
    for(int brightness=15;brightness>=0;--brightness) {
      test_ppu.inidisp=brightness;
      SmwRendererLatchFrame();SmwRendererBeginFrame();
      for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
      SmwRendererDraw(surface,558*4,native);
      const uint32_t *pixel=(const uint32_t *)surface;
      unsigned level=ppu_brightness_level(31,brightness);
      assert(pixel[100*558+550]==level<<16);
      assert(pixel[100*558+400]==level<<8);
    }
  }
  /* A newly loaded level fades in wide. An overworld/title fade sharing a
   * mode number must stay native, and save loading cannot inherit a scene. */
  const int modes[]={0x12,0x13,0x14,0x0c,0x0d,0x0e,0x0b,0x0f};
  for(unsigned i=0;i<sizeof(modes)/sizeof(*modes);++i) {
    g_ram[0x100]=modes[i];test_ppu.inidisp=15;
    SmwRendererLatchFrame();SmwRendererBeginFrame();
    for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
    SmwRendererDraw(surface,558*4,native);
    const uint32_t *pixel=(const uint32_t *)surface;
    assert(pixel[80*558+550]==(modes[i]==0x13 || modes[i]==0x14 ? 0xff0000u : 0));
  }
  memset(native,0,sizeof(native));SmwRendererResetScene();
}
static void map16(void) {
  memset(g_ram,0,sizeof(g_ram));memset(rom,0,sizeof(rom));g_ram[0x5e]=31;
  rom[0x3da8]=0x00;rom[0x3da9]=0xc0; /* mode-0 screen table -> $00:C000 */
  rom[0x4000]=0x00;rom[0x4001]=0xc8;
  rom[0x4003]=0xb0;rom[0x4004]=0xc9;
  g_ram[0xc800]=1;g_ram[0xc9b0]=1;word(0xfc0,0x9000);
  unsigned base=(13<<15)+0x1000;
  for(unsigned i=0;i<8;++i)rom[base+i]=i+1;
  uint16_t tile=0;
  assert(SmwRendererMapTile(g_ram,0,0,0,&tile) && tile==0x0201);
  assert(SmwRendererMapTile(g_ram,0,0,8,&tile) && tile==0x0403);
  assert(SmwRendererMapTile(g_ram,0,8,0,&tile) && tile==0x0605);
  assert(SmwRendererMapTile(g_ram,0,8,8,&tile) && tile==0x0807);
  assert(SmwRendererMapTile(g_ram,0,256,0,&tile) && tile==0x0201);
  assert(!SmwRendererMapTile(g_ram,0,-1,0,&tile));
  assert(!SmwRendererMapTile(g_ram,0,0,432,&tile));
}
static void hud(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  g_ram[0x100]=20;g_ram[0x5e]=31;
  g_smw_video=(SmwVideoSettings){true,true,0};
  test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.screenEnabled[0]=4;
  test_ppu.bgXsc[2]=0x20;
  test_ppu.cgram[1]=31;test_ppu.cgram[5]=0x03e0;test_ppu.cgram[9]=0x7c00;
  for(int y=0;y<8;++y)test_ppu.vram[8+y]=0xff;
  /* Distinct glyphs in the actual left, reserve-box and right HUD groups. */
  test_ppu.vram[0x2000+32+2]=1;
  test_ppu.vram[0x2000+32+15]=1|(1<<10);
  test_ppu.vram[0x2000+32+23]=1|(2<<10);
  for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
  /* Reserve-item sprite must follow the centered BG3 box too. */
  g_ram[0xdc2]=1;test_ppu.oam[112]=0x0f78;test_ppu.oam[113]=0x3024;
  test_ppu.cgram[129]=31;
  for(int y=0;y<8;++y)test_ppu.vram[0x24*16+y]=0xff;
  const int widths[]={342,682,2134};
  for(unsigned i=0;i<sizeof(widths)/sizeof(*widths);++i) for(int camera=0;camera<=4096;camera+=4096) {
    int width=widths[i],extra=(width-256)/2;
    word(0x1a,camera);g_smw_viewport=(SmwViewport){width,extra,width/192.0};
    test_ppu.screenEnabled[0]=4|16;
    SmwRendererLatchFrame();SmwRendererBeginFrame();
    for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
    SmwRendererDraw(surface,width*4,native);
    const uint32_t *pixel=(const uint32_t *)surface;
    assert(pixel[10*width+16]==0xff0000);
    assert(pixel[10*width+120+extra]==0x00ff00);
    assert(pixel[10*width+184+width-256]==0x0000ff);
    assert(pixel[10*width+120]==0);
    assert(pixel[16*width+120+extra]==0xff0000);
    assert(pixel[16*width+120]==0);
  }
}
static void parallax(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  g_ram[0x100]=20;g_ram[0x5e]=32;
  g_smw_video=(SmwVideoSettings){true,true,0};
  test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.screenEnabled[0]=2;
  test_ppu.bgXsc[1]=0x20;
  /* Every source pixel identifies its position in a repeating 256px strip.
   * Exercise the composed pixels, including odd camera positions, both level
   * edges and a per-scanline offset that must survive the projection. */
  for(int i=1;i<16;++i)test_ppu.cgram[i]=i;
  for(int ty=0;ty<32;++ty)for(int tx=0;tx<32;++tx)
    test_ppu.vram[0x2000+ty*32+tx]=tx;
  for(int tile=0;tile<32;++tile)for(int y=0;y<8;++y)for(int x=0;x<8;++x) {
    unsigned value=1+(tile*8+x)%15;
    for(int bit=0;bit<4;++bit) if(value&(1u<<bit))
      test_ppu.vram[tile*16+y+(bit/2)*8] |= 1u<<(7-x+(bit%2)*8);
  }
  const int widths[]={342,1118,2134};
  for(unsigned w=0;w<sizeof(widths)/sizeof(*widths);++w) {
    int width=widths[w],extra=(width-256)/2,last=8192-width;
    const int cameras[]={0,1,extra-1,extra,extra+1,1023,4096,last+extra-1,last+extra,last+extra+1,7936};
    for(unsigned c=0;c<sizeof(cameras)/sizeof(*cameras);++c)for(int setting=0;setting<3;++setting) {
      int camera=cameras[c],origin=camera-extra;
      if(origin<0)origin=0;
      if(origin>last)origin=last;
      word(0x1a,camera);g_ram[0x1413]=setting;
      g_smw_viewport=(SmwViewport){width,extra,width/192.0};
      SmwRendererLatchFrame();
      /* The simulation advances after NMI; presentation must keep the camera
       * belonging to the uploaded tiles even across either clamp threshold. */
      word(0x1a,camera+4);
      SmwRendererBeginFrame();
      for(int y=1;y<=224;++y) {
        test_ppu.hScroll[1]=37+(setting==0?0:setting==1?camera:camera/2)+(y>100?11:0);
        SmwRendererCaptureLine(&test_ppu,y);
      }
      SmwRendererDraw(surface,width*4,native);
      const uint32_t *pixel=(const uint32_t *)surface;
      int phase=37+(setting==0?0:setting==1?origin:origin/2);
      for(int y=80;y<=120;y+=40)for(int x=0;x<width;++x) {
        unsigned red=1+((x+phase+(y>100?11:0))&255)%15;
        assert(pixel[y*width+x]==((red<<3)|(red>>2))<<16);
      }
    }
  }
  /* Layer-2 terrain keeps its full world projection even if a scroll command
   * changes the setting; never apply decorative-background compensation. */
  g_ram[0x1925]=1;g_ram[0x1413]=2;word(0x1a,700);
  g_smw_viewport=(SmwViewport){1118,431,1118.0/192};test_ppu.hScroll[1]=350;
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,1118*4,native);
  for(int x=0;x<256;++x) {
    unsigned red=1+((x+350)&255)%15;
    assert(((uint32_t *)surface)[80*1118+431+x]==((red<<3)|(red>>2))<<16);
  }
}
/* Scenery stands still while the picture does. The camera leaves the edge of a
 * level at once, the view only when the camera has passed the added part of it.
 * BG3's scroll is set in the middle of the picture, one game frame ahead. */
static unsigned strip(int at) { return ((at>>3)&7)*4+1+(at&7)%3; }
static void check_strip(int width,int at) {
  const uint32_t *line=(const uint32_t *)surface+80*width;
  for(int x=0;x<width;++x) {
    unsigned red=strip(x+at);
    assert(line[x]==((red<<3)|(red>>2))<<16);
  }
}
static void scenery_frame(unsigned layer,int camera,int next,int scroll) {
  word(0x1a,camera);SmwRendererLatchFrame();word(0x1a,next);
  SmwRendererBeginFrame();
  for(int y=1;y<=224;++y) {
    /* Above its first line BG3 is the status bar, at no scroll. */
    test_ppu.hScroll[layer]=layer==2 && y<38?0:scroll;
    test_ppu.vScroll[layer]=layer==2 && y<38?0:192;
    SmwRendererCaptureLine(&test_ppu,y);
  }
  SmwRendererCompleteFrame();
}
static void scenery(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));memset(native,0,sizeof(native));
  SmwRendererResetScene();g_ram[0x100]=20;g_ram[0x5e]=12;
  g_smw_video=(SmwVideoSettings){true,true,0};
  test_ppu.inidisp=15;test_ppu.bgmode=1;
  for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
  test_ppu.bgXsc[1]=0x20;test_ppu.bgXsc[2]=0x30;test_ppu.bgTileAdr=0x440;
  for(int i=1;i<32;++i)test_ppu.cgram[i]=i;
  /* The same strip for BG2 (16 colours) and for BG3 (4 colours, 8 palettes). */
  for(int ty=0;ty<32;++ty)for(int tx=0;tx<32;++tx) {
    test_ppu.vram[0x2000+ty*32+tx]=16+(tx&3)+((tx&4)<<8);
    test_ppu.vram[0x3000+ty*32+tx]=(tx&7)<<10;
  }
  for(int tile=0;tile<4;++tile)for(int x=0;x<8;++x)for(int bit=0;bit<4;++bit)
    if(strip(tile*8+x)&(1u<<bit))for(int y=0;y<8;++y)
      test_ppu.vram[0x4000+(16+tile)*16+y+(bit/2)*8]|=1u<<(7-x+(bit%2)*8);
  for(int x=0;x<8;++x)for(int bit=0;bit<2;++bit)
    if(strip(x)&(1u<<bit))for(int y=0;y<8;++y)test_ppu.vram[0x4000+y]|=1u<<(7-x+bit*8);
  enum { Bg2None,Bg2Half,Bg2Moves,Bg2Waits,Bg2Runs,Bg3Cave,Bg3Castle,Bg3Drifts,Bg3Tide,Bg3Sprite,Kinds };
  static const int speeds[]={0,1,2,1,0,3,1,1,2,4,1,1,1,2,0,5,1};
  for(int kind=0;kind<Kinds;++kind) {
    int width=342,extra=(width-256)/2,last=12*256-width;
    unsigned layer=kind>=Bg3Cave?2:1;
    g_smw_viewport=(SmwViewport){width,extra,16.0/9};
    test_ppu.screenEnabled[0]=1u<<layer;
    g_ram[0x1413]=kind==Bg2Half?2:0;
    g_ram[0x143f]=kind==Bg2Moves?9:kind==Bg2Waits || kind==Bg2Runs?13:0;
    g_ram[0x1931]=kind==Bg3Cave?3:kind==Bg3Drifts?9:1;
    g_ram[0x1403]=kind==Bg3Tide;g_ram[0x13d5]=kind==Bg3Sprite;
    for(int side=0;side<2;++side) {
      SmwRendererResetScene();
      int camera=side?11*256-extra-10:0,end=side?11*256:extra+10,taken=camera,last_camera=camera;
      for(int frame=0;camera<end;++frame) {
        int next=camera+speeds[frame%17];
        if(next>end)next=end;
        /* BG3's scroll comes from the next frame, a fast BG2's from the last. */
        int from=layer==2?next:kind==Bg2Runs && frame>=20?last_camera:camera,own=kind==Bg2Half || kind==Bg3Sprite || kind==Bg3Cave || kind==Bg3Castle?0:frame;
        g_ram[0x1b9a]=kind==Bg2Runs && frame>=20;
        g_ram[0x17bd]=(uint8_t)(camera-last_camera);
        if(frame<20)taken=camera;
        int origin=from-SmwLevelViewOffset(g_smw_viewport,from,0,12),scroll,at;
        assert(origin==(from<extra?0:from-extra>last?last:from-extra));
        switch(kind) {
          case Bg2None: case Bg2Waits: scroll=at=17;break;
          case Bg2Moves: scroll=at=own;break;
          case Bg2Half: case Bg3Cave: case Bg3Castle: scroll=from/2;at=origin/2;break;
          case Bg2Runs:
            scroll=own+(frame<20?0:from-taken);
            at=own+(frame<20?0:origin-(taken-SmwLevelViewOffset(g_smw_viewport,taken,0,12)));break;
          case Bg3Sprite: scroll=5;at=5-SmwLevelViewOffset(g_smw_viewport,camera,0,12);break;
          default: scroll=own+from;at=own+origin;
        }
        static int before;
        scenery_frame(layer,camera,next,scroll);
        SmwRendererSetPhase(1);SmwRendererDraw(surface,(size_t)width*4,native);check_strip(width,at);
        /* In between: part of the way, and no way at all where it stood still. */
        if(frame && kind!=Bg3Sprite) {
          int part=1+frame%3;
          SmwRendererSetPhase(part/4.0);SmwRendererDraw(surface,(size_t)width*4,native);
          check_strip(width,at-(int)lround((1-part/4.0)*(at-before)));
        }
        before=at;last_camera=camera;camera=next;
      }
    }
  }
  SmwRendererSetPhase(1);SmwRendererResetScene();
}
static void camera_timing(void) {
  /* Reuse parallax's uniquely colored tile strip as foreground terrain. */
  g_ram[0x1925]=0;test_ppu.screenEnabled[0]=1|16;
  test_ppu.bgXsc[0]=test_ppu.bgXsc[1];test_ppu.cgram[129]=0x7c00;
  for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
  test_ppu.oam[128]=0x6428;test_ppu.oam[129]=0x3040;
  for(int y=0;y<8;++y)test_ppu.vram[64*16+y]=0xff;
  const int widths[]={558,2134}, cameras[]={0,24,28,150,151,152,938,939,940,1023,1024};
  for(unsigned w=0;w<sizeof(widths)/sizeof(*widths);++w)
    for(unsigned c=0;c<sizeof(cameras)/sizeof(*cameras);++c) {
      int camera=cameras[c],width=widths[w],extra=(width-256)/2;
      int origin=camera>extra?camera-extra:0,offset=camera-origin;
      g_smw_viewport=(SmwViewport){width,extra,width/192.0};word(0x1a,camera);
      SmwRendererRecordOam(64,40,0x6428,0x3040);
      SmwRendererLatchFrame();
      /* Upload the latched scene, then vary the NEXT simulation camera. */
      test_ppu.hScroll[0]=camera&1023;
      const int deltas[]={4,1,2,0,-1};
      for(unsigned d=0;d<sizeof(deltas)/sizeof(*deltas);++d) {
        word(0x1a,camera+deltas[d]);
        SmwRendererBeginFrame();
        for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
        SmwRendererDraw(surface,width*4,native);
        const uint32_t *pixel=(const uint32_t *)surface;
        for(int x=0;x<256;++x) {
          unsigned red=1+((x+camera)&255)%15;
          assert(pixel[80*width+offset+x]==((red<<3)|(red>>2))<<16);
        }
        assert(pixel[100*width+offset+40]==0x0000ff);
      }
    }
}
static void capture_scene(int camera,int top,int sprite_x,int sprite_y) {
  word(0x1a,camera);test_ppu.hScroll[0]=camera&1023;
  word(0x1c,top);test_ppu.vScroll[0]=top;
  test_ppu.oam[128]=(uint16_t)((sprite_y&255)*256|(sprite_x&255));
  word(0x300,test_ppu.oam[128]);word(0x302,test_ppu.oam[129]);
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererCompleteFrame();
}
static void check_scene(double alpha,int camera,int sprite_x,int sprite_y) {
  SmwRendererSetPhase(alpha);SmwRendererDraw(surface,256*4,native);
  const uint32_t *pixel=(const uint32_t *)surface;
  for(int y=0;y<224;++y)for(int x=0;x<256;++x) {
    unsigned red=1+((x+camera)&255)%15;
    bool sprite=x>=sprite_x && x<sprite_x+8 && y>=sprite_y && y<sprite_y+16;
    assert(pixel[y*256+x]==(sprite?0x0000ffu:((red<<3)|(red>>2))<<16));
  }
}
static void check_stock(double alpha) {
  SmwRendererSetPhase(alpha);SmwRendererDraw(surface,256*4,native);
  assert(!memcmp(surface,native,sizeof(native)));
}
static void between_frames(void) {
  /* Reuse camera_timing's colored terrain strip and blue sprite in the 4:3 view. */
  g_smw_viewport=(SmwViewport){256,0,4.0/3};
  for(int i=0;i<256*224;++i)((uint32_t *)native)[i]=0x123456;
  test_ppu.highOam[16]=2;
  for(int y=0;y<8;++y)test_ppu.vram[80*16+y]=0xff;
  SmwRendererResetScene();
  capture_scene(100,0,40,100);check_stock(.5); /* no earlier scene yet */
  capture_scene(104,0,36,100);                 /* a sprite standing still in the level */
  check_scene(0,100,40,100);check_scene(.25,101,39,100);check_scene(.5,102,38,100);check_stock(1);
  capture_scene(108,0,36,100);                 /* a sprite keeping pace with the camera */
  check_scene(.5,106,36,100);
  capture_scene(108,0,136,100);                /* the slot now holds a different sprite */
  check_scene(.5,108,136,100);
  capture_scene(108,8,136,92);check_scene(.5,108,136,96);
  capture_scene(108,16,136,-6);capture_scene(108,20,136,-10); /* leaving over the top */
  check_scene(0,108,136,-6);check_scene(.5,108,136,-8);
  capture_scene(108,24,136,240);capture_scene(108,32,136,240); /* parked by the game */
  check_scene(0,108,136,240);check_scene(.5,108,136,240);
  capture_scene(400,32,136,100);check_stock(.5); /* camera jump */
  SmwRendererResetScene();check_stock(.5);
  test_ppu.highOam[16]=0;SmwRendererSetPhase(1);memset(native,0,sizeof(native));
}
static void pipe_variants(void) {
  memset(g_ram,0,sizeof(g_ram));memset(rom,0,sizeof(rom));g_ram[0x5e]=31;
  rom[0x3da9]=rom[0x3de9]=0xc0; /* both layers -> fixture screen table */
  for(unsigned screen=0;screen<8;++screen) {
    unsigned low=0xc800+screen*0x1b0;
    rom[0x4000+screen*3]=low;rom[0x4001+screen*3]=low>>8;
  }
  const unsigned bases[]={0x8ab0,0x84e0,0x8af0,0x8b30};
  for(unsigned variant=0;variant<4;++variant) {
    unsigned table=(5<<15)+0x776+variant*2;
    rom[table]=bases[variant];rom[table+1]=bases[variant]>>8;
    for(unsigned block=0;block<8;++block) for(unsigned part=0;part<4;++part) {
      unsigned address=(13<<15)+(bases[variant]&0x7fff)+block*8+part*2;
      rom[address]=block*4+part;rom[address+1]=variant*4+0x20;
    }
  }
  uint16_t tile;
  for(unsigned layer=0;layer<2;++layer) for(unsigned screen=0;screen<8;++screen)
    for(unsigned block=0;block<8;++block) for(unsigned current=0;current<4;++current) {
      unsigned low=0xc800+screen*0x1b0;
      g_ram[low]=0x33+block;g_ram[0x10000+low]=1;
      word(0xfbe + (0x133+block)*2,bases[current]+block*8);
      for(unsigned part=0;part<4;++part) {
        assert(SmwRendererMapTile(g_ram,layer,screen*256+(part/2)*8,(part%2)*8,&tile));
        assert(tile==((0x20+(screen%4)*4)<<8)+block*4+part);
      }
    }
  /* Vertical levels and background definitions keep the native lookup. */
  g_ram[0xc800]=0x33;g_ram[0x1c800]=1;word(0xfbe + 0x133*2,0x84e0);
  g_ram[0x5b]=3;
  for(unsigned layer=0;layer<2;++layer) {
    assert(SmwRendererMapTile(g_ram,layer,0,0,&tile) && tile==0x2400);
  }
  g_ram[0x5b]=0;g_ram[0x1931]=0x10;
  rom[(5<<15)+0x4e0]=0x34;rom[(5<<15)+0x4e1]=0x12;
  assert(SmwRendererMapTile(g_ram,0,0,0,&tile) && tile==0x1234);
}
#ifndef SMW_RASTER_FULL_COPY
#define SMW_RASTER_FULL_COPY 0
#endif
static void unexpected_capture_callback(Ppu *p,uint y,bool sub,void *context) {
  (void)p;(void)y;(void)sub;(void)context;assert(false);
}
static void raster_storage(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  memset(native,0,sizeof(native));
  SmwRendererResetScene();
  g_ram[0x100]=20;g_ram[0x5e]=31;word(0x1a,512);
  g_smw_video=(SmwVideoSettings){true,true,0};
  g_smw_viewport=(SmwViewport){342,43,16.0/9};
  test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.screenEnabled[0]=1;
  test_ppu.bgTileAdr=2;test_ppu.cgram[1]=31;test_ppu.cgram[2]=31<<5;
  for(unsigned row=0;row<8;++row)test_ppu.vram[0x2000+row]=0xff;
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int line=1;line<=224;++line) {
    if(line==65 || line==129)
      for(unsigned row=0;row<8;++row)test_ppu.vram[0x2000+row]=line==65?0xff00:0xff;
    if(line==193)test_ppu.vram[0x7fff]=1;
    SmwRendererCaptureLine(&test_ppu,line);
  }
  SmwRasterStats storage=SmwRendererGetRasterStats();
  assert(storage.vram_images==(SMW_RASTER_FULL_COPY?224u:4u));
  assert(storage.vram_copied_bytes==(uint64_t)storage.vram_images*65536);
  memset(test_ppu.vram,0,sizeof(test_ppu.vram));
  for(unsigned draw=0;draw<3;++draw) {
    SmwRendererDraw(surface,342*4,native);
    const uint32_t *pixel=(const uint32_t *)surface;
    for(unsigned y=0;y<224;++y)
      assert(pixel[y*342+SmwRendererNativeOffset()+128]==
             (y>=64 && y<128?0x00ff00u:0xff0000u));
  }
  /* A restarted frame must see arbitrary raw edits, even at the same PPU
   * address. No port-write counter or persistent dirty history is required. */
  for(unsigned row=0;row<8;++row)test_ppu.vram[0x2000+row]=0xff;
  SmwRendererBeginFrame();
  SmwRendererBeginHardwareRaster(&test_ppu);
  for(int line=1;line<=224;++line) {
    if(line==3 || line==5) {
      for(unsigned row=0;row<8;++row)test_ppu.vram[0x2000+row]=line==3?0xff00:0xff;
      if(line==3)++test_ppu.vramWriteCount;
      else SmwRendererHardwareVramChanged(); /* Direct write from a guest/native IRQ. */
    }
    if(line==100)test_ppu.widescreenLineEnhancer=unexpected_capture_callback;
    if(line==101) {
      test_ppu.widescreenLineEnhancer=NULL;
      test_ppu.vram[0x7fff]^=1; /* Removing a callback must not restore trust. */
    }
    SmwRendererCaptureLine(&test_ppu,line);
  }
  SmwRendererEndHardwareRaster();
  storage=SmwRendererGetRasterStats();
  assert(storage.vram_images==(SMW_RASTER_FULL_COPY?224u:4u));
  if(!SMW_RASTER_FULL_COPY)assert(storage.vram_compared_bytes==
#if SMW_RASTER_TRACK_WRITES && !SNESRECOMP_TRACE
      127u*65536);
#else
      223u*65536);
#endif
  SmwRendererDraw(surface,342*4,native);
  const uint32_t *pixel=(const uint32_t *)surface;
  for(unsigned y=0;y<224;++y)
    assert(pixel[y*342+SmwRendererNativeOffset()+128]==
           (y==2 || y==3?0x00ff00u:0xff0000u));
  SmwRendererResetScene();
}
/* The game's camera stops at (last screen-1)*256, so the view must stop with
 * the level's last column on its right edge. */
static void level_edges(void) {
  const SmwViewport v={342,43,16.0/9};
  for(unsigned last=1;last<=32;++last) {
    int width=SmwLevelWidth(last), camera=(last-1)*256;
    int origin=camera-SmwViewOffset(v,camera,width);
    assert(width==camera+256);
    assert(origin==(last==1?0:width-v.width));
  }
  /* Reznor and the rotating boss rooms: last screen 0, camera up to $80. */
  for(int camera=0;camera<=256;++camera) {
    /* Vertical levels: two screens wide, whatever $5E says; no column left of 0. */
    int origin=camera-SmwLevelViewOffset(v,camera,1,1);
    assert(origin>=0 && origin+v.width<=512);
    assert(SmwLevelViewOffset(v,camera,0,20)==SmwViewOffset(v,camera,20*256));
    const SmwViewport wide={682,213,32.0/9};
    assert(camera-SmwLevelViewOffset(wide,camera,1,1)==-85);
  }
  assert(SmwLevelWidth(0)==0x80+256 && SmwViewOffset(v,0,SmwLevelWidth(0))==0 &&
         SmwViewOffset(v,0x80,SmwLevelWidth(0))==342-256);
}
/* Level fades: blocks start at the native left edge and at the first visible
 * line, also in the added view and with a parallax projection. */
static void mosaic(void) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  memset(native,0,sizeof(native));SmwRendererResetScene();
  g_ram[0x100]=20;g_ram[0x5e]=31;word(0x1a,101);
  g_smw_video=(SmwVideoSettings){true,true,0};
  g_smw_viewport=(SmwViewport){342,43,16.0/9};
  test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.screenEnabled[0]=2;
  test_ppu.bgTileAdr=2<<4;test_ppu.mosaic=0x32;
  for(int i=0;i<128;++i)test_ppu.oam[i*2]=0xf000;
  /* Rows 1 and 5 and every two columns are distinct colours. */
  for(unsigned row=0;row<8;++row) for(unsigned column=0;column<8;++column) {
    unsigned colour=(row==1?1:row==5?2:3)+3*(column/2);
    for(unsigned plane=0;plane<4;++plane) if(colour&(1u<<plane))
      test_ppu.vram[0x2000+row+(plane&2)*4]|=(0x80u>>column)<<((plane&1)*8);
  }
  for(unsigned i=1;i<16;++i)test_ppu.cgram[i]=i;
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,342*4,native);
  const uint32_t *pixel=(const uint32_t *)surface;
  const int offset=SmwRendererNativeOffset();
  assert(offset==43);
  for(int y=0;y<224;++y) for(int x=0;x<342;++x) {
    int left=x-(((x-offset)%4)+4)%4;
    if(left<0)continue;
    assert(pixel[y*342+x]==pixel[(y-y%4)*342+left]);
  }
  /* Blocks sample their first line: rows 1 and 5 of the tile, by turns. */
  assert(pixel[offset]!=pixel[4*342+offset] && pixel[offset]==pixel[8*342+offset]);
  assert(pixel[3*342+offset]==pixel[offset] && pixel[4*342+offset]==pixel[7*342+offset]);
  test_ppu.mosaic=0;SmwRendererResetScene();
}
/* Self-scrolling levels: Mario stops, and is pushed out, at the edges of the view. */
static void autoscroll_edges(void) {
  CpuState cpu={0};memset(g_ram,0,sizeof(g_ram));g_ram[0x100]=20;g_ram[0x5e]=20;
  g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){398,71,16.0/9};
  g_ram[0x143e]=1;
  /* camera, screen x, past the edge, right edge, fatal. The left margin is 0 at
   * the start of the level and the whole added view at its end (20 screens). */
  const struct { int camera,x; bool over,right,fatal; } cases[]={
    {2048,-71+8,false,false,false},{2048,-71+7,true,false,false},{2048,-72,true,false,true},
    {2048,0xe8+71,false,false,false},{2048,0xe9+71,true,true,false},{2048,0xf0+71,true,true,true},
    {0,8,false,false,false},{0,7,true,false,false},{0,0xe8+142,false,false,false},{0,0xe9+142,true,true,false},
    {4864,8-142,false,false,false},{4864,7-142,true,false,false},{4864,0xe9,true,true,false}};
  for(unsigned i=0;i<sizeof(cases)/sizeof(*cases);++i) {
    word(0x1a,cases[i].camera);word(0x1462,cases[i].camera);word(0x94,cases[i].camera+cases[i].x);
    cpu._flag_C=!cases[i].fatal;SmwRendererGuestHook(&cpu,0x00E9A5);
    assert(cpu._flag_C==cases[i].fatal && (cpu.P&1)==cases[i].fatal);
    cpu._flag_Z=1;cpu._flag_N=!cases[i].over;cpu.Y=7;SmwRendererGuestHook(&cpu,0x00E9C8);
    assert(!cpu._flag_Z && cpu._flag_N==cases[i].over && ((cpu.P>>7)&1)==cases[i].over);
    if(cases[i].over) assert(cpu.Y==!cases[i].right);
  }
  /* The game's own test stands in every other scene, and without the wide view. */
  word(0x1a,2048);word(0x1462,2048);word(0x94,2048-40);
  for(int mode=0;mode<5;++mode) {
    g_ram[0x143e]=mode==0?0:mode==1?3:0x0c;g_ram[0x1411]=mode==2;g_ram[0x5b]=mode==3;
    g_smw_video.enabled=mode!=4;
    cpu.Y=7;cpu._flag_N=1;cpu._flag_C=1;
    SmwRendererGuestHook(&cpu,0x00E9C8);SmwRendererGuestHook(&cpu,0x00E9A5);
    assert(cpu.Y==7 && cpu._flag_N==1 && cpu._flag_C==1);
  }
}
static const uint32_t *draw_objects(void) {
  for(int i=0;i<128;++i) {
    test_ppu.oam[i*2]=(uint16_t)(g_ram[0x200+i*4]|(g_ram[0x201+i*4]<<8));
    test_ppu.oam[i*2+1]=(uint16_t)(g_ram[0x202+i*4]|(g_ram[0x203+i*4]<<8));
  }
  SmwRendererLatchFrame();SmwRendererBeginFrame();
  for(int y=1;y<=224;++y)SmwRendererCaptureLine(&test_ppu,y);
  SmwRendererDraw(surface,(size_t)g_smw_viewport.width*4,native);
  return (const uint32_t *)surface;
}
static void object_scene(int width,int camera) {
  memset(g_ram,0,sizeof(g_ram));memset(&test_ppu,0,sizeof(test_ppu));
  SmwRendererResetScene();g_ram[0x100]=20;g_ram[0x5e]=20;word(0x1a,camera);
  g_smw_video=(SmwVideoSettings){true,true,0};g_smw_viewport=(SmwViewport){width,(width-256)/2,16.0/9};
  test_ppu.inidisp=15;test_ppu.bgmode=1;test_ppu.screenEnabled[0]=16;
  test_ppu.cgram[129]=31;
  for(int y=0;y<8;++y)test_ppu.vram[y]=0xff;
  for(int i=0;i<128;++i)g_ram[0x201+i*4]=0xf0;
}
/* Flames belong to candles of a background that moves at half speed and repeats
 * in the added view: each visible candle has its flame, in the same place. */
static void candle_flames(void) {
  const int width=912, left=328;
  object_scene(width,2048);
  g_ram[0x1413]=2;g_ram[0x1925]=0; /* BG2 follows at half speed */
  CpuState cpu={0};cpu.X=1;cpu.Y=0xf4;g_ram[0x1893]=5;
  word(0x3f4,100*256+40);word(0x3f6,0x3000);
  SmwRendererGuestHook(&cpu,0x02FA83);
  const uint32_t *line=draw_objects()+100*width;
  int shift=left+(2048-left)/2-2048/2, flames=0;
  for(int x=0;x<width;++x) {
    bool flame=((x-left-40+shift)&255)<8;
    assert((line[x]!=0)==flame);
    flames+=flame;
  }
  assert(flames>=24);
}
/* Small effects beyond the native picture. */
static void wide_effects(void) {
  const int width=398, left=71, camera=2048;
  CpuState cpu={0};
  object_scene(width,camera);
  /* A question block hit at x=-50 keeps bouncing there, and not at x=206. */
  int x=camera-50;
  g_ram[0x1699]=3;g_ram[0x16a5]=(uint8_t)x;g_ram[0x16ad]=(uint8_t)(x>>8);
  SmwRendererGuestHook(&cpu,0x02903D);
  cpu._flag_Z=0;SmwRendererGuestHook(&cpu,0x02922B);assert(cpu._flag_Z);
  word(0x200,100*256+((x-camera)&255));word(0x202,0x3000);
  SmwRendererGuestHook(&cpu,0x029398);
  const uint32_t *line=draw_objects()+100*width;
  assert(line[left-50] && !line[left+206]);
  /* Outside the view, and for an effect inside the picture, nothing changes. */
  x=camera-100;g_ram[0x16a5]=(uint8_t)x;g_ram[0x16ad]=(uint8_t)(x>>8);
  SmwRendererGuestHook(&cpu,0x02903D);SmwRendererGuestHook(&cpu,0x02922B);assert(!cpu._flag_Z);
  SmwRendererGuestHook(&cpu,0x029398);
  /* Its coin: BCS would end it, because (x & 255) is past the native edge. */
  object_scene(width,camera);x=camera-4;
  g_ram[0x17d0]=1;g_ram[0x17e0]=(uint8_t)x;g_ram[0x17ec]=(uint8_t)(x>>8);
  SmwRendererGuestHook(&cpu,0x0299F1);
  cpu._flag_C=1;SmwRendererGuestHook(&cpu,0x029A31);assert(!cpu._flag_C);
  SmwRendererGuestHook(&cpu,0x0299DF);
  /* Smoke has only a low byte. Beside a sprite at x=300 it is at 304, not 48. */
  object_scene(width,camera);SmwRendererStateLoaded(1);
  word(0x94,camera+100);
  cpu.X=5;g_ram[0xe4+5]=(uint8_t)(camera+300);g_ram[0x14e0+5]=(camera+300)>>8;
  SmwRendererGuestHook(&cpu,0x0180AF);
  g_ram[0x17c0]=1;g_ram[0x17c8]=(uint8_t)(camera+304);g_ram[0x17cc]=0x1b;
  SmwRendererGuestHook(&cpu,0x0180B2);
  cpu.X=0;SmwRendererGuestHook(&cpu,0x029046);
  cpu._flag_C=1;SmwRendererGuestHook(&cpu,0x029755);assert(!cpu._flag_C);
  /* A rewind forgets the place, which must not change what the game does. */
  word(0x220,100*256+48);word(0x222,0x3000);
  SmwRendererGuestHook(&cpu,0x029049);
  line=draw_objects()+100*width;
  assert(line[left+304] && !line[left+48]);
  /* Mario makes skid smoke wherever he is visible. */
  word(0x7e,0xffd0);cpu._flag_Z=0;SmwRendererGuestHook(&cpu,0x00FE56);assert(cpu._flag_Z);
  g_ram[0x72]=1;SmwRendererGuestHook(&cpu,0x00FE56);assert(!cpu._flag_Z);
  word(0x7e,0xff00);SmwRendererGuestHook(&cpu,0x00FD5E);assert(!cpu._flag_Z);
}
int main(void) { geometry();level_edges();mosaic();autoscroll_edges();candle_flames();wide_effects();spawn();shooter_continuation();spawn_lifecycle();ghost_house_capacity();objects();sprite_parts();parked_tiles();completed_draws();transitions();map16();pipe_variants();hud();parallax();camera_timing();between_frames();scenery();raster_storage();puts("geometry, level edges, mosaic grid, self-scrolling edges, candle flames, small effects, shooter continuation, spawn lifecycle/save state and ghost-house capacity, signed OAM/sprite parts, parked tiles, independent sprite draws, transitions, Map16/pipe variants, anchored HUD, parallax, scenery at level edges, presentation camera timing, in-between pictures and immutable VRAM raster storage: passed");return 0; }
