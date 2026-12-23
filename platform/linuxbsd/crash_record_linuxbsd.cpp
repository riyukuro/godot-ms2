/**************************************************************************/
/*  crash_record_linuxbsd.cpp                                               */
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

#include "crash_record_linuxbsd.h"

#ifdef CRASH_RECORD_ENABLED

#include "core/os/crash_record_text.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <ctime>

namespace CrashRecord {

static const int SIGNALS[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGTRAP, SIGABRT };
static constexpr size_t STACK_SIZE = 64 * 1024; // The .NET runtime's handler runs on it as well, before this one.
static constexpr size_t GUARD_SIZE = 4096;

static const char *version = "";
static char record_path[4096];
static pid_t process = 0;
static std::atomic<bool> enabled = false;
static std::atomic<pid_t> writer = 0; // The thread that writes the record.
static std::atomic<bool> written = false;

static thread_local void *signal_stack = nullptr;

static int out_fd = -1;

static bool write_text(const char *p_text, size_t p_size) {
	while (p_size) {
		const ssize_t n = write(out_fd, p_text, p_size);
		if (n > 0) {
			p_text += n;
			p_size -= n;
		} else if (n == 0 || errno != EINTR) {
			return false;
		}
	}
	return true;
}

static CrashRecordText out(write_text);

// ---- The memory map. ----

struct Module {
	char name[96]; // The file's name without its folder.
	uint64_t path_hash;
	uintptr_t base; // Where the start of the file is mapped, 0 when it is not.
	uintptr_t bias; // What the file's own addresses are moved by.
	uintptr_t unwind; // .eh_frame_hdr, or 0.
	uint8_t build_id[32];
	uint8_t build_id_size;
	bool code, read, used;
};

struct Map {
	uintptr_t start, end;
	int16_t module; // -1: no file.
	bool readable, executable;
};

static constexpr int MAX_MODULES = 2048;
static constexpr int MAX_MAPS = 65536;
static Module modules[MAX_MODULES];
static Map maps[MAX_MAPS];
static int module_count = 0, map_count = 0;

static uintptr_t parse_hex(const char *&p_text) {
	uintptr_t value = 0;
	for (;; p_text++) {
		const char c = *p_text;
		if (c >= '0' && c <= '9') {
			value = value * 16 + (c - '0');
		} else if (c >= 'a' && c <= 'f') {
			value = value * 16 + (c - 'a' + 10);
		} else {
			return value;
		}
	}
}

// "start-end perms offset device inode   path"
static void add_map(const char *p_line) {
	if (map_count == MAX_MAPS) {
		return;
	}
	Map &map = maps[map_count];
	map.start = parse_hex(p_line);
	if (*p_line++ != '-') {
		return;
	}
	map.end = parse_hex(p_line);
	if (*p_line++ != ' ') {
		return;
	}
	map.readable = p_line[0] == 'r';
	map.executable = p_line[2] == 'x';
	map.module = -1;
	p_line += 5;
	const uintptr_t offset = parse_hex(p_line);
	for (int fields = 0; fields < 3 && *p_line; p_line++) { // Up to the inode's end.
		fields += *p_line == ' ';
	}
	while (*p_line == ' ') {
		p_line++;
	}
	map_count++;

	const bool vdso = strcmp(p_line, "[vdso]") == 0;
	if (strncmp(p_line, "/dev/", 5) == 0 || (strncmp(p_line, "[v", 2) == 0 && !vdso)) {
		map.readable = false; // A device's or the kernel's memory: a read can have an effect or fail.
		return;
	}
	if ((*p_line != '/' && !vdso) || strncmp(p_line, "/memfd:", 7) == 0) { // The .NET runtime keeps the code it makes in a memfd.
		return;
	}
	uint64_t hash = 14695981039346656037u;
	const char *name = p_line;
	for (const char *c = p_line; *c; c++) {
		hash = (hash ^ (uint8_t)*c) * 1099511628211u;
		if (*c == '/') {
			name = c + 1;
		}
	}
	int found = -1;
	for (int i = module_count - 1; i >= 0 && i >= module_count - 8; i--) { // A library's parts follow each other.
		if (modules[i].path_hash == hash) {
			found = i;
			break;
		}
	}
	if (found < 0) {
		if (module_count == MAX_MODULES) {
			return;
		}
		found = module_count++;
		Module &module = modules[found];
		module.path_hash = hash;
		size_t n = 0;
		for (; name[n] && n < sizeof(module.name) - 1; n++) {
			module.name[n] = name[n] > ' ' && name[n] < 127 && name[n] != '(' && name[n] != ')' ? name[n] : '_';
		}
		module.name[n] = 0;
	}
	if (offset == 0 && modules[found].base == 0) {
		modules[found].base = map.start;
	}
	modules[found].code |= map.executable;
	map.module = found;
}

static void read_maps() {
	static char buffer[4096];
	static char line[4096 + 128];
	const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return;
	}
	size_t length = 0;
	for (;;) {
		const ssize_t n = read(fd, buffer, sizeof(buffer));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			break;
		}
		for (ssize_t i = 0; i < n; i++) {
			if (buffer[i] == '\n') {
				line[length] = 0;
				add_map(line);
				length = 0;
			} else if (length < sizeof(line) - 1) {
				line[length++] = buffer[i];
			}
		}
	}
	close(fd);
}

