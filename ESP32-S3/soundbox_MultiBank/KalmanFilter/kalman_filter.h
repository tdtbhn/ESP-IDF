#ifndef __KALMAN_FILTER_H__
#define __KALMAN_FILTER_H__

#include <stdint.h>

typedef struct
{
    float ADC_OLD_Value;
    float P_k1_k1;
    float Q;
    float R;
    float Kg;
    float P_k_k1;
    float kalman_adc_old;

    uint8_t init_data;
} _adc_kalman_filter_t_;

uint16_t ADC_Kalman_Filter( uint16_t  ADC_Value, _adc_kalman_filter_t_ *_adc_kalman_);

#endif