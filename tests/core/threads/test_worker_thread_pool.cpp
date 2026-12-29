/**************************************************************************/
/*  test_worker_thread_pool.cpp                                           */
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

TEST_FORCE_LINK(test_worker_thread_pool)

#include "core/object/callable_mp.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/os.h"

namespace TestWorkerThreadPool {

static LocalVector<SafeNumeric<int>> counter;
static SafeFlag exit;

static void static_test(void *p_arg) {
	counter[(uint64_t)p_arg].increment();
	counter[0].add(2);
}
static void static_callable_test() {
	counter[0].sub(2);
}
TEST_CASE("[WorkerThreadPool] Process threads using individual tasks") {
	for (int iterations = 0; iterations < 500; iterations++) {
		const int count = Math::pow(2.0f, Math::random(0.0f, 5.0f));
		const bool low_priority = Math::rand() % 2;

		LocalVector<WorkerThreadPool::TaskID> tasks1;
		LocalVector<WorkerThreadPool::TaskID> tasks2;
		tasks1.resize(count);
		tasks2.resize(count);

		counter.clear();
		counter.resize(count);
		for (int i = 0; i < count; i++) {
			tasks1[i] = WorkerThreadPool::get_singleton()->add_native_task(static_test, (void *)(uintptr_t)i, low_priority);
			tasks2[i] = WorkerThreadPool::get_singleton()->add_task(callable_mp_static(static_callable_test), !low_priority);
		}
		for (int i = 0; i < count; i++) {
			WorkerThreadPool::get_singleton()->wait_for_task_completion(tasks1[i]);
			WorkerThreadPool::get_singleton()->wait_for_task_completion(tasks2[i]);
		}

		bool all_run_once = true;
		for (int i = 0; i < count; i++) {
			//Reduce number of check messages
			all_run_once &= counter[i].get() == 1;
		}
		CHECK(all_run_once);
	}
}

static void static_group_test(void *p_arg, uint32_t p_index) {
	counter[p_index].increment();
	counter[0].add((uintptr_t)p_arg);
}
static void static_callable_group_test(uint32_t p_index) {
	counter[p_index].increment();
	counter[0].sub(2);
}
TEST_CASE("[WorkerThreadPool] Process elements using group tasks") {
	for (int iterations = 0; iterations < 500; iterations++) {
		const int count = Math::pow(2.0f, Math::random(0.0f, 5.0f));
		const int tasks = Math::pow(2.0f, Math::random(0.0f, 5.0f));
		const bool low_priority = Math::rand() % 2;

		counter.clear();
		counter.resize(count);
		WorkerThreadPool::GroupID group1 = WorkerThreadPool::get_singleton()->add_native_group_task(static_group_test, (void *)2, count, tasks, !low_priority);
		WorkerThreadPool::GroupID group2 = WorkerThreadPool::get_singleton()->add_group_task(callable_mp_static(static_callable_group_test), count, tasks, low_priority);
		WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group1);
		WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group2);

		bool all_run_once = true;
		for (int i = 0; i < count; i++) {
			//Reduce number of check messages
			all_run_once &= counter[i].get() == 2;
		}
		CHECK(all_run_once);
	}
}

static void static_test_daemon(void *p_arg) {
	while (!exit.is_set()) {
		counter[0].add(1);
		WorkerThreadPool::get_singleton()->yield();
	}
}

static void static_busy_task(void *p_arg) {
	while (!exit.is_set()) {
		OS::get_singleton()->delay_usec(1);
	}
}

static void static_legit_task(void *p_arg) {
	*((bool *)p_arg) = counter[0].get() > 0;
	counter[1].add(1);
}

