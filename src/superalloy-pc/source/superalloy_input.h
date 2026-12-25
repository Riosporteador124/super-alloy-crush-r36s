#pragma once
#include <stdint.h>

enum { SUPERALLOY_PADS = 4 };

typedef struct {
    uint32_t buttons;
    int32_t connected;
    float axes[8];
} MaidenCopsPad;

void superalloy_input_snapshot(MaidenCopsPad snapshot[SUPERALLOY_PADS]);
