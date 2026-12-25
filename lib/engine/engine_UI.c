/*
* APACHE 2
*/

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/sys/minmax.h>
#include <stdlib.h>
#include <math.h>

#include <lvgl.h>
#include <lvgl_mem.h>
#include <lvgl_zephyr.h>

#include <zephyr/timing/timing.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(engine_UI);

#include "engine.h"

static lv_display_t *lvgl_display;

static lv_style_t engine_default_transparency;

#ifdef CONFIG_DEFAULT_UI
static lv_obj_t *engine_trianglecount;
static lv_obj_t *engine_FPS;
static lv_obj_t *render_FPS;
#endif
static timing_t engine_FPS_last_time;
static uint32_t engine_FPS_total_time_avg = 0;

LV_FONT_DECLARE(four_pixel_font);

void engine_UI_set_area(int32_t x, int32_t y, int32_t w, int32_t h)
{
	lv_display_set_resolution(lvgl_display, w, h);
	lv_display_set_offset(lvgl_display, x, y);
}

/* Puts a row of UI pixels over a row of the frame */
static inline void engine_UI_put_row(L3_COLORTYPE *dst, const L3_COLORTYPE *src, int32_t w)
{
#ifdef CONFIG_TRANSPARENT_UI
	for (int32_t x = 0; x < w; x++) {
		dst[x] = min(dst[x] + src[x], 0xff);
	}
#else
	memcpy(dst, src, w * sizeof(L3_COLORTYPE));
#endif
}

#if CONFIG_ENGINE_UI_REFRESH_RATIO > 1
/* What LVGL last rendered. It is kept between UI refreshes and put over every frame,
 * so that LVGL only has to run when the UI is refreshed and not once per frame.
 */
static L3_COLORTYPE engine_UI_layer[L3_RESOLUTION_X * L3_RESOLUTION_Y];
/* Rows of the layer to put over the frame, first > last when there are none */
static uint16_t engine_UI_first_row = 1;
static uint16_t engine_UI_last_row;
/* Frames left before the next refresh */
static uint16_t engine_UI_frames_left;

/* Finds which rows of the layer are to be put over the frame: with a transparent UI the
 * blank ones change nothing and are skipped.
 */
static void engine_UI_find_rows(void)
{
#ifdef CONFIG_TRANSPARENT_UI
	engine_UI_first_row = 1;
	engine_UI_last_row = 0;

	for (uint16_t y = 0; y < L3_RESOLUTION_Y; y++) {
		const L3_COLORTYPE *row = &engine_UI_layer[y * L3_RESOLUTION_X];

		for (uint16_t x = 0; x < L3_RESOLUTION_X; x++) {
			if (row[x] != 0) {
				if (engine_UI_first_row > engine_UI_last_row) {
					engine_UI_first_row = y;
				}
				engine_UI_last_row = y;
				break;
			}
		}
	}
#else
	/* All the rows LVGL draws to: one row up leaves the last one out */
	engine_UI_first_row = 0;
	engine_UI_last_row = L3_RESOLUTION_Y - 2;
#endif
}

/* Puts the layer over the frame */
static void engine_UI_composite(void)
{
	if (engine_UI_first_row > engine_UI_last_row) {
		return;
	}

	for (uint16_t y = engine_UI_first_row; y <= engine_UI_last_row; y++) {
		engine_UI_put_row(&L3_video_buffer[y * L3_RESOLUTION_X],
				  &engine_UI_layer[y * L3_RESOLUTION_X], L3_RESOLUTION_X);
	}
}
#endif

void engine_UI_lvgl_flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *px_map)
{
	const int32_t w = area->x2 - area->x1 + 1;

	/* Only flush the engine UI display, other displays take care of themselves */
	if (display != lvgl_display) {
		lv_display_flush_ready(display);
		return;
	}

	for (int32_t y = area->y1; y <= area->y2; y++) {
		/* The UI is drawn one row up, as it always was. The row above the first one
		 * does not exist.
		 */
		if (y >= 1 && y <= L3_RESOLUTION_Y && area->x1 >= 0 && area->x2 < L3_RESOLUTION_X) {
#if CONFIG_ENGINE_UI_REFRESH_RATIO > 1
			memcpy(&engine_UI_layer[area->x1 + (y - 1) * L3_RESOLUTION_X], px_map,
			       w * sizeof(L3_COLORTYPE));
#else
			engine_UI_put_row(&L3_video_buffer[area->x1 + (y - 1) * L3_RESOLUTION_X],
					  px_map, w);
#endif
		}
		/* Need to clear the buffer ourself for some reason? */
		memset(px_map, 0, w * sizeof(L3_COLORTYPE));
		px_map = &(px_map[w]);
	}

	lv_display_flush_ready(display);
}