TEST_CASE("[WorkerThreadPool] Run a yielding daemon as the only hope for other tasks to run") {
	exit.clear();
	counter.clear();
	counter.resize(2);

	WorkerThreadPool::TaskID daemon_task_id = WorkerThreadPool::get_singleton()->add_native_task(static_test_daemon, nullptr, true);

	int num_threads = WorkerThreadPool::get_singleton()->get_thread_count();

	// Keep all the other threads busy.
	LocalVector<WorkerThreadPool::TaskID> task_ids;
	for (int i = 0; i < num_threads - 1; i++) {
		task_ids.push_back(WorkerThreadPool::get_singleton()->add_native_task(static_busy_task, nullptr, true));
	}

	LocalVector<bool> legit_task_needed_yield;
	int legit_tasks_count = num_threads * 4;
	legit_task_needed_yield.resize(legit_tasks_count);
	for (int i = 0; i < legit_tasks_count; i++) {
		legit_task_needed_yield[i] = false;
		task_ids.push_back(WorkerThreadPool::get_singleton()->add_native_task(static_legit_task, &legit_task_needed_yield[i], i >= legit_tasks_count / 2));
	}

	while (counter[1].get() != legit_tasks_count) {
		OS::get_singleton()->delay_usec(1);
	}

	exit.set();
	for (uint32_t i = 0; i < task_ids.size(); i++) {
		WorkerThreadPool::get_singleton()->wait_for_task_completion(task_ids[i]);
	}
	WorkerThreadPool::get_singleton()->notify_yield_over(daemon_task_id);
	WorkerThreadPool::get_singleton()->wait_for_task_completion(daemon_task_id);

	CHECK_MESSAGE(counter[0].get() > 0, "Daemon task should have looped at least once.");
	CHECK_MESSAGE(counter[1].get() == legit_tasks_count, "All legit tasks should have been able to run.");

	bool all_needed_yield = true;
	for (int i = 0; i < legit_tasks_count; i++) {
		if (!legit_task_needed_yield[i]) {
			all_needed_yield = false;
			break;
		}
	}
	CHECK_MESSAGE(all_needed_yield, "All legit tasks should have needed the daemon yielding to run.");
}

struct PumpWaits {
	WorkerThreadPool *pool = WorkerThreadPool::get_named_pool("PumpWaits", 3);
	SafeFlag busy[3], stop[3], pumping, yielded, go_on, waits, back, small_done, other_runs, other_stop;
	Thread::ID pump_thread = 0, small_thread = 0, other_thread = 0;
	WorkerThreadPool::TaskID awaited = WorkerThreadPool::INVALID_TASK_ID;

	static bool until(const SafeFlag &p_flag, int p_msec) {
		for (int i = 0; i < p_msec && !p_flag.is_set(); i++) {
			OS::get_singleton()->delay_usec(1000);
		}
		return p_flag.is_set();
	}

	static void run_busy(uint64_t p_self, int p_i) {
		PumpWaits *self = (PumpWaits *)p_self;
		self->busy[p_i].set();
		until(self->stop[p_i], 10000);
	}
	static void run_pump(uint64_t p_self) {
		PumpWaits *self = (PumpWaits *)p_self;
		self->pump_thread = Thread::get_caller_id();
		self->pumping.set();
		self->pool->yield();
		self->yielded.set();
		until(self->go_on, 10000);
		self->waits.set();
		self->pool->wait_for_task_completion(self->awaited);
		self->back.set();
	}
	static void run_small(uint64_t p_self) {
		PumpWaits *self = (PumpWaits *)p_self;
		self->small_thread = Thread::get_caller_id();
		self->small_done.set();
	}
	static void run_other(uint64_t p_self) {
		PumpWaits *self = (PumpWaits *)p_self;
		self->other_thread = Thread::get_caller_id();
		self->other_runs.set();
		until(self->other_stop, 10000);
	}
};

TEST_CASE("[WorkerThreadPool] A pump task that worked on another task takes no second pump task") {
	PumpWaits w;
	const uint64_t self = (uint64_t)&w;
	LocalVector<WorkerThreadPool::TaskID> tasks;
	// Both other threads are busy, so the yielding pump has to do the small task.
	for (int i = 0; i < 2; i++) {
		tasks.push_back(w.pool->add_task(callable_mp_static(&PumpWaits::run_busy).bind(self, i), true));
		CHECK(PumpWaits::until(w.busy[i], 5000));
	}
	WorkerThreadPool::TaskID pump = w.pool->add_task(callable_mp_static(&PumpWaits::run_pump).bind(self), true, "", true);
	tasks.push_back(pump);
	CHECK(PumpWaits::until(w.pumping, 5000));
	tasks.push_back(w.pool->add_task(callable_mp_static(&PumpWaits::run_small).bind(self), true));
	CHECK(PumpWaits::until(w.small_done, 5000));
	CHECK_MESSAGE(w.small_thread == w.pump_thread, "The yielding pump works on another task.");
	w.pool->notify_yield_over(pump);
	CHECK(PumpWaits::until(w.yielded, 5000));

	// The pump waits for a task that a thread of the others works on.
	w.stop[0].set();
	w.awaited = w.pool->add_task(callable_mp_static(&PumpWaits::run_busy).bind(self, 2), true);
	CHECK(PumpWaits::until(w.busy[2], 5000));
	w.go_on.set();
	CHECK(PumpWaits::until(w.waits, 5000));
	tasks.push_back(w.pool->add_task(callable_mp_static(&PumpWaits::run_other).bind(self), true, "", true));
	OS::get_singleton()->delay_usec(50000);
	w.stop[2].set();
	CHECK_MESSAGE(PumpWaits::until(w.back, 2000), "The pump goes on when what it waits for is done.");
	CHECK_MESSAGE(PumpWaits::until(w.other_runs, 2000), "The other pump gets a thread.");
	CHECK_MESSAGE(w.other_thread != w.pump_thread, "A thread has one pump task.");

	w.other_stop.set();
	w.stop[1].set();
	for (WorkerThreadPool::TaskID task : tasks) {
		w.pool->wait_for_task_completion(task);
	}
}

