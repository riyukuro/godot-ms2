/**************************************************************************/
/*  bindless_block.h                                                      */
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

#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/rendering_device.h"

// The path tracer's bindless texture tables. One per texture type, each with its own index space and index 0 a white
// default of that type. In the ray tracing set: binding 0 texture2DArray[MAX_2D_ARRAY_TEXTURES], binding 1
// texture3D[MAX_3D_TEXTURES] (fixed size, unused slots hold the default) and binding 2 texture2D[] (variable count,
// which Vulkan allows only on the highest binding).
class BindlessBlock {
public:
	constexpr static uint32_t MAX_BINDLESS_TEXTURES = 128000;
	constexpr static uint32_t MAX_2D_ARRAY_TEXTURES = 256;
	constexpr static uint32_t MAX_3D_TEXTURES = 64;

	enum Table {
		TABLE_2D,
		TABLE_2D_ARRAY,
		TABLE_3D,
		TABLE_MAX,
	};

	constexpr static uint32_t BINDING_2D_ARRAY = 0;
	constexpr static uint32_t BINDING_3D = 1;
	constexpr static uint32_t BINDING_2D = 2;

	uint32_t add_texture(RID p_texture, Table p_table = TABLE_2D);

	void initialize(RenderingDevice *p_rd);

	void begin_frame();

	// Drops the textures that are gone without a set of its own to tell by (consumers of create_uniform_set only).
	// r_dead: per table, true for the slots that were freed by this call.
	void scrub(LocalVector<bool> (&r_dead)[TABLE_MAX]);

	// Whether a texture of the tables is gone: no set can be made then before a scrub.
	bool has_dead_textures() const;

	void finalize(RID p_shader, uint32_t p_set_index);

	// For consumers whose set layout differs from the finalized one (e.g. other shader stages).
	// Recreate when get_version() changes. p_2d_only: the set holds only the texture2D table, at binding 0.
	// p_first: uniforms of the consumer; they take the bindings from 0 and the tables move up behind them.
	RID create_uniform_set(RID p_shader, uint32_t p_set_index, bool p_2d_only = false, const Vector<RD::Uniform> &p_first = Vector<RD::Uniform>()) const;
	uint64_t get_version() const { return version; }

	RID get_uniform_set() const { return uniform_set; }
	uint32_t get_texture_count(Table p_table = TABLE_2D) const { return tables[p_table].textures.size(); }
	RID get_texture(uint32_t p_index, Table p_table) const { return tables[p_table].textures[p_index]; }
	bool is_initialized() const { return rd != nullptr; }
	bool is_finalized() const { return uniform_set.is_valid(); }

	void clear();
	~BindlessBlock();

	struct TextureTable {
		LocalVector<RID> textures;
		HashMap<RID, uint32_t> texture_to_index;
		LocalVector<uint32_t> free_indices;
		uint32_t free_indices_count = 0; // logical top to avoid resize of free_indices array
		uint32_t max_textures = 0;
		RID default_texture;

		// Rebuilds texture_to_index and frees the slots of textures that are gone. p_is_valid(RID): the texture still exists.
		template <typename IsValid>
		void scrub(IsValid p_is_valid) {
			texture_to_index.clear();
			texture_to_index[default_texture] = 0;

			for (uint32_t i = 1; i < textures.size(); i++) {
				if (textures[i] == default_texture) {
					// Freed by an earlier scrub and still on the freelist. The default is valid: mapping it to this slot
					// would hand the slot out twice, once as the default and once to the next texture that takes it.
					continue;
				}
				if (p_is_valid(textures[i])) {
					texture_to_index[textures[i]] = i;
					continue;
				}
				textures[i] = default_texture;
				if (free_indices_count < free_indices.size()) {
					free_indices[free_indices_count] = i;
				} else {
					free_indices.push_back(i);
				}
				++free_indices_count;
			}
		}
	};

private:
	RenderingDevice *rd = nullptr;
	TextureTable tables[TABLE_MAX];
	RID uniform_set;
	bool needs_refinalize = false;
	uint64_t version = 0;

	void _append_table(Vector<RD::Uniform> &r_uniforms, Table p_table, uint32_t p_binding, bool p_round_up = false) const;
};
