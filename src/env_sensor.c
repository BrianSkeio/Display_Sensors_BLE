/*
 * env_sensor.c - one reading thread per sensor (Zephyr sensor API)
 *
 * A sensor is compiled in only if its node is "okay" in the devicetree:
 *   bosch,bme280    @ 0x77
 *   ams,ccs811      @ 0x5b   (needs wake-gpios / reset-gpios in the node)
 *   vishay,vcnl4040 @ 0x60
 * prj.conf: CONFIG_SENSOR=y CONFIG_BME280=y CONFIG_CCS811=y
 *           CONFIG_VCNL4040=y CONFIG_VCNL4040_ENABLE_ALS=y
 */
#include <errno.h>
#include <math.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "app_cal.h"
#include "env_sensor.h"

LOG_MODULE_REGISTER(env_sensor, LOG_LEVEL_INF);

/* Reading periods (ms) */
#define BME_PERIOD_MS   2000
#define CCS_PERIOD_MS   1000   /* CCS811 produces one sample per second */
#define VCNL_PERIOD_MS   100

/* Warn when a single fetch takes longer than this, or fails */
#define SLOW_FETCH_MS    200

#define MAX_WORKERS       3
#define WORKER_STACK_SIZE 2048
#define WORKER_PRIORITY   K_PRIO_PREEMPT(7)   /* lower priority than main (0) */

#define HAS_BME  DT_HAS_COMPAT_STATUS_OKAY(bosch_bme280)
#define HAS_CCS  DT_HAS_COMPAT_STATUS_OKAY(ams_ccs811)
#define HAS_VCNL DT_HAS_COMPAT_STATUS_OKAY(vishay_vcnl4040)

static K_MUTEX_DEFINE(data_lock);
static struct env_data shared;

/* ------------------------------------------------------------------------
 * BME280
 * --------------------------------------------------------------------- */
#if HAS_BME
static const struct device *const bme = DEVICE_DT_GET_ONE(bosch_bme280);
static bool bme_ready;

/* Saturation vapour pressure (hPa), Magnus formula */
static float saturation_hpa(float t_c)
{
	return 6.112f * expf(17.62f * t_c / (243.12f + t_c));
}

static void poll_bme(void)
{
	struct sensor_value t, h, p;
	int64_t t0 = k_uptime_get();
	int ret = sensor_sample_fetch(bme);
	int64_t dt = k_uptime_get() - t0;

	if (ret != 0 || dt > SLOW_FETCH_MS) {
		LOG_WRN("BME280 fetch ret=%d took %lld ms", ret, dt);
	}
	if (ret != 0) {
		return;
	}

	sensor_channel_get(bme, SENSOR_CHAN_AMBIENT_TEMP, &t);
	sensor_channel_get(bme, SENSOR_CHAN_HUMIDITY, &h);
	sensor_channel_get(bme, SENSOR_CHAN_PRESS, &p);   /* kPa */

	int32_t t_raw = t.val1 * 100 + t.val2 / 10000;
	uint32_t rh_raw = h.val1 * 100 + h.val2 / 10000;
	uint32_t p_raw = p.val1 * 1000 + p.val2 / 1000;

	int32_t t_cal = t_raw - CAL_TEMP_OFFSET_X100;
	uint32_t rh_cal = rh_raw;
	int32_t p_cal = (int32_t)p_raw + CAL_PRESS_OFFSET_PA;

#if CAL_RH_FROM_TEMP
	{
		/* Same absolute humidity, lower temperature -> higher relative humidity */
		float v = (float)rh_raw * saturation_hpa(t_raw / 100.0f) /
			  saturation_hpa(t_cal / 100.0f);

		if (v < 0.0f) {
			v = 0.0f;
		} else if (v > 10000.0f) {
			v = 10000.0f;
		}
		rh_cal = (uint32_t)(v + 0.5f);
	}
#endif

#if CAL_ALTITUDE_M != 0
	p_cal = (int32_t)((float)p_cal * powf(1.0f - (float)CAL_ALTITUDE_M / 44330.0f, -5.255f));
#endif

	if (p_cal < 0) {
		p_cal = 0;
	}

	k_mutex_lock(&data_lock, K_FOREVER);
	shared.temp_raw_x100 = t_raw;
	shared.rh_raw_x100 = rh_raw;
	shared.press_raw_pa = p_raw;
	shared.temp_c_x100 = t_cal;
	shared.rh_x100 = rh_cal;
	shared.press_pa = (uint32_t)p_cal;
	shared.bme_valid = true;
	k_mutex_unlock(&data_lock);
}
#endif

/* ------------------------------------------------------------------------
 * CCS811
 * --------------------------------------------------------------------- */
#if HAS_CCS
static const struct device *const ccs = DEVICE_DT_GET_ONE(ams_ccs811);
static bool ccs_ready;

