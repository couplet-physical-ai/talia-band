/*
 * band_battery.h - 150 mAh LiPo state of charge from the XIAO VBAT divider. Pure functions; the HAL owns
 * sampling and caching (hal_battery_read).
 */
#ifndef BAND_BATTERY_H
#define BAND_BATTERY_H

#include <stdint.h>

/* VBAT in mV from the P0.31 pin voltage (1M/510k divider). */
int band_battery_vbat_mv(int pin_mv);
/* Rested open-circuit voltage -> percent, 0..100 (PROVISIONAL generic LiPo curve, not measured on the cell). */
int band_battery_pct(int vbat_mv);
/* Exponential smoothing for a noisy ADC: returns the new filtered mV (first sample when filtered <= 0). */
int band_battery_filter(int filtered_mv, int sample_mv);

#endif
