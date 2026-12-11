/**************************************************************************/
/*  pt_denoiser.h                                                         */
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


#pragma once

#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/os/mutex.h"
#include "core/templates/safe_refcount.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/pt_denoiser_api.h"
#include "servers/rendering/renderer_rd/storage_rd/render_buffer_custom_data_rd.h"
#include "servers/rendering/rendering_device.h"

class RenderSceneBuffersRD;

namespace RendererRD {

// Runs the optional denoiser plugin (servers/rendering/pt_denoiser_plugin.h) inside the
// path traced frame: records a driver callback that hands the plugin the native command
// buffer and images. Only created when the plugin reported ready.
class PtDenoiserEffect {
public:
	enum Mode {
		MODE_NATIVE, // Denoise at the render size, straight after the trace.
		MODE_UPSCALE, // Denoise while upscaling, in place of the temporal upscaler.
	};

	struct Parameters {
		Mode mode = MODE_NATIVE;
		RID color;
		RID output;
		RID depth;
		RID motion;
		RID diffuse_albedo;
		RID specular_albedo;
		RID normal_roughness;
		RID specular_motion; // Optional.
		Size2i render_size;
		Size2i output_size;
		Vector2 jitter; // Render pixels.
		Transform3D cam_transform;
		Projection cam_projection; // Without jitter.
		bool depth_inverted = true;
		float frame_time_ms = 0.0f;
	};

private:
	class ViewData : public RenderBufferCustomDataRD {
		GDCLASS(ViewData, RenderBufferCustomDataRD);

	public:
		uint64_t view_key = 0;
		bool has_history = false;
		Mode mode = MODE_NATIVE;
		Size2i render_size;
		Size2i output_size;
		Transform3D cam_transform;
		uint32_t reset_serial = 0;
		uint64_t last_frame = 0;

		virtual void configure(RenderSceneBuffersRD *p_render_buffers) override {}
		virtual void free_data() override;
		~ViewData();
	};

	struct PendingRelease {
		uint64_t view_key = 0;
		uint64_t frame = 0;
	};

	static inline PtDenoiserEffect *singleton = nullptr;
	static inline Mutex release_mutex;
	static inline LocalVector<PendingRelease> pending_releases;
	static inline uint64_t current_frame = 0;
	static inline uint64_t next_view_key = 1;

	// The callbacks of a frame run when its draw graph is flushed, long before the
	// ring wraps (one slot per evaluated view and frame). Static: a callback
	// recorded in the last frame may run after the effect is gone.
	static constexpr uint32_t FRAME_RING_SIZE = 32;
	static inline PtDenoiserFrame frame_ring[FRAME_RING_SIZE] = {};
	static inline uint32_t frame_ring_next = 0;
	real_t cut_distance = 4.0;

	// Evaluations the plugin failed in a row (counted by the driver callback, on the render
	// thread). After MAX_FAILED_EVALUATIONS the caller's own path runs again, and the plugin is
	// not asked again until the mode, the sizes or a reset change.
	static constexpr uint32_t MAX_FAILED_EVALUATIONS = 2;
	static inline SafeNumeric<uint32_t> failed_evaluations{ 0u };
	bool failed_held = false;
	Mode failed_mode = MODE_NATIVE;
	Size2i failed_render_size;
	Size2i failed_output_size;
	uint32_t failed_reset_serial = 0;

	static void _queue_release(uint64_t p_view_key);
	static void _callback(RenderingDeviceDriver *p_driver, RenderingDeviceDriver::CommandBufferID p_command_buffer, void *p_userdata);
	static void _fill_image(PtDenoiserImage &r_image, RID p_texture, const Size2i &p_size);
	bool _camera_cut(const Transform3D &p_prev, const Transform3D &p_cur) const;

public:
	static bool is_available() { return singleton != nullptr; }

	// Once per rendered frame: hands views that went away to the plugin after the
	// frames that could still use their history have finished on the GPU.
	void begin_frame(uint64_t p_frame);
	// Records the evaluation. False when the inputs do not suit the plugin; the
	// caller then takes its usual path.
	bool evaluate(const Ref<RenderSceneBuffersRD> &p_render_buffers, const Parameters &p_params);

	PtDenoiserEffect();
	~PtDenoiserEffect();
};

} // namespace RendererRD
