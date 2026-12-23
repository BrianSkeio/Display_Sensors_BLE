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
 * prj.conf needs (besides the sensor / PWM / LVGL swap options):
 *   CONFIG_LV_FONT_MONTSERRAT_14=y
 *   CONFIG_LV_FONT_MONTSERRAT_16=y
 *   CONFIG_LV_FONT_MONTSERRAT_40=y
 *
 * Files in src/: main.c PO.c env_sensor.c env_sensor.h app_cal.h
 *                ico_temp.c ico_drop.c ico_gauge.c ico_cloud.c ico_wind.c
 *                ico_sun.c ico_hand.c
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
#include "ble_ota.h"

LOG_MODULE_REGISTER(app, LOG_LEVEL_INF);

LV_IMG_DECLARE(corgi_logo);
LV_IMG_DECLARE(ico_temp);
LV_IMG_DECLARE(ico_drop);
LV_IMG_DECLARE(ico_gauge);
LV_IMG_DECLARE(ico_cloud);
LV_IMG_DECLARE(ico_wind);
LV_IMG_DECLARE(ico_sun);
LV_IMG_DECLARE(ico_hand);

#define SPLASH_MS          3000
#define BACKLIGHT_PERCENT  100   /* 0..100 */
#define UI_PERIOD_MS       200

/* Bars */
#define ECO2_BAR_MAX       2000  /* ppm  */
#define PROX_BAR_MAX       200   /* raw counts, hand at 5-10 cm reads ~100+ */

/* Level colors */
#define COL_GOOD   0x3fb950
#define COL_WARN   0xf5c542
#define COL_BAD    0xf85149
#define COL_GRAY   0x888888
#define COL_CARD   0x1c1c1c
#define COL_TRACK  0x333333

static lv_obj_t *pscr_splash;
static lv_obj_t *pscr_main;

static lv_obj_t *pval_temp;
static lv_obj_t *pval_rh;
static lv_obj_t *pval_press;
static lv_obj_t *pval_eco2;
static lv_obj_t *pval_tvoc;
static lv_obj_t *pval_prox;
static lv_obj_t *pval_lux;
static lv_obj_t *pbar_eco2;
static lv_obj_t *pbar_prox;

/* ------------------------------------------------------------------------
 * Splash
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

/* ------------------------------------------------------------------------
 * Main screen
 * --------------------------------------------------------------------- */

/*static lv_obj_t *add_row(lv_obj_t *parent, const char *pszName, int y)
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
}*/

static lv_obj_t *add_icon(lv_obj_t *parent, const lv_img_dsc_t *dsc, int x, int y)
{
	lv_obj_t *img = lv_img_create(parent);

	lv_img_set_src(img, dsc);
	lv_obj_set_pos(img, x, y);
	return img;
}

static lv_obj_t *add_card(lv_obj_t *parent, int x, int y, int w, int h)
{
	lv_obj_t *c = lv_obj_create(parent);

	lv_obj_remove_style_all(c);
	lv_obj_set_pos(c, x, y);
	lv_obj_set_size(c, w, h);
	lv_obj_set_style_bg_color(c, lv_color_hex(COL_CARD), 0);
	lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(c, 8, 0);
	lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
	return c;
}

static lv_obj_t *add_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color,
			   const char *text, lv_align_t align, int x, int y)
{
	lv_obj_t *l = lv_label_create(parent);

	lv_label_set_text(l, text);
	lv_obj_set_style_text_font(l, font, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
	lv_obj_align(l, align, x, y);
	return l;
}

static lv_obj_t *add_bar(lv_obj_t *parent, int x, int y, int w, int h, int max, uint32_t color)
{
	lv_obj_t *b = lv_bar_create(parent);

	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, h);
	lv_bar_set_range(b, 0, max);
	lv_bar_set_value(b, 0, LV_ANIM_OFF);
	lv_obj_set_style_radius(b, h / 2, LV_PART_MAIN);
	lv_obj_set_style_radius(b, h / 2, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(b, lv_color_hex(COL_TRACK), LV_PART_MAIN);
	lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(b, lv_color_hex(color), LV_PART_INDICATOR);
	lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_INDICATOR);
	return b;
}

/* A half-width card: icon + small name on top, value below */
static lv_obj_t *add_small_card(lv_obj_t *parent, const lv_img_dsc_t *icon, const char *name,
				int x, int y, int h)
{
	lv_obj_t *c = add_card(parent, x, y, 105, h);

	add_icon(c, icon, 8, 5);
	add_label(c, &lv_font_montserrat_14, COL_GRAY, name, LV_ALIGN_TOP_LEFT, 32, 6);
	return add_label(c, &lv_font_montserrat_14, 0xffffff, "--", LV_ALIGN_TOP_LEFT, 10, h - 22);
}

