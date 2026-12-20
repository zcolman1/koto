#include "src/ui/fbsnap.h"

#include <string.h>

#include "lvgl_private.h"
#include "src/device/display.h"
#include "src/ui/nighttint.h"

#define SCREEN_W 480
#define SCREEN_H 800

const uint16_t *fbsnap_visible(lv_display_t *d, int32_t *stride_px) {
	if (!d || d->render_mode != LV_DISPLAY_RENDER_MODE_DIRECT || d->rendering_in_progress) return NULL;
	if (d->rotation != LV_DISPLAY_ROTATION_0 || !nighttint_current()->identity || display_previewing())
		return NULL;
	/* LVGL moves buf_act on as soon as a frame is handed over, so between frames it is the buffer drawn next: the one
	 * shown is the one before it in the round. With a single buffer it is that one. */
	lv_draw_buf_t *b = d->buf_act;
	if (lv_display_is_double_buffered(d)) {
		if (b == d->buf_1) b = d->buf_3 ? d->buf_3 : d->buf_2;
		else b = b == d->buf_2 ? d->buf_1 : d->buf_2;
	}
	if (!b || !b->data || b->header.cf != LV_COLOR_FORMAT_RGB565 || b->header.w != SCREEN_W || b->header.h != SCREEN_H ||
		b->header.stride < SCREEN_W * 2 || b->header.stride % 2)
		return NULL;
	*stride_px = (int32_t)(b->header.stride / 2);
	return (const uint16_t *)(const void *)b->data;
}

/* A shown object that reaches into area, over its ext draw size (a shadow) too. */
static bool reaches(lv_obj_t *o, const lv_area_t *area) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return false;
	lv_area_t a, both;
	lv_obj_get_coords(o, &a);
	int32_t ext = lv_obj_get_ext_draw_size(o);
	lv_area_increase(&a, ext, ext);
	return lv_area_intersect(&both, &a, area);
}

static bool child_reaches(lv_obj_t *parent, int32_t from, const lv_area_t *area) {
	int32_t n = (int32_t)lv_obj_get_child_count(parent);
	for (int32_t i = from; i < n; i++)
		if (reaches(lv_obj_get_child(parent, i), area)) return true;
	return false;
}

/* Anything drawn after root in area: the copy would hold it. */
static bool covered(lv_display_t *d, lv_obj_t *root, const lv_area_t *area) {
	lv_obj_t *o = root, *parent;
	while ((parent = lv_obj_get_parent(o)) != NULL) {
		if (child_reaches(parent, lv_obj_get_index(o) + 1, area)) return true;
		o = parent;
	}
	return o != lv_display_get_screen_active(d) || child_reaches(lv_display_get_layer_top(d), 0, area) ||
		child_reaches(lv_display_get_layer_sys(d), 0, area);
}

/* root drawn into buf inside clip, as lv_snapshot_take_to_draw_buf draws the whole of it: over black. */
static void draw_part(lv_display_t *d, lv_obj_t *root, lv_draw_buf_t *buf, const lv_area_t *map, const lv_area_t *clip) {
	size_t w = (size_t)lv_area_get_width(clip) * 2;
	for (int32_t y = clip->y1; y <= clip->y2; y++)
		memset(buf->data + (size_t)(y - map->y1) * buf->header.stride + (size_t)(clip->x1 - map->x1) * 2, 0, w);
	lv_layer_t layer;
	lv_layer_init(&layer);
	layer.draw_buf = buf;
	layer.buf_area = *map;
	layer.color_format = LV_COLOR_FORMAT_RGB565;
	layer._clip_area = *clip;
	layer.phy_clip_area = *clip;
	lv_display_t *was = lv_refr_get_disp_refreshing();
	lv_layer_t *head = d->layer_head;
	d->layer_head = &layer;
	lv_refr_set_disp_refreshing(d);
	lv_obj_redraw(&layer, root);
	while (layer.draw_task_head) {
		lv_draw_dispatch_wait_for_request();
		lv_draw_dispatch();
	}
	d->layer_head = head;
	lv_refr_set_disp_refreshing(was);
}

bool fbsnap_take(lv_obj_t *root, uint16_t *dst, int32_t stride_px, const lv_area_t *map, const lv_area_t *area,
	const lv_area_t *redraw, int n) {
	lv_display_t *d = lv_obj_get_display(root);
	int32_t from_stride;
	const uint16_t *fb = fbsnap_visible(d, &from_stride);
	if (!fb || !lv_obj_is_visible(root)) return false;
	if (area->x1 < 0 || area->y1 < 0 || area->x2 >= SCREEN_W || area->y2 >= SCREEN_H || !lv_area_is_in(area, map, 0))
		return false;
	lv_obj_update_layout(root); /* what is due moves now, so all that changed is among the invalidated areas */
	if (covered(d, root, area)) return false;
	uint32_t due = 0;
	for (uint32_t i = 0; i < d->inv_p; i++) {
		lv_area_t a;
		if (lv_area_intersect(&a, &d->inv_areas[i], area)) due += lv_area_get_size(&a);
	}
	if (due > lv_area_get_size(area) / 2) return false;

	size_t w = (size_t)lv_area_get_width(area) * sizeof *dst;
	for (int32_t y = area->y1; y <= area->y2; y++)
		memcpy(dst + (size_t)(y - map->y1) * (size_t)stride_px + (area->x1 - map->x1),
		       fb + (size_t)y * (size_t)from_stride + area->x1, w);

	lv_draw_buf_t buf;
	uint32_t h = (uint32_t)lv_area_get_height(map);
	lv_draw_buf_init(&buf, (uint32_t)lv_area_get_width(map), h, LV_COLOR_FORMAT_RGB565, (uint32_t)stride_px * 2, dst,
	                 (uint32_t)stride_px * 2 * h);
	lv_area_t a;
	for (uint32_t i = 0; i < d->inv_p; i++)
		if (lv_area_intersect(&a, &d->inv_areas[i], area)) draw_part(d, root, &buf, map, &a);
	for (int i = 0; i < n; i++)
		if (lv_area_intersect(&a, &redraw[i], map)) draw_part(d, root, &buf, map, &a);
	return true;
}
