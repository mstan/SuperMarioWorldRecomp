#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "snes/ppu.h"
#include "desktop/display_aspect.h"

/* The guest always scans out 256x224. Host geometry has no OAM width limit. */
enum { SMW_RENDER_MAX_WIDTH = 16384 };
typedef struct SmwViewport { int width, extra; double aspect; } SmwViewport;
typedef struct SmwVideoSettings {
  bool enabled, adaptive_spawns;
  /* 0 = Fit to screen; otherwise the desired display aspect. */
  double aspect;
} SmwVideoSettings;
extern SmwVideoSettings g_smw_video;
extern SmwViewport g_smw_viewport;
SmwViewport SmwCalculateViewport(const SmwVideoSettings *settings, int w, int h,
                                 SnesDisplayAspect display_aspect);
int SmwViewOffset(SmwViewport view, int camera, int level_width);
/* Pixels the game's own camera can ever show in a horizontal level. */
int SmwLevelWidth(unsigned last_screen);
/* Where the native picture sits in the view: $5B and $5E of the current level. */
int SmwLevelViewOffset(SmwViewport view, int camera, unsigned screen_mode, unsigned last_screen);
void SmwDestination(SmwViewport view, int w, int h, int *x, int *y, int *dw, int *dh);
void SmwRendererBeginFrame(void);
void SmwRendererCaptureLine(const Ppu *ppu, int line);
void SmwRendererBeginHardwareRaster(const Ppu *ppu);
void SmwRendererEndHardwareRaster(void);
void SmwRendererHardwareVramChanged(void);
typedef struct SmwRasterStats {
  uint64_t vram_copied_bytes, vram_capacity_bytes, metadata_bytes, vram_compared_bytes;
  unsigned vram_images;
} SmwRasterStats;
SmwRasterStats SmwRendererGetRasterStats(void);
void SmwRendererDraw(uint8_t *pixels, size_t pitch, const uint8_t *stock);
/* Call once per captured picture; SetPhase then places a draw between the last two. */
void SmwRendererCompleteFrame(void);
void SmwRendererSetPhase(double alpha);
int SmwRendererNativeOffset(void);
bool SmwRendererIsLevelScene(void);
bool SmwRendererMapTile(const uint8_t *ram, unsigned layer, int x, int y, uint16_t *tile);
/* Signed host coordinates paired with the exact OAM image, latched at NMI. */
void SmwRendererRecordOam(unsigned slot, int x, uint16_t position, uint16_t attr);
void SmwRendererRecordSprite(unsigned slot, int x, int y, unsigned first, unsigned end);
void SmwRendererRecordSpriteTile(unsigned piece, int x, int y);
/* A decoration that the game places on BG2 and wraps every 256 pixels. */
void SmwRendererRecordBackgroundTile(unsigned slot);
/* Commit each object's completed draw before another object reuses guest OAM.
 * kind is a kSmwDraw_ value (smw_wide_effects.h). Host storage grows as needed. */
void SmwRendererBeginActor(unsigned kind, unsigned index);
/* The actor's true screen X: every piece that it draws lies beside it. */
void SmwRendererActorOrigin(int x);
void SmwRendererEndActor(void);
/* Latch scene RAM and completed OAM ownership together, immediately before NMI. */
void SmwRendererLatchFrame(void);
void SmwRendererResetScene(void);
void SmwRendererSpawnFrame(void);
struct SaveLoadInfo;
void SmwRendererSaveExtra(struct SaveLoadInfo *sli);
void SmwRendererLoadExtra(struct SaveLoadInfo *sli, uint32_t version);
void SmwRendererStateLoaded(uint32_t version);
void SmwRendererDiagnostics(const uint8_t *stock, const uint8_t *image, size_t pitch);