// What a renderer does while it is taken down: the languages are gone, the pool is not.
struct LateTasks {
	WorkerThreadPool *pool = nullptr;
	SafeFlag posted, inner_done, outer_done;

	static void inner(void *p_self) {
		((LateTasks *)p_self)->inner_done.set();
	}
	static void outer(void *p_self) {
		LateTasks *self = (LateTasks *)p_self;
		self->pool->add_native_task(&LateTasks::inner, self, false, "Late, from a task");
		self->outer_done.set();
	}
	static void post(void *p_self) {
		LateTasks *self = (LateTasks *)p_self;
		self->pool->add_native_task(&LateTasks::outer, self, true, "Late");
		self->posted.set();
	}
};

TEST_CASE("[WorkerThreadPool] Native tasks still run after the languages are gone") {
	LateTasks late;
	late.pool = memnew(WorkerThreadPool(false));
	late.pool->init(3, 0.4);
	late.pool->exit_languages_threads();

	// Posted from a thread of its own, so that a post that never returns fails the test and does not hang it.
	Thread poster;
	poster.start(&LateTasks::post, &late);
	CHECK_MESSAGE(PumpWaits::until(late.posted, 3000), "A native task can be posted.");
	CHECK_MESSAGE(PumpWaits::until(late.outer_done, 3000), "It runs, and can post another one.");
	CHECK_MESSAGE(PumpWaits::until(late.inner_done, 3000), "That one runs too.");

	late.pool->finish();
	poster.wait_to_finish();
	memdelete(late.pool);
}

TEST_CASE("[WorkerThreadPool] An empty group ends at once after the languages are gone") {
	WorkerThreadPool *pool = memnew(WorkerThreadPool(false));
	pool->init(3, 0.4);
	pool->exit_languages_threads();

	WorkerThreadPool::GroupID group = pool->add_native_group_task([](void *, uint32_t) {}, nullptr, 0, -1, true, "Late and empty");
	CHECK_MESSAGE(pool->is_group_task_completed(group), "It has nothing to wait for.");
	pool->wait_for_group_task_completion(group);

	pool->finish();
	memdelete(pool);
}

// Short groups from many sides at once: from threads of their own and from tasks of the pool, with all numbers of elements around
// the number of threads, both priorities, and a task that waits for each. GODOT_POOL_STRESS_SECONDS runs it longer.
struct ManyGroups {
	WorkerThreadPool *pool = nullptr;
	int threads = 0;
	SafeFlag stop;
	SafeNumeric<uint64_t> groups, wrong;
	SafeNumeric<int> waiting; // Threads of the pool that wait for a group: they do not take other tasks meanwhile.

	struct One {
		ManyGroups *self = nullptr;
		SafeNumeric<uint32_t> seen[80];
		int inner = 0; // The number of elements that post a group themselves.
		uint32_t seed = 0;
	};

	static uint32_t next(uint32_t &r_seed) {
		r_seed ^= r_seed << 13;
		r_seed ^= r_seed >> 17;
		r_seed ^= r_seed << 5;
		return r_seed;
	}

	static void element(void *p_one, uint32_t p_index) {
		One *one = (One *)p_one;
		one->seen[p_index].increment();
		if ((int)p_index < one->inner) {
			// One thread always stays free for the inner groups.
			if (one->self->waiting.increment() < one->self->threads) {
				uint32_t seed = one->seed + p_index * 77 + 1;
				one->self->group(seed, false);
			}
			one->self->waiting.decrement();
		}
	}

