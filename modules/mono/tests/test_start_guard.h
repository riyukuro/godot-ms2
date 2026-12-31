/**************************************************************************/
/*  test_start_guard.h                                                    */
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

#include "../utils/start_guard.h"

#include "tests/test_macros.h"

namespace TestStartGuard {

enum End {
	UP, // The game reports that it is up.
	DIES,
	BACKGROUND, // Sent to the background, then ended.
	COMES_BACK, // Sent to the background twice, then up all the same.
};

// The note between two starts, as the caller keeps it.
struct Phone {
	String note;
	int64_t next_pid = 100;

	// One start from beginning to end; returns whether it loads the compiled code.
	bool start(End p_end, const String &p_install = "/data/app/one") {
		StartGuard guard;
		guard.parse(note);
		REQUIRE(guard.begin(p_install, next_pid++, false));
		note = guard.to_text();
		if (p_end == COMES_BACK) {
			guard.end(false);
			guard.end(false);
		}
		if (p_end != DIES) {
			note = guard.end(p_end != BACKGROUND) ? guard.to_text() : String();
		}
		return guard.with_code;
	}
};

TEST_CASE("[Mono][StartGuard] A start that comes through leaves nothing") {
	Phone phone;
	for (int i = 0; i < 3; i++) {
		CHECK(phone.start(UP));
		CHECK(phone.note.is_empty());
	}
}

TEST_CASE("[Mono][StartGuard] One failed start costs one start without the compiled code") {
	Phone phone;
	CHECK(phone.start(DIES));
	CHECK_FALSE(phone.start(UP));
	CHECK(phone.start(UP));
	CHECK(phone.note.is_empty());
	CHECK(phone.start(DIES)); // Counted from the beginning again.
	CHECK_FALSE(phone.start(UP));
	CHECK(phone.start(UP));
}

TEST_CASE("[Mono][StartGuard] Code that always kills the start is tried again now and then") {
	Phone phone;
	int with_code = 0;
	for (int i = 0; i < 2 + 1 + 5 * (StartGuard::RETRY_AFTER + 1); i++) {
		Phone copy = phone;
		const bool with = copy.start(UP); // What the start will load decides how it ends.
		CHECK(phone.start(with ? DIES : UP) == with);
		with_code += with ? 1 : 0;
	}
	CHECK(with_code == 2 + 5);
}

TEST_CASE("[Mono][StartGuard] Starts that die without the compiled code too do not keep it out") {
	Phone phone;
	CHECK(phone.start(DIES));
	CHECK_FALSE(phone.start(DIES));
	CHECK(phone.start(DIES));
	for (int i = 0; i < StartGuard::RETRY_AFTER; i++) {
		CHECK_FALSE(phone.start(DIES));
	}
	CHECK(phone.start(UP));
	CHECK(phone.note.is_empty());
}

TEST_CASE("[Mono][StartGuard] Leaving the app during the start does not count") {
	Phone phone;
	for (int i = 0; i < 20; i++) {
		CHECK(phone.start(BACKGROUND));
		CHECK(phone.note.is_empty());
	}
	// Nor does it forgive a failure.
	CHECK(phone.start(DIES));
	CHECK_FALSE(phone.start(BACKGROUND));
	CHECK_FALSE(phone.start(UP));
	CHECK(phone.start(BACKGROUND));
	CHECK(phone.start(DIES));
	CHECK_FALSE(phone.start(UP));
	CHECK_FALSE(phone.start(UP));
}

TEST_CASE("[Mono][StartGuard] A start that comes back from the background and gets up counts as up") {
	Phone phone;
	CHECK(phone.start(DIES));
	CHECK_FALSE(phone.start(COMES_BACK)); // The one start without the code: used up.
	CHECK(phone.start(COMES_BACK)); // Clears the failure.
	CHECK(phone.note.is_empty());

	// Leaving more than once gives one start back, not more.
	CHECK(phone.start(DIES));
	StartGuard guard;
	REQUIRE(guard.parse(phone.note));
	REQUIRE(guard.begin("/data/app/one", 50, false));
	guard.end(false);
	guard.end(false);
	CHECK(guard.starts_without == 1);
	guard.end(true);
	CHECK(guard.starts_without == 0);
}

TEST_CASE("[Mono][StartGuard] A start without the compiled code that starts itself again stays without it") {
	Phone phone;
	CHECK(phone.start(DIES));
	CHECK_FALSE(phone.start(BACKGROUND)); // The first instance ends for the second one.
	CHECK_FALSE(phone.start(UP));
	CHECK(phone.start(DIES));
	for (int i = 0; i < StartGuard::RETRY_AFTER; i++) {
		CHECK_FALSE(phone.start(BACKGROUND));
		CHECK_FALSE(phone.start(UP));
	}
	CHECK(phone.start(UP));
}

TEST_CASE("[Mono][StartGuard] A start without the compiled code can say how many failed") {
	StartGuard guard;
	int64_t pid = 100;
	guard.begin("/data/app/one", pid++, false);
	CHECK(guard.left_out_for() == 0);
	guard.begin("/data/app/one", pid++, false); // The one before died.
	CHECK(guard.left_out_for() == 1);
	guard.end(true);
	CHECK(guard.left_out_for() == 1); // Also once it is up.
	guard.begin("/data/app/one", pid++, false);
	CHECK(guard.left_out_for() == 0); // Loads it again, though the failure is not forgotten yet.
	for (int i = 0; i < StartGuard::RETRY_AFTER; i++) {
		guard.begin("/data/app/one", pid++, false);
		CHECK(guard.left_out_for() == 2);
		guard.end(true);
	}
	guard.begin("/data/app/one", pid++, false);
	CHECK(guard.left_out_for() == 0);
	guard.end(true);
	CHECK(guard.failures == 0);
}

TEST_CASE("[Mono][StartGuard] An update or a new installation starts afresh") {
	Phone phone;
	CHECK(phone.start(DIES));
	CHECK(phone.start(DIES, "/data/app/two"));
	CHECK_FALSE(phone.start(UP, "/data/app/two"));
	CHECK(phone.start(UP, "/data/app/two"));
}

TEST_CASE("[Mono][StartGuard] A start that is running in another process is left alone") {
	StartGuard first;
	REQUIRE(first.begin("/data/app/one", 100, false));
	StartGuard second;
	REQUIRE(second.parse(first.to_text()));
	CHECK_FALSE(second.begin("/data/app/one", 200, true));
	CHECK(second.with_code);
	CHECK(second.pid == 100);
}

TEST_CASE("[Mono][StartGuard] A note that can't be read is none") {
	const char *notes[] = { "", "1", "1\n\n5\n1\n0\n0\n", "2\n/data/app/one\n5\n1\n0\n0\n", "1\n/data/app/one\n5\n1\n0\n", "1\n/data/app/one\nx\n1\n0\n0\n", "1\n/data/app/one\n5\n1\n-1\n0\n" };
	for (const char *note : notes) {
		StartGuard guard;
		CHECK_FALSE(guard.parse(note));
		CHECK(guard.begin("/data/app/one", 100, false));
		CHECK(guard.with_code);
	}
	StartGuard guard;
	REQUIRE(guard.parse("1\n/data/app/one\n5\n1\n1\n99999\n"));
	CHECK(guard.starts_without == StartGuard::RETRY_AFTER); // A damaged number does not keep the code out for good.
}

} // namespace TestStartGuard
