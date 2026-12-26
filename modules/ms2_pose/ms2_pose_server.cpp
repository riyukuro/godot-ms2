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

#include "ms2_pose_clips.h"
#include "ms2_pose_events.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_method.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/rendering_server_globals.h"

void MS2PoseServer::_bind_methods() {
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_api"), &MS2PoseServer::get_api);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_body_api"), &MS2PoseServer::get_body_api);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_clip_api"), &MS2PoseServer::get_clip_api);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_event_api"), &MS2PoseServer::get_event_api);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_sort_api"), &MS2PoseServer::get_sort_api);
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

int64_t MS2PoseServer::get_body_api() {
	get_api();
	return int64_t(uintptr_t(&singleton->body_api));
}

int64_t MS2PoseServer::get_clip_api() {
	return int64_t(uintptr_t(MS2ClipKeys::api()));
}

int64_t MS2PoseServer::get_event_api() {
	return int64_t(uintptr_t(MS2EventTrack::api()));
}

static Transform3D frame_of(const float *f) {
	Transform3D t;
	t.basis.set_columns(Vector3(f[0], f[1], f[2]), Vector3(f[3], f[4], f[5]), Vector3(f[6], f[7], f[8]));
	t.origin = Vector3(f[9], f[10], f[11]);
	return t;
}

static void read_sorts(uint64_t p_instances, int p_count, uint64_t p_out) {
	const uint64_t *instances = reinterpret_cast<const uint64_t *>(uintptr_t(p_instances));
	float *out = reinterpret_cast<float *>(uintptr_t(p_out));
	for (int i = 0; i < p_count; i++, out += 6) {
		Vector3 center;
		float radius = 0, offset = 0;
		out[0] = RSG::scene->instance_get_sort_sphere(RID::from_uint64(instances[i]), center, radius, offset) ? 1 : 0;
		out[1] = center.x;
		out[2] = center.y;
		out[3] = center.z;
		out[4] = radius;
		out[5] = offset;
	}
}

