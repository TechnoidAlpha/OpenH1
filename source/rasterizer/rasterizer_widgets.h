/*
RASTERIZER_WIDGETS.H

header included in hcex build.
*/

#ifndef __RASTERIZER_WIDGETS_H
#define __RASTERIZER_WIDGETS_H
#pragma once

/* ---------- headers */

#include "cseries.h"

#define RASTERIZER_WIDGET_SIGNATURES_OWNED

/* ---------- constants */

/* ---------- macros */

/* ---------- structures */

typedef void (*rasterizer_widget_render_proc)(
	long object_index,
	long widget_index);

/* ---------- prototypes/RASTERIZER.C */

void rasterizer_widget_submit(
	long object_index,
	long widget_index,
	real_point3d const *centroid,
	rasterizer_widget_render_proc render_proc);
void rasterizer_widget_begin(
	short type,
	word flags);
boolean rasterizer_widget_set_texture(
	short stage_index,
	long bitmap_group_index,
	short sequence_index);
void rasterizer_widget_set_tint_factor(
	real tint_factor);
void rasterizer_widget_set_zbuffer_enable(
	boolean zbuffer_enable);
void rasterizer_widget_draw_sprite2d(
	real_point2d const *point,
	real radius,
	real_vector2d const *scale,
	real_vector2d const *texture_scale,
	real rotation,
	unsigned long color);
void rasterizer_widget_draw_sprite3d(
	real_point3d const *point,
	real radius,
	real_vector2d const *scale,
	real rotation,
	unsigned long color);
long rasterizer_widget_submit_occlusion_test(
	real_point3d const *point,
	real radius,
	long index);
long rasterizer_widget_get_occlusion_test_result(
	long index);

/* ---------- prototypes/RASTERIZER_XBOX_WIDGETS.C */

void _rasterizer_widget_submit(
	long object_index,
	long widget_index,
	real_point3d const *centroid,
	rasterizer_widget_render_proc render_proc);
void _rasterizer_widget_begin(
	short type,
	word flags);
boolean _rasterizer_widget_set_texture(
	short stage_index,
	long bitmap_group_index,
	short sequence_index);
void _rasterizer_widget_set_tint_factor(
	real tint_factor);
void _rasterizer_widget_set_zbuffer_enable(
	boolean zbuffer_enable);
void _rasterizer_widget_draw_sprite2d(
	real_point2d const *point,
	real radius,
	real_vector2d const *scale,
	real_vector2d const *texture_scale,
	real rotation,
	unsigned long color);
void _rasterizer_widget_draw_sprite3d(
	real_point3d const *point,
	real radius,
	real_vector2d const *scale,
	real rotation,
	unsigned long color);
long _rasterizer_widget_submit_occlusion_test(
	real_point3d const *point,
	real radius,
	long index);
long _rasterizer_widget_get_occlusion_test_result(
	long index);
/* port: whether the occlusion tests submitted now are counted by rays from
the eye through the ray-traced scene (each of the test's pixels a ray to
its point at the tested depth: it sees through what the scene leaves out,
glass) in place of their draws' depth test: the lens flares' with the
ray-traced lighting on, not the first-person weapon's (drawn in a view of
its own, not in the scene) (rasterizer_lights.c, rasterizer_xbox_widgets.c) */
extern boolean rasterizer_widget_port_occlusion_rays;
/* port: of the occlusion test submitted last, the part of its pixels it
can count: those on the screen where it is drawn (its count is of them
alone), all where it is counted by rays; 1 where it is not tested
(rasterizer_xbox_widgets.c) */
extern real rasterizer_widget_port_occlusion_test_on_screen;
/* port: a slot's latest count, and in test the number of the test it is of
(d3d8_visibility_test_number's; 0: none yet): the count is of that test or
a later one of the slot (rasterizer_xbox_widgets.c) */
long rasterizer_widget_port_occlusion_test_count(
	long index,
	unsigned long *test);
/* port: the 3D sprites drawn until it is turned off, or a widget's state
changes, are one draw (rasterizer_xbox_widgets.c) */
void rasterizer_widget_batch_sprites(
	boolean batch);
void _rasterizer_widget_end(
	void);

/* ---------- globals */

/* ---------- public code */

#endif // __RASTERIZER_WIDGETS_H
