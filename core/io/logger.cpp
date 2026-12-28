/**************************************************************************/
/*  logger.cpp                                                            */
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

#include "logger.h"

#include "core/core_globals.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/object/script_backtrace.h"
#include "core/os/time.h"
#include "core/string/regex.h"
#include "core/templates/rb_set.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <time.h>

#if defined(MINGW_ENABLED) || defined(_MSC_VER)
#define sprintf sprintf_s
#endif

namespace {

struct ReentrancyGuard {
	bool &flag;
	explicit ReentrancyGuard(bool &p_flag) :
			flag(p_flag) {
		flag = true;
	}
	~ReentrancyGuard() {
		flag = false;
	}
};

// Formats local wall-clock time as "[YYYY-MM-DD HH:MM:SS.fff] " (26 ASCII bytes) into a stack buffer with no allocation.
static int format_local_timestamp(char *p_out) {
	using namespace std::chrono;
	const auto ms_since_epoch = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
	time_t secs = static_cast<time_t>(ms_since_epoch / 1000);
	int ms = static_cast<int>(ms_since_epoch % 1000);
	if (ms < 0) {
		ms += 1000;
		secs -= 1;
	}

	struct tm local_tm = {};
#if defined(_WIN32)
	localtime_s(&local_tm, &secs);
#else
	localtime_r(&secs, &local_tm);
#endif

	auto write2 = [](char *p_dst, int p_val) {
		const int v = p_val < 0 ? 0 : (p_val > 99 ? 99 : p_val);
		p_dst[0] = static_cast<char>('0' + v / 10);
		p_dst[1] = static_cast<char>('0' + v % 10);
	};
	auto write3 = [](char *p_dst, int p_val) {
		const int v = p_val < 0 ? 0 : (p_val > 999 ? 999 : p_val);
		p_dst[0] = static_cast<char>('0' + v / 100);
		p_dst[1] = static_cast<char>('0' + (v / 10) % 10);
		p_dst[2] = static_cast<char>('0' + v % 10);
	};
	auto write4 = [&](char *p_dst, int p_val) {
		const int v = p_val < 0 ? 0 : (p_val > 9999 ? 9999 : p_val);
		write2(p_dst, v / 100);
		write2(p_dst + 2, v % 100);
	};

	p_out[0] = '[';
	write4(p_out + 1, local_tm.tm_year + 1900);
	p_out[5] = '-';
	write2(p_out + 6, local_tm.tm_mon + 1);
	p_out[8] = '-';
	write2(p_out + 9, local_tm.tm_mday);
	p_out[11] = ' ';
	write2(p_out + 12, local_tm.tm_hour);
	p_out[14] = ':';
	write2(p_out + 15, local_tm.tm_min);
	p_out[17] = ':';
	write2(p_out + 18, local_tm.tm_sec);
	p_out[20] = '.';
	write3(p_out + 21, ms);
	p_out[24] = ']';
	p_out[25] = ' ';
	p_out[26] = '\0';
	return 26;
}

static thread_local bool rotated_logger_in_write = false;

} // namespace

bool Logger::should_log(bool p_err) {
	return (!p_err || CoreGlobals::print_error_enabled) && (p_err || CoreGlobals::print_line_enabled);
}

void Logger::set_flush_stdout_on_print(bool p_value) {
	_flush_stdout_on_print = p_value;
}

void Logger::log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) {
	if (!should_log(true)) {
		return;
	}

	const char *err_type = error_type_string(p_type);

	const char *err_details;
	if (p_rationale && *p_rationale) {
		err_details = p_rationale;
	} else {
		err_details = p_code;
	}

	logf_error("%s: %s\n", err_type, err_details);
	logf_error("   at: %s (%s:%i)\n", p_function, p_file, p_line);

	for (const Ref<ScriptBacktrace> &backtrace : p_script_backtraces) {
		if (!backtrace->is_empty()) {
			logf_error("%s\n", backtrace->format(3).utf8().get_data());
		}
	}
}

void Logger::logf(const char *p_format, ...) {
	if (!should_log(false)) {
		return;
	}

	va_list argp;
	va_start(argp, p_format);

	logv(p_format, argp, false);

	va_end(argp);
}

void Logger::logf_error(const char *p_format, ...) {
	if (!should_log(true)) {
		return;
	}

	va_list argp;
	va_start(argp, p_format);

	logv(p_format, argp, true);

	va_end(argp);
}