static const Map *find_map(uintptr_t p_address) {
	int low = 0, high = map_count;
	while (low < high) {
		const int middle = (low + high) / 2;
		if (maps[middle].end <= p_address) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}
	return low < map_count && maps[low].start <= p_address ? &maps[low] : nullptr;
}

template <typename T>
static bool read_memory(uintptr_t p_address, T &r_value) {
	const Map *map = find_map(p_address);
	if (!map || !map->readable || map->end - p_address < sizeof(T)) {
		return false;
	}
	memcpy(&r_value, (const void *)p_address, sizeof(T));
	return true;
}

// Reads a file's header in memory: where it is loaded, its unwind table and its build id.
static void read_module(Module &p_module) {
	if (p_module.read) {
		return;
	}
	p_module.read = true;
	p_module.bias = p_module.base; // For a file of another kind, such as a library of the .NET runtime's.
	uint32_t magic = 0;
	uint64_t headers = 0;
	uint16_t count = 0;
	if (!p_module.base || !read_memory(p_module.base, magic) || magic != 0x464c457f ||
			!read_memory(p_module.base + 0x20, headers) || !read_memory(p_module.base + 0x38, count)) {
		return;
	}
	struct Header {
		uint32_t type, flags;
		uint64_t offset, address, physical, file_size, memory_size, align;
	} header;
	uintptr_t unwind = 0;
	for (int pass = 0; pass < 2; pass++) { // The first loaded part gives the bias, which the other addresses need.
		for (int i = 0; i < count; i++) {
			if (!read_memory(p_module.base + headers + i * sizeof(Header), header)) {
				return;
			}
			if (pass == 0 && header.type == 1) { // PT_LOAD
				p_module.bias = p_module.base - (header.address - header.offset);
				break;
			}
			if (pass == 1 && header.type == 0x6474e550) { // PT_GNU_EH_FRAME
				unwind = p_module.bias + header.address;
			}
			if (pass == 1 && header.type == 4) { // PT_NOTE
				uintptr_t note = p_module.bias + header.address;
				const uintptr_t end = note + header.memory_size;
				uint32_t sizes[3];
				while (note + sizeof(sizes) <= end && read_memory(note, sizes)) {
					uint32_t owner = 0;
					const uintptr_t data = note + sizeof(sizes) + ((sizes[0] + 3) & ~3u);
					if (sizes[2] == 3 && sizes[0] == 4 && read_memory(note + sizeof(sizes), owner) && owner == 0x00554e47) { // NT_GNU_BUILD_ID, "GNU"
						for (uint32_t b = 0; b < sizes[1] && b < sizeof(p_module.build_id); b++) {
							if (read_memory(data + b, p_module.build_id[b])) {
								p_module.build_id_size = b + 1;
							}
						}
					}
					note = data + ((sizes[1] + 3) & ~3u);
				}
			}
		}
	}
	p_module.unwind = unwind;
}

static Module *module_of(uintptr_t p_address) {
	const Map *map = find_map(p_address);
	if (!map || map->module < 0) {
		return nullptr;
	}
	Module &module = modules[map->module];
	read_module(module);
	return &module;
}

static bool is_code(uintptr_t p_address) {
	const Map *map = find_map(p_address);
	return map && map->executable;
}

// ---- The stack, by the call frame information every library carries for C++ exceptions. ----

enum { DWARF_RBP = 6, DWARF_RSP = 7, DWARF_PC = 16, DWARF_COUNT = 17 };

struct Registers {
	uint64_t value[DWARF_COUNT];
	uint32_t known; // One bit for each.
};

struct Rule {
	enum Kind : uint8_t { SAME, UNDEFINED, OFFSET, VALUE_OFFSET, REGISTER, EXPRESSION, VALUE_EXPRESSION } kind;
	int64_t value; // Offset, register, or address of the expression.
	uint32_t size; // Of the expression.
};

struct Row {
	Rule rules[DWARF_COUNT];
	Rule cfa; // OFFSET (from cfa_register) or EXPRESSION.
	uint64_t cfa_register;
};

// Reads the tables; a read outside of the mapped memory ends the walk.
struct Reader {
	uintptr_t at;
	bool ok = true;

