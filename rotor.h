#pragma once
#include <stdbool.h>

typedef struct {
    float az_current;
    float el_current;
    float az_target;
    float el_target;
    bool  moving;
} RotorState;
