/**************************************************************************/
/*  test_render_data_rd.cpp                                               */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_render_data_rd)

#ifdef RD_ENABLED

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

namespace TestRenderDataRD {

TEST_CASE("[RenderDataRD] Nothing of a view is left after a reset") {
	RenderSceneDataRD *scene_data = memnew(RenderSceneDataRD);
	RenderDataRD *render_data = memnew(RenderDataRD);
	const ObjectID id = render_data->get_instance_id();
	PagedArray<RID> lights;
	const RID rid = RID::from_uint64(7);

	render_data->scene_data = scene_data;
	render_data->lights = &lights;
	render_data->rt_decals = &lights;
	render_data->environment = rid;
	render_data->camera_attributes = rid;
	render_data->reflection_probe = rid;
	render_data->reflection_probe_pass = 3;
	render_data->window_output_max_value = 4.0;
	render_data->transparent_bg = true;
	render_data->render_region = Rect2i(1, 2, 3, 4);
	render_data->shadows.push_back(5);
	render_data->cube_shadows.push_back(6);
	render_data->set_meta("seen", 1);

	render_data->reset();

	CHECK(render_data->get_instance_id() == id);
	CHECK(render_data->get_render_scene_data() == nullptr);
	CHECK(render_data->get_render_scene_buffers().is_null());
	CHECK(render_data->get_environment().is_null());
	CHECK(render_data->get_camera_attributes().is_null());
	CHECK(render_data->lights == nullptr);
	CHECK(render_data->rt_decals == nullptr);
	CHECK(render_data->reflection_probe.is_null());
	CHECK(render_data->reflection_probe_pass == 0);
	CHECK(render_data->window_output_max_value == 1.0);
	CHECK_FALSE(render_data->transparent_bg);
	CHECK(render_data->render_region == Rect2i());
	CHECK(render_data->shadows.is_empty());
	CHECK(render_data->cube_shadows.is_empty());
	CHECK_FALSE(render_data->has_meta("seen"));

	memdelete(render_data);
	memdelete(scene_data);
}

TEST_CASE("[RenderDataRD] Nothing of a view's scene data is left after a reset") {
	RenderSceneDataRD *scene_data = memnew(RenderSceneDataRD);
	scene_data->cam_transform.origin = Vector3(1, 2, 3);
	scene_data->cam_projection.set_perspective(60, 1, 0.1, 100);
	scene_data->view_count = 2;
	scene_data->view_eye_offset[1] = Vector3(4, 5, 6);
	scene_data->view_projection[1].set_perspective(60, 1, 0.1, 100);
	scene_data->prev_view_projection[1].set_perspective(60, 1, 0.1, 100);
	scene_data->calculate_motion_vectors = true;
	scene_data->radiance_pixel_size = 0.5;
	scene_data->time = 9.0;
	scene_data->uniform_buffer = RID::from_uint64(7);
	scene_data->set_meta("seen", 1);

	scene_data->reset();

	CHECK(scene_data->get_cam_transform() == Transform3D());
	CHECK(scene_data->cam_projection == Projection());
	CHECK(scene_data->get_view_count() == 1);
	CHECK(scene_data->view_eye_offset[1] == Vector3());
	CHECK(scene_data->view_projection[1] == Projection());
	CHECK(scene_data->prev_view_projection[1] == Projection());
	CHECK_FALSE(scene_data->calculate_motion_vectors);
	CHECK(scene_data->radiance_pixel_size == 0.0);
	CHECK(scene_data->time == 0.0);
	CHECK(scene_data->get_uniform_buffer().is_null());
	CHECK_FALSE(scene_data->has_meta("seen"));

	memdelete(scene_data);
}

TEST_CASE("[RenderDataRD] Every scene data field has an initial value") {
	// Built in memory that is not zero, a field without one would show it.
	alignas(RenderSceneDataFieldsRD) uint8_t memory[sizeof(RenderSceneDataFieldsRD)];
	memset(memory, 0xaa, sizeof(memory));
	RenderSceneDataFieldsRD *fields = memnew_placement(memory, RenderSceneDataFieldsRD);
	CHECK(fields->camera_visible_layers == 0);
	CHECK(fields->radiance_pixel_size == 0.0);
	CHECK(fields->radiance_border_size == 0.0);
	CHECK(fields->time == 0.0);
	CHECK(fields->time_step == 0.0);
	fields->~RenderSceneDataFieldsRD();
}

} // namespace TestRenderDataRD

#endif // RD_ENABLED
