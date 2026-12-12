#include "kalman_filter.h"

/**
 * @brief Anti-interference for the analog voltage
 *
 * @param ADC_Value : analog voltage value
 * @param _adc_kalman_ : structure for the kalman filter
 * @return uint16_t : analog voltage after filtering
 */
uint16_t ADC_Kalman_Filter(uint16_t ADC_Value, _adc_kalman_filter_t_ *_adc_kalman_)
{
	float x_k1_k1,x_k_k1;
	uint16_t kalman_adc;
	float Z_k;
	if(_adc_kalman_->init_data == 0)
	{
		_adc_kalman_->Q = 0.0001; //Q: Regulation noise, Q increases, dynamic response becomes faster, and convergence stability becomes worse
		_adc_kalman_->R = 0.0005;    //R: Test noise, R increases, dynamic response becomes slower, convergence stability becomes better
		_adc_kalman_->Kg = 0;
		/* Khoi tao bang CHINH mau do dau tien (khong phai 0) va P_k1_k1=R
			* (tin gan nhu hoan toan mau dau) - neu khong, uoc luong se bat dau
			* tu 0 roi mat ~10-12 chu ky moi leo len gan gia tri that (gain lan
			* dau chi ~0.17), khien dien ap/pin bi doc THAP GIA trong vai phut
			* dau sau moi lan reset bo loc (boot may, hoac reset sau hieu chinh
			* OCV) - du gay bao pin yeu/nguy cap sai. */
		_adc_kalman_->ADC_OLD_Value = (float)ADC_Value;
		_adc_kalman_->kalman_adc_old = ADC_Value;
		_adc_kalman_->P_k1_k1 = _adc_kalman_->R;
		_adc_kalman_->P_k_k1 = _adc_kalman_->R;
		_adc_kalman_->init_data = 1;
		return ADC_Value;
	}
    Z_k = ADC_Value;
    x_k1_k1 = _adc_kalman_->kalman_adc_old;

    x_k_k1 = x_k1_k1;
    _adc_kalman_->P_k_k1 = _adc_kalman_->P_k1_k1 + _adc_kalman_->Q;

    _adc_kalman_->Kg = _adc_kalman_->P_k_k1/(_adc_kalman_->P_k_k1 + _adc_kalman_->R);

    kalman_adc = x_k_k1 + _adc_kalman_->Kg * (Z_k - _adc_kalman_->kalman_adc_old);
    _adc_kalman_->P_k1_k1 = (1 - _adc_kalman_->Kg)*_adc_kalman_->P_k_k1;
    _adc_kalman_->P_k_k1 = _adc_kalman_->P_k1_k1;

    _adc_kalman_->ADC_OLD_Value = ADC_Value;
    _adc_kalman_->kalman_adc_old = kalman_adc;
	return kalman_adc;
}