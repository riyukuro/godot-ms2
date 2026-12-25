/**************************************************************************/
/*  ms2_pose_server.cpp                                                   */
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

#include "ms2_pose_server.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"

void MS2PoseServer::_bind_methods() {
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_api"), &MS2PoseServer::get_api);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_texture"), &MS2PoseServer::get_texture);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("set_camera", "camera"), &MS2PoseServer::set_camera);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_stats"), &MS2PoseServer::get_stats);
}

int64_t MS2PoseServer::get_api() {
	if (!singleton) {
		singleton = memnew(MS2PoseServer);
	}
	return int64_t(uintptr_t(&singleton->api));
}

Ref<Texture2D> MS2PoseServer::get_texture() {
	ERR_FAIL_NULL_V(singleton, Ref<Texture2D>());
	return singleton->texture;
}

void MS2PoseServer::set_camera(Camera3D *p_camera) {
	ERR_FAIL_NULL(singleton);
	singleton->camera = p_camera ? p_camera->get_instance_id() : ObjectID();
}

PackedFloat64Array MS2PoseServer::get_stats() {
	ERR_FAIL_NULL_V(singleton, PackedFloat64Array());
	const MS2PoseServer &s = *singleton;
	return { double(s.posed), double(s.live), s.last_eval_usec, double(s.pixels.size()), double(s.width), double(s.height) };
}

void MS2PoseServer::finish() {
	if (singleton) {
		memdelete(singleton);
		singleton = nullptr;
	}
}

int32_t MS2PoseServer::_slot_add(MS2PoseServer *p_server, ms2pose::Model *p_model, float *r_code, int32_t *r_width) {
	MS2PoseServer &s = *p_server;
	const int entries = ms2pose::entry_count(p_model);
	// rows are shared by palettes of one width: rounded up so that few widths are in use
	const int w = MAX(16, (entries * 2 + 15) & ~15);
	if (entries == 0 || w > BLOCK_ROWS || (s.free_slots.is_empty() && s.high >= MAX_SLOTS)) {
		return -1;
	}
	int row = -1, spare = -1;
	for (uint32_t i = 0; i < s.rows.size() && row < 0; i++) {
		if (s.rows[i].width == w && s.rows[i].used < int(s.rows[i].taken.size())) {
			row = i;
		} else if (s.rows[i].width == 0 && spare < 0) {
			spare = i;
		}
	}
	if (row < 0) {
		row = spare >= 0 ? spare : int(s.rows.size());
		if (!s._grow(MAX(w, s.width), row + 1)) {
			return -1;
		}
		if (row == int(s.rows.size())) {
			s.rows.push_back(Row());
		}
		Row &r = s.rows[row];
		r.width = w;
		r.used = 0;
		r.taken.resize(s.width / w);
		for (bool &t : r.taken) {
			t = false;
		}
	}
	Row &r = s.rows[row];
	int column = 0;
	while (r.taken[column]) {
		column++;
	}
	r.taken[column] = true;
	r.used++;
	int slot;
	if (s.free_slots.is_empty()) {
		slot = s.high++;
	} else {
		slot = s.free_slots[s.free_slots.size() - 1];
		s.free_slots.resize(s.free_slots.size() - 1);
	}
	ms2pose::State &st = s.states[slot];
	st = ms2pose::State();
	st.model = p_model;
	st.column = column * w;
	st.row = row;
	s.live++;
	// the shader's row number holds the block of columns and the row in it; times 4 with the loop mode in the low bits
	*r_code = float((int64_t(column) * BLOCK_ROWS + row) * 4);
	*r_width = w;
	return slot;
}

void MS2PoseServer::_slot_free(MS2PoseServer *p_server, int32_t p_slot) {
	MS2PoseServer &s = *p_server;
	ERR_FAIL_INDEX(p_slot, s.high);
	ms2pose::State &st = s.states[p_slot];
	ERR_FAIL_NULL(st.model);
	Row &r = s.rows[st.row];
	r.taken[st.column / r.width] = false;
	if (--r.used == 0) {
		r.width = 0;
	}
	st = ms2pose::State();
	s.free_slots.push_back(p_slot);
	s.live--;
}

void MS2PoseServer::_model_free(MS2PoseServer *p_server, ms2pose::Model *p_model) {
	p_server->dying.push_back(p_model);
	// a window that is not drawn (minimised, or a run without one) has no next frame to do it in
	if (!p_server->pending.load(std::memory_order_acquire)) {
		p_server->_free_models();
	}
}

void MS2PoseServer::_free_models() {
	for (ms2pose::Model *m : dying) {
		ms2pose::api()->model_free(m);
	}
	dying.clear();
}

