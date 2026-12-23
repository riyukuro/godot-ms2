/**************************************************************************/
/*  crash_record_linuxbsd.h                                                 */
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

// The release build's crash handler. A debug build prints a backtrace with names (crash_handler_linuxbsd.cpp); a release
// build has no symbols and the players who run it have no terminal, so it writes the addresses to a small file instead:
// the signal, the registers and the stack of the thread that crashed, with the build id of each library in it. The names
// come later, from the symbol file kept with the engine release.
//
// Nothing happens before a crash but the calls below. In the handler, only system calls and reads of memory that
// /proc/self/maps shows as readable: no allocation, no lock, no library function that may need one.

#if !defined(DEBUG_ENABLED) && defined(__linux__) && defined(__x86_64__)
#define CRASH_RECORD_ENABLED

namespace CrashRecord {

// Installs the handler and the main thread's signal stack. To be called before the .NET runtime starts: the runtime then
// takes the signals first and hands on those that are not from C# code. p_version is kept, not copied.
void initialize(const char *p_version);
// The folder for crash-<process id>.txt. No file is written before this call.
void set_folder(const char *p_folder);
// No more files; the signals still end the process as they would without a handler.
void disable();

// A signal stack for the calling thread, so that a stack overflow can be recorded too.
void thread_enter();
void thread_exit();

} // namespace CrashRecord

#endif
