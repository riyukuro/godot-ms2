/**************************************************************************/
/*  ms2_nif_core.h                                                        */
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

// Reads the geometry of a nif file (NIF 20.5 and later, NiMesh with data streams) straight from the file's bytes: only the
// block table is walked, and a mesh's streams are turned into vertex, index and skin arrays in one pass. What a mesh is drawn
// with (properties, controllers, tags) is the game's to read. Nothing here uses the engine, so the file can be built and
// tested alone. A File keeps no copy: the bytes must live as long as it does. A File never changes, so any number of threads
// may read meshes from it.

#include <cstdint>

namespace ms2nif {

struct File;
struct Mesh;

enum RequestFlags {
	REQUEST_SKINNED = 1, // the mesh has a skin: the bind pose streams first, joints and weights read
	REQUEST_TO_ROOT = 2, // positions and directions go through to_root
	REQUEST_FIRST_TARGET = 4, // the positions are the first target alone, whatever the weights
	REQUEST_KEEP_TARGETS = 8, // the targets stay with the mesh (PART_TARGETS, mesh_weighted)
};

struct Request {
	int32_t block; // the NiMesh
	int32_t flags;
	double rotation[9], position[3], scale; // to_root: row-major for column vectors
	const int32_t *joints; // the number each bone of the skin has for the game
	int32_t joint_count;
	// A mesh without a skin whose positions are a sum of targets: the first one, and each other one times its weight. Files name the
	// targets MORPH_POSITION and number them. A mesh that has not all of them, or no weights, keeps its stored positions.
	int32_t targets; // how many, 0: none
	const float *weights; // one for each target, the first of no use; not a number: the weight the file has
};

enum MeshParts {
	PART_POSITION = 0, // 3 floats a vertex
	PART_NORMAL, // 3, unit length
	PART_TANGENT, // 3
	PART_BINORMAL, // 3
	PART_UV0, // 2
	PART_UV1,
	PART_UV2,
	PART_UV3,
	PART_COLOR, // 4, 0 to 1
	PART_WEIGHTS, // 4, sum 1
	PART_JOINTS, // 4 int32
	PART_INDEX, // int32: triangles (or lines) in the file's winding
	PART_TARGETS, // 3 a vertex for each target, one target after the other; the first is whole, the others are offsets
	PART_TARGET_WEIGHTS, // one a target; there whenever the targets were found
	PART_COUNT,
};

enum InfoFlags {
	INFO_LINES = 1,
	INFO_EMPTY = 2, // no face is left once those with a vertex that is no number are dropped
	INFO_OTHER_REGIONS = 4, // a stream has other submesh regions than the positions
	INFO_SHARED_VERTICES = 8, // submeshes share vertices under different bone palettes
	INFO_READABLE = 16, // positions as three floats in a stream the processor may read
};

struct Info {
	int32_t vertices, flags;
	int32_t counts[PART_COUNT]; // elements (floats or int32) of each part, 0: the mesh has none
};

struct FileInfo {
	int32_t blocks, types, strings, roots;
	uint32_t version, user_version;
};

struct Api {
	int32_t version;
	int32_t request_size;
	// Null when the file is not one this reads, with the reason in `error`.
	File *(*open)(const uint8_t *bytes, int64_t length, FileInfo *info, char *error, int32_t error_size);
	void (*close)(File *file);
	// A block's place in the file, its length and its type's number; false when there is no such block.
	int32_t (*block)(const File *file, int32_t block, int32_t *offset, int32_t *length, int32_t *type);
	Mesh *(*mesh_read)(const File *file, const Request *request, Info *info, char *error, int32_t error_size);
	const void *(*mesh_part)(const Mesh *mesh, int32_t part);
	void (*mesh_info)(const Mesh *mesh, Info *info);
	void (*mesh_free)(Mesh *mesh);
	// Marks in used[0..count) the joints a vertex has a weight on; the first vertex' first joint when none has.
	void (*mesh_joints)(const Mesh *mesh, uint8_t *used, int32_t count);
	// Grows the box (lowest x, y, z, highest x, y, z) of each entry by the vertices it moves: a vertex belongs to map[joint] for each
	// joint it has a weight on, every vertex of a mesh without a skin to map[0]. any[entry] tells that a box holds something.
	void (*mesh_boxes)(const Mesh *mesh, const int32_t *map, int32_t map_count, float *boxes, uint8_t *any);
	// The same mesh with its positions at one weight for every target but the first; the rest is shared, and either may be freed first.
	// Null when the mesh kept no targets.
	Mesh *(*mesh_weighted)(const Mesh *mesh, float weight, Info *info);
};

const Api *api();

} // namespace ms2nif
