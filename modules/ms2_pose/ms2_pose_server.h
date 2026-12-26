/**************************************************************************/
/*  ms2_pose_server.h                                                     */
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

#include "core/object/object.h"
#include "core/object/worker_thread_pool.h"
#include "scene/3d/camera_3d.h"
#include "scene/resources/texture_rd.h"

#include <atomic>

// Poses every instance of the game once a frame from the clips of ms2_pose_core and uploads the palettes as one texture.
// The game writes the instances' states into shared memory (no engine call per instance and frame); frame_pre_draw takes a
// copy of them and starts the pose tasks, and the render thread waits for those right before it draws.
// Not exposed: a game reaches it by ClassDB.class_call_static, so the language bindings need nothing of it. The one server
// is made by the first get_api().
class MS2PoseServer : public Object {
	GDCLASS(MS2PoseServer, Object);

public:
	static constexpr int MAX_SLOTS = 8192;
	// a texture column block of the baked skinning shader (its bake_block_rows)
	static constexpr int BLOCK_ROWS = 16384;

	struct ServerApi {
		const ms2pose::Api *core;
		ms2pose::State *states; // MAX_SLOTS of them, at the same address for the server's life
		double *clock; // the time the poses are taken at, written by the game before the frame is drawn
		MS2PoseServer *server;
		// A free state for an instance of `model`, with its place in the texture set; -1 when there is none. *code is what the
		// shader's clip value x must be, *width its row width.
		int32_t (*slot_add)(MS2PoseServer *server, ms2pose::Model *model, float *code, int32_t *width);
		void (*slot_free)(MS2PoseServer *server, int32_t slot);
		// Frees a model and its clips once no pose task can still read them; its slots must be free.
		void (*model_free)(MS2PoseServer *server, ms2pose::Model *model);
		// The slot's state keeps a copy of `poses` (one a bone) as its `held`; null: none.
		void (*slot_hold)(MS2PoseServer *server, int32_t slot, const ms2pose::Pose *poses);
	};

	// Bodies with palette entries of their own: a player's, one table for each thing it wears, one after another. The meshes keep
	// the numbers of their own table, so one mesh serves every body that wears it, and each instance says where its table starts.
	// Such a body's place is counted in blocks of BODY_BLOCK texels and BODY_ROWS rows (the shader's bake_width and bake_block_rows).
	static constexpr int BODY_BLOCK = 16;
	static constexpr int BODY_ROWS = 1024;
	struct BodyApi {
		int32_t version;
		int32_t block, rows; // BODY_BLOCK, BODY_ROWS
		// As slot_add, with a copy of `entries`. The table that starts at entry n (a multiple of BODY_BLOCK / 2) has the clip value
		// *code + n / (BODY_BLOCK / 2) * BODY_ROWS * 4. slot_free gives it back.
		int32_t (*slot_add)(MS2PoseServer *server, ms2pose::Model *model, const ms2pose::EntryDesc *entries, int32_t entry_count, float *code);
	};

private:
	struct Entries {
		LocalVector<ms2pose::EntryDesc> list;
	};
	struct Job {
		ms2pose::State state;
		const Entries *entries = nullptr; // null: the model's
		int32_t offset = 0; // floats from the start of the row memory
	};
	struct Row {
		int width = 0; // texels an entry row takes, 0: the row is free
		int used = 0;
		LocalVector<bool> taken;
	};

	static inline MS2PoseServer *singleton = nullptr;

	ServerApi api;
	BodyApi body_api;
	ms2pose::State *states = nullptr;
	LocalVector<Entries *> entries; // by slot, null where the model's are used
	double clock = 0;
	int high = 0; // slots in use lie below this one
	LocalVector<int> free_slots;
	LocalVector<Row> rows;

	LocalVector<Job> jobs;
	double jobs_clock = 0;
	Vector<uint8_t> pixels;
	uint8_t *pixels_w = nullptr;
	int width = 0, height = 0;
	RID texture_rd;
	Ref<Texture2DRD> texture;
	WorkerThreadPool::GroupID group = WorkerThreadPool::INVALID_TASK_ID;
	std::atomic<bool> pending{ false };
	std::atomic<uint64_t> eval_usec{ 0 };
	uint64_t frame = 0;
	int posed = 0, live = 0;
	double last_eval_usec = 0;
	LocalVector<ms2pose::Model *> dying;
	LocalVector<Entries *> dying_entries;
	LocalVector<ms2pose::Pose *> dying_poses;
	ObjectID camera;

	void _frame();
	void _upload();
	void _finish_tasks();
	void _free_models();
	bool _grow(int p_width, int p_rows);
	static void _pose(void *p_self, uint32_t p_index);

	int _place(ms2pose::Model *p_model, int p_width, int p_max_rows);
	static int32_t _slot_add(MS2PoseServer *p_server, ms2pose::Model *p_model, float *r_code, int32_t *r_width);
	static int32_t _body_add(MS2PoseServer *p_server, ms2pose::Model *p_model, const ms2pose::EntryDesc *p_entries, int32_t p_count, float *r_code);
	static void _slot_free(MS2PoseServer *p_server, int32_t p_slot);
	static void _model_free(MS2PoseServer *p_server, ms2pose::Model *p_model);
	static void _slot_hold(MS2PoseServer *p_server, int32_t p_slot, const ms2pose::Pose *p_poses);

protected:
	static void _bind_methods();

public:
	static int64_t get_api();
	static int64_t get_body_api();
	static int64_t get_clip_api(); // ms2_pose_clips.h; makes no server
	static Ref<Texture2D> get_texture();
	static void set_camera(Camera3D *p_camera);
	static PackedFloat64Array get_stats();
	static void finish();

	MS2PoseServer();
	~MS2PoseServer();
};
