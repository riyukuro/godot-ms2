/**************************************************************************/
/*  pt_denoiser_plugin.h                                                  */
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
#include "core/templates/safe_refcount.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/pt_denoiser_api.h"

// Optional path tracing denoiser plugin. Loaded by the Vulkan context only when
// the project enables the path tracer and <executable dir>/denoiser/ holds the
// plugin library; otherwise every call here is a cheap no-op.
class PtDenoiserPlugin {
public:
	enum Status {
		STATUS_ABSENT = 0, // No plugin file (or path tracing off).
		STATUS_LOADED = 1, // Loaded, but it cannot run on this device (see message).
		STATUS_READY = 2, // Loaded and initialized on the rendering device.
	};

private:
	static inline void *library = nullptr;
	static inline const PtDenoiserApi *api = nullptr;
	static inline Status status = STATUS_ABSENT;
	static inline uint32_t caps = 0;
	static inline String message;
	static inline String name;
	static inline const void *device_owner = nullptr;
	static inline void *device = nullptr;
	static inline SafeNumeric<uint32_t> reset_serial{ 0u };

	static void _fail(const String &p_message);

public:
	static String get_plugin_folder();
	static String get_plugin_path();
	static String prepare_data_dir();

	// Vulkan context: before the instance extensions are chosen / after the instance is gone.
	static void load();
	static void unload();
	static void get_instance_extensions(LocalVector<CharString> &r_names);

	// Vulkan device driver. Only the first device that claims the plugin gets it
	// (the main rendering device; local devices never do).
	static bool claim_device(const void *p_owner);
	static void get_device_extensions(void *p_instance, void *p_physical_device, PtDenoiserGetInstanceProcAddr p_get_instance_proc_addr, LocalVector<CharString> &r_names);
	static void device_created(const void *p_owner, const PtDenoiserDeviceInfo &p_info, const String &p_missing);
	static void device_destroying(const void *p_owner);

	static Status get_status() { return status; }
	static uint32_t get_caps() { return caps; }
	static const String &get_message() { return message; }
	static const String &get_name() { return name; }
	static bool is_loaded() { return api != nullptr; }
	static bool is_ready() { return status == STATUS_READY; }
	static const PtDenoiserApi *get_api() { return status == STATUS_READY ? api : nullptr; }

	// Any thread: drop every view's history on its next evaluation (new field, loading screen).
	static void request_reset() { reset_serial.increment(); }
	static uint32_t get_reset_serial() { return reset_serial.get(); }
};