static void create_main_screen(void)
{
	//pscr_main = lv_obj_create(NULL);
	//lv_obj_set_style_bg_color(pscr_main, lv_color_black(), 0);
	//lv_obj_set_style_bg_opa(pscr_main, LV_OPA_COVER, 0);

	/* 7 rows, 38 px apart: 8 ... 236 (+24) fits the 240x280 screen */
	/*pval_temp  = add_row(pscr_main, "Temp",      8);
	pval_rh    = add_row(pscr_main, "Humidity",  46);
	pval_press = add_row(pscr_main, "Pressure",  84);
	pval_eco2  = add_row(pscr_main, "eCO2",      122);
	pval_tvoc  = add_row(pscr_main, "TVOC",      160);
	pval_prox  = add_row(pscr_main, "Proximity", 198);
	pval_lux   = add_row(pscr_main, "Light",     236);*/

	pscr_main = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(pscr_main, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(pscr_main, LV_OPA_COVER, 0);
	lv_obj_clear_flag(pscr_main, LV_OBJ_FLAG_SCROLLABLE);

	/* Temperature, the big one */
	add_icon(pscr_main, &ico_temp, 12, 20);
	pval_temp = add_label(pscr_main, &lv_font_montserrat_40, 0xffffff, "--",
			     LV_ALIGN_TOP_LEFT, 42, 8);

	/* Humidity / Pressure */
	pval_rh = add_small_card(pscr_main, &ico_drop, "Humidity", 10, 62, 48);
	pval_press = add_small_card(pscr_main, &ico_gauge, "Pressure", 125, 62, 48);

	/* eCO2: wide card with level bar */
	lv_obj_t *c = add_card(pscr_main, 10, 118, 220, 56);

	add_icon(c, &ico_cloud, 8, 5);
	add_label(c, &lv_font_montserrat_14, COL_GRAY, "eCO2", LV_ALIGN_TOP_LEFT, 32, 6);
	pval_eco2 = add_label(c, &lv_font_montserrat_16, COL_GOOD, "--", LV_ALIGN_TOP_RIGHT, -10, 4);
	pbar_eco2 = add_bar(c, 10, 38, 200, 8, ECO2_BAR_MAX, COL_GOOD);

	/* TVOC / Light */
	pval_tvoc = add_small_card(pscr_main, &ico_wind, "TVOC", 10, 182, 46);
	pval_lux = add_small_card(pscr_main, &ico_sun, "Light", 125, 182, 46);

	/* Proximity: icon, bar, and the number at the end of the bar */
	add_icon(pscr_main, &ico_hand, 10, 240);
	pbar_prox = add_bar(pscr_main, 38, 245, 155, 10, PROX_BAR_MAX, 0xff7a59); // 138 -> bar length
	pval_prox = add_label(pscr_main, &lv_font_montserrat_14, 0xffffff, "--",
			     LV_ALIGN_TOP_LEFT, 184, 242);
	lv_obj_set_width(pval_prox, 46);
	lv_obj_set_style_text_align(pval_prox, LV_TEXT_ALIGN_RIGHT, 0);
}

/* ------------------------------------------------------------------------
 * Sensor values -> widgets. Runs inside lv_task_handler (main thread).
 * A widget is only touched when its content really changed, so the SPI bus
 * is not flooded with redraws.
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

/* 0 = good, 1 = warn, 2 = bad */
static int level_of(int value, int warn_from, int bad_from)
{
	return value >= bad_from ? 2 : (value >= warn_from ? 1 : 0);
}

static uint32_t level_color(int level)
{
	return level == 2 ? COL_BAD : (level == 1 ? COL_WARN : COL_GOOD);
}

static void ui_update_cb(lv_timer_t *timer)
{
	static int eco2_level = -1;
	static int tvoc_level = -1;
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

	if (d.ccs_valid) {
		int eco2 = (int)d.eco2_ppm;
		int tvoc = (int)d.tvoc_ppb;
		int el = level_of(eco2, 800, 1500);
		int tl = level_of(tvoc, 65, 220);

		set_text(pval_eco2, "%d ppm", eco2);
		set_text(pval_tvoc, "%d ppb", tvoc);
		lv_bar_set_value(pbar_eco2, eco2 > ECO2_BAR_MAX ? ECO2_BAR_MAX : eco2, LV_ANIM_OFF);

		if (el != eco2_level) {
			eco2_level = el;
			lv_obj_set_style_text_color(pval_eco2, lv_color_hex(level_color(el)), 0);
			lv_obj_set_style_bg_color(pbar_eco2, lv_color_hex(level_color(el)),
						  LV_PART_INDICATOR);
		}
		if (tl != tvoc_level) {
			tvoc_level = tl;
			lv_obj_set_style_text_color(pval_tvoc, lv_color_hex(level_color(tl)), 0);
		}
	}

	if (d.vcnl_valid) {
		int prox = (int)d.prox;

		/* The bar stops at PROX_BAR_MAX, the number always shows the real value */
		lv_bar_set_value(pbar_prox, prox > PROX_BAR_MAX ? PROX_BAR_MAX : prox, LV_ANIM_OFF);
		set_text(pval_prox, "%d", prox);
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
	{
		env_sensor_start();
		int ble_err = ble_ota_init();
		if(ble_err)
			printk("BLE init failed (%d)\n", ble_err);
	}
	else
		LOG_ERR("No sensor available");

	while (1)
	{
		lv_task_handler();
		k_msleep(10);
	}

	return 0;
}