int64_t MS2PoseServer::get_sort_api() {
	static const SortApi a = {
		1, 0,
		[](uint64_t p_instance, int32_t p_enable, const float *p_center, float p_radius) {
			RS::get_singleton()->instance_set_sort_sphere(RID::from_uint64(p_instance), p_enable != 0, Vector3(p_center[0], p_center[1], p_center[2]), p_radius);
		},
		[](uint64_t p_instance, const int32_t *p_binds, const float *p_spheres, int32_t p_count, const float *p_frame) {
			ERR_FAIL_COND(p_count <= 0);
			Vector<int32_t> binds;
			binds.resize(p_count);
			memcpy(binds.ptrw(), p_binds, sizeof(int32_t) * p_count);
			Vector<float> values;
			values.resize(p_count * 8);
			memcpy(values.ptrw(), p_spheres, sizeof(float) * 8 * p_count);
			RS::get_singleton()->instance_set_sort_bones(RID::from_uint64(p_instance), binds, values, frame_of(p_frame));
		},
		_slot_bones, _slot_clear,
		[](const uint64_t *p_instances, int32_t p_count, float *r_out) {
			RS::get_singleton()->call_on_render_thread(callable_mp_static(&read_sorts).bind(uint64_t(uintptr_t(p_instances)), p_count, uint64_t(uintptr_t(r_out))));
			RS::get_singleton()->sync();
		}
	};
	return int64_t(uintptr_t(&a));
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

// A free state with a place of p_width texels in one of the first p_max_rows rows; -1 when there is none.
int MS2PoseServer::_place(ms2pose::Model *p_model, int p_width, int p_max_rows) {
	MS2PoseServer &s = *this;
	const int w = p_width;
	if (w > BLOCK_ROWS || (s.free_slots.is_empty() && s.high >= MAX_SLOTS)) {
		return -1;
	}
	int row = -1, spare = -1;
	for (uint32_t i = 0; i < s.rows.size() && row < 0; i++) {
		if (s.rows[i].width == w && s.rows[i].used < int(s.rows[i].taken.size()) && int(i) < p_max_rows) {
			row = i;
		} else if (s.rows[i].width == 0 && spare < 0) {
			spare = i;
		}
	}
	if (row < 0) {
		row = spare >= 0 ? spare : int(s.rows.size());
		if (row >= p_max_rows || !s._grow(MAX(w, s.width), row + 1)) {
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
	if (s.entries.size() <= uint32_t(slot)) {
		s.entries.resize_initialized(slot + 1);
		s.sorts.resize_initialized(slot + 1);
	}
	return slot;
}

int32_t MS2PoseServer::_slot_add(MS2PoseServer *p_server, ms2pose::Model *p_model, float *r_code, int32_t *r_width) {
	const int count = ms2pose::entry_count(p_model);
	if (count == 0) {
		return -1;
	}
	// rows are shared by palettes of one width: rounded up so that few widths are in use
	const int w = MAX(16, (count * 2 + 15) & ~15);
	const int slot = p_server->_place(p_model, w, BLOCK_ROWS);
	if (slot < 0) {
		return -1;
	}
	const ms2pose::State &st = p_server->states[slot];
	// the shader's row number holds the block of columns and the row in it; times 4 with the loop mode in the low bits
	*r_code = float((int64_t(st.column / w) * BLOCK_ROWS + st.row) * 4);
	*r_width = w;
	return slot;
}

int32_t MS2PoseServer::_body_add(MS2PoseServer *p_server, ms2pose::Model *p_model, const ms2pose::EntryDesc *p_entries, int32_t p_count, float *r_code) {
	if (!p_model || !p_entries || p_count <= 0 || p_count > BLOCK_ROWS / 2) {
		return -1;
	}
	const int bones = ms2pose::bone_count(p_model);
	for (int32_t i = 0; i < p_count; i++) {
		if (p_entries[i].bone < -1 || p_entries[i].bone >= bones) {
			return -1;
		}
	}
	// wider steps than a model's: bodies differ in what they wear, and a place left by one should fit the next
	const int slot = p_server->_place(p_model, (p_count * 2 + 127) & ~127, BODY_ROWS);
	if (slot < 0) {
		return -1;
	}
	Entries *e = memnew(Entries);
	e->list.resize(p_count);
	memcpy(e->list.ptr(), p_entries, sizeof(ms2pose::EntryDesc) * p_count);
	p_server->entries[slot] = e;
	const ms2pose::State &st = p_server->states[slot];
	*r_code = float((int64_t(st.column / BODY_BLOCK) * BODY_ROWS + st.row) * 4);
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
	if (st.held) {
		s.dying_poses.push_back(const_cast<ms2pose::Pose *>(st.held));
	}
	st = ms2pose::State();
	s.free_slots.push_back(p_slot);
	s.live--;
	if (Entries *&e = s.entries[p_slot]) {
		s.dying_entries.push_back(e);
		e = nullptr;
	}
	if (SortList *&l = s.sorts[p_slot]) {
		for (const Sorted *i : l->list) {
			s.dying_sorted.push_back(i);
		}
		s.dying_sorts.push_back(l);
		l = nullptr;
	}
	if (!s.pending.load(std::memory_order_acquire)) {
		s._free_models();
	}
}

void MS2PoseServer::_slot_hold(MS2PoseServer *p_server, int32_t p_slot, const ms2pose::Pose *p_poses) {
	MS2PoseServer &s = *p_server;
	ERR_FAIL_INDEX(p_slot, s.high);
	ms2pose::State &st = s.states[p_slot];
	ERR_FAIL_NULL(st.model);
	ms2pose::Pose *held = nullptr;
	if (p_poses) {
		const size_t bytes = sizeof(ms2pose::Pose) * ms2pose::bone_count(st.model);
		held = static_cast<ms2pose::Pose *>(memalloc(bytes));
		memcpy(held, p_poses, bytes);
	}
	if (st.held) {
		s.dying_poses.push_back(const_cast<ms2pose::Pose *>(st.held)); // the pose tasks may still read it
	}
	st.held = held;
	if (!s.pending.load(std::memory_order_acquire)) {
		s._free_models();
	}
}

// The slot's list without p_instance and with p_new, as a new list: the pose tasks may still read the one before.
void MS2PoseServer::_sorted(int p_slot, RID p_instance, const Sorted *p_new) {
	SortList *&at = sorts[p_slot];
	SortList *made = memnew(SortList);
	if (at) {
		for (const Sorted *i : at->list) {
			if (i->instance == p_instance) {
				dying_sorted.push_back(i);
			} else {
				made->list.push_back(i);
			}
		}
		dying_sorts.push_back(at);
	}
	if (p_new) {
		made->list.push_back(p_new);
	}
	if (made->list.is_empty()) {
		memdelete(made);
		made = nullptr;
	}
	at = made;
	if (!pending.load(std::memory_order_acquire)) {
		_free_models();
	}
}

void MS2PoseServer::_slot_bones(MS2PoseServer *p_server, int32_t p_slot, uint64_t p_instance, const int32_t *p_bones, const float *p_spheres, int32_t p_count, const float *p_frame) {
	ERR_FAIL_INDEX(p_slot, p_server->high);
	const ms2pose::State &st = p_server->states[p_slot];
	ERR_FAIL_NULL(st.model);
	ERR_FAIL_COND(p_count <= 0);
	const int bones = ms2pose::bone_count(st.model);
	Sorted *made = memnew(Sorted);
	made->instance = RID::from_uint64(p_instance);
	made->sort.frame = frame_of(p_frame);
	made->sort.bones.resize(p_count);
	for (int32_t i = 0; i < p_count; i++) {
		if (p_bones[i] < 0 || p_bones[i] >= bones) {
			memdelete(made);
			ERR_FAIL_MSG("Not a bone of the slot's model.");
		}
		made->sort.bones[i].index = p_bones[i];
		made->sort.bones[i].sphere = { Vector3(p_spheres[i * 4], p_spheres[i * 4 + 1], p_spheres[i * 4 + 2]), p_spheres[i * 4 + 3] };
	}
	p_server->_sorted(p_slot, made->instance, made);
}

void MS2PoseServer::_slot_clear(MS2PoseServer *p_server, int32_t p_slot, uint64_t p_instance) {
	ERR_FAIL_INDEX(p_slot, p_server->high);
	const RID instance = RID::from_uint64(p_instance);
	if (p_server->sorts[p_slot]) {
		p_server->_sorted(p_slot, instance, nullptr);
	}
	RS::get_singleton()->instance_set_sort_sphere(instance, false, Vector3(), 0); // after the upload of the poses being made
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
	for (Entries *e : dying_entries) {
		memdelete(e);
	}
	dying_entries.clear();
	for (ms2pose::Pose *p : dying_poses) {
		memfree(p);
	}
	dying_poses.clear();
	for (SortList *l : dying_sorts) {
		memdelete(l);
	}
	dying_sorts.clear();
	for (const Sorted *i : dying_sorted) {
		memdelete(const_cast<Sorted *>(i));
	}
	dying_sorted.clear();
}

static SortSphere merged(const SortBones &p_sort, const ms2pose::Pose *p_bones) {
	SortSphere all;
	bool first = true;
	for (const SortBones::Bone &bone : p_sort.bones) {
		const ms2pose::Pose &p = p_bones[bone.index];
		const Vector3 center = Quaternion(p.q[0], p.q[1], p.q[2], p.q[3]).xform(bone.sphere.center * p.s) + Vector3(p.t[0], p.t[1], p.t[2]);
		const SortSphere at = { center, p.s * bone.sphere.radius };
		if (first) {
			all = at;
			first = false;
		} else {
			all.merge(at);
		}
	}
	return all.xform(p_sort.frame);
}

// Room for p_rows rows: a new texture under the same Texture2D. What it held is written again by the next frame.
bool MS2PoseServer::_grow(int p_width, int p_rows) {
	int w = MAX(width, 1024), h = MAX(height, 32); // few steps up to a full field: a new texture costs every user of it a new binding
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
	float *to = reinterpret_cast<float *>(s->pixels_w) + j.offset;
	const ms2pose::Model *m = j.state.model;
	const ms2pose::Pose *bones = j.entries
			? ms2pose::palette_of(&j.state, s->jobs_clock, j.entries->list.ptr(), j.entries->list.size(), to)
			: ms2pose::palette_of(&j.state, s->jobs_clock, ms2pose::entries_of(m), ms2pose::entry_count(m), to);
	if (j.sorts) {
		for (uint32_t i = 0; i < j.sorts->list.size(); i++) {
			s->spheres[j.sphere + i] = merged(j.sorts->list[i]->sort, bones);
		}
	}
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
	uint32_t sphere_count = 0;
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
		j.entries = entries[i];
		j.offset = (st.row * width + st.column) * 4;
		j.sorts = sorts[i];
		if (j.sorts) {
			j.sphere = sphere_count;
			sphere_count += j.sorts->list.size();
		}
		jobs.push_back(j);
	}
	posed = jobs.size();
	if (jobs.is_empty()) {
		return;
	}
	spheres.resize(sphere_count);
	jobs_clock = clock;
	pixels_w = pixels.ptrw();
	pending.store(true, std::memory_order_release);
	group = WorkerThreadPool::get_singleton()->add_native_group_task(&MS2PoseServer::_pose, this, jobs.size(), -1, true, SNAME("MS2 poses"));
	RS::get_singleton()->call_on_render_thread(callable_mp(this, &MS2PoseServer::_upload));
}

void MS2PoseServer::_upload() {
	WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group);
	RD::get_singleton()->texture_update(texture_rd, 0, pixels);
	for (const Job &j : jobs) {
		for (uint32_t i = 0; j.sorts && i < j.sorts->list.size(); i++) {
			const SortSphere &at = spheres[j.sphere + i];
			RSG::scene->instance_set_sort_sphere(j.sorts->list[i]->instance, true, at.center, at.radius);
		}
	}
	pending.store(false, std::memory_order_release);
}

MS2PoseServer::MS2PoseServer() {
	// zeroed by the system when first touched: the states above the highest one used cost no memory
	states = static_cast<ms2pose::State *>(calloc(MAX_SLOTS, sizeof(ms2pose::State)));
	texture.instantiate();
	texture->get_rid(); // made here, not at a first use while the render thread sets it
	api = { ms2pose::api(), states, &clock, this, _slot_add, _slot_free, _model_free, _slot_hold };
	body_api = { 1, BODY_BLOCK, BODY_ROWS, _body_add };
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
	for (Entries *e : entries) {
		if (e) {
			dying_entries.push_back(e);
		}
	}
	for (int i = 0; i < high; i++) {
		if (states[i].held) {
			dying_poses.push_back(const_cast<ms2pose::Pose *>(states[i].held));
		}
	}
	for (SortList *l : sorts) {
		if (l) {
			for (const Sorted *i : l->list) {
				dying_sorted.push_back(i);
			}
			dying_sorts.push_back(l);
		}
	}
	_free_models();
	free(states);
}
