/**************************************************************************/
/*  crash_record_windows.cpp                                                */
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

#include "crash_record_windows.h"

#ifdef CRASH_RECORD_ENABLED

#include "core/os/crash_record_text.h"

#include <windows.h>

#include <winternl.h>

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cwchar>

namespace CrashRecord {

static const char *version = "";
static wchar_t record_path[1024];
static LPTOP_LEVEL_EXCEPTION_FILTER next_filter = nullptr;
static std::atomic<bool> enabled = false;
static std::atomic<DWORD> writer = 0; // The thread that writes the record.
static std::atomic<bool> written = false;
static std::atomic<int> early_records = 0;

static HANDLE out_file = INVALID_HANDLE_VALUE;

static bool write_text(const char *p_text, size_t p_size) {
	DWORD done = 0;
	return WriteFile(out_file, p_text, DWORD(p_size), &done, nullptr) && done == p_size;
}

static CrashRecordText out(write_text);

// Fails where a plain read would fault.
static bool read_bytes(uint64_t p_address, void *p_to, size_t p_size) {
	SIZE_T done = 0;
	return ReadProcessMemory(GetCurrentProcess(), (const void *)p_address, p_to, p_size, &done) && done == p_size;
}

template <typename T>
static bool read_memory(uint64_t p_address, T &r_value) {
	return read_bytes(p_address, &r_value, sizeof(T));
}

// ---- The modules, from the loader's own list: the functions that name a module take the loader's lock. ----

struct Module {
	char name[96]; // The file's name without its folder.
	uint64_t base;
	uint32_t size;
	bool used;
};

static constexpr int MAX_FRAMES = 128;
static constexpr int MAX_MODULES = 1024;
static Module modules[MAX_MODULES];
static int module_count = 0;

// The loader's entry, from its links in the order of memory on (winternl.h leaves most of it unnamed).
struct LoaderEntry {
	LIST_ENTRY in_memory_order, in_initialization_order;
	uint64_t base, entry_point;
	uint32_t size;
	UNICODE_STRING full_name, name;
};

static void read_modules() {
	module_count = 0;
	const PEB *peb = NtCurrentTeb()->ProcessEnvironmentBlock;
	PEB_LDR_DATA *loader = nullptr;
	LIST_ENTRY *at = nullptr;
	if (!read_memory(uint64_t(&peb->Ldr), loader)) {
		return;
	}
	const LIST_ENTRY *head = &loader->InMemoryOrderModuleList;
	if (!read_memory(uint64_t(&head->Flink), at)) {
		return;
	}
	while (at != head && module_count < MAX_MODULES) {
		LoaderEntry entry;
		if (!read_memory(uint64_t(at), entry)) {
			return;
		}
		Module &module = modules[module_count++];
		module.base = entry.base;
		module.size = entry.size;
		module.used = false;
		wchar_t name[sizeof(module.name)] = {};
		size_t length = entry.name.Length / sizeof(wchar_t);
		length = length < sizeof(module.name) - 1 ? length : sizeof(module.name) - 1;
		if (!read_bytes(uint64_t(entry.name.Buffer), name, length * sizeof(wchar_t))) {
			length = 0;
		}
		for (size_t i = 0; i < length; i++) {
			module.name[i] = name[i] > ' ' && name[i] < 127 && name[i] != '(' && name[i] != ')' ? char(name[i]) : '_';
		}
		at = entry.in_memory_order.Flink;
	}
}

static Module *module_of(uint64_t p_address) {
	for (int i = 0; i < module_count; i++) {
		if (p_address >= modules[i].base && p_address - modules[i].base < modules[i].size) {
			return &modules[i];
		}
	}
	return nullptr;
}

static bool is_mapped(uint64_t p_address, bool *r_code = nullptr) {
	MEMORY_BASIC_INFORMATION info = {};
	if (!VirtualQuery((const void *)p_address, &info, sizeof(info)) || info.State != MEM_COMMIT) {
		return false;
	}
	if (r_code) {
		*r_code = info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
	}
	return true;
}

static bool is_code(uint64_t p_address) {
	bool code = false;
	return is_mapped(p_address, &code) && code;
}

// What names the exact build of a file: the id of its symbol file, and the link time with the size.
static void put_build(const Module &p_module) {
	IMAGE_DOS_HEADER dos;
	IMAGE_NT_HEADERS64 header;
	if (!read_memory(p_module.base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
			!read_memory(p_module.base + dos.e_lfanew, header) || header.Signature != IMAGE_NT_SIGNATURE) {
		out.put("no build id");
		return;
	}
	const IMAGE_DATA_DIRECTORY &debug = header.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
	for (uint32_t at = 0; at + sizeof(IMAGE_DEBUG_DIRECTORY) <= debug.Size; at += sizeof(IMAGE_DEBUG_DIRECTORY)) {
		IMAGE_DEBUG_DIRECTORY entry;
		struct {
			uint32_t kind;
			uint8_t id[16];
			uint32_t age;
		} view;
		if (!read_memory(p_module.base + debug.VirtualAddress + at, entry)) {
			break;
		}
		if (entry.Type == IMAGE_DEBUG_TYPE_CODEVIEW && read_memory(p_module.base + entry.AddressOfRawData, view) && view.kind == 0x53445352) { // "RSDS"
			for (const uint8_t b : view.id) {
				out.put_hex(b, 2);
			}
			out.put(" ");
			break;
		}
	}
	out.put_hex(header.FileHeader.TimeDateStamp, 8);
	out.put("-");
	out.put_hex(header.OptionalHeader.SizeOfImage);
}

// ---- The stack. ----

enum Step {
	STEP_FRAME,
	STEP_START_OF_THREAD,
	STEP_LOST,
};

// From a function to its caller.
static Step step_up(CONTEXT &r_context, bool p_first) {
	const uint64_t stack_end = uint64_t(((const NT_TIB *)NtCurrentTeb())->StackBase);
	const uint64_t before = r_context.Rsp;
	if (before + 8 > stack_end || before < stack_end - 256 * 1024 * 1024) {
		return STEP_LOST;
	}
	DWORD64 base = 0;
	// The address after a call can be another function's when the callee does not return.
	RUNTIME_FUNCTION *function = RtlLookupFunctionEntry(p_first ? r_context.Rip : r_context.Rip - 1, &base, nullptr);
	if (function) {
		void *handler_data = nullptr;
		DWORD64 frame = 0;
		RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, r_context.Rip, function, &r_context, &handler_data, &frame, nullptr);
	} else { // A function without an entry calls nothing and keeps the stack as it is. So does a call to a wrong address.
		if (!p_first || !read_memory(before, r_context.Rip)) {
			return STEP_LOST;
		}
		r_context.Rsp += 8;
	}
	if (r_context.Rip == 0) {
		return STEP_START_OF_THREAD;
	}
	return r_context.Rsp > before && is_code(r_context.Rip) ? STEP_FRAME : STEP_LOST;
}

// Whether a library's header says that it holds C# code, like the runtime's own System.Private.CoreLib.dll.
static bool has_csharp(const Module &p_module) {
	IMAGE_DOS_HEADER dos;
	IMAGE_NT_HEADERS64 header;
	return read_memory(p_module.base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE && read_memory(p_module.base + dos.e_lfanew, header) &&
			header.Signature == IMAGE_NT_SIGNATURE && header.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR].VirtualAddress != 0;
}

// By hand: the C library's functions for it can allocate memory for the thread's language, and the fault may be in the heap.
static bool is_name(const char *p_name, const char *p_lower_case) {
	while (*p_name && (*p_name >= 'A' && *p_name <= 'Z' ? *p_name + ('a' - 'A') : *p_name) == *p_lower_case) {
		p_name++;
		p_lower_case++;
	}
	return *p_name == *p_lower_case;
}

// Whether the .NET runtime ends the process for a fault there: one in native code that C# code has called. A fault in the
// runtime's own code or in C# code is not one, the runtime makes some of those an exception of C#.
static bool is_below_csharp(const CONTEXT *p_context) {
	read_modules();
	static CONTEXT context;
	context = *p_context;
	for (int i = 0; i < MAX_FRAMES; i++) {
		const Module *module = module_of(context.Rip);
		// Generated code or a library of the runtime's. A call to a wrong address has no code in the first place.
		if (module ? has_csharp(*module) : is_code(context.Rip)) {
			return i > 0;
		}
		if (module && is_name(module->name, "coreclr.dll")) {
			return false;
		}
		if (step_up(context, i == 0) != STEP_FRAME) {
			return false;
		}
	}
	return false;
}

// ---- The record. ----

static bool put_place(uint64_t p_address) {
	Module *module = module_of(p_address);
	if (!module) {
		return false;
	}
	module->used = true;
	out.put(module->name);
	out.put(" + 0x");
	out.put_hex(p_address - module->base);
	return true;
}

static void put_frame(int p_index, uint64_t p_address) {
	out.put("   #");
	out.put_dec(p_index);
	out.put(p_index < 10 ? "  0x" : " 0x");
	out.put_hex(p_address, 16);
	out.put(" n/a (");
	if (!put_place(p_address)) {
		out.put(is_code(p_address) ? "C# or other generated code" : "no code there");
	}
	out.put(")\n");
}

// An address is written as it is, another value only when it does not look like text.
static void put_value(uint64_t p_value) {
	bool code = false;
	if (!is_mapped(p_value, &code) && CrashRecordText::may_be_text(p_value)) {
		out.put("(left out: may be text)");
		return;
	}
	out.put("0x");
	out.put_hex(p_value, 16);
	if (code && module_of(p_value)) {
		out.put(" ");
		put_place(p_value);
	}
}

static const char *exception_name(DWORD p_code) {
	switch (p_code) {
		case EXCEPTION_ACCESS_VIOLATION:
			return "access violation";
		case EXCEPTION_IN_PAGE_ERROR:
			return "a page could not be read";
		case EXCEPTION_STACK_OVERFLOW:
			return "stack overflow";
		case EXCEPTION_ILLEGAL_INSTRUCTION:
			return "illegal instruction";
		case EXCEPTION_INT_DIVIDE_BY_ZERO:
			return "division by zero";
		case EXCEPTION_BREAKPOINT:
			return "breakpoint";
		case 0x20474343:
			return "a C++ exception nobody caught";
		case 0xe06d7363:
			return "a C++ exception nobody caught";
	}
	return "other";
}

static bool ends_with_call(uint64_t p_address) {
	uint8_t code[8];
	return read_memory(p_address - 8, code) && CrashRecordText::ends_with_call(code);
}

// p_exception: null for abort().
static void write_record(const EXCEPTION_RECORD *p_exception, const CONTEXT *p_context, bool p_early) {
	static const struct {
		const char *name;
		DWORD64 CONTEXT::*value;
	} NAMES[] = {
		{ "rip", &CONTEXT::Rip }, { "rsp", &CONTEXT::Rsp }, { "rbp", &CONTEXT::Rbp }, { "rax", &CONTEXT::Rax }, { "rbx", &CONTEXT::Rbx }, { "rcx", &CONTEXT::Rcx },
		{ "rdx", &CONTEXT::Rdx }, { "rsi", &CONTEXT::Rsi }, { "rdi", &CONTEXT::Rdi }, { "r8 ", &CONTEXT::R8 }, { "r9 ", &CONTEXT::R9 }, { "r10", &CONTEXT::R10 },
		{ "r11", &CONTEXT::R11 }, { "r12", &CONTEXT::R12 }, { "r13", &CONTEXT::R13 }, { "r14", &CONTEXT::R14 }, { "r15", &CONTEXT::R15 }
	};

	out.put("Crash record 1\nEngine: ");
	out.put(version);
	out.put("\nTime: ");
	FILETIME now;
	GetSystemTimeAsFileTime(&now);
	out.put_time(int64_t((uint64_t(now.dwHighDateTime) << 32 | now.dwLowDateTime) / 10000000) - 11644473600);
	out.put("\nProcess: ");
	out.put_dec(GetCurrentProcessId());
	out.put(", thread ");
	out.put_dec(GetCurrentThreadId());
	if (p_exception) {
		out.put("\nException: ");
		out.put_hex(p_exception->ExceptionCode, 8);
		out.put(" (");
		out.put(exception_name(p_exception->ExceptionCode));
		out.put(")\n");
	} else {
		out.put("\nException: abort() (the program ended itself)\n");
	}
	if (p_early) {
		out.put("Written: before any handler ran, as C# code is below. If the program went on after this time, this was not its end.\n");
	}
	out.flush();

	read_modules();
	if (p_exception && p_exception->NumberParameters >= 2 && (p_exception->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || p_exception->ExceptionCode == EXCEPTION_IN_PAGE_ERROR)) {
		const ULONG_PTR kind = p_exception->ExceptionInformation[0];
		out.put("Fault address: ");
		put_value(p_exception->ExceptionInformation[1]);
		out.put(kind == 0 ? " (read" : (kind == 1 ? " (write" : " (run as code"));
		out.put(is_mapped(p_exception->ExceptionInformation[1]) ? ", mapped)\n" : ", not mapped)\n");
	}
	out.put("Registers:\n");
	for (const auto &reg : NAMES) {
		out.put("   ");
		out.put(reg.name);
		out.put(" ");
		put_value(p_context->*reg.value);
		out.put("\n");
	}

	out.put("Stack trace of the thread:\n");
	put_frame(0, p_context->Rip);
	out.flush();
	static CONTEXT context;
	context = *p_context;
	static uint64_t return_places[MAX_FRAMES];
	int frames = 1;
	Step step = STEP_FRAME;
	while (frames < MAX_FRAMES && (step = step_up(context, frames == 1)) == STEP_FRAME) {
		return_places[frames] = context.Rsp - 8;
		put_frame(frames, context.Rip);
		frames++;
	}
	if (step == STEP_FRAME) {
		out.put("   (more)\n");
	} else if (step == STEP_LOST) {
		out.put("   (not complete)\n");
	}
	out.flush();

	if (step == STEP_LOST) {
		// The rest of the stack, unsorted: every word that can be a return address.
		out.put("Possible return addresses above it (stack offset, address):\n");
		const uint64_t stack_end = uint64_t(((const NT_TIB *)NtCurrentTeb())->StackBase);
		const uint64_t start = (p_context->Rsp + 7) & ~uint64_t(7);
		int found = 0;
		for (uint64_t at = start; at + 8 <= stack_end && at - start < 256 * 1024 && found < 64; at += 8) {
			uint64_t word = 0;
			if (!read_memory(at, word)) {
				break;
			}
			bool known = !module_of(word) || !is_code(word) || !ends_with_call(word);
			for (int i = 1; i < frames && !known; i++) {
				known = return_places[i] == at;
			}
			if (known) {
				continue;
			}
			out.put("   +0x");
			out.put_hex(at - p_context->Rsp, 4);
			out.put(" 0x");
			out.put_hex(word, 16);
			out.put(" n/a (");
			put_place(word);
			out.put(")\n");
			found++;
		}
	}

	out.put("Modules named above (first address, build id):\n");
	for (int i = 0; i < module_count; i++) {
		if (modules[i].used) {
			out.put("   ");
			out.put(modules[i].name);
			out.put(" 0x");
			out.put_hex(modules[i].base, 16);
			out.put(" ");
			put_build(modules[i]);
			out.put("\n");
		}
	}
	out.put("Other libraries:");
	for (int i = 0; i < module_count; i++) {
		if (!modules[i].used) {
			out.put(" ");
			out.put(modules[i].name);
		}
	}
	out.put("\nEnd of the record\n");
	out.flush();
}

static void write_file(const EXCEPTION_RECORD *p_exception, const CONTEXT *p_context, bool p_early) {
	out_file = CreateFileW(record_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (out_file != INVALID_HANDLE_VALUE) {
		write_record(p_exception, p_context, p_early);
		CloseHandle(out_file);
		out_file = INVALID_HANDLE_VALUE;
	}
}

static void record(const EXCEPTION_RECORD *p_exception, const CONTEXT *p_context) {
	if (!enabled || !record_path[0]) {
		return;
	}
	const DWORD thread = GetCurrentThreadId();
	for (int i = 0; i < 50; i++) {
		DWORD none = 0;
		if (writer.compare_exchange_strong(none, thread)) {
			write_file(p_exception, p_context, false);
			written = true;
			return;
		}
		if (none == thread) {
			return; // This handler has failed itself. The process ends now, with what it could write.
		}
		if (written) {
			break;
		}
		Sleep(i < 25 ? 1 : 200); // Another thread writes its crash, or before_handlers() looks at a fault, which is soon over.
	}
	Sleep(1000); // The other thread ends the process now.
}

static CONTEXT look_again;
static std::atomic<bool> looking = false;
static volatile bool look_failed = false;

// The walk up the stack reads what the stack says, so it can fault itself. before_handlers() then goes on after the walk: the
// first fault may still be one that a library takes. False when that happened.
static __declspec(noinline) bool look(EXCEPTION_POINTERS *p_exception) {
	static constexpr int MAX_EARLY_RECORDS = 8;
	look_failed = false;
	RtlCaptureContext(&look_again); // Goes on here for a second time after a fault.
	if (look_failed) {
		return false;
	}
	looking = true;
	if (early_records < MAX_EARLY_RECORDS && is_below_csharp(p_exception->ContextRecord)) {
		early_records++;
		write_file(p_exception->ExceptionRecord, p_exception->ContextRecord, true);
	}
	return true;
}

// Sees an exception before the handlers on the stack do. When native code that C# code has called faults, the .NET runtime
// is such a handler and ends the process at once: the filter below never runs. A library between the two may still take
// the fault, so the record says when it was written, and a few of them are enough.
static LONG WINAPI before_handlers(EXCEPTION_POINTERS *p_exception) {
	switch (p_exception->ExceptionRecord->ExceptionCode) { // Those the runtime ends the process for.
		case EXCEPTION_ACCESS_VIOLATION:
		case EXCEPTION_IN_PAGE_ERROR:
		case EXCEPTION_ILLEGAL_INSTRUCTION:
		case EXCEPTION_PRIV_INSTRUCTION:
			break;
		default:
			return EXCEPTION_CONTINUE_SEARCH;
	}
	if (!enabled || !record_path[0]) {
		return EXCEPTION_CONTINUE_SEARCH;
	}
	const DWORD thread = GetCurrentThreadId();
	DWORD none = 0;
	if (writer.compare_exchange_strong(none, thread)) {
		if (!look(p_exception)) { // What there is of the record goes to the file, and nothing of it into the next one.
			out.flush();
			if (out_file != INVALID_HANDLE_VALUE) {
				CloseHandle(out_file);
				out_file = INVALID_HANDLE_VALUE;
			}
		}
		looking = false;
		writer = 0;
	} else if (none == thread) {
		if (looking.exchange(false)) {
			look_failed = true;
			*p_exception->ContextRecord = look_again;
			return EXCEPTION_CONTINUE_EXECUTION;
		}
	} else {
		// Another thread writes; the runtime must not end the process for this one before that is done.
		for (int i = 0; i < 500 && writer; i++) {
			Sleep(i < 25 ? 1 : 10);
		}
	}
	return EXCEPTION_CONTINUE_SEARCH;
}

static LONG WINAPI filter(EXCEPTION_POINTERS *p_exception) {
	record(p_exception->ExceptionRecord, p_exception->ContextRecord);
	return next_filter ? next_filter(p_exception) : EXCEPTION_CONTINUE_SEARCH;
}

static void aborted(int) {
	CONTEXT context;
	RtlCaptureContext(&context);
	record(nullptr, &context); // abort() goes on after this and ends the process.
}

void initialize(const char *p_version) {
	version = p_version;
	thread_enter();
	next_filter = SetUnhandledExceptionFilter(filter);
	AddVectoredExceptionHandler(0, before_handlers);
	signal(SIGABRT, aborted);
	enabled = true;
}

void set_folder(const wchar_t *p_folder) {
	static const wchar_t NAME[] = L"\\crash-";
	record_path[0] = 0;
	const size_t length = wcslen(p_folder);
	if (!length || length + 32 > sizeof(record_path) / sizeof(wchar_t)) {
		return;
	}
	wchar_t digits[12];
	int n = 0;
	for (DWORD rest = GetCurrentProcessId(); rest; rest /= 10) {
		digits[n++] = L'0' + rest % 10;
	}
	wchar_t *at = record_path + 1; // The first character last: a crash in between finds no path.
	at = wmemcpy(at, p_folder + 1, length - 1) + (length - 1);
	at = wmemcpy(at, NAME, 7) + 7;
	while (n) {
		*at++ = digits[--n];
	}
	wmemcpy(at, L".txt", 5);
	std::atomic_signal_fence(std::memory_order_seq_cst);
	record_path[0] = p_folder[0];
}

void disable() {
	enabled = false;
}

void thread_enter() {
	ULONG size = 64 * 1024;
	SetThreadStackGuarantee(&size);
}

} // namespace CrashRecord

#endif // CRASH_RECORD_ENABLED