	template <typename T>
	T get() {
		T value = 0;
		ok = ok && read_memory(at, value);
		at += sizeof(T);
		return ok ? value : T(0);
	}
	uint64_t uleb() {
		uint64_t value = 0;
		for (int shift = 0; ok; shift += 7) {
			const uint8_t b = get<uint8_t>();
			if (shift < 64) {
				value |= uint64_t(b & 127) << shift;
			}
			if (!(b & 128)) {
				break;
			}
		}
		return value;
	}
	int64_t sleb() {
		uint64_t value = 0;
		int shift = 0;
		while (ok) {
			const uint8_t b = get<uint8_t>();
			if (shift < 64) {
				value |= uint64_t(b & 127) << shift;
			}
			shift += 7;
			if (!(b & 128)) {
				if (shift < 64 && (b & 64)) {
					value |= ~uint64_t(0) << shift;
				}
				break;
			}
		}
		return value;
	}
	// DW_EH_PE_*: absolute or relative to its own place, not indirect.
	uint64_t pointer(uint8_t p_encoding) {
		const uint64_t place = (p_encoding & 0x70) == 0x10 ? at : 0;
		ok = ok && ((p_encoding & 0x70) == 0 || (p_encoding & 0x70) == 0x10);
		switch (p_encoding & 15) {
			case 0x0:
			case 0x4:
			case 0xc:
				return place + get<uint64_t>();
			case 0x1:
				return place + uleb();
			case 0x2:
				return place + get<uint16_t>();
			case 0x3:
				return place + get<uint32_t>();
			case 0x9:
				return place + sleb();
			case 0xa:
				return place + get<int16_t>();
			case 0xb:
				return place + get<int32_t>();
		}
		ok = false;
		return 0;
	}
};

static bool evaluate(const Rule &p_rule, const Registers &p_registers, const uint64_t *p_initial, uint64_t &r_value) {
	uint64_t stack[16] = {};
	int n = 0;
	if (p_initial) {
		stack[n++] = *p_initial;
	}
	Reader r{ uintptr_t(p_rule.value) };
	const uintptr_t end = r.at + p_rule.size;
	while (r.ok && r.at < end) {
		const uint8_t op = r.get<uint8_t>();
		if (n >= 15) {
			return false;
		}
		if (op >= 0x30 && op <= 0x4f) { // DW_OP_lit
			stack[n++] = op - 0x30;
			continue;
		}
		if (op >= 0x70 && op <= 0x8f) { // DW_OP_breg
			const int reg = op - 0x70;
			if (reg >= DWARF_COUNT || !(p_registers.known & (1u << reg))) {
				return false;
			}
			stack[n++] = p_registers.value[reg] + r.sleb();
			continue;
		}
		switch (op) {
			case 0x08:
				stack[n++] = r.get<uint8_t>();
				continue;
			case 0x09:
				stack[n++] = r.get<int8_t>();
				continue;
			case 0x0a:
				stack[n++] = r.get<uint16_t>();
				continue;
			case 0x0b:
				stack[n++] = r.get<int16_t>();
				continue;
			case 0x0c:
				stack[n++] = r.get<uint32_t>();
				continue;
			case 0x0d:
				stack[n++] = r.get<int32_t>();
				continue;
			case 0x03:
			case 0x0e:
			case 0x0f:
				stack[n++] = r.get<uint64_t>();
				continue;
			case 0x10:
				stack[n++] = r.uleb();
				continue;
			case 0x11:
				stack[n++] = r.sleb();
				continue;
			case 0x96: // DW_OP_nop
				continue;
		}
		if (n < 1) {
			return false;
		}
		uint64_t &top = stack[n - 1];
		switch (op) {
			case 0x06: // DW_OP_deref
				if (!read_memory(top, top)) {
					return false;
				}
				continue;
			case 0x12: // DW_OP_dup
				stack[n] = top;
				n++;
				continue;
			case 0x13: // DW_OP_drop
				n--;
				continue;
			case 0x1f: // DW_OP_neg
				top = -top;
				continue;
			case 0x23: // DW_OP_plus_uconst
				top += r.uleb();
				continue;
		}
		if (n < 2) {
			return false;
		}
		const uint64_t b = stack[--n];
		uint64_t &a = stack[n - 1];
		switch (op) {
			case 0x1a:
				a &= b;
				break;
			case 0x1c:
				a -= b;
				break;
			case 0x1e:
				a *= b;
				break;
			case 0x21:
				a |= b;
				break;
			case 0x22:
				a += b;
				break;
			case 0x24:
				a = b < 64 ? a << b : 0;
				break;
			case 0x25:
				a = b < 64 ? a >> b : 0;
				break;
			case 0x27:
				a ^= b;
				break;
			case 0x29:
				a = a == b;
				break;
			case 0x2a:
				a = int64_t(a) >= int64_t(b);
				break;
			case 0x2b:
				a = int64_t(a) > int64_t(b);
				break;
			case 0x2c:
				a = int64_t(a) <= int64_t(b);
				break;
			case 0x2d:
				a = int64_t(a) < int64_t(b);
				break;
			case 0x2e:
				a = a != b;
				break;
			default:
				return false;
		}
	}
	if (!r.ok || n < 1) {
		return false;
	}
	r_value = stack[n - 1];
	return true;
}

