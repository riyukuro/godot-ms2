/**************************************************************************/
/*  register_types.cpp                                                    */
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

#include "register_types.h"

#include "audio_stream_mp3.h"
#include "audio_stream_mpeg_frames.h"

#include "core/config/project_settings.h"
#include "core/io/resource_importer.h"
#include "core/object/class_db.h"

#ifdef TOOLS_ENABLED
#include "resource_importer_mp3.h"

#include "editor/editor_node.h"
#include "editor/inspector/editor_inspector.h"

#include "modules/mp3/editor/audio_stream_mp3_editor_plugin.h"

static void _editor_init() {
	Ref<ResourceImporterMP3> mp3_import;
	mp3_import.instantiate();
	ResourceFormatImporter::get_singleton()->add_importer(mp3_import);

	Ref<EditorInspectorPluginAudioStreamMP3> plugin;
	plugin.instantiate();
	EditorInspector::add_inspector_plugin(plugin);
}
#endif

void initialize_mp3_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		GDREGISTER_CLASS(AudioStreamMP3);

#ifndef DR_MP3_ONLY_MP3
		// Without layers I and II it would take a sound and play silence. A project that finds no class can unpack the sound itself.
		GDREGISTER_CLASS(AudioStreamMPEGFrames);
#endif

		GLOBAL_DEF(PropertyInfo(Variant::INT, "audio/general/mpeg_frames_max_first_decodes_per_mix", PROPERTY_HINT_RANGE, "0,256,1"), 0);
		GLOBAL_DEF(PropertyInfo(Variant::INT, "audio/general/mpeg_frames_max_first_decodes_per_mix.mobile", PROPERTY_HINT_RANGE, "0,256,1"), 50);
		MPEGFramesStarts::max_decodes.store((int)GLOBAL_GET("audio/general/mpeg_frames_max_first_decodes_per_mix"));
	}

#ifdef TOOLS_ENABLED
	if (p_level == MODULE_INITIALIZATION_LEVEL_EDITOR) {
		GDREGISTER_CLASS(ResourceImporterMP3);

		EditorNode::add_init_callback(_editor_init);
	}
#endif
}

void uninitialize_mp3_module(ModuleInitializationLevel p_level) {
}