int init_engine_UI(void)
{
	lv_display_t *d = NULL;
	lv_style_init(&engine_default_transparency);
	lv_style_set_bg_opa(&engine_default_transparency, LV_OPA_TRANSP);

	for (int i = 0; i < DT_ZEPHYR_DISPLAYS_COUNT; i++) {
		d = lv_display_get_next(d);
		if (d == NULL) {
			LOG_ERR("Invalid LV display %d object", i);
			return -1;
		}
		lv_display_set_color_format(d, LV_COLOR_FORMAT_L8);
		lv_display_set_flush_cb(d, engine_UI_lvgl_flush_cb);
		lvgl_display = d;
	}

	lv_display_set_default(lvgl_display);

	lv_obj_set_style_bg_opa(lv_screen_active(), LV_OPA_TRANSP, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(lv_layer_bottom(), LV_OPA_TRANSP, LV_PART_MAIN);
	lv_obj_set_style_text_color(lv_screen_active(), lv_color_hex(0xffffff), LV_PART_MAIN);
	lv_obj_set_style_text_font(lv_screen_active(), &four_pixel_font, LV_PART_MAIN);

	engine_UI_set_area(0,0, CONFIG_RESOLUTION_X, CONFIG_RESOLUTION_Y);

#ifdef CONFIG_DEFAULT_UI
	engine_trianglecount = lv_label_create(lv_screen_active());
	lv_label_set_text_fmt(engine_trianglecount, "Tris: %d", engine_drawnTriangles);
	lv_obj_align(engine_trianglecount, LV_ALIGN_TOP_LEFT, 0, L3_RESOLUTION_Y - 4);

	engine_FPS = lv_label_create(lv_screen_active());
	lv_label_set_text_fmt(engine_FPS, "FPS: %d", 0);
	lv_obj_align(engine_FPS, LV_ALIGN_TOP_LEFT, 48, L3_RESOLUTION_Y - 4);

	render_FPS = lv_label_create(lv_screen_active());
	lv_label_set_text_fmt(render_FPS, "RFPS: %d", 0);
	lv_obj_align(render_FPS, LV_ALIGN_TOP_LEFT, 76, L3_RESOLUTION_Y - 4);
#endif

	engine_FPS_last_time = timing_counter_get();

	return 0;
}

/* Updates the labels and has LVGL draw the UI */
static void engine_UI_refresh(void)
{
#ifdef CONFIG_DEFAULT_UI
	lv_label_set_text_fmt(engine_trianglecount, "Tris: %d", engine_drawnTriangles);
	lv_label_set_text_fmt(engine_FPS, "FPS: %d", 1000000 / (engine_FPS_total_time_avg != 0 ? engine_FPS_total_time_avg : 1));
#if defined(CONFIG_FPU)
	lv_label_set_text_fmt(render_FPS, "RFPS: %0.1f", (double)engine_rFPS);
#else
	lv_label_set_text_fmt(render_FPS, "RFPS: %d", (int)engine_rFPS);
#endif
#endif
	lv_obj_invalidate(lv_screen_active());
	lv_timer_handler();
}

int engine_render_UI(void)
{
	timing_t fps_time = timing_counter_get();
	uint32_t total_time_us = timing_cycles_to_ns(timing_cycles_get(&engine_FPS_last_time, &fps_time)) / 1000;
	engine_FPS_last_time = fps_time;

	engine_FPS_total_time_avg = (engine_FPS_total_time_avg * 4 + total_time_us) / 5;

#if CONFIG_ENGINE_UI_REFRESH_RATIO > 1
	/* Formatting the labels and having LVGL draw is slow: only done every few frames */
	if (engine_UI_frames_left == 0) {
		engine_UI_frames_left = CONFIG_ENGINE_UI_REFRESH_RATIO;
		engine_UI_refresh();
		engine_UI_find_rows();
	}
	engine_UI_frames_left--;

	engine_UI_composite();
#else
	engine_UI_refresh();
#endif

	return 0;
}
