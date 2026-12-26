/**************************************************************************/
/*  ms2_pose_clips.cpp                                                    */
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

#include "ms2_pose_clips.h"

#include "core/object/object.h"

using namespace ms2pose;

MS2ClipKeys::~MS2ClipKeys() {
	clip_delete(clip);
}

int MS2ClipKeys::get_channel_count() const {
	return clip_channels(clip);
}

bool MS2ClipKeys::sample_vector(int p_channel, Part p_part, double p_time, Vector3 &r_value) const {
	const ms2pose::Part part = p_part == PART_POSITION ? PART_T : PART_S;
	if (p_part == PART_ROTATION || p_channel < 0 || p_channel >= clip_channels(clip) || !(clip_parts(clip, p_channel) & part)) {
		return false;
	}
	float v[3];
	clip_part(clip, p_channel, part, p_time, v);
	r_value = part == PART_T ? Vector3(v[0], v[1], v[2]) : Vector3(v[0], v[0], v[0]);
	return true;
}

bool MS2ClipKeys::sample_rotation(int p_channel, double p_time, Quaternion &r_value) const {
	if (p_channel < 0 || p_channel >= clip_channels(clip) || !(clip_parts(clip, p_channel) & PART_R)) {
		return false;
	}
	float q[4];
	clip_part(clip, p_channel, PART_R, p_time, q);
	r_value = Quaternion(q[0], q[1], q[2], q[3]);
	return true;
}

static MS2ClipKeys::Targets *targets_create(const BoneDesc *p_bones, int32_t p_count, const char *p_names, const char *p_paths) {
	MS2ClipKeys::Targets *t = memnew(MS2ClipKeys::Targets);
	t->model = ms2pose::api()->model_create(p_bones, p_count, p_names, nullptr, 0);
	t->paths.reserve(p_count);
	for (int i = 0; i < p_count; i++) {
		t->paths.push_back(NodePath(String::utf8(p_paths)));
		p_paths += strlen(p_paths) + 1;
	}
	return t;
}

static void targets_free(MS2ClipKeys::Targets *p_targets) {
	ms2pose::api()->model_free(p_targets->model);
	memdelete(p_targets);
}

static MS2ClipKeys::Loaded *loaded(const MS2ClipKeys::Targets *p_targets, const Clip *p_clip) {
	if (!p_clip) {
		return nullptr;
	}
	MS2ClipKeys::Loaded *l = memnew(MS2ClipKeys::Loaded);
	l->keys = Ref<MS2ClipKeys>(memnew(MS2ClipKeys(p_clip)));
	const int channels = clip_channels(p_clip);
	l->paths.reserve(channels);
	for (int i = 0; i < channels; i++) {
		l->paths.push_back(p_targets->paths[clip_bone(p_clip, i)]);
	}
	return l;
}

static MS2ClipKeys::Loaded *load(const MS2ClipKeys::Targets *p_targets, const uint8_t *p_wanted, const uint8_t *p_bytes, int64_t p_length, const char *p_sequence, ClipInfo *r_info, char *r_error, int32_t p_error_size) {
	return loaded(p_targets, clip_load(p_targets->model, p_wanted, p_bytes, p_length, p_sequence, r_info, r_error, p_error_size));
}

static MS2ClipKeys::Loaded *load_controllers(const MS2ClipKeys::Targets *p_targets, const uint8_t *p_bytes, int64_t p_length, const Controller *p_controllers, int32_t p_count, ClipInfo *r_info, char *r_error, int32_t p_error_size) {
	return loaded(p_targets, clip_controllers(p_targets->model, p_bytes, p_length, p_controllers, p_count, r_info, r_error, p_error_size));
}

static int32_t add(const MS2ClipKeys::Loaded *p_loaded, uint64_t p_animation) {
	Animation *a = ObjectDB::get_instance<Animation>(ObjectID(p_animation));
	ERR_FAIL_NULL_V(a, -1);
	ERR_FAIL_COND_V(a->get_key_source().is_valid(), -1);
	a->set_key_source(p_loaded->keys);
	static const struct {
		int part;
		Animation::TrackType type;
	} parts[3] = { { PART_T, Animation::TYPE_POSITION_3D }, { PART_R, Animation::TYPE_ROTATION_3D }, { PART_S, Animation::TYPE_SCALE_3D } };
	int added = 0;
	for (uint32_t i = 0; i < p_loaded->paths.size(); i++) {
		const int has = p_loaded->keys->get_channel_parts(i);
		for (const auto &p : parts) {
			if (has & p.part) {
				const int track = a->add_track(p.type);
				a->track_set_path(track, p_loaded->paths[i]);
				a->track_set_source_channel(track, i);
				added++;
			}
		}
	}
	return added;
}

static void loaded_free(MS2ClipKeys::Loaded *p_loaded) {
	memdelete(p_loaded);
}

const MS2ClipKeys::Api *MS2ClipKeys::api() {
	static const Api table = { 1, sizeof(Controller), targets_create, targets_free, load, load_controllers, add, loaded_free };
	return &table;
}
