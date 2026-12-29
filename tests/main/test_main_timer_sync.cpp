/**************************************************************************/
/*  test_main_timer_sync.cpp                                              */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_main_timer_sync)

#include "core/config/engine.h"
#include "core/os/os.h"
#include "main/main_timer_sync.h"

namespace TestMainTimerSync {

// The main loop's clock with frames of a given rate. The clock is read a little early or late each time, and now and then
// 1.5 ms late, as when the graphics driver holds a frame.
struct Frames {
	MainTimerSync sync;
	uint64_t now = 1000000;
	double due = 1000000;
	int64_t frame = 0;
	double given = 0; // What the game got, in seconds.
	double taken = 0; // What went by.
	double longest = 0;
	double uneven = 0; // The largest difference between a step and the frame's length (ms).

	const bool smoothing = OS::get_singleton()->is_delta_smoothing_enabled();
	const double jitter_fix = Engine::get_singleton()->get_physics_jitter_fix();
	const int max_fps = Engine::get_singleton()->get_max_fps();

	void one(double p_usec) {
		due += p_usec;
		const int64_t noise = (frame * 7919) % 241 - 120 + (frame % 335 == 134 ? 1500 : 0);
		const uint64_t before = now;
		now = MAX((uint64_t)(due + noise), now + 200);
		++frame;
		sync.set_cpu_ticks_usec(now);
		const double step = sync.advance(1.0 / 60, 60).process_step;
		given += step;
		taken += (now - before) / 1000000.0;
		longest = MAX(longest, step);
		uneven = MAX(uneven, Math::abs(step * 1000 - p_usec / 1000));
	}

	void run(double p_hz, double p_seconds) {
		longest = 0;
		uneven = 0;
		for (int64_t left = p_hz * p_seconds; left > 0; --left) {
			one(1000000 / p_hz);
		}
	}

	Frames() {
		OS::get_singleton()->set_delta_smoothing(true);
		Engine::get_singleton()->set_physics_jitter_fix(0); // Else the steps follow the physics ticks, too.
		Engine::get_singleton()->set_max_fps(0);
		sync.init(now);
		sync.set_fixed_fps(-1); // As the main loop does.
	}
	~Frames() {
		OS::get_singleton()->set_delta_smoothing(smoothing);
		Engine::get_singleton()->set_physics_jitter_fix(jitter_fix);
		Engine::get_singleton()->set_max_fps(max_fps);
	}
};

TEST_CASE("[SceneTree][MainTimerSync] Smoothing learns the rate again when the frame limit changes") {
	Frames f;
	f.run(144, 10);
	Engine::get_singleton()->set_max_fps(60);
	f.run(60, 10);
	f.run(60, 5);
	CHECK_MESSAGE(f.uneven < 0.3, "Even at the limit.");

	// A limit that is lifted lets a few frames through at once.
	Engine::get_singleton()->set_max_fps(120);
	for (double usec : { 1470.0, 4620.0, 1040.0, 2620.0, 3740.0 }) {
		f.one(usec);
	}
	f.run(120, 5);
	f.run(120, 5);
	CHECK_MESSAGE(f.uneven < 0.3, "Even at a limit it had not seen.");

	Engine::get_singleton()->set_max_fps(30);
	f.run(30, 10);
	Engine::get_singleton()->set_max_fps(120);
	f.run(120, 0.6);
	f.run(120, 3);
	CHECK_MESSAGE(f.uneven < 0.3, "Back from the background's limit it knows the rate at once.");
}

TEST_CASE("[SceneTree][MainTimerSync] Smoothing learns the rate again on a faster and on a slower screen") {
	Frames f;
	f.run(60, 40);
	f.run(144, 10);
	CHECK_MESSAGE(Math::abs(f.given - f.taken) < 0.02, "The game does not run ahead while the change is not noticed.");
	f.run(144, 25);
	CHECK_MESSAGE(f.uneven < 0.3, "Even on the faster screen.");
	f.run(75, 45);
	f.run(75, 15);
	CHECK_MESSAGE(f.uneven < 0.3, "Even on the slower screen.");
	CHECK(Math::abs(f.given - f.taken) < 0.02);
}

TEST_CASE("[SceneTree][MainTimerSync] The smoothed steps stay with the clock") {
	// 138 then 144: a screen with a variable refresh rate. The others: rates that are no whole number.
	for (double hz : { 144.0, 60.5, 144.4, 165.45, 59.94, 143.86 }) {
		Frames f;
		f.run(hz == 144.0 ? 138 : hz, 40);
		f.run(hz, 120);
		CHECK_MESSAGE(Math::abs(f.given - f.taken) < 0.02, vformat("%f Hz: %f s given, %f s taken", hz, f.given, f.taken));
		CHECK_MESSAGE(f.longest < 1.5 / hz, vformat("%f Hz: a step of %f s", hz, f.longest));
	}
}

} // namespace TestMainTimerSync