void RotatedFileLogger::clear_old_backups() {
	int max_backups = max_files - 1; // -1 for the current file

	String basename = base_path.get_file().get_basename();
	String extension = base_path.get_extension();

	Ref<DirAccess> da = DirAccess::open(base_path.get_base_dir());
	if (da.is_null()) {
		return;
	}

	da->list_dir_begin();
	String f = da->get_next();
	// backups is a RBSet because it guarantees that iterating on it is done in sorted order.
	// RotatedFileLogger depends on this behavior to delete the oldest log file first.
	RBSet<String> backups;
	while (!f.is_empty()) {
		if (!da->current_is_dir() && f.begins_with(basename) && f.get_extension() == extension && f != base_path.get_file()) {
			backups.insert(f);
		}
		f = da->get_next();
	}
	da->list_dir_end();

	if (backups.size() > max_backups) {
		// since backups are appended with timestamp and Set iterates them in sorted order,
		// first backups are the oldest
		int to_delete = backups.size() - max_backups;
		for (RBSet<String>::Element *E = backups.front(); E && to_delete > 0; E = E->next(), --to_delete) {
			da->remove(E->get());
		}
	}
}

void RotatedFileLogger::rotate_file() {
	file.unref();

	if (FileAccess::exists(base_path)) {
		if (max_files > 1) {
			String timestamp = Time::get_singleton()->get_datetime_string_from_system().replace_char(':', '.');
			String backup_name = base_path.get_basename() + timestamp;
			if (!base_path.get_extension().is_empty()) {
				backup_name += "." + base_path.get_extension();
			}

			Ref<DirAccess> da = DirAccess::open(base_path.get_base_dir());
			if (da.is_valid()) {
				da->copy(base_path, backup_name);
			}
			clear_old_backups();
		}
	} else {
		Ref<DirAccess> da = DirAccess::create(DirAccess::ACCESS_USERDATA);
		if (da.is_valid()) {
			da->make_dir_recursive(base_path.get_base_dir());
		}
	}

	file = FileAccess::open(base_path, FileAccess::WRITE);
	ERR_FAIL_COND_MSG(file.is_null(), "Failed to open log file for writing: " + base_path);
	file->detach_from_objectdb(); // Note: This FileAccess instance will exist longer than ObjectDB, therefore can't be registered in ObjectDB.
}

RotatedFileLogger::RotatedFileLogger(const String &p_base_path, int p_max_files, bool p_timestamp_lines) :
		base_path(p_base_path.simplify_path()),
		max_files(p_max_files > 0 ? p_max_files : 1),
		timestamp_lines(p_timestamp_lines) {
	rotate_file();

	strip_ansi_regex.instantiate();
	strip_ansi_regex->detach_from_objectdb(); // Note: This RegEx instance will exist longer than ObjectDB, therefore can't be registered in ObjectDB.
	strip_ansi_regex->compile("\u001b\\[((?:\\d|;)*)([a-zA-Z])");

#ifdef THREADS_ENABLED
	if (file.is_valid()) {
		writer.start(_writer_thread, this);
	}
#endif
}

RotatedFileLogger::~RotatedFileLogger() {
#ifdef THREADS_ENABLED
	if (writer.is_started()) {
		writer_exit.set();
		writer_wake.post();
		writer.wait_to_finish();
	}
#endif
	write_pending();
}

#ifdef THREADS_ENABLED
void RotatedFileLogger::_writer_thread(void *p_self) {
	Thread::set_name("Log writer");
	ReentrancyGuard guard(rotated_logger_in_write); // A failing write must not log into this file.
	RotatedFileLogger *self = static_cast<RotatedFileLogger *>(p_self);
	while (true) {
		self->writer_wake.wait();
		if (self->writer_exit.is_set()) {
			return; // The destructor writes what is left.
		}
		self->writer_woken.clear(); // Before the lines are taken: a later line wakes the thread again.
		self->write_pending();
	}
}
#endif

void RotatedFileLogger::wake_writer() {
#ifdef THREADS_ENABLED
	if (writer.is_started()) {
		if (writer_woken.set_if_clear()) {
			writer_wake.post();
		}
		return;
	}
#endif
	write_pending();
}

// Writes and flushes all lines stored so far. Must not be called with `log_mutex` held.
void RotatedFileLogger::write_pending() {
	MutexLock file_lock(file_mutex);
	{
		MutexLock lock(log_mutex);
		SWAP(pending, writing);
	}
	if (writing.is_empty() || file.is_null()) {
		return;
	}
	file->store_buffer(writing.ptr(), writing.size());
	file->flush();
	writing.clear(); // Keeps its memory for the next lines.
}

void RotatedFileLogger::store_locked(const char *p_buf, int p_len) {
	const uint32_t from = pending.size();
	pending.resize_uninitialized(from + p_len);
	memcpy(pending.ptr() + from, p_buf, p_len);
}