struct Entry {
	uint64_t code_align = 1;
	int64_t data_align = 1;
	uint8_t encoding = 0;
	bool signal_frame = false;
};

// Runs a list of DW_CFA_* instructions up to the row of p_pc.
static bool run_instructions(Reader p_reader, uintptr_t p_end, const Entry &p_entry, uint64_t p_location, uint64_t p_pc, const Row *p_initial, Row &r_row) {
	static Row remembered[8];
	int depth = 0;
	Reader &r = p_reader;
	while (r.ok && r.at < p_end) {
		const uint8_t op = r.get<uint8_t>();
		uint64_t reg = op & 0x3f;
		uint64_t advance = 0;
		Rule rule = { Rule::SAME, 0, 0 };
		bool set = false;
		switch (op & 0xc0) {
			case 0x40:
				advance = reg;
				break;
			case 0x80:
				rule = { Rule::OFFSET, int64_t(r.uleb()) * p_entry.data_align, 0 };
				set = true;
				break;
			case 0xc0:
				if (p_initial && reg < DWARF_COUNT) {
					rule = p_initial->rules[reg];
				}
				set = true;
				break;
			default:
				switch (op) {
					case 0x00: // nop
						break;
					case 0x01: { // set_loc
						const uint64_t to = r.pointer(p_entry.encoding);
						if (to > p_pc) {
							return r.ok;
						}
						p_location = to;
					} break;
					case 0x02:
						advance = r.get<uint8_t>();
						break;
					case 0x03:
						advance = r.get<uint16_t>();
						break;
					case 0x04:
						advance = r.get<uint32_t>();
						break;
					case 0x05: // offset_extended
						reg = r.uleb();
						rule = { Rule::OFFSET, int64_t(r.uleb()) * p_entry.data_align, 0 };
						set = true;
						break;
					case 0x06: // restore_extended
						reg = r.uleb();
						if (p_initial && reg < DWARF_COUNT) {
							rule = p_initial->rules[reg];
						}
						set = true;
						break;
					case 0x07: // undefined
						reg = r.uleb();
						rule.kind = Rule::UNDEFINED;
						set = true;
						break;
					case 0x08: // same_value
						reg = r.uleb();
						set = true;
						break;
					case 0x09: // register
						reg = r.uleb();
						rule = { Rule::REGISTER, int64_t(r.uleb()), 0 };
						set = true;
						break;
					case 0x0a: // remember_state
						if (depth == 8) {
							return false;
						}
						remembered[depth++] = r_row;
						break;
					case 0x0b: // restore_state
						if (depth == 0) {
							return false;
						}
						r_row = remembered[--depth];
						break;
					case 0x0c: // def_cfa
						r_row.cfa_register = r.uleb();
						r_row.cfa = { Rule::OFFSET, int64_t(r.uleb()), 0 };
						break;
					case 0x0d: // def_cfa_register
						r_row.cfa_register = r.uleb();
						break;
					case 0x0e: // def_cfa_offset
						r_row.cfa = { Rule::OFFSET, int64_t(r.uleb()), 0 };
						break;
					case 0x0f: { // def_cfa_expression
						const uint32_t size = r.uleb();
						r_row.cfa = { Rule::EXPRESSION, int64_t(r.at), size };
						r.at += size;
					} break;
					case 0x10: // expression
					case 0x16: { // val_expression
						reg = r.uleb();
						const uint32_t size = r.uleb();
						rule = { op == 0x10 ? Rule::EXPRESSION : Rule::VALUE_EXPRESSION, int64_t(r.at), size };
						set = true;
						r.at += size;
					} break;
					case 0x11: // offset_extended_sf
						reg = r.uleb();
						rule = { Rule::OFFSET, r.sleb() * p_entry.data_align, 0 };
						set = true;
						break;
					case 0x12: // def_cfa_sf
						r_row.cfa_register = r.uleb();
						r_row.cfa = { Rule::OFFSET, r.sleb() * p_entry.data_align, 0 };
						break;
					case 0x13: // def_cfa_offset_sf
						r_row.cfa = { Rule::OFFSET, r.sleb() * p_entry.data_align, 0 };
						break;
					case 0x14: // val_offset
						reg = r.uleb();
						rule = { Rule::VALUE_OFFSET, int64_t(r.uleb()) * p_entry.data_align, 0 };
						set = true;
						break;
					case 0x15: // val_offset_sf
						reg = r.uleb();
						rule = { Rule::VALUE_OFFSET, r.sleb() * p_entry.data_align, 0 };
						set = true;
						break;
					case 0x2e: // GNU_args_size
						r.uleb();
						break;
					case 0x2f: // GNU_negative_offset_extended
						reg = r.uleb();
						rule = { Rule::OFFSET, -int64_t(r.uleb()) * p_entry.data_align, 0 };
						set = true;
						break;
					default:
						return false;
				}
		}
		if (set && reg < DWARF_COUNT) {
			r_row.rules[reg] = rule;
		}
		if (advance) {
			p_location += advance * p_entry.code_align;
			if (p_location > p_pc) {
				break;
			}
		}
	}
	return r.ok;
}

