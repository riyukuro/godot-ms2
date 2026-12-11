/**************************************************************************/
/*  pt_denoiser.cpp                                                       */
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


#include "pt_denoiser.h"

#include "core/config/project_settings.h"
#include "servers/rendering/pt_denoiser_plugin.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

using namespace RendererRD;

// A camera that turns more than this between two frames, or moves further than
// CUT_DISTANCE_METERS, has cut: the old history would smear across the new view.
static constexpr real_t CUT_MIN_FORWARD_DOT = 0.5; // 60 degrees.
static constexpr real_t CUT_DISTANCE_METERS = 4.0;

PtDenoiserEffect::ViewData::~ViewData() {
	free_data();
}

void PtDenoiserEffect::ViewData::free_data() {
	if (view_key != 0) {
		_queue_release(view_key);
		view_key = 0;
	}
	has_history = false;
}

void PtDenoiserEffect::_queue_release(uint64_t p_view_key) {
	MutexLock lock(release_mutex);
	PendingRelease release;
	release.view_key = p_view_key;
	release.frame = current_frame;
	pending_releases.push_back(release);
}

void PtDenoiserEffect::begin_frame(uint64_t p_frame) {
	current_frame = p_frame;
	MutexLock lock(release_mutex);
	if (pending_releases.is_empty()) {
		return;
	}
	const PtDenoiserApi *api = PtDenoiserPlugin::get_api();
	const uint64_t delay = uint64_t(RD::get_singleton()->get_frame_delay()) + 1;
	for (uint32_t i = 0; i < pending_releases.size();) {
		if (p_frame >= pending_releases[i].frame + delay || p_frame < pending_releases[i].frame) {
			if (api && api->release_view) {
				api->release_view(pending_releases[i].view_key);
			}
			pending_releases.remove_at_unordered(i);
		} else {
			i++;
		}
	}
}

void PtDenoiserEffect::_callback(RenderingDeviceDriver *p_driver, RenderingDeviceDriver::CommandBufferID p_command_buffer, void *p_userdata) {
	PtDenoiserFrame *p_frame = static_cast<PtDenoiserFrame *>(p_userdata);
	const PtDenoiserApi *api = PtDenoiserPlugin::get_api();
	if (api) {
		p_frame->command_buffer = p_driver->command_buffer_get_native_handle(p_command_buffer);
		const int32_t result = api->evaluate(p_frame);
		if (result != 0) {
			failed_evaluations.increment();
			WARN_PRINT_ONCE(vformat("Path tracing denoiser plugin evaluation failed (%d).", result));
		} else {
			failed_evaluations.set(0);
		}
	}
}

void PtDenoiserEffect::_fill_image(PtDenoiserImage &r_image, RID p_texture, const Size2i &p_size) {
	RD *rd = RD::get_singleton();
	r_image.image = rd->get_driver_resource(RD::DRIVER_RESOURCE_TEXTURE, p_texture);
	r_image.view = rd->get_driver_resource(RD::DRIVER_RESOURCE_TEXTURE_VIEW, p_texture);
	r_image.format = uint32_t(rd->get_driver_resource(RD::DRIVER_RESOURCE_TEXTURE_DATA_FORMAT, p_texture));
	r_image.width = uint32_t(p_size.width);
	r_image.height = uint32_t(p_size.height);
}

bool PtDenoiserEffect::_camera_cut(const Transform3D &p_prev, const Transform3D &p_cur) const {
	const Vector3 prev_forward = -p_prev.basis.get_column(2).normalized();
	const Vector3 cur_forward = -p_cur.basis.get_column(2).normalized();
	if (prev_forward.dot(cur_forward) < CUT_MIN_FORWARD_DOT) {
		return true;
	}
	return p_prev.origin.distance_to(p_cur.origin) > cut_distance;
}

static void pt_denoiser_store_matrix(float *r_dst, const Projection &p_matrix) {
	for (int c = 0; c < 4; c++) {
		for (int r = 0; r < 4; r++) {
			r_dst[c * 4 + r] = float(p_matrix.columns[c][r]);
		}
	}
}

