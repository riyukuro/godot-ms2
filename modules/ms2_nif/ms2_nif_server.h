/**************************************************************************/
/*  ms2_nif_server.h                                                      */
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

#include "ms2_nif_core.h"

#include "core/object/object.h"
#include "scene/resources/mesh.h"

// Hands the nif reader of ms2_nif_core to the game and makes the meshes it reads into engine meshes: the vertex arrays go from
// the file to the renderer without passing through the game. Every call may come from any thread.
// Not exposed: a game reaches it by ClassDB.class_call_static, so the language bindings need nothing of it.
class MS2NifServer : public Object {
	GDCLASS(MS2NifServer, Object);

public:
	enum SurfaceFlags {
		SURFACE_UV2 = 1, // the second uv set as UV2
		SURFACE_COLOR = 2, // the vertex colours as COLOR
		SURFACE_SKIN = 4, // bones and weights: a vertex' joint is joint_map[joint]
		SURFACE_ON_BONE = 8, // every vertex moves with bone joint_map[0]
		SURFACE_SHARED = 16, // may lie in vertex and index buffers it shares with other meshes
	};

	struct SurfaceRequest {
		const ms2nif::Mesh *mesh;
		const int32_t *joint_map;
		int32_t joint_count;
		int32_t flags;
	};

	struct ServerApi {
		const ms2nif::Api *core;
		int32_t surface_request_size;
		int32_t reserved;
	};

protected:
	static void _bind_methods();

public:
	static int64_t get_api();
	// The mesh of a SurfaceRequest at that address: one surface without a material, null when it has no face. The faces are turned
	// round, as this engine takes the other winding for a front; a mesh without tangents gets some frame, as a shader that
	// reads one needs it.
	static Ref<ArrayMesh> make_mesh(int64_t p_request);
};