// The registers of the caller, by the tables of the library. r_done: the tables say that there is no caller.
static bool step_by_tables(Registers &r_registers, uint64_t p_pc, bool &r_signal_frame, uintptr_t &r_return_at, bool &r_done) {
	const Module *module = module_of(p_pc);
	if (!module || !module->unwind) {
		return false;
	}
	// .eh_frame_hdr: version, three encodings, the address of .eh_frame, the count, then (code, entry) sorted by code.
	uint32_t head = 0, count = 0;
	if (!read_memory(module->unwind, head) || head != 0x3b031b01 || !read_memory(module->unwind + 8, count) || !count) {
		return false;
	}
	const int64_t pc = p_pc - module->unwind;
	uint32_t low = 0, high = count;
	while (high - low > 1) {
		const uint32_t middle = low + (high - low) / 2;
		int32_t start = 0;
		if (!read_memory(module->unwind + 12 + uint64_t(middle) * 8, start)) {
			return false;
		}
		if (start <= pc) {
			low = middle;
		} else {
			high = middle;
		}
	}
	int32_t entry_at = 0;
	if (!read_memory(module->unwind + 12 + uint64_t(low) * 8 + 4, entry_at)) {
		return false;
	}

	Reader function{ module->unwind + entry_at };
	const uint32_t length = function.get<uint32_t>();
	const uintptr_t function_end = function.at + length;
	const uintptr_t common_field = function.at;
	const uint32_t common_offset = function.get<uint32_t>();
	if (!function.ok || !common_offset || length == 0xffffffff) {
		return false;
	}

	Reader common{ common_field - common_offset };
	const uint32_t common_length = common.get<uint32_t>();
	const uintptr_t common_end = common.at + common_length;
	common.get<uint32_t>();
	const uint8_t common_version = common.get<uint8_t>();
	char letters[8] = {};
	for (int i = 0;; i++) {
		const char c = common.get<char>();
		if (!common.ok || i == 7) {
			return false;
		}
		letters[i] = c;
		if (!c) {
			break;
		}
	}
	Entry entry;
	entry.code_align = common.uleb();
	entry.data_align = common.sleb();
	const uint64_t return_register = common_version == 1 ? common.get<uint8_t>() : common.uleb();
	if (return_register != DWARF_PC || (letters[0] && letters[0] != 'z')) {
		return false;
	}
	if (letters[0] == 'z') {
		const uint64_t size = common.uleb();
		const uintptr_t instructions = common.at + size;
		for (const char *c = letters + 1; *c; c++) {
			if (*c == 'R') {
				entry.encoding = common.get<uint8_t>();
			} else if (*c == 'L') {
				common.get<uint8_t>();
			} else if (*c == 'P') {
				const uint8_t encoding = common.get<uint8_t>();
				common.pointer(encoding & 15);
			} else if (*c == 'S') {
				entry.signal_frame = true;
			} else {
				return false;
			}
		}
		if (!common.ok) {
			return false;
		}
		common.at = instructions;
	}

	const uint64_t start = function.pointer(entry.encoding);
	const uint64_t size = function.pointer(entry.encoding & 15);
	if (!function.ok || p_pc < start || p_pc - start >= size) {
		return false;
	}
	if (letters[0] == 'z') {
		const uint64_t skip = function.uleb();
		function.at += skip;
	}

	static Row row, initial;
	row = {};
	if (!run_instructions(common, common_end, entry, 0, ~uint64_t(0), nullptr, row)) {
		return false;
	}
	initial = row;
	if (!run_instructions(function, function_end, entry, start, p_pc, &initial, row)) {
		return false;
	}

	uint64_t cfa = 0;
	if (row.cfa.kind == Rule::EXPRESSION) {
		if (!evaluate(row.cfa, r_registers, nullptr, cfa)) {
			return false;
		}
	} else if (row.cfa.kind == Rule::OFFSET && row.cfa_register < DWARF_COUNT && (r_registers.known & (1u << row.cfa_register))) {
		cfa = r_registers.value[row.cfa_register] + row.cfa.value;
	} else {
		return false;
	}

	if (row.rules[DWARF_PC].kind == Rule::UNDEFINED) {
		r_done = true;
		return false;
	}
	Registers caller = r_registers;
	caller.value[DWARF_RSP] = cfa;
	caller.known |= 1u << DWARF_RSP;
	for (int i = 0; i < DWARF_COUNT; i++) {
		const Rule &rule = row.rules[i];
		uint64_t value = 0;
		bool known = true;
		switch (rule.kind) {
			case Rule::SAME:
				if (i == DWARF_PC) {
					return false;
				}
				continue;
			case Rule::UNDEFINED:
				known = false;
				break;
			case Rule::OFFSET:
				known = read_memory(cfa + rule.value, value);
				if (i == DWARF_PC) {
					r_return_at = cfa + rule.value;
				}
				break;
			case Rule::VALUE_OFFSET:
				value = cfa + rule.value;
				break;
			case Rule::REGISTER:
				known = uint64_t(rule.value) < DWARF_COUNT && (r_registers.known & (1u << rule.value));
				value = known ? r_registers.value[rule.value] : 0;
				break;
			case Rule::EXPRESSION:
				known = evaluate(rule, r_registers, &cfa, value) && read_memory(value, value);
				break;
			case Rule::VALUE_EXPRESSION:
				known = evaluate(rule, r_registers, &cfa, value);
				break;
		}
		caller.value[i] = value;
		caller.known = known ? caller.known | (1u << i) : caller.known & ~(1u << i);
	}
	if (!(caller.known & (1u << DWARF_PC))) {
		return false;
	}
	r_registers = caller;
	r_signal_frame = entry.signal_frame;
	return true;
}

