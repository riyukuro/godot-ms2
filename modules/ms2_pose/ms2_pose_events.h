/**************************************************************************/
/*  ms2_pose_events.h                                                     */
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

#include "core/object/ref_counted.h"
#include "core/templates/local_vector.h"
#include "scene/animation/animation_player.h"

// The times of a clip's text keys, in the order they are to be told. What a key says stays with the caller: `tag` is his own.
class MS2EventKeys : public RefCounted {
	GDSOFTCLASS(MS2EventKeys, RefCounted);

public:
	LocalVector<double> times;
	double duration = 0.0;
	bool loops = false;
	int64_t tag = 0;

	~MS2EventKeys(); // on any thread: the tag then waits in Api::released
};

// Tells which text keys the time of a clip passed. A pass begins with the key at 0 and goes in the list's order; at a loop's end
// come the rest, any whole rounds and the new round's first keys; a key past the clip's duration never comes.
// The time is that of an AnimationPlayer, or a clock of the track's own (start, speed), which a group steps with one call.
// Everything on the main thread, but for the end of a list.
class MS2EventTrack : public AnimationStepListener {
public:
	enum { CURRENT = 1 }; // Event::flags: of the clip that plays, not of one that fades out

	struct Event {
		int64_t tag;
		double ago; // seconds between the key and the end of the step that passed it
		int32_t key; // its place in the list
		int32_t flags;
	};
	// Read by the caller in place: he takes the events and sets `count` to 0.
	struct Shared {
		Event *events = nullptr;
		int32_t count = 0;
		int32_t capacity = 0;
		MS2EventTrack *track = nullptr;
	};
	struct PlayerState {
		uint64_t animation; // instance id, 0 without one
		double position, length;
		double speed; // 0 when it does not play
		int32_t playing, loops;
	};
	struct Group {
		LocalVector<MS2EventTrack *> tracks;
	};
	// For the language bindings; a track is known by its Shared.
	struct Api {
		int32_t version;
		int32_t event_size;
		// A list has one owner, its maker, until `keys_drop`; animations and tracks that use it keep it too.
		MS2EventKeys *(*keys_new)(const double *times, int32_t count, double duration, int32_t loops, int64_t tag);
		int32_t (*keys_bind)(MS2EventKeys *keys, uint64_t animation); // the keys an AnimationPlayer's clip has; 0 when it cannot
		void (*keys_drop)(MS2EventKeys *keys);
		int32_t (*released)(int64_t *tags, int32_t room); // tags of lists that are gone, each told once
		Shared *(*track_new)(Group *group); // null: a track for a player
		void (*track_free)(Shared *track);
		int32_t (*track_player)(Shared *track, uint64_t player); // 0: none any more
		void (*track_restart)(Shared *track); // the clip was taken back to its start: a new pass
		int32_t (*track_state)(Shared *track, PlayerState *state); // of its player; 0 without one
		// Plays a list (or none) by the track's own clock: at `now` it stands at `phase`. What played before goes on for `fade` seconds.
		void (*track_play)(Shared *track, MS2EventKeys *keys, double now, double phase, double speed, double fade);
		// From `now` on another speed, from `position` when that is not negative. No new pass. 0 is a pause: what fades out stands
		// still as well, and has the rest of its fade when a speed above 0 ends the pause.
		void (*track_clock)(Shared *track, double now, double position, double speed);
		Group *(*group_new)();
		void (*group_free)(Group *group); // without its tracks
		int32_t (*group_step)(Group *group, double now); // how many tracks have events
	};
	static const Api *api();

private:
	struct Clock {
		Ref<MS2EventKeys> keys;
		double base = 0.0; // the position at `since`
		double since = 0.0;
		double speed = 0.0;
		double going = 0.0; // the speed it had before a pause
		double mark = 0.0; // the position up to which the keys were told; like `base` not wrapped, 0 is the start of a round
		double due = 0.0; // the time of the next key
		bool first = false; // the key at `mark` itself is still to come

		double at(double p_now) const { return base + speed * (p_now - since); }
		void rebase(double p_now);
		void find_due();
		void set_speed(double p_now, double p_speed);
	};
	struct Known {
		ObjectID animation;
		Ref<MS2EventKeys> keys;
	};

	Shared shared;
	Group *group = nullptr;
	ObjectID player;
	Known known[2]; // the clip that plays, and the last other one
	// Up to where the keys of a clip were told; `first`: the key at `at` itself is still to come.
	struct Mark {
		ObjectID animation;
		double at = 0.0;
		bool first = false;
	};
	Mark mark; // of the clip that plays
	LocalVector<Mark> replaced; // of those another was played over since the last step, for their fades
	LocalVector<Ref<MS2EventKeys>> told; // the lists of the events that wait: their tags stay good
	Clock clock, fading;
	double fading_end = 0.0;
	double fading_left = 0.0; // of the fade, while paused
	bool paused = false;

	void begin(ObjectID p_animation, double p_at);
	MS2EventKeys *keys_of(const Animation *p_animation, bool p_current);
	// One step of a clip, from and to in [start, end], passing the end `ends` times. `reach`: where it came to, neither wrapped nor held.
	struct Pass {
		double from, to, start, end, reach, speed, time;
		int64_t ends;
		bool first, current;
	};
	void pass(MS2EventKeys *p_keys, const Pass &p_pass);
	void pass_keys(const MS2EventKeys *p_keys, const Pass &p_pass);
	static void taken_back(Pass &r_pass, double p_from, const Animation *p_animation);
	void step_clock(Clock &r_clock, double p_now, double p_until, bool p_current);
	void step_fading(double p_now);
	void set_paused(double p_now, bool p_paused);
	void set_player(ObjectID p_player);

	static Shared *track_new(Group *p_group);
	static void track_free(Shared *p_track);
	static int32_t track_player(Shared *p_track, uint64_t p_player);
	static void track_restart(Shared *p_track);
	static int32_t track_state(Shared *p_track, PlayerState *r_state);
	static void track_play(Shared *p_track, MS2EventKeys *p_keys, double p_now, double p_phase, double p_speed, double p_fade);
	static void track_clock(Shared *p_track, double p_now, double p_position, double p_speed);
	static void group_free(Group *p_group);
	static int32_t group_step(Group *p_group, double p_now);

public:
	virtual void animation_stepped(const Step &p_step) override;
	virtual void animation_faded(const Animation *p_animation, double p_from, double p_start, double p_end, double p_speed, double p_time, double p_seen) override;
	~MS2EventTrack();
};
