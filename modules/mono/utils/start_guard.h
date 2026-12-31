/**************************************************************************/
/*  start_guard.h                                                         */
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

#include "core/string/ustring.h"

// Whether a start of the game loads the code compiled ahead of time. A start that dies because of that code would do so every time,
// before the game can show anything or fetch a corrected version. So each start leaves a note until the game says that it is up; a
// note that is still there at the next start is a failed start, and the code is left out for a while:
//   the first failure:           one start without the compiled code, then with it again,
//   each further one in a row:   RETRY_AFTER starts without it, then with it again.
// It is never left out for good, and a start that comes through with the code clears all of it. What does not count: a start whose
// app was sent to the background (that is how a user ends an app; the system may end it there too) or started itself again, a start of
// another installation or version of the app, and one that is still running in another process. If the app comes back from the
// background and gets up all the same, that counts like any other start that does: else a user who looks at another app during each
// slow start would never get the compiled code back.
// This is the rule alone. Where the note is kept, and who asks, is up to the caller.
struct StartGuard {
	static constexpr int RETRY_AFTER = 10;

	String install; // The installation the note belongs to.
	int64_t pid = 0; // The process whose start is under way, 0 if none is.
	bool with_code = true; // Whether that start loads the compiled code.
	int failures = 0; // Failed starts in a row with the compiled code.
	int starts_without = 0; // Starts still to be made without it.
	bool given_back = false; // Not in the note: end(false) has put this start back into starts_without.

	// A note that can't be read is no note: false, and nothing is changed.
	bool parse(const String &p_text) {
		const Vector<String> lines = p_text.split("\n");
		if (lines.size() != 7 || lines[0] != "1" || lines[1].is_empty() || !lines[6].is_empty()) {
			return false;
		}
		for (int i = 2; i < 6; i++) {
			if (!lines[i].is_valid_int() || lines[i].to_int() < 0) {
				return false;
			}
		}
		install = lines[1];
		pid = lines[2].to_int();
		with_code = lines[3].to_int() != 0;
		failures = lines[4].to_int();
		starts_without = MIN(lines[5].to_int(), RETRY_AFTER);
		return true;
	}

	String to_text() const {
		return vformat("1\n%s\n%d\n%d\n%d\n%d\n", install, pid, with_code ? 1 : 0, failures, starts_without);
	}

	// A start begins; *this is the note that was found, or a new one. p_running: the process in it is another one, and alive.
	// Returns whether this start is to be noted: write to_text(), then load the compiled code if with_code says so.
	bool begin(const String &p_install, int64_t p_pid, bool p_running) {
		if (install != p_install) {
			*this = StartGuard();
			install = p_install;
		}
		if (pid != 0 && p_running) {
			// Its note stays. This start does as the other one, and is not watched.
			return false;
		}
		if (pid != 0 && with_code) {
			failures++;
			starts_without = failures == 1 ? 1 : RETRY_AFTER;
		}
		with_code = starts_without == 0;
		if (!with_code) {
			starts_without--; // Counted now: a start that dies without the compiled code too brings the next try with it closer.
		}
		pid = p_pid;
		given_back = false;
		return true;
	}

	// The start is over: the game is up, or (p_up false) the app left the screen or starts itself again, and what happens
	// from here on says nothing, so a start without the compiled code is given back, once. It can still be up after that.
	// Returns whether anything is left to be noted; if not, remove the note.
	bool end(bool p_up) {
		pid = 0;
		if (with_code) {
			if (p_up) {
				failures = 0;
			}
		} else if (given_back == p_up) {
			starts_without += p_up ? -1 : 1;
			given_back = !p_up;
		}
		return failures > 0;
	}

	// The failed starts in a row that this start leaves the compiled code out for, 0 if it loads it.
	int left_out_for() const {
		return with_code ? 0 : failures;
	}
};
