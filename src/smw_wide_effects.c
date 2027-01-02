/* Effects outside the native picture: bouncing blocks, block coins, scores,
 * brick pieces, puffs of smoke and sparkles.
 *
 * Their routines test a position against the 256px picture, or keep only the
 * low byte of it, so an effect in the added view vanished or showed up 256px
 * away. The tests get their answer from the view here, and the pieces that a
 * routine draws are recorded at its effect's true place. Movement, slots, tiles
 * and lifetimes stay the game's own. */
#include "smw_wide_effects.h"
#include "smw_renderer.h"
#include <string.h>

static unsigned r8(CpuState *c,unsigned a) { return cpu_read8(c,0x7e,(uint16_t)a); }
static unsigned r16(CpuState *c,unsigned a) { return r8(c,a)|(r8(c,a+1)<<8); }

/* Smoke ($17C0) and some small effects ($17F0) have an 8-bit X. An effect
 * starts beside whatever made it, which tells the screen that it is on.
 * Only drawing may use this: it is not in save states or netplay. */
typedef struct Shadow { uint8_t id,low,timer; int x; } Shadow;
static Shadow smoke[4], small[12];
static int actor_x;
static unsigned kind,slot;
static bool running;

static int nearest(int x,unsigned low) { return x+(int8_t)(low-(unsigned)x); }
static void follow(Shadow *s,unsigned id,unsigned low,unsigned timer,int maker) {
  bool same=s->id==id && timer<=s->timer;
  *s=(Shadow){(uint8_t)id,(uint8_t)low,(uint8_t)timer,nearest(same?s->x:maker,low)};
}
static void find_new(CpuState *c,int maker) {
  for(unsigned i=0;i<4;++i) follow(&smoke[i],r8(c,0x17c0+i),r8(c,0x17c8+i),r8(c,0x17cc+i),maker);
  for(unsigned i=0;i<12;++i) follow(&small[i],r8(c,0x17f0+i),r8(c,0x1808+i),r8(c,0x1850+i),maker);
}
void SmwWideEffectsReset(void) {
  memset(smoke,0,sizeof(smoke));memset(small,0,sizeof(small));running=false;
}
void SmwWideEffectsMaker(CpuState *c,unsigned sprite_kind,unsigned index) {
  find_new(c,(int16_t)r16(c,0x94));
  actor_x=sprite_kind?r8(c,0x171f+index)|(r8(c,0x1733+index)<<8):r8(c,0xe4+index)|(r8(c,0x14e0+index)<<8);
}
void SmwWideEffectsMade(CpuState *c) { find_new(c,actor_x); }

