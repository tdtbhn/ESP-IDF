#ifndef GLOBAL_CONFIG_H
#define GLOBAL_CONFIG_H

/* ================= HARDWARE / MODEL CONFIG ================= */
#define DIGIT_COUNT 5
#define DIGIT_WIDTH 32
#define DIGIT_HEIGHT 32
/* ================= SYSTEM CONFIG ================= */
#define TENSOR_ARENA_SIZE (128 * 1024)
#define TASK_STACK_SIZE (64 * 1024) / 4
/* ================= STRUCTS ================= */
#include <stdint.h>

// struct to hold processed digit images (this struct is uint8_t arrays use for model input)
typedef struct
{
    uint8_t Split_Images[DIGIT_COUNT][DIGIT_WIDTH * DIGIT_HEIGHT];
} Digit_Buffer_Struct;

#endif // GLOBAL_CONFIG_H