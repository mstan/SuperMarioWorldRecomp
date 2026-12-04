#pragma once
#include <stdint.h>
#include <stddef.h>
/* The original image remains read-only; replaces only the loaded allocation. */
int CoopApplyPatch(uint8_t **rom,size_t *size,const char *path);