// Room for p_rows rows: a new texture under the same Texture2D. What it held is written again by the next frame.
bool MS2PoseServer::_grow(int p_width, int p_rows) {
	int w = MAX(width, 1024), h = MAX(height, 8);
	while (w < p_width) {
		w *= 2;
	}
	while (h < p_rows) {
		h *= 2;
	}
	if (w == width && h == height) {
		return true;
	}
	// without a device (a run that draws nothing) the bodies have their places all the same: no texture, and no frame poses them
	if (RenderingDevice *rd = RD::get_singleton()) {
		RD::TextureFormat f;
		f.format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
		f.width = w;
		f.height = h;
		f.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
		RID made = rd->texture_create(f, RD::TextureView());
		ERR_FAIL_COND_V(made.is_null(), false);
		_finish_tasks();
		const RID old = texture_rd;
		texture_rd = made;
		texture->set_texture_rd_rid(made);
		if (old.is_valid()) {
			RS::get_singleton()->call_on_render_thread(callable_mp_static(+[](RID p_old) { RD::get_singleton()->free_rid(p_old); }).bind(old));
		}
	}
	width = w;
	height = h;
	pixels.resize(int64_t(w) * h * 16);
	memset(pixels.ptrw(), 0, pixels.size());
	return true;
}

void MS2PoseServer::_pose(void *p_self, uint32_t p_index) {
	MS2PoseServer *s = static_cast<MS2PoseServer *>(p_self);
	const uint64_t from = OS::get_singleton()->get_ticks_usec();
	const Job &j = s->jobs[p_index];
	ms2pose::api()->palette(&j.state, s->jobs_clock, reinterpret_cast<float *>(s->pixels_w) + j.offset);
	s->eval_usec.fetch_add(OS::get_singleton()->get_ticks_usec() - from, std::memory_order_relaxed);
}

void MS2PoseServer::_finish_tasks() {
	if (group != WorkerThreadPool::INVALID_TASK_ID) {
		if (pending.load(std::memory_order_acquire)) {
			RS::get_singleton()->sync();
		}
		group = WorkerThreadPool::INVALID_TASK_ID;
	}
}

void MS2PoseServer::_frame() {
	// the frame before is drawn by now (the engine waits for it), so its tasks and its upload are done
	_finish_tasks();
	last_eval_usec = double(eval_usec.exchange(0));
	_free_models();
	frame++;
	jobs.clear();
	posed = 0;
	if (live == 0 || texture_rd.is_null()) {
		return;
	}
	Vector<Plane> planes;
	if (Camera3D *c = ObjectDB::get_instance<Camera3D>(camera)) {
		if (c->is_inside_tree()) {
			planes = c->get_frustum();
		}
	}
	for (int i = 0; i < high; i++) {
		const ms2pose::State &st = states[i];
		if (!st.model || !st.active) {
			continue;
		}
		if (st.radius > 0 && ((frame + i) & 3) != 0) {
			// a shadow can fall into the view from outside it: only what is several times its size away waits
			const Vector3 at(st.centre[0], st.centre[1], st.centre[2]);
			bool out = false;
			for (const Plane &p : planes) {
				if (p.distance_to(at) > st.radius * 4) {
					out = true;
					break;
				}
			}
			if (out) {
				continue;
			}
		}
		Job j;
		j.state = st;
		j.offset = (st.row * width + st.column) * 4;
		jobs.push_back(j);
	}
	posed = jobs.size();
	if (jobs.is_empty()) {
		return;
	}
	jobs_clock = clock;
	pixels_w = pixels.ptrw();
	pending.store(true, std::memory_order_release);
	group = WorkerThreadPool::get_singleton()->add_native_group_task(&MS2PoseServer::_pose, this, jobs.size(), -1, true, SNAME("MS2 poses"));
	RS::get_singleton()->call_on_render_thread(callable_mp(this, &MS2PoseServer::_upload));
}

void MS2PoseServer::_upload() {
	WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group);
	RD::get_singleton()->texture_update(texture_rd, 0, pixels);
	pending.store(false, std::memory_order_release);
}

MS2PoseServer::MS2PoseServer() {
	// zeroed by the system when first touched: the states above the highest one used cost no memory
	states = static_cast<ms2pose::State *>(calloc(MAX_SLOTS, sizeof(ms2pose::State)));
	texture.instantiate();
	texture->get_rid(); // made here, not at a first use while the render thread sets it
	api = { ms2pose::api(), states, &clock, this, _slot_add, _slot_free, _model_free };
	RS::get_singleton()->connect(SNAME("frame_pre_draw"), callable_mp(this, &MS2PoseServer::_frame));
}

MS2PoseServer::~MS2PoseServer() {
	if (RS::get_singleton()) {
		_finish_tasks();
		texture.unref();
		if (texture_rd.is_valid()) {
			RS::get_singleton()->call_on_render_thread(callable_mp_static(+[](RID p_old) { RD::get_singleton()->free_rid(p_old); }).bind(texture_rd));
		}
	}
	_free_models();
	free(states);
}
