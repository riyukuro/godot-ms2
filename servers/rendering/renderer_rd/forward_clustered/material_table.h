/**************************************************************************/
/*  material_table.h                                                      */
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

#include "servers/rendering/renderer_rd/bindless_block.h"

#include "core/os/mutex.h"
#include "core/templates/local_vector.h"

namespace RendererSceneRenderImplementation {

// Parameters and textures of all materials whose shader has render_mode material_table, in one uniform set. A material
// owns a row of the parameter buffer; the row holds its uniforms and the numbers of its textures in the bindless arrays.
// Draws of different materials then need no other binding and can share one indirect call.
//
// Set layout: binding 0 the rows, then the tables of BindlessBlock (2D arrays, 3D, 2D with the variable count last).
class MaterialTable {
public:
	// One table material. The owner keeps it as a member and calls free_row before it dies.
	struct Row {
		uint32_t stride = 0; // 0: no row.
		uint32_t index = 0; // In units of stride, as the shader indexes the buffer.
		LocalVector<uint32_t> textures; // Table << 24 | slot of every texture the row names.
		void *owner = nullptr;
		uint32_t list_index = UINT32_MAX;
	};

	constexpr static uint32_t PAGE_SIZE = 16384;
	constexpr static uint32_t MAX_STRIDE = PAGE_SIZE / 4;
	constexpr static uint32_t START_PAGES = 32;
	constexpr static uint32_t GROW_PAGES = 32; // At least; a quarter of the table when that is more.

	// Called for each material that named a texture which is gone. The owner queues an update of its textures.
	typedef void (*TextureLostFunc)(void *p_owner);

	void initialize(TextureLostFunc p_texture_lost);
	bool is_initialized() const { return initialized; }
	void set_shader(RID p_shader, uint32_t p_set_index);
	void clear();

	void write_row(Row &r_row, void *p_owner, uint32_t p_stride, const uint8_t *p_data);
	void free_row(Row &r_row);
	uint32_t add_texture(RID p_texture, BindlessBlock::Table p_table) { return textures.add_texture(p_texture, p_table); }

	// Before the materials of a frame are updated: gives back room that is no longer needed, finds textures that are gone
	// and tells their materials.
	void before_updates();
	// Rows keep their places while this is on: lists of the frame may already name them.
	void set_rows_fixed(bool p_fixed) { rows_fixed = p_fixed; }
	// Uploads changed rows and renews the set when needed. Not inside a draw list.
	void flush();
	bool is_dirty() const { return dirty_from != UINT32_MAX || buffer_pages != pages.size() || _is_set_due(); }
	bool is_set_valid() const;
	// Whether the next flush would make a set of textures that are gone, with the materials of the frame already updated.
	bool has_lost_textures() const { return _is_set_due() && textures.has_dead_textures(); }
	RID get_uniform_set() const { return uniform_set; }

	// For the statistics.
	uint32_t get_set_builds() const { return set_builds; }

private:
	struct Page {
		uint32_t stride = 0; // 0: free.
		uint32_t first = 0; // Index of the first row, in units of stride.
		uint32_t used = 0;
		LocalVector<uint32_t> free_rows;
		bool dirty = false;
	};

	bool initialized = false;
	TextureLostFunc texture_lost = nullptr;
	BindlessBlock textures;
	Mutex mutex;

	RID shader;
	uint32_t set_index = 0;

	RID buffer;
	uint32_t buffer_pages = 0;
	LocalVector<uint8_t> shadow;
	LocalVector<Page> pages;
	uint32_t dirty_from = UINT32_MAX;
	uint32_t dirty_to = 0;

	RID uniform_set;
	uint64_t set_version = UINT64_MAX;
	uint32_t set_builds = 0;

	LocalVector<Row *> rows;

	uint32_t updates_since_trim = 0;
	bool rows_fixed = false;

	void _allocate(Row &r_row, uint32_t p_stride);
	void _resize(uint32_t p_pages);
	void _trim();
	void _check_textures();
	bool _is_set_due() const { return set_version != textures.get_version() || !is_set_valid(); }
	void _release(Row &r_row);
};

} // namespace RendererSceneRenderImplementation
