/* Title settings and observation regions for the shared diagnostic recorder. */
#include "smw_replay.h"
#include "smw_rtl.h"
#include "smw_renderer.h"
#include "mods/coop/coop_runtime.h"
#include "common_rtl.h"
#include "cpu_state.h"
#include "desktop/config.h"
#include "snes/snes.h"
#include "snes/apu.h"
#include "snes/ppu.h"
#include <stdio.h>
#include <math.h>
extern CpuState g_cpu;
static unsigned playback_width=256;
static double playback_aspect=4.0/3.0;
static void cpu_words(uint64_t words[16]) {
  words[0]=g_cpu.A; words[1]=g_cpu.X; words[2]=g_cpu.Y;
  words[3]=g_cpu.S; words[4]=g_cpu.D; words[5]=g_cpu.DB; words[6]=g_cpu.PB;
  words[7]=g_cpu.P; words[8]=g_cpu.m_flag; words[9]=g_cpu.x_flag;
  words[10]=g_cpu.emulation; words[11]=g_cpu.cycles;
  words[12]=g_cpu.master_cycles; words[13]=g_cpu.coprocessor_master_cycles;
  words[14]=g_cpu.open_bus; words[15]=g_cpu.host_return_valid;
}
static unsigned policy(void) {
  return g_smw_video.enabled | g_smw_video.adaptive_spawns<<1 |
      g_config.new_renderer<<2 | g_config.no_sprite_limits<<3 |
      rtl_apu_extended_frame_timing()<<4 | SmwCoopEnabled()<<5 | g_config.enable_audio<<6;
}

static const char *blocker(void) {
  return SmwCoopPersistenceReady()?NULL:"choose a co-op save before recording";
}
static bool settings(char *out,size_t cap) {
  return snprintf(out,cap,"%x %u %.17g %x %u",policy(),(unsigned)g_smw_viewport.width,
      g_smw_viewport.aspect,SmwCoopDiagnosticHostState()|(SmwFrameDriverDiagnosticState()<<3),
      SmwCoopPlayerCount())<(int)cap;
}
static const char *apply(const char *fields) {
  unsigned flags,width,host,players; double ratio; char tail;
  if(sscanf(fields,"%x %u %lf %x %u %c",&flags,&width,&ratio,&host,&players,&tail)!=5 ||
      width<256 || width>SMW_RENDER_MAX_WIDTH || (width&1) || !isfinite(ratio) ||
      ratio<=0 || ratio>SMW_RENDER_MAX_WIDTH || host>31)
    return "invalid Mario World settings";
  if(flags!=policy() || players!=SmwCoopPlayerCount())
    return "select the recorded co-op, video and timing settings";
  playback_width=width; playback_aspect=ratio;
  g_smw_viewport=(SmwViewport){(int)width,((int)width-256)/2,ratio};
  SmwCoopRestoreDiagnosticHostState(host&7);
  SmwRestoreFrameDriverDiagnosticState(host>>3);
  return NULL;
}
static void parts(SnesReplayPart out[4]) {
  static uint64_t cpu[16]; cpu_words(cpu);
  out[0]=(SnesReplayPart){g_ram,0x20000};
  out[1]=(SnesReplayPart){cpu,sizeof(cpu)};
  out[2]=(SnesReplayPart){g_snes->apu->ram,sizeof(g_snes->apu->ram)};
  out[3]=(SnesReplayPart){g_ppu->vram,sizeof(g_ppu->vram)};
}
static bool render(char *out,size_t cap) {
  return snprintf(out,cap,"%u %.17g",(unsigned)g_smw_viewport.width,g_smw_viewport.aspect)<(int)cap;
}
static const char *apply_render(const char *fields) {
  unsigned width; double ratio; char tail;
  if(sscanf(fields,"%u %lf %c",&width,&ratio,&tail)!=2 || width<256 ||
      width>SMW_RENDER_MAX_WIDTH || (width&1) || !isfinite(ratio) || ratio<=0 ||
      ratio>SMW_RENDER_MAX_WIDTH) return "invalid Mario World raster geometry";
  playback_width=width; playback_aspect=ratio; return NULL;
}
void SmwReplayViewport(SmwViewport *view) {
  if(SnesReplaySessionPlaying()) *view=(SmwViewport){(int)playback_width,
      ((int)playback_width-256)/2,playback_aspect};
}
const SnesReplaySessionGame kSmwReplaySession={
  .tag="smw",.env_prefix="SMW",.magic="SMWREPLAY",.format=2,
  .build=SNESRECOMP_GAME_BUILD_ID,.fallback_folder="SuperMarioWorldSNESRecomp",
  .recording_feature_id="super-mario-world.diagnostics",
  .snapshot_limit=2*1024*1024,.blocker=blocker,
  .encode_settings=settings,.apply_settings=apply,.frame_parts=parts,
  .render_record_tag='V',.render_record=render,.apply_render_record=apply_render,
};
