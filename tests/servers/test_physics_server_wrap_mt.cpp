/**************************************************************************/
/*  test_skeleton_3d.cpp                                                  */
/*  test_physics_server_wrap_mt.cpp                                       */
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

TEST_FORCE_LINK(test_physics_server_wrap_mt)

#include "core/config/engine.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/os.h"
#include "core/os/thread.h"
#include "core/templates/safe_refcount.h"

#ifndef PHYSICS_2D_DISABLED
#include "servers/physics_2d/physics_server_2d_dummy.h"
#include "servers/physics_2d/physics_server_2d_wrap_mt.h"
#endif // PHYSICS_2D_DISABLED

#ifndef PHYSICS_3D_DISABLED
#include "servers/physics_3d/physics_server_3d_dummy.h"
#include "servers/physics_3d/physics_server_3d_wrap_mt.h"
#endif // PHYSICS_3D_DISABLED

namespace TestPhysicsServerWrapMT {

static void nothing(void *) {}

template <typename Wrap>
static void call_from_outside(void *p_wrap) {
	static_cast<Wrap *>(p_wrap)->set_active(true);
}

// One physics frame after the other as the main loop runs them. While the server is in sync the main thread's calls run at
// once, but those of another thread wait: the pump wakes up for them and may not run them yet. The step that follows must
// still come, and with it all of them.
template <typename Counting, typename Wrap>
void steps_after_calls_in_sync() {
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	WorkerThreadPool::TaskID before = pool->add_native_task(&nothing, nullptr);
	pool->wait_for_task_completion(before);

	Counting *server = memnew(Counting);
	Wrap *wrap = memnew(Wrap(server, true));
	wrap->init(); // The pump task, the next one after `before`.

	int late = 0;
	for (int i = 1; i <= 30 && !late; i++) {
		wrap->sync();
		wrap->flush_queries();
		OS::get_singleton()->delay_usec(2000); // As the scripts' part of the frame takes: the pump has gone to sleep.
		Thread other;
		other.start(&call_from_outside<Wrap>, wrap);
		other.wait_to_finish();
		OS::get_singleton()->delay_usec(2000); // It wakes up, and must leave the call.
		wrap->end_sync();
		wrap->step(1);
		for (int ms = 0; ms < 2000 && server->steps.get() < i; ms++) {
			OS::get_singleton()->delay_usec(1000);
		}
		if (server->steps.get() < i) {
			late = i;
			pool->notify_yield_over(before + 1); // So that the test ends.
		}
	}
	CHECK_MESSAGE(late == 0, "The step of a frame with such a call never ran.");
	wrap->end_sync();
	wrap->finish();
	CHECK(server->active_calls.get() == server->steps.get());
	memdelete(wrap); // With the server.
}

#ifndef PHYSICS_3D_DISABLED
class CountingServer3D : public PhysicsServer3DDummy {
	GDSOFTCLASS(CountingServer3D, PhysicsServer3DDummy);

public:
	SafeNumeric<int> steps;
	SafeNumeric<int> active_calls;
	virtual void set_active(bool p_active) override { active_calls.increment(); }
	virtual void step(real_t p_step) override { steps.increment(); }
};

TEST_CASE("[PhysicsServer3D] On its own thread, a call from another one while it is in sync does not stop it") {
	steps_after_calls_in_sync<CountingServer3D, PhysicsServer3DWrapMT>();
}
#endif // PHYSICS_3D_DISABLED

#ifndef PHYSICS_2D_DISABLED
class CountingServer2D : public PhysicsServer2DDummy {
	GDSOFTCLASS(CountingServer2D, PhysicsServer2DDummy);

public:
	SafeNumeric<int> steps;
	SafeNumeric<int> active_calls;
	virtual void set_active(bool p_active) override { active_calls.increment(); }
	virtual void step(real_t p_step) override { steps.increment(); }
};

TEST_CASE("[PhysicsServer2D] On its own thread, a call from another one while it is in sync does not stop it") {
	steps_after_calls_in_sync<CountingServer2D, PhysicsServer2DWrapMT>();
}
#endif // PHYSICS_2D_DISABLED

} // namespace TestPhysicsServerWrapMT
