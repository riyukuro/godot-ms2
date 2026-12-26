/**************************************************************************/
/*  ms2_pose_clips.h                                                      */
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

#include "ms2_pose_core.h"

#include "core/string/node_path.h"
#include "scene/resources/animation.h"

// The keys of a sequence, or of a nif's own controllers, as the source of an Animation's tracks: what an AnimationMixer plays
// is evaluated from the file's keys at the very time it asks for.
class MS2ClipKeys : public AnimationKeySource {
	GDSOFTCLASS(MS2ClipKeys, AnimationKeySource);

	const ms2pose::Clip *clip = nullptr;

public:
	// The nodes and bones clips can move, each with the path of its tracks.
	struct Targets {
		ms2pose::Model *model = nullptr;
		LocalVector<NodePath> paths;
	};
	// A clip that was read and is not in an Animation yet.
	struct Loaded {
		Ref<MS2ClipKeys> keys;
		LocalVector<NodePath> paths; // one a channel
	};
	// For the language bindings. Everything but `add` may be called on any thread, also at once for the same targets.
	struct Api {
		int32_t version;
		int32_t controller_size;
		// `names` and `paths`: one of each a bone, each ended by a zero, UTF-8 the paths.
		Targets *(*targets_create)(const ms2pose::BoneDesc *bones, int32_t count, const char *names, const char *paths);
		void (*targets_free)(Targets *targets);
		// See ms2pose::clip_load and clip_controllers; null with `error` set when the file cannot be read.
		Loaded *(*load)(const Targets *targets, const uint8_t *wanted, const uint8_t *bytes, int64_t length, const char *sequence, ms2pose::ClipInfo *info, char *error, int32_t error_size);
		Loaded *(*load_controllers)(const Targets *targets, const uint8_t *bytes, int64_t length, const ms2pose::Controller *controllers, int32_t count, ms2pose::ClipInfo *info, char *error, int32_t error_size);
		// Adds a track for every part the clip has keys for to an Animation without a source, named by its instance id. Returns
		// how many, -1 when it cannot.
		int32_t (*add)(const Loaded *loaded, uint64_t animation);
		void (*free)(Loaded *loaded);
	};
	static const Api *api();

	int get_channel_parts(int p_channel) const { return ms2pose::clip_parts(clip, p_channel); } // of ms2pose::Part
	virtual int get_channel_count() const override;
	virtual bool sample_vector(int p_channel, Part p_part, double p_time, Vector3 &r_value) const override;
	virtual bool sample_rotation(int p_channel, double p_time, Quaternion &r_value) const override;

	explicit MS2ClipKeys(const ms2pose::Clip *p_clip) :
			clip(p_clip) {}
	~MS2ClipKeys();
};
