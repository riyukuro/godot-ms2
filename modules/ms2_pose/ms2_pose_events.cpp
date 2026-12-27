/**************************************************************************/
/*  ms2_pose_events.cpp                                                   */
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

#include "ms2_pose_events.h"

#include "core/os/mutex.h"
#include "scene/resources/animation.h"

static Mutex released_mutex;
static LocalVector<int64_t> released_tags;

MS2EventKeys::~MS2EventKeys() {
	MutexLock lock(released_mutex);
	released_tags.push_back(tag);
}

static MS2EventKeys *keys_new(const double *p_times, int32_t p_count, double p_duration, int32_t p_loops, int64_t p_tag) {
	Ref<MS2EventKeys> keys = memnew(MS2EventKeys);
	keys->reference(); // the caller's, until keys_drop
	keys->times.resize(p_count);
	for (int i = 0; i < p_count; i++) {
		keys->times[i] = p_times[i];
	}
	keys->duration = p_duration;
	keys->loops = p_loops && p_duration > 0.0;
	keys->tag = p_tag;
	return keys.ptr();
}

static void keys_drop(MS2EventKeys *p_keys) {
	if (p_keys->unreference()) {
		memdelete(p_keys);
	}
}

static int32_t keys_bind(MS2EventKeys *p_keys, uint64_t p_animation) {
	Animation *animation = ObjectDB::get_instance<Animation>(ObjectID(p_animation));
	ERR_FAIL_NULL_V(animation, 0);
	animation->set_meta(SNAME("_ms2_event_keys"), Ref<RefCounted>(p_keys));
	return 1;
}

static int32_t released(int64_t *r_tags, int32_t p_room) {
	MutexLock lock(released_mutex);
	int32_t count = 0;
	while (count < p_room && !released_tags.is_empty()) {
		r_tags[count++] = released_tags[released_tags.size() - 1];
		released_tags.resize(released_tags.size() - 1);
	}
	return count;
}

MS2EventKeys *MS2EventTrack::keys_of(const Animation *p_animation, bool p_current) {
	const ObjectID id = p_animation->get_instance_id();
	if (known[0].animation == id) {
		return known[0].keys.ptr();
	}
	if (known[1].animation == id) {
		if (p_current) {
			SWAP(known[0], known[1]);
			return known[0].keys.ptr();
		}
		return known[1].keys.ptr();
	}
	if (p_current) {
		known[1] = known[0];
	}
	Known &k = known[p_current ? 0 : 1];
	k.animation = id;
	k.keys = Ref<MS2EventKeys>();
	if (p_animation->has_meta(SNAME("_ms2_event_keys"))) {
		k.keys = Ref<MS2EventKeys>(Object::cast_to<MS2EventKeys>(p_animation->get_meta(SNAME("_ms2_event_keys")).get_validated_object()));
	}
	return k.keys.ptr();
}

void MS2EventTrack::pass(MS2EventKeys *p_keys, const Pass &p_pass) {
	if (shared.count == 0 && !told.is_empty()) { // all taken
		told.clear();
	}
	const int32_t waiting = shared.count;
	pass_keys(p_keys, p_pass);
	if (shared.count > waiting && (told.is_empty() || told[told.size() - 1].ptr() != p_keys)) {
		told.push_back(Ref<MS2EventKeys>(p_keys));
	}
}

void MS2EventTrack::pass_keys(const MS2EventKeys *p_keys, const Pass &p_pass) {
	const double round = p_pass.end - p_pass.start;
	const auto tell = [&](double p_from, bool p_with_from, double p_to, int64_t p_round) {
		for (uint32_t i = 0; i < p_keys->times.size(); i++) {
			const double t = p_keys->times[i];
			if (t > p_to || t < p_from || (t == p_from && !p_with_from)) {
				continue;
			}
			if (shared.count == shared.capacity) {
				shared.capacity = MAX(8, shared.capacity * 2);
				shared.events = static_cast<Event *>(memrealloc(shared.events, shared.capacity * sizeof(Event)));
			}
			Event &e = shared.events[shared.count++];
			e.tag = p_keys->tag;
			e.ago = p_pass.speed > 0.0 ? CLAMP((p_pass.reach - t - p_round * round) / p_pass.speed, 0.0, p_pass.time) : 0.0;
			e.key = i;
			e.flags = p_pass.current ? CURRENT : 0;
		}
	};
	if (p_pass.ends <= 0) {
		if (p_pass.to > p_pass.from || p_pass.first) {
			tell(p_pass.from, p_pass.first, p_pass.to, 0);
		}
		return;
	}
	tell(p_pass.from, p_pass.first, p_pass.end, 0);
	const int64_t ends = MIN(p_pass.ends, 1000); // a clock nobody stepped for hours
	for (int64_t i = 1; i < ends; i++) {
		tell(p_pass.start, true, p_pass.end, p_pass.ends - ends + i);
	}
	tell(p_pass.start, true, p_pass.to, p_pass.ends);
}

