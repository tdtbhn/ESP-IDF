#ifndef AI_ENGINE_H
#define AI_ENGINE_H

#include <stdint.h>

bool Init_AI_Engine(void);

bool Run_Inference_Single_Digit(const uint8_t *Input_Image_Data, int *Output_Class, float *Output_Probability);

#endif // AI_ENGINE_H