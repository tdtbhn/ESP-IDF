#ifndef IMAGE_PROCESSING_H
#define IMAGE_PROCESSING_H

#include "Global_Config.h"
#include "esp_heap_caps.h"
#include "driver/ppa.h"

Digit_Buffer_Struct Process_Image_To_Digits(const uint8_t *Input_Raw_Data);

// Registers the PPA SRM client and allocates the working buffers once; call before
// using Process_Image_To_Digits_PPA / Image_Processing_PPA_Prepare / Image_Processing_PPA_Scale_Digits.
void Image_Processing_Init(void);
void Image_Processing_Deinit(void);

// Split for benchmarking: Prepare() does the GRAY8->RGB888 expansion (only needs to run once
// per source image), Scale_Digits() runs just the 5 PPA hardware crop+scale transactions.
void Image_Processing_PPA_Prepare(const uint8_t *Input_Raw_Data);
void Image_Processing_PPA_Scale_Digits(Digit_Buffer_Struct *Result_Buffer);

Digit_Buffer_Struct Process_Image_To_Digits_PPA(const uint8_t *Input_Raw_Data);

#endif // IMAGE_PROCESSING_H