#include "coop_patch.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "crc32.h"
#include "content_pack.h"

enum {
  kStockRomSize = 512 * 1024,
  kCoopRomSize = 1024 * 1024,
};

static const uint32_t kStockRomCrc32 = 0xB19ED489u;
static const uint32_t kCoopRomCrc32 = 0x05D84AE1u;

/*
 * The hack replaces ProcessGameMode with a Lunar Magic ExecutePtrLong
 * trampoline.  That trampoline deliberately constructs two nested return
 * frames before tail-dispatching through $80:86DF.  Replaying the trampoline
 * literally makes those guest frames straddle several generated C functions,
 * which obscures the paired-host-call boundary and can make an RTL continuation
 * restore the wrong stack watermark.
 *
 * Preserve the exact guest-visible operation with explicit paired calls: read
 * the stock game-mode vector selected by the wrapper, run that handler with an
 * ordinary two-byte return frame, then enter the hack's post-dispatch routine
 * using the original ProcessGameMode caller frame already on the stack.  The
 * latter routine performs the simultaneous-player update and consumes that
 * original frame itself, just as the ROM's PLA/PHY/PHA/RTL adapter does.
 */
RecompReturn HleCoopGameModeWrapper(CpuState *cpu) {
  /* ProcessGameMode and the Lunar Magic wrapper both have an M1X1 ABI. The
   * wrapper's synthetic stack trampoline made this implicit to the analyzer;
   * establish it explicitly before reading the 8-bit mode and dispatching. */
  cpu->P = (uint8)(cpu->P | 0x30u);
  cpu->m_flag = 1;
  cpu->x_flag = 1;
  cpu->X &= 0x00FFu;
  cpu->Y &= 0x00FFu;

  const uint8 mode = cpu_read8(cpu, cpu->DB, 0x0100);
  const uint16 handler =
      cpu_read16(cpu, 0x80, (uint16)(0x9329u + (uint16)mode * 2u));
  const uint8 saved_pb = cpu->PB;

  cpu->PB = 0x80;
  RecompReturn result =
      cpu_dispatch_call_pc(cpu, 0x800000u | handler, 0x8084CCu);
  if (result != RECOMP_RETURN_NORMAL) {
    cpu->PB = saved_pb;
    return result;
  }

  /* Every stock game-mode handler returns M1X1. Reassert that contract at the
   * synthetic continuation so its immediates and one-byte PHY are decoded as
   * the ROM intends even after a conservative interpreter-tier call. */
  cpu->P = (uint8)(cpu->P | 0x30u);
  cpu->m_flag = 1;
  cpu->x_flag = 1;
  cpu->X &= 0x00FFu;
  cpu->Y &= 0x00FFu;
  cpu->PB = 0x90;
  result = cpu_dispatch_pc_paired(cpu, 0x908051u, 2);
  if (result != RECOMP_RETURN_NORMAL) {
    cpu->PB = saved_pb;
    return result;
  }

  /* The ROM adapter returns through the $80 FastROM mirror of bank $00. */
  cpu->PB = 0x00;
  return RECOMP_RETURN_NORMAL;
}

/*
 * The co-op patch installs a JSL target at $10:8008 which waits for both
 * H-blank and V-blank to end before enabling NMI/auto-joypad.  A recompiled
 * tight loop cannot observe the PPU status changing while it owns the host
 * thread, so reproduce the state at the loop's eventual exit and its RTL.
 */
RecompReturn HleCoopWaitForBlank(CpuState *cpu) {
  const uint8 value = 0x81;
  const uint8 hvbjoy_at_exit =
      (uint8)(cpu_read8(cpu, cpu->DB, 0x4212) & 0x3Fu);

  cpu_write_a_m(cpu, value);
  cpu->_flag_N = 0;
  cpu->_flag_V = 0;
  cpu->_flag_Z = ((value & hvbjoy_at_exit) == 0) ? 1 : 0;
  cpu->P = (uint8)((cpu->P & (uint8)~0xC2u) |
                   (cpu->_flag_Z ? 0x02u : 0u));
  cpu_write8(cpu, cpu->DB, 0x4200, value);

  /* The generated HLE forwarding stub replaces the routine's RTL, so it
   * must consume the three-byte JSL return frame itself. */
  cpu->S = (uint16)(cpu->S + 3u);
  return RECOMP_RETURN_NORMAL;
}

/*
 * $90:8094 is the wrapper's five-byte JSR-to-RTL return adapter:
 *
 *   PHY / PHA / SEP #$20 / RTL
 *
 * The preceding code has already pulled the original two-byte JSR return
 * address into A and advanced S.  On hardware the adapter pushes that address
 * back as an $80-bank long frame and immediately consumes it with RTL.  At the
 * C boundary those stack operations cancel, so apply the lasting CPU effects
 * and return to the paired host caller directly. The hardware target is the
 * $80 FastROM mirror of bank $00; normalize it to $00 so SMW's LLE frame
 * scheduler recognizes its canonical $00:806B yield address.
 */
