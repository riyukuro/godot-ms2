/**************************************************************************/
/*  bindless_block.cpp                                                    */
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

#include "bindless_block.h"

#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"

void BindlessBlock::initialize(RenderingDevice *p_rd) {
	ERR_FAIL_NULL(p_rd);

	rd = p_rd;

	RendererRD::TextureStorage *ts = RendererRD::TextureStorage::get_singleton();
	const RendererRD::TextureStorage::DefaultRDTexture defaults[TABLE_MAX] = {
		RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE,
		RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE,
		RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE,
	};
	const uint32_t max_textures[TABLE_MAX] = { MAX_BINDLESS_TEXTURES, MAX_2D_ARRAY_TEXTURES, MAX_3D_TEXTURES };
	for (uint32_t t = 0; t < TABLE_MAX; t++) {
		TextureTable &table = tables[t];
		table.default_texture = ts->texture_rd_get_default(defaults[t]);
		table.max_textures = max_textures[t];
		table.textures.push_back(table.default_texture);
		table.texture_to_index[table.default_texture] = 0;
	}
}

void BindlessBlock::begin_frame() {
	if (!is_initialized()) {
		return;
	}

	bool set_valid = uniform_set.is_valid() && rd->uniform_set_is_valid(uniform_set);
	if (set_valid) {
		return;
	}

	// Uniform set was externally invalidated (a texture was destroyed/recreated).
	// Scrub dead RIDs: replace with default and add slots to the freelist.
	uniform_set = RID();

	for (uint32_t t = 0; t < TABLE_MAX; t++) {
		tables[t].scrub([this](RID p_texture) { return rd->texture_is_valid(p_texture); });
	}

	needs_refinalize = true;
	version++;
}

void BindlessBlock::scrub(LocalVector<bool> (&r_dead)[TABLE_MAX]) {
	for (uint32_t t = 0; t < TABLE_MAX; t++) {
		TextureTable &table = tables[t];
		LocalVector<bool> &dead = r_dead[t];
		dead.resize(table.textures.size());
		for (uint32_t i = 0; i < table.textures.size(); i++) {
			dead[i] = table.textures[i] != table.default_texture && !rd->texture_is_valid(table.textures[i]);
		}
		table.scrub([this](RID p_texture) { return rd->texture_is_valid(p_texture); });
	}
	version++;
}

bool BindlessBlock::has_dead_textures() const {
	for (const TextureTable &table : tables) {
		for (const RID &texture : table.textures) {
			if (texture != table.default_texture && !rd->texture_is_valid(texture)) {
				return true;
			}
		}
	}
	return false;
}

uint32_t BindlessBlock::add_texture(RID p_texture, Table p_table) {
	ERR_FAIL_COND_V_MSG(!is_initialized(), 0, "BindlessBlock not initialized. Call initialize() first.");
	ERR_FAIL_INDEX_V(p_table, TABLE_MAX, 0);
	TextureTable &table = tables[p_table];

	// Substitute null/stale RIDs with the default white texture.
	if (!p_texture.is_valid() || !rd->texture_is_valid(p_texture)) {
		p_texture = table.default_texture;
	}

	HashMap<RID, uint32_t>::Iterator it = table.texture_to_index.find(p_texture);
	if (it != table.texture_to_index.end()) {
		return it->value;
	}

	// One texture that does not fit its binding would make the set of all of them impossible.
	const RD::TextureFormat format = rd->texture_get_format(p_texture);
	if (format.texture_type != rd->texture_get_format(table.default_texture).texture_type || !(format.usage_bits & RD::TEXTURE_USAGE_SAMPLING_BIT)) {
		ERR_PRINT_ONCE(vformat("BindlessBlock: A texture is not of the type of table %d or cannot be sampled. Using default texture.", p_table));
		return 0;
	}

	if (table.textures.size() >= table.max_textures && table.free_indices_count == 0) {
		ERR_PRINT_ONCE(vformat("BindlessBlock: Maximum texture count exceeded (%d) in table %d. Using default texture.", table.max_textures, p_table));
		return 0;
	}

	if (is_finalized()) {
		needs_refinalize = true;
	}

	uint32_t index;
	if (table.free_indices_count > 0) {
		--table.free_indices_count;
		index = table.free_indices[table.free_indices_count];
		table.textures[index] = p_texture;
	} else {
		index = table.textures.size();
		table.textures.push_back(p_texture);
	}

	table.texture_to_index[p_texture] = index;
	version++;
	return index;
}

void BindlessBlock::_append_table(Vector<RD::Uniform> &r_uniforms, Table p_table, uint32_t p_binding, bool p_round_up) const {
	const TextureTable &table = tables[p_table];
	RD::Uniform u;
	u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
	u.binding = p_binding;
	// Only the texture2D table is variable; the fixed ones fill every slot (no partially bound flag on them).
	u.variable_count = p_table == TABLE_2D;
	uint32_t count = table.max_textures;
	if (u.variable_count) {
		// The device keeps a descriptor pool per count, so a table that grows by a texture should mostly keep its count.
		count = p_round_up ? MIN(MAX(Math::next_power_of_2(table.textures.size()), 256u), table.max_textures) : table.textures.size();
	}
	for (uint32_t i = 0; i < count; i++) {
		u.append_id(i < table.textures.size() ? table.textures[i] : table.default_texture);
	}
	r_uniforms.push_back(u);
}

RID BindlessBlock::create_uniform_set(RID p_shader, uint32_t p_set_index, bool p_2d_only, const Vector<RD::Uniform> &p_first) const {
	ERR_FAIL_COND_V_MSG(!is_initialized(), RID(), "BindlessBlock not initialized.");

	Vector<RD::Uniform> uniforms = p_first;
	const uint32_t first = p_first.size();
	if (p_2d_only) {
		_append_table(uniforms, TABLE_2D, first);
	} else {
		_append_table(uniforms, TABLE_2D_ARRAY, first + BINDING_2D_ARRAY);
		_append_table(uniforms, TABLE_3D, first + BINDING_3D);
		_append_table(uniforms, TABLE_2D, first + BINDING_2D, first > 0);
	}

	return rd->uniform_set_create(uniforms, p_shader, p_set_index);
}

void BindlessBlock::finalize(RID p_shader, uint32_t p_set_index) {
	ERR_FAIL_COND_MSG(!is_initialized(), "BindlessBlock not initialized.");
	ERR_FAIL_COND_MSG(tables[TABLE_2D].textures.is_empty(), "BindlessBlock has no textures.");

	if (is_finalized() && !needs_refinalize && rd->uniform_set_is_valid(uniform_set)) {
		return;
	}

	if (uniform_set.is_valid() && rd->uniform_set_is_valid(uniform_set)) {
		rd->free_rid(uniform_set);
	}
	uniform_set = create_uniform_set(p_shader, p_set_index);
	ERR_FAIL_COND_MSG(!uniform_set.is_valid(), "Failed to create bindless uniform set.");
	rd->set_resource_name(uniform_set, "Bindless Texture Set");

	needs_refinalize = false;
}

void BindlessBlock::clear() {
	if (uniform_set.is_valid() && rd && rd->uniform_set_is_valid(uniform_set)) {
		rd->free_rid(uniform_set);
	}
	uniform_set = RID();
	for (uint32_t t = 0; t < TABLE_MAX; t++) {
		tables[t] = TextureTable();
	}
	rd = nullptr;
}

BindlessBlock::~BindlessBlock() {
	clear();
}