static void poll_ccs(void)
{
	struct sensor_value co2, voc;
	int64_t t0 = k_uptime_get();
	int ret = sensor_sample_fetch(ccs);
	int64_t dt = k_uptime_get() - t0;

	/* -EAGAIN = no new sample yet, not an error */
	if ((ret != 0 && ret != -EAGAIN) || dt > SLOW_FETCH_MS) {
		LOG_WRN("CCS811 fetch ret=%d took %lld ms", ret, dt);
	}
	if (ret != 0) {
		return;
	}

	sensor_channel_get(ccs, SENSOR_CHAN_CO2, &co2);
	sensor_channel_get(ccs, SENSOR_CHAN_VOC, &voc);

	k_mutex_lock(&data_lock, K_FOREVER);
	shared.eco2_ppm = co2.val1;
	shared.tvoc_ppb = voc.val1;
	shared.ccs_valid = true;
	k_mutex_unlock(&data_lock);
}
#endif

/* ------------------------------------------------------------------------
 * VCNL4040 (proximity + ambient light)
 * --------------------------------------------------------------------- */
#if HAS_VCNL
static const struct device *const vcnl = DEVICE_DT_GET_ONE(vishay_vcnl4040);
static bool vcnl_ready;

static void poll_vcnl(void)
{
	static uint32_t err_cnt;
	struct sensor_value prox, light = {0};
	static bool light_logged;
	int64_t t0 = k_uptime_get();
	int ret = sensor_sample_fetch(vcnl);
	int64_t dt = k_uptime_get() - t0;

	if (ret != 0 || dt > SLOW_FETCH_MS) {
		/* polled every 100 ms: do not flood the log */
		if ((err_cnt++ % 20) == 0) {
			LOG_WRN("VCNL4040 fetch ret=%d took %lld ms", ret, dt);
		}
	}
	if (ret != 0) {
		return;
	}

	sensor_channel_get(vcnl, SENSOR_CHAN_PROX, &prox);
	int lret = sensor_channel_get(vcnl, SENSOR_CHAN_LIGHT, &light);
	bool have_light = (lret == 0);

	/* One-time diagnostic: is the ambient-light channel available at all? */
	if (!light_logged) {
		light_logged = true;
		LOG_INF("VCNL4040 light channel ret=%d val=%d.%06d", lret, light.val1, light.val2);
	}

	k_mutex_lock(&data_lock, K_FOREVER);
	shared.prox = prox.val1;
	if (have_light) {
		shared.lux = light.val1;
	}
	shared.vcnl_valid = true;
	k_mutex_unlock(&data_lock);
}
#endif

/* ------------------------------------------------------------------------
 * Worker threads
 * --------------------------------------------------------------------- */
struct worker {
	void (*poll)(void);
	const bool *ready;
	uint32_t period_ms;
	const char *name;
};

static const struct worker workers[] = {
#if HAS_BME
	{ poll_bme, &bme_ready, BME_PERIOD_MS, "bme280" },
#endif
#if HAS_CCS
	{ poll_ccs, &ccs_ready, CCS_PERIOD_MS, "ccs811" },
#endif
#if HAS_VCNL
	{ poll_vcnl, &vcnl_ready, VCNL_PERIOD_MS, "vcnl4040" },
#endif
};

static K_THREAD_STACK_ARRAY_DEFINE(worker_stacks, MAX_WORKERS, WORKER_STACK_SIZE);
static struct k_thread worker_threads[MAX_WORKERS];

static void worker_fn(void *p1, void *p2, void *p3)
{
	const struct worker *w = p1;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (1) {
		int64_t start = k_uptime_get();
		int64_t wait;

		w->poll();

		wait = (int64_t)w->period_ms - (k_uptime_get() - start);
		if (wait < 5) {
			wait = 5;
		}
		k_msleep(wait);
	}
}

int env_sensor_init(void)
{
	int ok = 0;

#if HAS_BME
	bme_ready = device_is_ready(bme);
	if (bme_ready) {
		ok++;
	} else {
		LOG_ERR("BME280 not ready (wiring / address 0x77 / overlay)");
	}
#endif
#if HAS_CCS
	ccs_ready = device_is_ready(ccs);
	if (ccs_ready) {
		ok++;
	} else {
		LOG_ERR("CCS811 not ready (wiring / address 0x5B / wake-gpios in overlay)");
	}
#endif
#if HAS_VCNL
	vcnl_ready = device_is_ready(vcnl);
	if (vcnl_ready) {
		ok++;
	} else {
		LOG_ERR("VCNL4040 not ready (wiring / address 0x60 / overlay)");
	}
#endif

	return ok > 0 ? 0 : -ENODEV;
}

int env_sensor_start(void)
{
	int started = 0;

	BUILD_ASSERT(ARRAY_SIZE(workers) <= MAX_WORKERS, "too many sensors");

	for (size_t i = 0; i < ARRAY_SIZE(workers); i++) {
		if (!*workers[i].ready) {
			continue;
		}
		k_thread_create(&worker_threads[i], worker_stacks[i],
				K_THREAD_STACK_SIZEOF(worker_stacks[i]),
				worker_fn, (void *)&workers[i], NULL, NULL,
				WORKER_PRIORITY, 0, K_NO_WAIT);
		k_thread_name_set(&worker_threads[i], workers[i].name);
		started++;
	}

	return started > 0 ? 0 : -ENODEV;
}

void env_sensor_get(struct env_data *out)
{
	k_mutex_lock(&data_lock, K_FOREVER);
	*out = shared;
	k_mutex_unlock(&data_lock);
}
