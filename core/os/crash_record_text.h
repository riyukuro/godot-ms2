/**************************************************************************/
/*  crash_record_text.h                                                     */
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

#include <cstddef>
#include <cstdint>

// The text of a release build's crash record (crash_record_linuxbsd.h, crash_record_windows.h). It is written from inside
// the crash, so there is no allocation, no lock and no call but the one that writes.
class CrashRecordText {
	bool (*write)(const char *p_text, size_t p_size);
	char buffer[4096] = {};
	size_t size = 0;

public:
	constexpr CrashRecordText(bool (*p_write)(const char *p_text, size_t p_size)) :
			write(p_write) {}

	void flush() {
		if (size) {
			write(buffer, size);
			size = 0;
		}
	}

	void put_char(char p_char) {
		if (size == sizeof(buffer)) {
			flush();
		}
		buffer[size++] = p_char;
	}

	void put(const char *p_text) {
		while (*p_text) {
			put_char(*p_text++);
		}
	}

	void put_dec(uint64_t p_value, int p_digits = 1) {
		char digits[20];
		int n = 0;
		do {
			digits[n++] = '0' + p_value % 10;
			p_value /= 10;
		} while (p_value || n < p_digits);
		while (n) {
			put_char(digits[--n]);
		}
	}

	void put_hex(uint64_t p_value, int p_digits = 1) {
		char digits[16];
		int n = 0;
		do {
			digits[n++] = "0123456789abcdef"[p_value & 15];
			p_value >>= 4;
		} while (p_value || n < p_digits);
		while (n) {
			put_char(digits[--n]);
		}
	}

	// Seconds since 1970 as "2026-01-31 12:34:56 UTC".
	void put_time(int64_t p_seconds) {
		const int64_t days = p_seconds / 86400, rest = p_seconds % 86400;
		// The date by eras of 400 years that start in March.
		const int64_t shifted = days + 719468;
		const int64_t era = shifted / 146097, day_of_era = shifted % 146097;
		const int64_t year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
		const int64_t day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
		const int64_t m = (5 * day_of_year + 2) / 153;
		const int64_t month = m < 10 ? m + 3 : m - 9;
		put_dec(year_of_era + era * 400 + (month <= 2), 4);
		put("-");
		put_dec(month, 2);
		put("-");
		put_dec(day_of_year - (153 * m + 2) / 5 + 1, 2);
		put(" ");
		put_dec(rest / 3600, 2);
		put(":");
		put_dec(rest / 60 % 60, 2);
		put(":");
		put_dec(rest % 60, 2);
		put(" UTC");
	}

	// Whether a value that is no address can be a piece of a text the program worked on.
	static bool may_be_text(uint64_t p_value) {
		int letters = 0;
		for (int i = 0; i < 64; i += 8) {
			const uint8_t c = p_value >> i;
			letters += c >= ' ' && c < 127;
		}
		return letters >= 3;
	}

	// Whether the eight bytes of code before a return address end with a call: E8, or FF /2 with any operand.
	static bool ends_with_call(const uint8_t *p_code) {
		if (p_code[3] == 0xe8) {
			return true;
		}
		for (int n = 2; n <= 7; n++) {
			if (p_code[8 - n] == 0xff && ((p_code[9 - n] >> 3) & 7) == 2) {
				return true;
			}
		}
		return false;
	}
};