// Without a table: C# code keeps the frame pointer, and a call to a wrong address has left only its return address.
static bool step_by_frame(Registers &r_registers, bool p_first, uintptr_t &r_return_at) {
	uint64_t next = 0, frame = 0;
	const uint64_t stack = r_registers.value[DWARF_RSP];
	if (p_first && !is_code(r_registers.value[DWARF_PC])) {
		if (!read_memory(stack, next) || !is_code(next)) {
			return false;
		}
		r_return_at = stack;
		r_registers.value[DWARF_RSP] = stack + 8;
		r_registers.value[DWARF_PC] = next;
		return true;
	}
	const uint64_t base = r_registers.value[DWARF_RBP];
	if (!(r_registers.known & (1u << DWARF_RBP)) || base < stack || base - stack > 16 * 1024 * 1024 ||
			!read_memory(base, frame) || !read_memory(base + 8, next) || !is_code(next)) {
		return false;
	}
	r_return_at = base + 8;
	r_registers.value[DWARF_RBP] = frame;
	r_registers.value[DWARF_RSP] = base + 16;
	r_registers.value[DWARF_PC] = next;
	r_registers.known = (1u << DWARF_RBP) | (1u << DWARF_RSP) | (1u << DWARF_PC); // What else C# code saved is not known.
	return true;
}

// ---- The record. ----

// "name + 0xoffset", the offset being the address in the file.
static bool put_place(uintptr_t p_address) {
	Module *module = module_of(p_address);
	if (!module) {
		return false;
	}
	module->used = true;
	out.put(module->name);
	out.put(" + 0x");
	out.put_hex(p_address - module->bias);
	return true;
}

static void put_frame(int p_index, uintptr_t p_address) {
	out.put("   #");
	out.put_dec(p_index);
	out.put(p_index < 10 ? "  0x" : " 0x");
	out.put_hex(p_address, 16);
	const Map *map = find_map(p_address);
	out.put(" n/a (");
	if (!put_place(p_address)) {
		out.put(map && map->executable ? "C# or other generated code" : "no code there");
	}
	out.put(")\n");
}

// An address is written as it is. Another value can be a piece of a text the program worked on, so one that looks like
// text is left out.
static void put_value(uint64_t p_value) {
	const Map *map = find_map(p_value);
	if (!map) {
		if (CrashRecordText::may_be_text(p_value)) {
			out.put("(left out: may be text)");
			return;
		}
	}
	out.put("0x");
	out.put_hex(p_value, 16);
	if (map && map->executable) {
		out.put(" ");
		put_place(p_value);
	}
}

static const char *signal_name(int p_signal) {
	switch (p_signal) {
		case SIGSEGV:
			return "SEGV";
		case SIGBUS:
			return "BUS";
		case SIGFPE:
			return "FPE";
		case SIGILL:
			return "ILL";
		case SIGTRAP:
			return "TRAP";
		case SIGABRT:
			return "ABRT";
	}
	return "other";
}

static bool after_call(uintptr_t p_address) {
	uint8_t code[8];
	return read_memory(p_address - 8, code) && CrashRecordText::ends_with_call(code);
}

