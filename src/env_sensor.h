/*
 * env_sensor.h - BME280 + CCS811 + VCNL4040 reading module (Zephyr sensor API)
 *
 * Each sensor is read by its own thread (own period). The threads only write
 * into one shared snapshot; UI code (LVGL) and, later, BLE code only call
 * env_sensor_get(). No LVGL call is ever made from a sensor thread.
 */
#ifndef ENV_SENSOR_H_
#define ENV_SENSOR_H_

#include <stdbool.h>
#include <stdint.h>

struct env_data {
	/* BME280, calibrated (see app_cal.h) */
	int32_t  temp_c_x100;   /* 0.01 degC   (2534 = 25.34 C)   */
	uint32_t rh_x100;       /* 0.01 %RH    (5012 = 50.12 %)   */
	uint32_t press_pa;      /* Pa          (101325 = 1013.25 hPa) */

	/* BME280, raw values straight from the driver */
	int32_t  temp_raw_x100;
	uint32_t rh_raw_x100;
	uint32_t press_raw_pa;

	/* CCS811 */
	uint16_t eco2_ppm;      /* equivalent CO2, ppm            */
	uint16_t tvoc_ppb;      /* total VOC, ppb                 */

	/* VCNL4040 */
	uint16_t prox;          /* raw proximity counts (bigger = closer, no unit) */
	uint32_t lux;           /* ambient light, lux             */

	bool     bme_valid;     /* each flag becomes true after the first good read */
	bool     ccs_valid;
	bool     vcnl_valid;
};

/* Check which sensors are ready. Returns 0 if at least one works. */
int env_sensor_init(void);

/* Start one reading thread for every sensor that is ready. */
int env_sensor_start(void);

/* Copy the newest values. Never touches I2C, never blocks for long. */
void env_sensor_get(struct env_data *out);

#endif /* ENV_SENSOR_H_ */
