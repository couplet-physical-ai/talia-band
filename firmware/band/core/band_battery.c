#include "band_battery.h"

#include "band_config.h"

int band_battery_vbat_mv(int pin_mv)
{
    if (pin_mv <= 0) return 0;
    return (int)(((int64_t)pin_mv * BAND_BAT_DIV_NUM + BAND_BAT_DIV_DEN / 2) / BAND_BAT_DIV_DEN);
}

/* (mV, %) points, descending. 0 % is the firmware's low-battery cut-off (BAND_BAT_CUTOFF_MV), so the host's
 * battery_pct reaches 0 when the Band is about to power itself off. */
static const int16_t CURVE[][2] = {
    {4200, 100}, {4150, 95}, {4110, 90}, {4080, 85}, {4020, 80}, {3980, 75}, {3950, 70}, {3910, 65},
    {3870, 60}, {3850, 55}, {3840, 50}, {3820, 45}, {3800, 40}, {3790, 35}, {3770, 30}, {3750, 25},
    {3730, 20}, {3710, 15}, {3690, 10}, {3610, 5}, {BAND_BAT_CUTOFF_MV, 0},
};

int band_battery_pct(int mv)
{
    const int n = (int)(sizeof CURVE / sizeof CURVE[0]);
    if (mv >= CURVE[0][0]) return 100;
    if (mv <= CURVE[n - 1][0]) return 0;
    for (int i = 1; i < n; i++) {
        if (mv >= CURVE[i][0]) {
            int hi_mv = CURVE[i - 1][0], lo_mv = CURVE[i][0];
            int hi_p = CURVE[i - 1][1], lo_p = CURVE[i][1];
            return lo_p + ((mv - lo_mv) * (hi_p - lo_p) + (hi_mv - lo_mv) / 2) / (hi_mv - lo_mv);
        }
    }
    return 0;
}

int band_battery_filter(int filtered_mv, int sample_mv)
{
    if (filtered_mv <= 0) return sample_mv;
    return filtered_mv + (sample_mv - filtered_mv) / 8;
}