static void write_record(int p_signal, const siginfo_t *p_info, const ucontext_t *p_context, pid_t p_thread) {
	static const struct {
		const char *name;
		int index;
		int dwarf;
	} NAMES[] = {
		{ "rip", REG_RIP, 16 }, { "rsp", REG_RSP, 7 }, { "rbp", REG_RBP, 6 }, { "rax", REG_RAX, 0 }, { "rbx", REG_RBX, 3 }, { "rcx", REG_RCX, 2 },
		{ "rdx", REG_RDX, 1 }, { "rsi", REG_RSI, 4 }, { "rdi", REG_RDI, 5 }, { "r8 ", REG_R8, 8 }, { "r9 ", REG_R9, 9 }, { "r10", REG_R10, 10 },
		{ "r11", REG_R11, 11 }, { "r12", REG_R12, 12 }, { "r13", REG_R13, 13 }, { "r14", REG_R14, 14 }, { "r15", REG_R15, 15 }
	};
	const greg_t *context = p_context->uc_mcontext.gregs;

	out.put("Crash record 1\nEngine: ");
	out.put(version);
	out.put("\nTime: ");
	timespec now = {};
	clock_gettime(CLOCK_REALTIME, &now);
	out.put_time(now.tv_sec);
	out.put("\nProcess: ");
	out.put_dec(process);
	out.put(", thread ");
	out.put_dec(p_thread);
	char name[17] = {};
	if (prctl(PR_GET_NAME, name) == 0) {
		out.put(" \"");
		for (const char *c = name; *c; c++) {
			out.put_char(*c >= ' ' && *c < 127 && *c != '"' ? *c : '_');
		}
		out.put("\"");
	}
	out.put("\nSignal: ");
	out.put_dec(p_signal);
	out.put(" (");
	out.put(signal_name(p_signal));
	out.put("), code ");
	if (p_info->si_code < 0) {
		out.put("-");
	}
	out.put_dec(p_info->si_code < 0 ? -int64_t(p_info->si_code) : p_info->si_code);
	out.put("\n");
	out.flush();

	read_maps();
	const bool fault = p_info->si_code > 0;
	if (fault && p_signal != SIGTRAP) {
		out.put("Fault address: ");
		if (p_signal == SIGSEGV && p_info->si_code == SI_KERNEL) {
			out.put("not known (the address is not a valid one)");
		} else {
			put_value((uintptr_t)p_info->si_addr);
			const Map *map = find_map((uintptr_t)p_info->si_addr);
			out.put(map ? map->readable ? " (mapped, readable)" : " (mapped, not readable)" : " (not mapped)");
		}
		out.put("\n");
	}

	Registers registers = {};
	out.put("Registers:\n");
	for (const auto &reg : NAMES) {
		registers.value[reg.dwarf] = context[reg.index];
		registers.known |= 1u << reg.dwarf;
		out.put("   ");
		out.put(reg.name);
		out.put(" ");
		put_value(context[reg.index]);
		out.put("\n");
	}

	out.put("Stack trace of the thread:\n");
	put_frame(0, context[REG_RIP]);
	out.flush();
	static uintptr_t return_places[128];
	int frames = 1;
	bool exact = true, done = false; // exact: the address is the instruction itself, not the one after a call.
	const uint64_t stack_start = context[REG_RSP];
	while (frames < 128) {
		const uint64_t stack_before = registers.value[DWARF_RSP], pc = registers.value[DWARF_PC];
		bool signal_frame = false;
		return_places[frames] = 0;
		if (!step_by_tables(registers, exact ? pc : pc - 1, signal_frame, return_places[frames], done)) {
			if (done || !step_by_frame(registers, frames == 1, return_places[frames])) {
				break;
			}
		}
		exact = signal_frame;
		if (registers.value[DWARF_PC] == 0) {
			done = true;
			break;
		}
		if (!is_code(registers.value[DWARF_PC]) || (registers.value[DWARF_RSP] <= stack_before && !signal_frame)) {
			break;
		}
		put_frame(frames, registers.value[DWARF_PC]);
		frames++;
	}
	if (frames == 128) {
		out.put("   (more)\n");
	} else if (!done) {
		out.put("   (not complete)\n");
	}
	out.flush();

	if (!done && frames < 128) {
		// The rest of the stack, unsorted: every word that can be a return address.
		out.put("Possible return addresses above it (stack offset, address):\n");
		const Map *map = nullptr;
		for (int i = 0; i < map_count && !map; i++) { // After a stack overflow, rsp is below the stack.
			if (maps[i].end > stack_start && maps[i].readable && maps[i].start < stack_start + 1024 * 1024) {
				map = &maps[i];
			}
		}
		if (map) {
			uintptr_t at = (stack_start > map->start ? stack_start : map->start) + 7;
			at &= ~uintptr_t(7);
			const uintptr_t end = map->end - at > 256 * 1024 ? at + 256 * 1024 : map->end;
			int found = 0;
			for (; at + 8 <= end && found < 64; at += 8) {
				const uintptr_t word = *(const volatile uintptr_t *)at;
				bool known = !is_code(word) || !module_of(word) || !after_call(word);
				for (int i = 1; i < frames && !known; i++) {
					known = return_places[i] == at;
				}
				if (known) {
					continue;
				}
				out.put("   +0x");
				out.put_hex(at - stack_start, 4);
				out.put(" 0x");
				out.put_hex(word, 16);
				out.put(" n/a (");
				put_place(word);
				out.put(")\n");
				found++;
			}
		}
	}

	out.put("Modules named above (first address, build id):\n");
	for (int i = 0; i < module_count; i++) {
		const Module &module = modules[i];
		if (!module.used || !module.base) {
			continue;
		}
		out.put("   ");
		out.put(module.name);
		out.put(" 0x");
		out.put_hex(module.base, 16);
		out.put(" ");
		for (int b = 0; b < module.build_id_size; b++) {
			out.put_hex(module.build_id[b], 2);
		}
		out.put(module.build_id_size ? "\n" : "no build id\n");
	}
	out.put("Other libraries:");
	for (int i = 0; i < module_count; i++) {
		if (modules[i].code && !modules[i].used) {
			out.put(" ");
			out.put(modules[i].name);
		}
	}
	out.put("\nEnd of the record\n");
	out.flush();
}