void RotatedFileLogger::write_formatted_locked(const char *p_buf, int p_len, bool p_stamp_if_line_start) {
	if (p_len <= 0 || file.is_null()) {
		return;
	}

	const char *payload = p_buf;
	int payload_len = p_len;

	if (timestamp_lines && p_stamp_if_line_start && at_line_start) {
		// Preserve leading blank lines (e.g. startup separator, crash banner leading '\n') without stamping an empty line.
		int lead = 0;
		while (lead < payload_len && (payload[lead] == '\n' || payload[lead] == '\r')) {
			lead++;
		}
		if (lead > 0) {
			store_locked(payload, lead);
			payload += lead;
			payload_len -= lead;
		}
		if (payload_len > 0) {
			char ts_buf[32];
			const int ts_len = format_local_timestamp(ts_buf);
			store_locked(ts_buf, ts_len);
		}
	}

	if (payload_len > 0) {
		// Strip ANSI escape codes (such as those inserted by `print_rich()`)
		// before writing to file, as text editors cannot display those
		// correctly. Skip regex/String allocation when no ESC byte is present.
		if (memchr(payload, '\x1b', payload_len) != nullptr) {
			const CharString plain = strip_ansi_regex->sub(String::utf8(payload, payload_len), "", true).utf8();
			store_locked(plain.get_data(), plain.length());
		} else {
			store_locked(payload, payload_len);
		}
	}

	at_line_start = (p_buf[p_len - 1] == '\n');
}

void RotatedFileLogger::write_vformatted_locked(const char *p_format, va_list p_list, bool p_stamp_if_line_start) {
	const int static_buf_size = 512;
	char static_buf[static_buf_size];
	char *buf = static_buf;
	va_list list_copy;
	va_copy(list_copy, p_list);
	int len = vsnprintf(buf, static_buf_size, p_format, p_list);
	if (len >= static_buf_size) {
		buf = (char *)Memory::alloc_static(len + 1);
		vsnprintf(buf, len + 1, p_format, list_copy);
	}
	va_end(list_copy);

	if (len > 0) {
		write_formatted_locked(buf, len, p_stamp_if_line_start);
	}

	if (len >= static_buf_size) {
		Memory::free_static(buf);
	}
}

void RotatedFileLogger::logf_stamped_locked(const char *p_format, ...) {
	va_list argp;
	va_start(argp, p_format);
	write_vformatted_locked(p_format, argp, true);
	va_end(argp);
}

void RotatedFileLogger::logf_continuation_locked(const char *p_format, ...) {
	va_list argp;
	va_start(argp, p_format);
	write_vformatted_locked(p_format, argp, false);
	va_end(argp);
}

void RotatedFileLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	if (!should_log(p_err) || file.is_null() || rotated_logger_in_write) {
		return;
	}

	ReentrancyGuard guard(rotated_logger_in_write);
	bool many = false;
	{
		MutexLock lock(log_mutex);
		write_vformatted_locked(p_format, p_list, true);
		many = pending.size() >= 4096;
	}
	if (p_err) {
		write_pending(); // A crash may follow: the lines are in the file when this returns.
	} else if (_flush_stdout_on_print || many) {
		wake_writer();
	}
}

void RotatedFileLogger::log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) {
	if (!should_log(true) || file.is_null() || rotated_logger_in_write) {
		return;
	}

	ReentrancyGuard guard(rotated_logger_in_write);
	{
		MutexLock lock(log_mutex);

		if (!at_line_start) {
			store_locked("\n", 1);
			at_line_start = true;
		}

		const char *err_type = error_type_string(p_type);
		const char *err_details = (p_rationale && *p_rationale) ? p_rationale : (p_code ? p_code : "");

		logf_stamped_locked("%s: %s\n", err_type, err_details);
		logf_continuation_locked("   at: %s (%s:%i)\n", p_function ? p_function : "", p_file ? p_file : "", p_line);

		for (const Ref<ScriptBacktrace> &backtrace : p_script_backtraces) {
			if (!backtrace->is_empty()) {
				const CharString bt_utf8 = backtrace->format(3).utf8();
				logf_continuation_locked("%s\n", bt_utf8.get_data());
			}
		}
	}

	write_pending(); // A crash may follow: the lines are in the file when this returns.
}

void StdLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	if (!should_log(p_err)) {
		return;
	}

	if (p_err) {
		vfprintf(stderr, p_format, p_list);
	} else {
		vprintf(p_format, p_list);
		if (_flush_stdout_on_print) {
			// Don't always flush when printing stdout to avoid performance
			// issues when `print()` is spammed in release builds.
			fflush(stdout);
		}
	}
}

CompositeLogger::CompositeLogger(const Vector<Logger *> &p_loggers) :
		loggers(p_loggers) {
}

void CompositeLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	if (!should_log(p_err)) {
		return;
	}

	for (int i = 0; i < loggers.size(); ++i) {
		va_list list_copy;
		va_copy(list_copy, p_list);
		loggers[i]->logv(p_format, list_copy, p_err);
		va_end(list_copy);
	}
}

void CompositeLogger::log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) {
	if (!should_log(true)) {
		return;
	}

	for (int i = 0; i < loggers.size(); ++i) {
		loggers[i]->log_error(p_function, p_file, p_line, p_code, p_rationale, p_editor_notify, p_type, p_script_backtraces);
	}
}

void CompositeLogger::add_logger(Logger *p_logger) {
	loggers.push_back(p_logger);
}

CompositeLogger::~CompositeLogger() {
	for (int i = 0; i < loggers.size(); ++i) {
		memdelete(loggers[i]);
	}
}