	void group(uint32_t &r_seed, bool p_nest) {
		One one;
		one.self = this;
		const int counts[] = { 0, 1, 1, 2, 3, threads - 1, threads, threads + 1, 70 };
		const int elements = counts[next(r_seed) % 9];
		const int tasks[] = { -1, -1, -1, 1, 2, threads * 3 };
		one.inner = p_nest && next(r_seed) % 4 == 0 ? 2 : 0;
		one.seed = next(r_seed);
		// A task that waits for another works on other tasks meanwhile. A low priority one that got an element with an inner group
		// would hold the place this group needs, so inner groups have high priority.
		const bool high = one.inner > 0 || !p_nest || next(r_seed) % 3 != 0;
		WorkerThreadPool::GroupID id = pool->add_native_group_task(&ManyGroups::element, &one, elements, tasks[next(r_seed) % 6], high);
		pool->wait_for_group_task_completion(id);
		for (int i = 0; i < 80; i++) {
			if (one.seen[i].get() != (i < elements ? 1u : 0u)) {
				wrong.increment();
			}
		}
		groups.increment();
	}

	struct Poster {
		ManyGroups *self = nullptr;
		uint32_t seed = 0;
		Thread thread;
	};
	static void small_task(void *p_count) {
		((SafeNumeric<uint32_t> *)p_count)->increment();
	}
	static void awaiting_task(void *p_poster) {
		Poster *poster = (Poster *)p_poster;
		SafeNumeric<uint32_t> count;
		WorkerThreadPool::TaskID task = poster->self->pool->add_native_task(&ManyGroups::small_task, &count, true);
		poster->self->pool->wait_for_task_completion(task);
		if (count.get() != 1) {
			poster->self->wrong.increment();
		}
	}
	static void post(void *p_poster) {
		Poster *poster = (Poster *)p_poster;
		while (!poster->self->stop.is_set()) {
			poster->self->group(poster->seed, true);
			const uint32_t what = next(poster->seed) % 16;
			if (what < 4) {
				WorkerThreadPool::TaskID task = poster->self->pool->add_native_task(&ManyGroups::awaiting_task, poster, what < 2);
				poster->self->pool->wait_for_task_completion(task);
			} else if (what == 4) {
				OS::get_singleton()->delay_usec(200); // The threads go to sleep.
			}
		}
	}
};

TEST_CASE("[WorkerThreadPool] Short groups from many sides all end") {
	const double seconds = MAX(0.5, OS::get_singleton()->get_environment("GODOT_POOL_STRESS_SECONDS").to_float());
	for (int threads : { 2, 3, 4, 8 }) {
		ManyGroups m;
		m.pool = memnew(WorkerThreadPool(false));
		m.threads = threads;
		m.pool->init(threads, 0.3);
		ManyGroups::Poster posters[6];
		for (int i = 0; i < 6; i++) {
			posters[i].self = &m;
			posters[i].seed = 1234567 * (i + 1) + threads;
			posters[i].thread.start(&ManyGroups::post, &posters[i]);
		}
		uint64_t last = 0;
		int still = 0;
		for (int ms = 0; ms < seconds * 1000 && still < 200; ms += 50) {
			OS::get_singleton()->delay_usec(50000);
			const uint64_t groups = m.groups.get();
			still = groups == last ? still + 1 : 0;
			last = groups;
		}
		REQUIRE_MESSAGE(still < 200, "No group has ended for ten seconds.");
		m.stop.set();
		for (ManyGroups::Poster &poster : posters) {
			poster.thread.wait_to_finish();
		}
		CHECK_MESSAGE(m.wrong.get() == 0, "Each element is done once.");
		if (seconds > 0.5) {
			MESSAGE(vformat("%d threads: %d groups", threads, (int64_t)m.groups.get()));
		}
		m.pool->finish();
		memdelete(m.pool);
	}
}

TEST_CASE("[WorkerThreadPool] A group of no tasks still does its elements") {
	SafeNumeric<uint32_t> count;
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	WorkerThreadPool::GroupID group = pool->add_native_group_task([](void *p_count, uint32_t) { ((SafeNumeric<uint32_t> *)p_count)->increment(); }, &count, 3, 0, true);
	for (int ms = 0; ms < 3000 && count.get() < 3; ms++) {
		OS::get_singleton()->delay_usec(1000);
	}
	CHECK(count.get() == 3);
	if (count.get() == 3) {
		pool->wait_for_group_task_completion(group);
	}
}

} // namespace TestWorkerThreadPool