void MS2EventTrack::begin(ObjectID p_animation, double p_at) {
	if (mark.animation.is_valid() && mark.animation != p_animation) {
		replaced.push_back(mark);
	}
	for (uint32_t i = 0; i < replaced.size(); i++) {
		if (replaced[i].animation == p_animation) {
			replaced.remove_at_unordered(i);
			break;
		}
	}
	mark.animation = p_animation;
	mark.at = p_at;
	mark.first = true;
}

void MS2EventTrack::animation_stepped(const Step &p_step) {
	const MS2EventKeys *was = known[0].keys.ptr();
	const ObjectID was_id = known[0].animation, id = p_step.animation->get_instance_id();
	MS2EventKeys *keys = keys_of(p_step.animation, true);
	if (mark.animation != id && keys && keys == was && mark.animation == was_id && !p_step.started) {
		mark.animation = id; // a copy of the clip put in its place while it plays: the pass goes on
	}
	if (p_step.started) {
		if (mark.animation == id && !mark.first && p_step.from == mark.at && mark.at > p_step.start) { // paused there, and played on
			return;
		}
		begin(id, p_step.start);
		return;
	}
	if (mark.animation != id) { // it played before the track knew the player
		mark.animation = id;
		mark.at = p_step.from;
		mark.first = false;
	}
	if (p_step.seeked && p_step.delta == 0.0) {
		return;
	}
	if (keys && p_step.delta >= 0.0) {
		Pass p;
		p.from = mark.at;
		p.to = p_step.to;
		p.start = p_step.start;
		p.end = p_step.end;
		p.reach = p_step.from + p_step.speed * p_step.time;
		p.speed = p_step.speed;
		p.time = p_step.time;
		p.ends = 0;
		p.first = mark.first;
		p.current = true;
		if (p_step.animation->get_loop_mode() == Animation::LOOP_LINEAR && p.end > p.start) {
			p.ends = int64_t(Math::round((p_step.from + p_step.delta - p_step.to) / (p.end - p.start)));
		}
		taken_back(p, p_step.from, p_step.animation);
		pass(keys, p);
	}
	mark.first = false;
	mark.at = p_step.to;
	replaced.clear(); // their fades came before
}

// A clip taken back behind its mark by a seek: a loop ends the round it was in, another goes on from there.
void MS2EventTrack::taken_back(Pass &r_pass, double p_from, const Animation *p_animation) {
	if (p_from >= r_pass.from) {
		return;
	}
	if (p_animation->get_loop_mode() == Animation::LOOP_LINEAR && r_pass.end > r_pass.start) {
		r_pass.ends++;
		r_pass.reach += r_pass.end - r_pass.start;
	} else {
		r_pass.from = p_from;
	}
}

void MS2EventTrack::animation_faded(const Animation *p_animation, double p_from, double p_start, double p_end, double p_speed, double p_time, double p_seen) {
	if (p_seen <= 0.0) {
		return;
	}
	// What was not told yet when another clip was played over this one comes with its first step as a fading one.
	const ObjectID id = p_animation->get_instance_id();
	Mark from;
	from.at = p_from;
	if (mark.animation == id) {
		from = mark;
		mark = Mark();
	} else {
		for (uint32_t i = 0; i < replaced.size(); i++) {
			if (replaced[i].animation == id) {
				from = replaced[i];
				replaced.remove_at_unordered(i);
				break;
			}
		}
	}
	MS2EventKeys *keys = p_speed > 0.0 || (p_speed == 0.0 && (from.first || from.at != p_from)) ? keys_of(p_animation, false) : nullptr;
	if (!keys) {
		return;
	}
	Pass p;
	p.from = from.at;
	p.to = p_from + p_speed * p_seen;
	p.start = p_start;
	p.end = p_end;
	p.reach = p_from + p_speed * p_time;
	p.speed = p_speed;
	p.time = p_time;
	p.ends = 0;
	p.first = from.first;
	p.current = false;
	if (p_animation->get_loop_mode() == Animation::LOOP_LINEAR && p_end > p_start) {
		p.ends = int64_t(Math::floor((p.to - p_start) / (p_end - p_start)));
		p.to -= p.ends * (p_end - p_start);
	} else {
		p.to = MIN(p.to, p_end);
	}
	taken_back(p, p_from, p_animation);
	pass(keys, p);
}