static bool byte_x(CpuState *c) {
  if(kind==kSmwDraw_Smoke) return true;
  if(kind!=kSmwDraw_Small) return false;
  switch(r8(c,0x17f0+slot)) {
    /* Brick pieces, splashes and the ghost stream. */
    case 1: case 4: case 7: case 10: case 11: return false;
    default: return true;
  }
}
/* World X of the running effect, and the camera of the layer that it is on. */
static int effect_x(CpuState *c,unsigned *camera) {
  unsigned layer=0,x;
  switch(kind) {
    case kSmwDraw_Bounce: x=r8(c,0x16a5+slot)|(r8(c,0x16ad+slot)<<8);layer=r8(c,0x16c9+slot)>>7;break;
    case kSmwDraw_Coin: x=r8(c,0x17e0+slot)|(r8(c,0x17ec+slot)<<8);layer=r8(c,0x17e4+slot)&1;break;
    case kSmwDraw_Score: x=r8(c,0x16ed+slot)|(r8(c,0x16f3+slot)<<8);layer=r8(c,0x1705+slot)&1;break;
    case kSmwDraw_Smoke: x=(unsigned)smoke[slot].x;break;
    default:
      x=byte_x(c)?(unsigned)nearest(small[slot].x,r8(c,0x1808+slot)):
                  r8(c,0x1808+slot)|(r8(c,0x18ea+slot)<<8);
  }
  *camera=r16(c,0x1a+4*layer);
  return (int16_t)x;
}
static int screen_x(CpuState *c) {
  unsigned camera;int x=effect_x(c,&camera);
  return (int16_t)(x-(int)camera);
}
static void begin(CpuState *c,unsigned which) {
  kind=which;slot=c->X&255;running=true;
  if(kind==kSmwDraw_Small) find_new(c,(int16_t)r16(c,0x94));
  int x=screen_x(c);
  /* A piece that is well inside the native picture needs no help. */
  if(x>=16 && x<216) return;
  SmwRendererBeginActor(kind,slot);
  SmwRendererActorOrigin(x);
}
static void end(CpuState *c) {
  if(!running) return;
  running=false;SmwRendererEndActor();
  unsigned camera;
  if(kind!=kSmwDraw_Score) find_new(c,effect_x(c,&camera));
}
static bool in_view(CpuState *c,int x,int width) {
  int left=SmwLevelViewOffset(g_smw_viewport,(int)r16(c,0x1a),r8(c,0x5b),r8(c,0x5e));
  return x+width>-left && x<g_smw_viewport.width-left;
}
/* An effect with an 8-bit X always runs until its timer ends. */
static bool visible(CpuState *c) { return byte_x(c) || in_view(c,screen_x(c),16); }
static void answer(CpuState *c,bool z,bool carry) {
  /* The tests are BEQ/BNE or BCC/BCS; each site uses one of the two. */
  c->_flag_Z=z;c->_flag_C=carry;
  c->P=(uint8_t)((c->P&~0x03)|(z?2:0)|(carry?1:0));
}

bool SmwWideEffectsHook(CpuState *c,uint32_t pc) {
  switch(pc) {
    case 0x02903D: if(r8(c,0x1699+(c->X&255))) begin(c,kSmwDraw_Bounce);return true;
    case 0x029046: if(r8(c,0x17c0+(c->X&255))) begin(c,kSmwDraw_Smoke);return true;
    case 0x0299F1: begin(c,kSmwDraw_Coin);return true;
    case 0x02ADC9: begin(c,kSmwDraw_Score);return true;
    case 0x028B6E: begin(c,kSmwDraw_Small);return true;
    case 0x029398: case 0x029049: case 0x0299DF: case 0x02ADC5: case 0x028B74:
      end(c);return true;
    /* Visible: BNE leaves the drawing path, and so does BCS. */
    case 0x02922B: case 0x029A31: case 0x02AE81: case 0x02AE8D:
    case 0x028D0F: case 0x028D59: case 0x028D99: case 0x028E2F: case 0x028EAC:
    case 0x028EEC: case 0x028F39: case 0x028FED:
    case 0x02970C: case 0x029755: case 0x0297BC: case 0x029842: {
      if(!running) return true;
      bool keep=visible(c);
      answer(c,keep,!keep);
      return true;
    }
    case 0x028E2B: /* the same test, where BCC leaves the drawing path */
      if(running) answer(c,false,visible(c));
      return true;
    /* Mario makes these only while he is in the picture. */
    case 0x00FD5E: case 0x01C5B2: case 0x028AF9: case 0x00FE56: {
      bool keep=in_view(c,(int16_t)r16(c,0x7e),16) && !r8(c,0x81);
      if(pc==0x00FE56) keep=keep && !(r8(c,0x13)&3) && !r8(c,0x72) && !r8(c,0x9d);
      if(pc==0x028AF9) {
        unsigned star=r8(c,0x1490);
        /* $18D3 has been counted down since its test. */
        unsigned blink=star>=8?r8(c,0x13)&cpu_read8(c,2,0x8aa9+(star>>5)):(r8(c,0x18d3)+1)&1;
        keep=keep && !blink;
      }
      answer(c,keep,c->_flag_C!=0);
      return true;
    }
  }
  return false;
}