static void wait_for(const std::atomic<bool> &p_flag, int p_tenths) {
	for (int i = 0; i < p_tenths && !p_flag; i++) {
		const timespec tenth = { 0, 100000000 };
		nanosleep(&tenth, nullptr);
	}
}

static void handle(int p_signal, siginfo_t *p_info, void *p_context) {
	const pid_t thread = syscall(SYS_gettid);
	if (enabled && getpid() == process) { // A forked child has not replaced itself yet: its crash is not the game's.
		pid_t none = 0;
		if (writer.compare_exchange_strong(none, thread)) {
			out_fd = record_path[0] ? open(record_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600) : -1;
			if (out_fd >= 0) {
				write_record(p_signal, p_info, (const ucontext_t *)p_context, thread);
				close(out_fd);
			}
			written = true;
		} else if (none != thread) {
			// Another thread writes its crash and then ends the process; this one waits for that end.
			wait_for(written, 50);
			static const std::atomic<bool> never = false;
			wait_for(never, 10);
		}
		// Else: this handler has failed itself. The process ends now, with what it could write.
	}

	// The end the signal has without a handler, core dump and exit code included. A fault comes again from the same
	// instruction; a signal that was sent has to be sent again.
	struct sigaction action = {};
	action.sa_handler = SIG_DFL;
	sigaction(p_signal, &action, nullptr);
	if (p_info->si_code <= 0 || p_signal == SIGTRAP) {
		syscall(SYS_tgkill, getpid(), thread, p_signal);
	}
}

void initialize(const char *p_version) {
	version = p_version;
	process = getpid();
	thread_enter();
	struct sigaction action = {};
	action.sa_sigaction = handle;
	action.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&action.sa_mask);
	for (const int s : SIGNALS) {
		struct sigaction previous = {};
		if (sigaction(s, nullptr, &previous) == 0 && previous.sa_handler == SIG_DFL) {
			sigaction(s, &action, nullptr);
		}
	}
	enabled = true;
}

void set_folder(const char *p_folder) {
	static const char NAME[] = "/crash-";
	record_path[0] = 0;
	const size_t length = strlen(p_folder);
	if (!length || length + 32 > sizeof(record_path)) {
		return;
	}
	char digits[12];
	int n = 0;
	for (pid_t rest = process; rest; rest /= 10) {
		digits[n++] = '0' + rest % 10;
	}
	char *at = record_path + 1; // The first character last: a crash in between finds no path.
	memcpy(at, p_folder + 1, length - 1);
	at += length - 1;
	memcpy(at, NAME, sizeof(NAME) - 1);
	at += sizeof(NAME) - 1;
	while (n) {
		*at++ = digits[--n];
	}
	memcpy(at, ".txt", 5);
	std::atomic_signal_fence(std::memory_order_seq_cst);
	record_path[0] = p_folder[0];
}

void disable() {
	enabled = false;
}

void thread_enter() {
	stack_t current = {};
	if (signal_stack || sigaltstack(nullptr, &current) != 0 || !(current.ss_flags & SS_DISABLE)) {
		return;
	}
	void *memory = mmap(nullptr, GUARD_SIZE + STACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK | MAP_NORESERVE, -1, 0);
	if (memory == MAP_FAILED) {
		return;
	}
	stack_t stack = {};
	stack.ss_sp = (char *)memory + GUARD_SIZE;
	stack.ss_size = STACK_SIZE;
	if (mprotect(memory, GUARD_SIZE, PROT_NONE) != 0 || sigaltstack(&stack, nullptr) != 0) {
		munmap(memory, GUARD_SIZE + STACK_SIZE);
		return;
	}
	signal_stack = memory;
}

void thread_exit() {
	if (!signal_stack) {
		return;
	}
	stack_t current = {};
	if (sigaltstack(nullptr, &current) == 0 && current.ss_sp == (char *)signal_stack + GUARD_SIZE) {
		stack_t none = {};
		none.ss_flags = SS_DISABLE;
		none.ss_size = MINSIGSTKSZ;
		sigaltstack(&none, nullptr);
	}
	munmap(signal_stack, GUARD_SIZE + STACK_SIZE);
	signal_stack = nullptr;
}

} // namespace CrashRecord

#endif // CRASH_RECORD_ENABLED