bool PtDenoiserEffect::evaluate(const Ref<RenderSceneBuffersRD> &p_render_buffers, const Parameters &p_params) {
	const PtDenoiserApi *api = PtDenoiserPlugin::get_api();
	ERR_FAIL_COND_V(p_render_buffers.is_null(), false);
	if (!api) {
		return false;
	}
	const uint32_t need_cap = p_params.mode == MODE_UPSCALE ? PT_DENOISER_CAP_UPSCALE : PT_DENOISER_CAP_RAY_RECONSTRUCTION;
	if (!(PtDenoiserPlugin::get_caps() & need_cap)) {
		return false;
	}
	// The plugin writes the output as a storage image and has one history per view.
	if (!p_render_buffers->get_can_be_storage() || p_render_buffers->get_view_count() != 1) {
		return false;
	}
	if (p_params.color.is_null() || p_params.output.is_null() || p_params.depth.is_null() || p_params.motion.is_null() ||
			p_params.diffuse_albedo.is_null() || p_params.specular_albedo.is_null() || p_params.normal_roughness.is_null()) {
		return false;
	}

	// A plugin that failed its last evaluations wrote nothing: the caller's path runs instead
	// until something the failure may have depended on changes.
	const uint32_t reset_serial = PtDenoiserPlugin::get_reset_serial();
	if (failed_evaluations.get() >= MAX_FAILED_EVALUATIONS) {
		if (!failed_held) {
			failed_held = true;
			failed_mode = p_params.mode;
			failed_render_size = p_params.render_size;
			failed_output_size = p_params.output_size;
			failed_reset_serial = reset_serial;
			WARN_PRINT(vformat("Path tracing denoiser plugin failed %d evaluations in a row; the path tracer's own output is shown until the view size, the mode or the scene changes.", MAX_FAILED_EVALUATIONS));
		}
		if (p_params.mode == failed_mode && p_params.render_size == failed_render_size && p_params.output_size == failed_output_size && reset_serial == failed_reset_serial) {
			return false;
		}
		failed_held = false;
		failed_evaluations.set(0);
	}

	static const StringName scope = "pt_denoiser";
	Ref<ViewData> view;
	if (p_render_buffers->has_custom_data(scope)) {
		view = p_render_buffers->get_custom_data(scope);
	} else {
		view.instantiate();
		p_render_buffers->set_custom_data(scope, view);
	}
	if (view->view_key == 0) {
		view->view_key = next_view_key++;
		view->has_history = false;
	}

	const bool reset = !view->has_history || view->mode != p_params.mode || view->render_size != p_params.render_size ||
			view->output_size != p_params.output_size || view->reset_serial != reset_serial ||
			view->last_frame + 1 != current_frame || // Skipped frames: raster fallback, path tracing toggled.
			_camera_cut(view->cam_transform, p_params.cam_transform);
	view->has_history = true;
	view->mode = p_params.mode;
	view->render_size = p_params.render_size;
	view->output_size = p_params.output_size;
	view->cam_transform = p_params.cam_transform;
	view->reset_serial = reset_serial;
	view->last_frame = current_frame;

	PtDenoiserFrame *frame = &frame_ring[frame_ring_next];
	frame_ring_next = (frame_ring_next + 1) % FRAME_RING_SIZE;
	*frame = PtDenoiserFrame();
	frame->struct_size = sizeof(PtDenoiserFrame);
	frame->flags = (reset ? PT_DENOISER_FRAME_RESET : 0u) | (p_params.depth_inverted ? PT_DENOISER_FRAME_DEPTH_INVERTED : 0u);
	frame->view_key = view->view_key;
	_fill_image(frame->color, p_params.color, p_params.render_size);
	_fill_image(frame->output, p_params.output, p_params.output_size);
	_fill_image(frame->depth, p_params.depth, p_params.render_size);
	_fill_image(frame->motion, p_params.motion, p_params.render_size);
	_fill_image(frame->diffuse_albedo, p_params.diffuse_albedo, p_params.render_size);
	_fill_image(frame->specular_albedo, p_params.specular_albedo, p_params.render_size);
	_fill_image(frame->normal_roughness, p_params.normal_roughness, p_params.render_size);
	if (p_params.specular_motion.is_valid()) {
		_fill_image(frame->specular_motion, p_params.specular_motion, p_params.render_size);
	}
	frame->render_width = uint32_t(p_params.render_size.width);
	frame->render_height = uint32_t(p_params.render_size.height);
	frame->output_width = uint32_t(p_params.output_size.width);
	frame->output_height = uint32_t(p_params.output_size.height);
	frame->jitter_x = float(p_params.jitter.x);
	frame->jitter_y = float(p_params.jitter.y);
	// Motion is in UV units (previous minus current); the render size turns it into pixels.
	frame->motion_scale_x = float(p_params.render_size.width);
	frame->motion_scale_y = float(p_params.render_size.height);
	pt_denoiser_store_matrix(frame->world_to_view, Projection(p_params.cam_transform.affine_inverse()));
	pt_denoiser_store_matrix(frame->view_to_clip, p_params.cam_projection);
	frame->frame_time_ms = p_params.frame_time_ms;

	RD::CallbackResource resources[8];
	uint32_t resource_count = 0;
	const RID inputs[7] = { p_params.color, p_params.depth, p_params.motion, p_params.diffuse_albedo, p_params.specular_albedo, p_params.normal_roughness, p_params.specular_motion };
	for (const RID &input : inputs) {
		if (input.is_valid()) {
			resources[resource_count].rid = input;
			resources[resource_count].type = RD::CALLBACK_RESOURCE_TYPE_TEXTURE;
			resources[resource_count].usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE;
			resource_count++;
		}
	}
	resources[resource_count].rid = p_params.output;
	resources[resource_count].type = RD::CALLBACK_RESOURCE_TYPE_TEXTURE;
	resources[resource_count].usage = RD::CALLBACK_RESOURCE_USAGE_STORAGE_IMAGE_READ_WRITE;
	resource_count++;

	const Error err = RD::get_singleton()->driver_callback_add(_callback, frame, VectorView<RD::CallbackResource>(resources, resource_count));
	if (err != OK) {
		view->has_history = false;
		return false;
	}
	return true;
}

PtDenoiserEffect::PtDenoiserEffect() {
	singleton = this;
	const real_t world_unit_scale = MAX(real_t(GLOBAL_GET("rendering/pathtracing/world_unit_scale")), real_t(1.0e-6));
	cut_distance = CUT_DISTANCE_METERS / world_unit_scale;
}

PtDenoiserEffect::~PtDenoiserEffect() {
	if (singleton == this) {
		singleton = nullptr;
	}
}
