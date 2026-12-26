#include "smw_renderer.h"
#include <math.h>

SmwVideoSettings g_smw_video = {false, true, 0};
SmwViewport g_smw_viewport = {256, 0, 4.0 / 3.0};

int SmwViewOffset(SmwViewport view, int camera, int level_width) {
  int origin = camera - view.extra;
  int last = level_width > view.width ? level_width - view.width : 0;
  if (origin > last) origin = last;
  if (origin < 0) origin = 0;
  int offset = camera - origin;
  if (offset < 0) offset = 0;
  if (offset > view.width - 256) offset = view.width - 256;
  return offset;
}

/* $00:F749 stops Layer1XPos at (LastScreenHoriz-1)*256, or at $80 when that is
 * negative (Reznor and the rotating boss rooms). Past that the level is not
 * finished: its ground just ends, so a wide view must stop there as well. */
int SmwLevelWidth(unsigned last_screen) {
  return last_screen ? (int)last_screen * 256 : 0x80 + 256;
}
int SmwLevelViewOffset(SmwViewport view, int camera, unsigned screen_mode, unsigned last_screen) {
  if (!(screen_mode & 1)) return SmwViewOffset(view, camera, SmwLevelWidth(last_screen));
  /* A vertical level is two screens wide; $00:F75C keeps its camera in 0..$100. */
  if (view.width > 512) return camera + (view.width - 512) / 2;
  return SmwViewOffset(view, camera, 512);
}

SmwViewport SmwCalculateViewport(const SmwVideoSettings *s, int w, int h,
                                 SnesDisplayAspect display_aspect) {
  double target = s->aspect;
  if (!isfinite(target) || target <= 0)
    target = w > 0 && h > 0 ? (double)w / h : 0;
  SnesDisplayFrame frame = SnesDisplayAspect_ComputeAdaptiveFrame(
      256, 224, s->enabled ? SMW_RENDER_MAX_WIDTH : 256, target, display_aspect);
  return (SmwViewport){frame.width, frame.extra, frame.aspect};
}
void SmwDestination(SmwViewport view, int w, int h, int *x, int *y, int *dw, int *dh) {
  SnesDisplayViewport dst = SnesDisplayAspect_FitViewport(
      view.aspect, w > 0 ? w : 1, h > 0 ? h : 1);
  *x = dst.x; *y = dst.y; *dw = dst.width; *dh = dst.height;
}