void MS2EventTrack::Clock::rebase(double p_now) {
	base = at(p_now);
	since = p_now;
	if (keys.is_null()) {
		return;
	}
	if (keys->loops) {
		const double rounds = Math::floor(base / keys->duration) * keys->duration;
		base -= rounds;
		mark -= rounds;
	} else {
		base = MIN(base, keys->duration);
	}
}

void MS2EventTrack::Clock::find_due() {
	due = Math::INF;
	if (keys.is_null() || speed <= 0.0) {
		return;
	}
	const double round = keys->loops ? Math::floor(mark / keys->duration) * keys->duration : 0.0;
	const double from = mark - round;
	double next = Math::INF, head = Math::INF;
	for (const double t : keys->times) {
		if (t <= keys->duration) {
			head = MIN(head, t);
			if (t > from || (first && t == from)) {
				next = MIN(next, t);
			}
		}
	}
	if (keys->loops) {
		next = MIN(next, head + keys->duration);
	}
	due = since + (round + next - base) / speed;
}

void MS2EventTrack::Clock::set_speed(double p_now, double p_speed) {
	rebase(p_now);
	speed = p_speed;
	if (p_speed > 0.0) {
		going = p_speed;
	}
	find_due();
}

void MS2EventTrack::step_clock(Clock &r_clock, double p_now, double p_until, bool p_current) {
	const double until = MIN(p_now, p_until);
	if (until < r_clock.due || until <= r_clock.since) {
		return;
	}
	MS2EventKeys *keys = r_clock.keys.ptr();
	Pass p;
	p.start = 0.0;
	p.end = keys->duration;
	p.from = r_clock.mark;
	p.to = r_clock.at(until);
	p.reach = r_clock.at(p_now);
	p.speed = r_clock.speed;
	p.time = p_now - r_clock.since;
	p.ends = 0;
	p.first = r_clock.first;
	p.current = p_current;
	if (keys->loops) {
		r_clock.mark = p.to;
		const double from_round = Math::floor(p.from / p.end), to_round = Math::floor(p.to / p.end);
		p.ends = int64_t(to_round - from_round);
		p.from -= from_round * p.end;
		p.to -= to_round * p.end;
		p.reach -= from_round * p.end;
	} else {
		p.to = MIN(p.to, p.end);
		r_clock.mark = p.to;
	}
	pass(keys, p);
	r_clock.first = false;
	r_clock.find_due();
}

void MS2EventTrack::step_fading(double p_now) {
	if (fading.keys.is_null()) {
		return;
	}
	step_clock(fading, p_now, fading_end, false);
	if (p_now >= fading_end) {
		fading = Clock();
		fading.due = Math::INF;
	}
}

void MS2EventTrack::set_paused(double p_now, bool p_paused) {
	if (p_paused == paused) {
		return;
	}
	if (p_paused) {
		step_fading(p_now);
	}
	paused = p_paused;
	if (fading.keys.is_null()) {
		return;
	}
	if (p_paused) {
		fading_left = fading_end - p_now;
		fading_end = Math::INF;
		fading.set_speed(p_now, 0.0);
	} else {
		fading_end = p_now + fading_left;
		fading.set_speed(p_now, fading.going);
	}
}

void MS2EventTrack::set_player(ObjectID p_player) {
	AnimationPlayer *old = ObjectDB::get_instance<AnimationPlayer>(player);
	if (old && old->get_step_listener() == this) {
		old->set_step_listener(nullptr);
	}
	player = p_player;
	known[0] = known[1] = Known();
	mark = Mark();
	replaced.clear();
}

MS2EventTrack::~MS2EventTrack() {
	set_player(ObjectID());
	if (group) {
		group->tracks.erase_unordered(this);
	}
	if (shared.events) {
		memfree(shared.events);
	}
}

MS2EventTrack::Shared *MS2EventTrack::track_new(Group *p_group) {
	MS2EventTrack *track = memnew(MS2EventTrack);
	track->shared.track = track;
	track->clock.due = track->fading.due = Math::INF;
	track->group = p_group;
	if (p_group) {
		p_group->tracks.push_back(track);
	}
	return &track->shared;
}

