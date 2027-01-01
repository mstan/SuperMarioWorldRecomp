#pragma once
#include "cpu_state.h"

/* Recorded draws: the two sprite kinds, then the small effects by their tables. */
enum { kSmwDraw_Sprite, kSmwDraw_Extended, kSmwDraw_Bounce, kSmwDraw_Smoke, kSmwDraw_Coin,
       kSmwDraw_Score, kSmwDraw_Small, kSmwDraw_Background, kSmwDraw_Kinds };
/* Handles pc if it belongs to an effect. */
bool SmwWideEffectsHook(CpuState *c,uint32_t pc);
/* Around a sprite's turn: what appears in between was made by that sprite. */
void SmwWideEffectsMaker(CpuState *c,unsigned sprite_kind,unsigned index);
void SmwWideEffectsMade(CpuState *c);
void SmwWideEffectsReset(void);