RecompReturn HleCoopReturnToHost(CpuState *cpu) {
  cpu->P = (uint8)(cpu->P | 0x20u);
  cpu->m_flag = 1;
  cpu->PB = 0x00;
  return RECOMP_RETURN_NORMAL;
}

static RecompReturn HleCoopLevelInitConditional(CpuState *cpu,
                                                 uint32 continuation) {
  const uint8 value = (uint8)(cpu_read8(cpu, cpu->DB, 0x1928u) & 0x10u);
  cpu_write_a_m(cpu, value);
  cpu->_flag_Z = value == 0;
  cpu->_flag_N = 0;
  cpu->P = (uint8)((cpu->P & (uint8)~0x82u) |
                   (cpu->_flag_Z ? 0x02u : 0u));

  if (value != 0) {
    /* This is the helper's RTL through the parent routine's JSL frame. */
    cpu->P = (uint8)(cpu->P | 0x30u);
    cpu->m_flag = 1;
    cpu->x_flag = 1;
    cpu->X &= 0x00FFu;
    cpu->Y &= 0x00FFu;
    cpu->S = (uint16)(cpu->S + 3u);
    return RECOMP_RETURN_NORMAL;
  }

  /* The original branch falls through with the parent JSL frame still on the
   * guest stack. Pair that existing frame with the generated continuation. */
  const uint8 saved_pb = cpu->PB;
  cpu->PB = 0x1Fu;
  RecompReturn result = cpu_dispatch_pc_paired(cpu, continuation, 3);
  cpu->PB = saved_pb;
  return result;
}

RecompReturn HleCoopLevelInitConditionalAfterA7D9(CpuState *cpu) {
  return HleCoopLevelInitConditional(cpu, 0x1FAC9Bu);
}

RecompReturn HleCoopLevelInitConditionalAfterA84D(CpuState *cpu) {
  return HleCoopLevelInitConditional(cpu, 0x1FB04Au);
}

/*
 * The patched VRAM upload loop is a cross-bank JML cycle:
 *   $00:8726 -> $1F:A485 -> $00:8726
 * Native code represents those JMLs as tail calls, which would recurse once
 * per DMA row. The interpreter-tail bridge owns the cycle and converts a
 * nested trip back to $00:8726 into an unwind/resume instead.
 */
RecompReturn HleCoopVramUploadLoop(CpuState *cpu) {
  return interp_tier_dispatch_tail(cpu, 0x008726u, 0x008726u,
                                   cpu->S, cpu->host_return_valid);
}

RecompReturn HleCoopProcessNormalSprites(CpuState *cpu) {
  return interp_tier_run_call_frame(cpu, 0x01808Cu, 0x00986Cu, 3, NULL);
}

RecompReturn HleCoopInitializeLevelTilemaps(CpuState *cpu) {
  /* These Lunar Magic dispatch roots contain inline pointer tables and their
   * selected handlers RTL through the caller's frame. Keeping the roots in
   * one interpreter frame prevents a handler return from bouncing into the
   * published $05 continuation as a new nested host call. */
  static const uint32 dispatch_roots[] = {
      0x1FA5CFu,
      0x1FA7D9u,
      0x1FA84Du,
  };
  interp_bridge_set_lle_bounce_exclusions(
      dispatch_roots, sizeof(dispatch_roots) / sizeof(dispatch_roots[0]));
  return interp_tier_run_call_frame(cpu, 0x05809Eu, 0x00A5ABu, 3, NULL);
}

/* Verify and apply the committed patch to a new in-memory cartridge. */
int CoopApplyPatch(uint8_t **rom,size_t *size,const char *path) {
  if(!rom || !*rom || !size)return 0;
  size_t header=*size==kStockRomSize+512?512:0;
  if(*size-header!=kStockRomSize || crc32_compute(*rom+header,*size-header)!=kStockRomCrc32)return 0;
  FILE *f=fopen(path,"rb");if(!f)return 0;
  if(fseek(f,0,SEEK_END)){fclose(f);return 0;}
  long n=ftell(f);
  if(n<=0 || n>4*1024*1024 || fseek(f,0,SEEK_SET)){fclose(f);return 0;}
  uint8_t *patch=malloc((size_t)n),*mapped=NULL;size_t mapped_size=0;
  int ok=patch && fread(patch,1,(size_t)n,f)==(size_t)n;
  fclose(f);char error[160];
  if(ok)ok=cp_patch_apply(*rom+header,*size-header,patch,(size_t)n,&mapped,&mapped_size,error,sizeof(error));
  free(patch);
  if(!ok || mapped_size!=kCoopRomSize || crc32_compute(mapped,mapped_size)!=kCoopRomCrc32){free(mapped);return 0;}
  free(*rom);*rom=mapped;*size=mapped_size;return 1;
}
