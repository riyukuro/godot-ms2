/**************************************************************************/
/*  crash_record_windows.h                                                  */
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

// The release build's crash handler on Windows, the counterpart of crash_record_linuxbsd.h (see there for the why). It is
// the process's filter for unhandled exceptions, so it runs only when nothing else takes an exception, and it hands on to
// the next filter: the exit code and the entry in the event log stay as they are. It writes with kernel calls alone.
// A fault in native code that C# code has called is recorded before that, because the .NET runtime ends the process for it.
// What ends the process without an exception that can be filtered (heap corruption, a fail-fast) leaves no record here;
// the event log names those.

#if !defined(DEBUG_ENABLED) && defined(_WIN64) && defined(__x86_64__)
#define CRASH_RECORD_ENABLED

namespace CrashRecord {

// To be called before the .NET runtime starts: the runtime then takes exceptions first and hands on those that are not
// from C# code. p_version is kept, not copied.
void initialize(const char *p_version);
// The folder for crash-<process id>.txt. No file is written before this call.
void set_folder(const wchar_t *p_folder);
void disable();

// Keeps a piece of the calling thread's stack back, so that a stack overflow can be recorded too.
void thread_enter();

} // namespace CrashRecord

#endif
