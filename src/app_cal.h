/*
 * app_cal.h - calibration values for the BME280 readings.
 *
 * The raw readings are always kept (env_data.*_raw*); the display and BLE can
 * choose which one to use. Edit the numbers below, rebuild, compare again.
 */
#ifndef APP_CAL_H_
#define APP_CAL_H_

/*
 * Temperature: this value is SUBTRACTED from the BME280 reading, in 0.01 degC.
 * The board self-heats (CCS811 heater, DK, LCD backlight), so it reads high.
 * Measured: BME280 showed 28.4 C, reference thermometer ~24.0 C -> 440.
 * Measure again after ~20 min warm-up, with your normal backlight brightness.
 */
#define CAL_TEMP_OFFSET_X100   440

/*
 * Humidity: 1 = recompute the relative humidity at the corrected temperature
 * (the air keeps the same absolute humidity; only the sensor is warmer).
 * 0 = show the raw BME280 humidity.
 */
#define CAL_RH_FROM_TEMP       1

/*
 * Pressure offset: ADDED to the BME280 reading, in Pa (100 Pa = 1 hPa).
 * Leave at 0 unless a sensor-vs-reference check, done at the SAME altitude,
 * shows a constant error. (The BME280 absolute accuracy is about +-1 hPa.)
 */
#define CAL_PRESS_OFFSET_PA    0

/*
 * Altitude in metres. 0 = show the pressure the sensor measures (station
 * pressure). Non-zero = convert it to sea-level pressure, the number that
 * weather services and many phone apps show.
 * Measured: sensor 987.4 hPa, reference 1019 hPa (sea level) -> about 265 m.
 * Check this against the real altitude of the place (phone GPS, a map): if
 * the real altitude is different, use the real one and look at what is left.
 */
#define CAL_ALTITUDE_M         265

#endif /* APP_CAL_H_ */
