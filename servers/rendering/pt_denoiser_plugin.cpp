/**************************************************************************/
/*  pt_denoiser_plugin.cpp                                                */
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


#include "pt_denoiser_plugin.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/os.h"

String PtDenoiserPlugin::get_plugin_folder() {
	return OS::get_singleton()->get_executable_path().get_base_dir().path_join("denoiser");
}

String PtDenoiserPlugin::get_plugin_path() {
#if defined(WINDOWS_ENABLED)
	const char *file = "pt_denoiser.dll";
#elif defined(MACOS_ENABLED)
	const char *file = "pt_denoiser.dylib";
#else
	const char *file = "pt_denoiser.so";
#endif
	return get_plugin_folder().path_join(file);
}

String PtDenoiserPlugin::prepare_data_dir() {
	// Per-user and writable: the plugin keeps its logs and any downloaded model files here.
	const String dir = OS::get_singleton()->get_user_data_dir().path_join("denoiser");
	if (!DirAccess::exists(dir)) {
		DirAccess::make_dir_recursive_absolute(dir);
	}
	return dir;
}

void PtDenoiserPlugin::_fail(const String &p_message) {
	status = STATUS_LOADED;
	caps = 0;
	message = p_message;
	print_line(vformat("Path tracing denoiser plugin not used: %s", p_message));
}

void PtDenoiserPlugin::load() {
	if (library != nullptr || OS::get_singleton() == nullptr) {
		return;
	}
	// The plugin only serves the path tracer, a restart setting. This runs before the rendering server defines it, so read
	// the project's value without the definition.
	const ProjectSettings *settings = ProjectSettings::get_singleton();
	const StringName enabled_setting = "rendering/pathtracing/enabled";
	if (settings == nullptr || !settings->has_setting(enabled_setting) || !bool(settings->get_setting(enabled_setting))) {
		return;
	}
	const String path = get_plugin_path();
	if (!FileAccess::exists(path)) {
		return;
	}

	void *handle = nullptr;
	if (OS::get_singleton()->open_dynamic_library(path, handle) != OK || handle == nullptr) {
		_fail("the library did not load");
		return;
	}
	library = handle;

	void *symbol = nullptr;
	if (OS::get_singleton()->get_dynamic_library_symbol_handle(library, PT_DENOISER_ENTRY_POINT, symbol, true) != OK || symbol == nullptr) {
		_fail("no " PT_DENOISER_ENTRY_POINT " entry point");
		return;
	}
	const PtDenoiserApi *table = ((PtDenoiserGetApi)symbol)(PT_DENOISER_API_VERSION);
	if (table == nullptr || table->struct_size < sizeof(PtDenoiserApi) || table->api_version != PT_DENOISER_API_VERSION ||
			!table->init || !table->evaluate || !table->shutdown) {
		_fail("the plugin was built for another interface version");
		return;
	}
	api = table;
	name = table->name ? String::utf8(table->name) : String("unnamed");
	status = STATUS_LOADED;
	message = "waiting for the rendering device";
	print_verbose(vformat("Path tracing denoiser plugin loaded: %s (%s).", name, path));
}

void PtDenoiserPlugin::unload() {
	if (library != nullptr) {
		OS::get_singleton()->close_dynamic_library(library);
		library = nullptr;
	}
	api = nullptr;
}

void PtDenoiserPlugin::get_instance_extensions(LocalVector<CharString> &r_names) {
	if (api == nullptr || !api->instance_extensions) {
		return;
	}
	const char *const *names = nullptr;
	const uint32_t count = api->instance_extensions(&names);
	for (uint32_t i = 0; names != nullptr && i < count; i++) {
		if (names[i] != nullptr) {
			r_names.push_back(CharString(names[i]));
		}
	}
}

bool PtDenoiserPlugin::claim_device(const void *p_owner) {
	if (api == nullptr) {
		return false;
	}
	if (device_owner == nullptr) {
		device_owner = p_owner;
	}
	return device_owner == p_owner;
}

void PtDenoiserPlugin::get_device_extensions(void *p_instance, void *p_physical_device, PtDenoiserGetInstanceProcAddr p_get_instance_proc_addr, LocalVector<CharString> &r_names) {
	if (api == nullptr || !api->device_extensions) {
		return;
	}
	const char *const *names = nullptr;
	const uint32_t count = api->device_extensions(p_instance, p_physical_device, p_get_instance_proc_addr, &names);
	for (uint32_t i = 0; names != nullptr && i < count; i++) {
		if (names[i] != nullptr) {
			r_names.push_back(CharString(names[i]));
		}
	}
}

void PtDenoiserPlugin::device_created(const void *p_owner, const PtDenoiserDeviceInfo &p_info, const String &p_missing) {
	if (api == nullptr || p_owner != device_owner) {
		return;
	}
	if (!p_missing.is_empty()) {
		_fail(vformat("the device lacks %s", p_missing));
		return;
	}
	if ((api->required_features & ~p_info.features) != 0) {
		_fail("the device lacks a required feature");
		return;
	}
	const char *init_message = nullptr;
	const uint32_t init_caps = api->init(&p_info, &init_message);
	if ((init_caps & (PT_DENOISER_CAP_RAY_RECONSTRUCTION | PT_DENOISER_CAP_UPSCALE)) == 0) {
		_fail(init_message ? String::utf8(init_message) : String("the plugin reported no capability"));
		// init may have created state before failing.
		api->shutdown();
		return;
	}
	device = p_info.device;
	caps = init_caps;
	status = STATUS_READY;
	message = init_message ? String::utf8(init_message) : String();
	print_line(vformat("Path tracing denoiser plugin ready: %s%s", name, message.is_empty() ? String() : " (" + message + ")"));
}

void PtDenoiserPlugin::device_destroying(const void *p_owner) {
	if (p_owner != device_owner) {
		return;
	}
	if (api != nullptr && status == STATUS_READY) {
		api->shutdown();
	}
	if (status == STATUS_READY) {
		status = STATUS_LOADED;
		message = "the rendering device is gone";
	}
	caps = 0;
	device = nullptr;
	device_owner = nullptr;
}
