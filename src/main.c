/*
 * main.c - nRF52840 DK + Waveshare 1.69" LCD (ST7789V2) + LVGL v8
 *          + BME280 / CCS811 / VCNL4040 (I2C)
 *
 * Boot flow:
 *   1. backlight off -> build splash screen (white bg + corgi_logo image)
 *   2. render the first frame, then turn display + backlight on
 *   3. after SPLASH_MS switch to the main screen (black bg, sensor values)
 *
 * Threads:
 *   - main thread       : the ONLY thread that calls LVGL
 *   - one thread/sensor : created by env_sensor_start(), they only write data
 * An LVGL timer copies the newest values (env_sensor_get) into the labels.
 *
 * prj.conf needs:
 *   CONFIG_LV_COLOR_16_SWAP=y
 *   CONFIG_PWM=y CONFIG_LED=y CONFIG_LED_PWM=y
 *   CONFIG_I2C=y CONFIG_SENSOR=y CONFIG_BME280=y CONFIG_CCS811=y
 *   CONFIG_VCNL4040=y CONFIG_VCNL4040_ENABLE_ALS=y
 *   CONFIG_LV_FONT_MONTSERRAT_14=y CONFIG_LV_FONT_MONTSERRAT_20=y
 */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/led.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>
#include <lvgl.h>

#include "env_sensor.h"

LOG_MODULE_REGISTER(app, LOG_LEVEL_INF);

LV_IMG_DECLARE(corgi_logo);

#define SPLASH_MS          3000
#define BACKLIGHT_PERCENT  100   /* 0..100 */
#define UI_PERIOD_MS       200

static lv_obj_t *pscr_splash;
static lv_obj_t *pscr_main;

static lv_obj_t *pval_temp;
static lv_obj_t *pval_rh;
static lv_obj_t *pval_press;
static lv_obj_t *pval_eco2;
static lv_obj_t *pval_tvoc;
static lv_obj_t *pval_prox;
static lv_obj_t *pval_lux;

/* ------------------------------------------------------------------------
 * Screens
 * --------------------------------------------------------------------- */
static void splash_done_cb(lv_timer_t *timer)
{
	ARG_UNUSED(timer);

	/* No animation (SPI is only 8 MHz); auto_del = true frees the splash screen */
	lv_scr_load_anim(pscr_main, LV_SCR_LOAD_ANIM_NONE, 0, 0, true);
	pscr_splash = NULL;
}

static void create_splash_screen(void)
{
	pscr_splash = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(pscr_splash, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(pscr_splash, LV_OPA_COVER, 0);

	lv_obj_t *img = lv_img_create(pscr_splash);
	lv_img_set_src(img, &corgi_logo);
	lv_obj_center(img);
}

/* One row: small grey name on the left, white value on the right */
static lv_obj_t *add_row(lv_obj_t *parent, const char *pszName, int y)
{
	lv_obj_t *n = lv_label_create(parent);

	lv_label_set_text(n, pszName);
	lv_obj_set_style_text_color(n, lv_color_hex(0x808080), 0);
	lv_obj_set_style_text_font(n, &lv_font_montserrat_14, 0);
	lv_obj_align(n, LV_ALIGN_TOP_LEFT, 12, y + 5);

	lv_obj_t *v = lv_label_create(parent);

	lv_label_set_text(v, "--");
	lv_obj_set_style_text_color(v, lv_color_white(), 0);
	lv_obj_set_style_text_font(v, &lv_font_montserrat_20, 0);
	lv_obj_align(v, LV_ALIGN_TOP_RIGHT, -12, y);

	return v;
}

static void create_main_screen(void)
{
	pscr_main = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(pscr_main, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(pscr_main, LV_OPA_COVER, 0);

	/* 7 rows, 38 px apart: 8 ... 236 (+24) fits the 240x280 screen */
	pval_temp  = add_row(pscr_main, "Temp",      8);
	pval_rh    = add_row(pscr_main, "Humidity",  46);
	pval_press = add_row(pscr_main, "Pressure",  84);
	pval_eco2  = add_row(pscr_main, "eCO2",      122);
	pval_tvoc  = add_row(pscr_main, "TVOC",      160);
	pval_prox  = add_row(pscr_main, "Proximity", 198);
	pval_lux   = add_row(pscr_main, "Light",     236);
}

/* ------------------------------------------------------------------------
 * Sensor values -> labels. Runs inside lv_task_handler (main thread).
 * A label is only touched when its text really changed, so the SPI bus is
 * not flooded with redraws.
 * --------------------------------------------------------------------- */
static void set_text(lv_obj_t *label, const char *fmt, ...) __printf_like(2, 3);

static void set_text(lv_obj_t *label, const char *pszfmt, ...)
{
	char buf[24] = {0};
	va_list ap;

	va_start(ap, pszfmt);
	vsnprintk(buf, sizeof(buf), pszfmt, ap);
	va_end(ap);

	if(strcmp(lv_label_get_text(label), buf) != 0)
		lv_label_set_text(label, buf);
}

static void ui_update_cb(lv_timer_t *timer)
{
	struct env_data d;

	ARG_UNUSED(timer);
	env_sensor_get(&d);

	if(d.bme_valid)
	{
		int t = d.temp_c_x100;
		int rh = (int)d.rh_x100;
		int p = (int)d.press_pa;

		set_text(pval_temp, "%s%d.%d C", t < 0 ? "-" : "",
			abs(t) / 100, (abs(t) % 100) / 10);
		set_text(pval_rh, "%d.%d %%", rh / 100, (rh % 100) / 10);
		set_text(pval_press, "%d.%d hPa", p / 100, (p % 100) / 10);
	}

	if(d.ccs_valid)
	{
		set_text(pval_eco2, "%d ppm", (int)d.eco2_ppm);
		set_text(pval_tvoc, "%d ppb", (int)d.tvoc_ppb);
	}

	if(d.vcnl_valid)
	{
		set_text(pval_prox, "%d", (int)d.prox);
		set_text(pval_lux, "%d lx", (int)d.lux);
	}
}

/* ------------------------------------------------------------------------ */
int main(void)
{
	const struct device *display_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
	const struct device *bl = DEVICE_DT_GET(DT_NODELABEL(backlight));

	if(!device_is_ready(display_dev))
	{
		LOG_ERR("Display device not ready");
		return 0;
	}

	/* Keep the backlight off until the first frame is rendered (no flash) */
	if(device_is_ready(bl))
		led_set_brightness(bl, 0, 0);
	else
		LOG_WRN("Backlight PWM not ready");

	create_splash_screen();
	create_main_screen();
	lv_scr_load(pscr_splash);

	/* Force the first frame to be drawn now, then switch the panel on */
	lv_refr_now(NULL);
	lv_task_handler();
	display_blanking_off(display_dev);

	if(device_is_ready(bl))
		led_set_brightness(bl, 0, BACKLIGHT_PERCENT);

	/* Start the 3 s timer only now, so the splash is visible for ~3 s */
	lv_timer_t *pt = lv_timer_create(splash_done_cb, SPLASH_MS, NULL);

	lv_timer_set_repeat_count(pt, 1);

	/* Periodic label update */
	lv_timer_create(ui_update_cb, UI_PERIOD_MS, NULL);

	/* Sensors: check them, then start one reading thread per sensor */
	if(env_sensor_init() == 0)
		env_sensor_start();
	else
		LOG_ERR("No sensor available");

	while (1)
	{
		lv_task_handler();
		k_msleep(10);
	}

	return 0;
}