void MS2EventTrack::track_free(Shared *p_track) {
	memdelete(p_track->track);
}

int32_t MS2EventTrack::track_player(Shared *p_track, uint64_t p_player) {
	AnimationPlayer *next = ObjectDB::get_instance<AnimationPlayer>(ObjectID(p_player));
	ERR_FAIL_COND_V_MSG(next && next->get_step_listener() && next->get_step_listener() != p_track->track, 0, "The AnimationPlayer has an event track already.");
	p_track->track->set_player(next ? next->get_instance_id() : ObjectID());
	if (next) {
		next->set_step_listener(p_track->track);
	}
	return next != nullptr;
}

void MS2EventTrack::track_restart(Shared *p_track) {
	const AnimationPlayer *p = ObjectDB::get_instance<AnimationPlayer>(p_track->track->player);
	const Ref<Animation> animation = p ? p->get_animation_or_null(p->get_assigned_animation()) : Ref<Animation>();
	p_track->track->begin(animation.is_valid() ? animation->get_instance_id() : ObjectID(), 0.0);
}

int32_t MS2EventTrack::track_state(Shared *p_track, PlayerState *r_state) {
	*r_state = PlayerState();
	const AnimationPlayer *p = ObjectDB::get_instance<AnimationPlayer>(p_track->track->player);
	if (!p) {
		return 0;
	}
	if (p->is_valid()) {
		r_state->position = p->get_current_animation_position();
		r_state->length = p->get_current_animation_length();
	}
	r_state->speed = p->get_playing_speed();
	r_state->playing = p->is_playing();
	const Ref<Animation> animation = p->get_animation_or_null(p->get_assigned_animation());
	if (animation.is_valid()) {
		r_state->animation = animation->get_instance_id();
		r_state->loops = animation->get_loop_mode() != Animation::LOOP_NONE;
	}
	return 1;
}

void MS2EventTrack::track_play(Shared *p_track, MS2EventKeys *p_keys, double p_now, double p_phase, double p_speed, double p_fade) {
	MS2EventTrack *t = p_track->track;
	if (p_fade > 0.0 && t->clock.keys.is_valid() && t->clock.keys.ptr() != p_keys) {
		t->fading = t->clock;
		t->fading_end = t->paused ? Math::INF : p_now + p_fade;
		t->fading_left = p_fade;
	} else {
		t->fading = Clock();
		t->fading.due = Math::INF;
	}
	t->set_paused(p_now, p_speed <= 0.0);
	Clock &c = t->clock;
	c.keys = Ref<MS2EventKeys>(p_keys);
	c.base = p_phase;
	c.since = p_now;
	c.speed = c.going = p_speed;
	c.first = true;
	c.rebase(p_now);
	c.mark = 0.0;
	c.find_due();
}

void MS2EventTrack::track_clock(Shared *p_track, double p_now, double p_position, double p_speed) {
	p_track->track->set_paused(p_now, p_speed <= 0.0);
	Clock &c = p_track->track->clock;
	c.rebase(p_now);
	if (p_position >= 0.0 && c.keys.is_valid()) {
		if (p_position < c.base) {
			c.mark = c.keys->loops ? c.mark - c.keys->duration : p_position;
			c.first = c.first && c.keys->loops;
		}
		c.base = p_position;
	}
	c.set_speed(p_now, p_speed);
}

static MS2EventTrack::Group *group_new() {
	return memnew(MS2EventTrack::Group);
}

void MS2EventTrack::group_free(Group *p_group) {
	for (MS2EventTrack *track : p_group->tracks) {
		track->group = nullptr;
	}
	memdelete(p_group);
}

int32_t MS2EventTrack::group_step(Group *p_group, double p_now) {
	int32_t with_events = 0;
	for (MS2EventTrack *t : p_group->tracks) {
		t->step_fading(p_now);
		if (p_now >= t->clock.due) {
			t->step_clock(t->clock, p_now, p_now, true);
		}
		with_events += t->shared.count > 0;
	}
	return with_events;
}

const MS2EventTrack::Api *MS2EventTrack::api() {
	static const Api table = { 1, sizeof(Event), keys_new, keys_bind, keys_drop, released, track_new, track_free, track_player, track_restart, track_state, track_play, track_clock, group_new, group_free, group_step };
	return &table;
}
