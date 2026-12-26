/**************************************************************************/
/*  ms2_pose_core.h                                                       */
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

// Plays a character model's keyframe files (kf) as they are: a clip keeps the file's own keys and curves, and a pose is
// evaluated at the time asked for. Nothing here uses the engine, so the file can be built and tested alone; the engine side
// is ms2_pose_server. The functions in Api are what the game calls, through plain function pointers.
//
// Threads: a model, its clips and its fill pose never change once a pose may read them (a change makes a new object and the
// old one is freed with the model), so poses are evaluated on any thread while the main thread adds clips.

#include <cstdint>

namespace ms2pose {

enum Loop { LOOP_REPEAT = 0, LOOP_HOLD = 1, LOOP_PING_PONG = 2 };

struct Clip;
struct Model;

// One bone of a model: its parent (-1: none), the pose it has without keys (rotation x y z w, uniform scale) and whether a
// clip may move it.
struct BoneDesc {
	int32_t parent;
	int32_t driven;
	float position[3];
	float rotation[4];
	float scale;
	// what a bone with a key that is no number keeps (its scale is then 0)
	float rest_position[3];
	float rest_rotation[4];
};

// One palette entry: the bone and the bind transform (rotation x y z w, translation, uniform scale) applied before it.
struct EntryDesc {
	int32_t bone;
	float rotation[4];
	float position[3];
	float scale;
};

struct ClipInfo {
	double duration;
	int32_t loop;
	int32_t channels; // bound to a bone of the model
	int32_t moving; // channels with a curve (the others hold one value)
	int64_t bytes; // memory of the clip
};

// A clip being played: at the clock `now` it stands at phase + rate * (now - start), in seconds of the clip.
struct Play {
	const Clip *clip;
	double phase;
	double start;
	double rate;
	int32_t loop;
	int32_t pad;
};

// Rotation x y z w, position, uniform scale.
struct Pose {
	float q[4];
	float t[3];
	float s;
};

// An instance's state. The game writes it, the pose tasks read a copy taken once a frame.
struct State {
	Model *model;
	Play cur;
	Play prev; // the clip fading out, no clip: none
	double fade_start;
	double fade_length;
	double free_start; // when the clip of the model's own controllers started
	float centre[3]; // the bounding sphere in the world, for the view test
	float radius; // 0: always in view
	int32_t active; // 0: not evaluated
	int32_t column, row; // where its palette starts in the texture, in texels
	int32_t reserved;
	// Every bone in its parent as the clips before left it: a part (position, rotation, scale) the playing clip has no keys for
	// stays there, as in the client. Null: no clip played before, such a part has the model's own pose or the filled one.
	const Pose *held;
};

// One of a nif's own transform controllers: the bone it moves, the block of its interpolator, and how its time runs. At `t`
// seconds of the clip its keys are read at offset + scale * t, `t` no later than `limit` when that is above 0; with a loop that
// time stays between begin and end.
struct Controller {
	int32_t bone;
	int32_t interpolator;
	double offset, scale;
	double begin, end;
	double limit;
	int32_t loop; // Loop, or -1: the time as it is, the keys hold their first and last value
	int32_t pad;
};

struct Api {
	int32_t version;
	int32_t state_size;
	// names: the bones' names, each ended by a zero byte, in the file's own bytes
	Model *(*model_create)(const BoneDesc *bones, int32_t bone_count, const char *names, const EntryDesc *entries, int32_t entry_count);
	void (*model_free)(Model *model);
	// Reads the sequence `sequence` (by name, else ignoring case, else the first) of a kf file. The clip belongs to the model.
	// Null when the file cannot be read, with the reason in `error`.
	const Clip *(*clip_read)(Model *model, const uint8_t *bytes, int64_t length, const char *sequence, ClipInfo *info, char *error, int32_t error_size);
	// The transform controllers `controllers` of a nif as one clip of `duration` seconds. The clip belongs to the model; null with
	// the reason in `error` when the file cannot be read.
	const Clip *(*clip_own)(Model *model, const uint8_t *bytes, int64_t length, const Controller *controllers, int32_t count, double duration, int32_t loop, ClipInfo *info, char *error, int32_t error_size);
	// The clip whose first frame the bones take that neither the playing clip nor one before it has keys for; later clips fill
	// what is still missing.
	void (*clip_fill)(Model *model, const Clip *clip);
	// The clip of the model's own controllers: it plays beside the others, over the bones it has keys for.
	void (*clip_free)(Model *model, const Clip *clip);
	// Every bone in the model's space, or one of them.
	void (*pose_bones)(const State *state, double now, Pose *out);
	void (*pose_bone)(const State *state, double now, int32_t bone, Pose *out);
	// The bones in their parents at `time` of a clip, and per bone which parts have keys (mask as above).
	void (*clip_locals)(const Model *model, const Clip *clip, double time, Pose *out, uint8_t *mask);
	// The box of the entries' boxes (6 floats each: low, high; low > high: not drawn) over `samples` even times of the clip.
	void (*clip_bounds)(const Model *model, const Clip *clip, const float *boxes, int32_t boxes_count, int32_t samples, float *out);
	// The palette as the shader reads it: 8 floats an entry (rotation * 0.5 + 0.5, position, scale * 0.5 + 0.5).
	void (*palette)(const State *state, double now, float *out);
	// What the clips of `state` leave behind when another takes over at `now`: the clip fading out as its fade ends, over it the
	// playing one, which goes on for `seconds` of its own time while it fades. The next state's `held`.
	void (*leave)(const State *state, double now, double seconds, Pose *out);
};

const Api *api();

enum Part { PART_T = 1, PART_R = 2, PART_S = 4 };

// A clip that belongs to whoever loads it and needs no model afterwards, so that its channels can be asked one by one from any
// thread. clip_load reads a sequence as Api::clip_read does; `wanted`, a byte a bone, says which bones it may move (null: the
// driven ones). clip_controllers reads the transform controllers of a nif.
const Clip *clip_load(const Model *model, const uint8_t *wanted, const uint8_t *bytes, int64_t length, const char *sequence, ClipInfo *info, char *error, int32_t error_size);
const Clip *clip_controllers(const Model *model, const uint8_t *bytes, int64_t length, const Controller *controllers, int32_t count, ClipInfo *info, char *error, int32_t error_size);
void clip_delete(const Clip *clip);
int clip_channels(const Clip *clip);
int clip_bone(const Clip *clip, int channel);
int clip_parts(const Clip *clip, int channel); // of Part
// One part of a channel at `time`: 3 floats of position, 4 of rotation (x y z w) or 1 of scale.
void clip_part(const Clip *clip, int channel, Part part, double time, float *out);

// How many entries the model's palette has.
int entry_count(const Model *model);
const EntryDesc *entries_of(const Model *model);
int bone_count(const Model *model);

// The palette of a body with entries of its own (what it wears) in place of the model's; an entry of no bone (-1) is left as it is.
// Returns the bones in the model's space, good until the thread's next pose.
const Pose *palette_of(const State *state, double now, const EntryDesc *entries, int32_t entry_count, float *out);

} // namespace ms2pose
