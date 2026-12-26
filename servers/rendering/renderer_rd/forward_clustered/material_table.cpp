/**************************************************************************/
/*  material_table.cpp                                                    */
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

#include "material_table.h"

using namespace RendererSceneRenderImplementation;

void MaterialTable::initialize(TextureLostFunc p_texture_lost) {
	texture_lost = p_texture_lost;
	textures.initialize(RD::get_singleton());
	pages.resize(START_PAGES);
	shadow.resize(START_PAGES * PAGE_SIZE);
	memset(shadow.ptr(), 0, shadow.size());
	initialized = true;
}

void MaterialTable::set_shader(RID p_shader, uint32_t p_set_index) {
	shader = p_shader;
	set_index = p_set_index;
}

void MaterialTable::clear() {
	if (!initialized) {
		return;
	}
	if (is_set_valid()) {
		RD::get_singleton()->free_rid(uniform_set);
	}
	uniform_set = RID();
	if (buffer.is_valid()) {
		RD::get_singleton()->free_rid(buffer);
		buffer = RID();
	}
	textures.clear();
	initialized = false;
}

bool MaterialTable::is_set_valid() const {
	return uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(uniform_set);
}

void MaterialTable::_allocate(Row &r_row, uint32_t p_stride) {
	uint32_t page_index = UINT32_MAX;
	uint32_t free_page = UINT32_MAX;
	for (uint32_t i = 0; i < pages.size(); i++) {
		if (pages[i].stride == p_stride && !pages[i].free_rows.is_empty()) {
			page_index = i;
			break;
		}
		if (pages[i].stride == 0 && free_page == UINT32_MAX) {
			free_page = i;
		}
	}
	if (page_index == UINT32_MAX) {
		if (free_page == UINT32_MAX) {
			free_page = pages.size();
			_resize(pages.size() + MAX(pages.size() / 4, GROW_PAGES));
		}
		page_index = free_page;
		Page &page = pages[page_index];
		page.stride = p_stride;
		// Rows are indexed in units of their stride from the start of the buffer, so the first one starts at a multiple of it.
		const uint32_t start = page_index * PAGE_SIZE;
		page.first = (start + p_stride - 1) / p_stride;
		const uint32_t end = (start + PAGE_SIZE) / p_stride;
		page.used = 0;
		page.free_rows.clear();
		for (uint32_t i = end; i > page.first; i--) {
			page.free_rows.push_back(i - 1);
		}
	}
	Page &page = pages[page_index];
	r_row.stride = p_stride;
	r_row.index = page.free_rows[page.free_rows.size() - 1];
	page.free_rows.resize(page.free_rows.size() - 1);
	page.used++;
}

void MaterialTable::_resize(uint32_t p_pages) {
	LocalVector<uint8_t> resized; // LocalVector::resize keeps the memory of a larger size.
	resized.resize(p_pages * PAGE_SIZE);
	const uint32_t kept = MIN(shadow.size(), resized.size());
	memcpy(resized.ptr(), shadow.ptr(), kept);
	memset(resized.ptr() + kept, 0, resized.size() - kept);
	SWAP(shadow, resized);
	pages.resize(p_pages);
}

// Lays the rows out anew in a smaller table when much of it is unused.
void MaterialTable::_trim() {
	if (pages.size() <= START_PAGES) {
		return;
	}
	HashMap<uint32_t, uint32_t> row_counts;
	for (const Page &page : pages) {
		if (page.stride != 0) {
			row_counts[page.stride] += page.used;
		}
	}
	uint32_t needed = 0;
	for (const KeyValue<uint32_t, uint32_t> &E : row_counts) {
		needed += Math::division_round_up(E.value, PAGE_SIZE / E.key - 1); // A page may lose a row to the alignment of its first one.
	}
	const uint32_t target = MAX(needed + needed / 8, START_PAGES);
	if (target + MAX(target / 4, GROW_PAGES) > pages.size()) {
		return;
	}
	LocalVector<uint8_t> old_shadow;
	SWAP(shadow, old_shadow);
	pages.clear();
	_resize(target);
	for (Row *row : rows) {
		if (row->stride == 0) {
			continue;
		}
		const uint8_t *data = old_shadow.ptr() + row->index * row->stride;
		_allocate(*row, row->stride);
		const uint32_t offset = row->index * row->stride;
		memcpy(shadow.ptr() + offset, data, row->stride);
		pages[offset / PAGE_SIZE].dirty = true;
	}
	dirty_from = 0;
	dirty_to = pages.size();
}

void MaterialTable::_release(Row &r_row) {
	Page &page = pages[r_row.index * r_row.stride / PAGE_SIZE];
	page.free_rows.push_back(r_row.index);
	page.used--;
	if (page.used == 0) {
		page.stride = 0;
		page.free_rows.reset();
	}
	r_row.stride = 0;
}

void MaterialTable::write_row(Row &r_row, void *p_owner, uint32_t p_stride, const uint8_t *p_data) {
	MutexLock lock(mutex);
	if (r_row.stride != p_stride) {
		if (r_row.stride != 0) {
			_release(r_row);
		}
		_allocate(r_row, p_stride);
	}
	if (r_row.list_index == UINT32_MAX) {
		r_row.owner = p_owner;
		r_row.list_index = rows.size();
		rows.push_back(&r_row);
	}
	const uint32_t offset = r_row.index * p_stride;
	memcpy(shadow.ptr() + offset, p_data, p_stride);
	const uint32_t page = offset / PAGE_SIZE;
	pages[page].dirty = true;
	dirty_from = MIN(dirty_from, page);
	dirty_to = MAX(dirty_to, page + 1);
}

void MaterialTable::free_row(Row &r_row) {
	MutexLock lock(mutex);
	if (!initialized) {
		return;
	}
	if (r_row.stride != 0) {
		_release(r_row);
	}
	if (r_row.list_index != UINT32_MAX) {
		Row *last = rows[rows.size() - 1];
		rows[r_row.list_index] = last;
		last->list_index = r_row.list_index;
		rows.resize(rows.size() - 1);
		r_row.list_index = UINT32_MAX;
	}
	r_row.textures.clear();
}

void MaterialTable::before_updates() {
	if (!initialized) {
		return;
	}
	MutexLock lock(mutex);
	if (++updates_since_trim >= 64 && !rows_fixed) {
		updates_since_trim = 0;
		_trim();
	}
	_check_textures();
}

void MaterialTable::_check_textures() {
	// The device frees a set with the first of its textures. A texture can also go before a set was made with it.
	if (!has_lost_textures()) {
		return;
	}
	LocalVector<bool> dead[BindlessBlock::TABLE_MAX];
	textures.scrub(dead);
	for (Row *row : rows) {
		for (uint32_t texture : row->textures) {
			if (dead[texture >> 24][texture & 0xFFFFFF]) {
				texture_lost(row->owner);
				break;
			}
		}
	}
}

void MaterialTable::flush() {
	MutexLock lock(mutex);
	RD *rd = RD::get_singleton();
	if (buffer_pages != pages.size()) {
		// Pages that were written since the last flush are dirty; the device copies the others.
		const RID resized = rd->storage_buffer_create(shadow.size());
		rd->set_resource_name(resized, "Material Table");
		if (is_set_valid()) {
			rd->free_rid(uniform_set);
		}
		uniform_set = RID();
		if (buffer.is_valid()) {
			rd->buffer_copy(buffer, resized, 0, 0, MIN(buffer_pages, pages.size()) * PAGE_SIZE);
			rd->free_rid(buffer);
		}
		buffer = resized;
		buffer_pages = pages.size();
	}
	if (dirty_from != UINT32_MAX) {
		// Neighbouring pages go in one copy: each copy between draws costs a barrier.
		uint32_t i = dirty_from;
		while (i < dirty_to) {
			if (!pages[i].dirty) {
				i++;
				continue;
			}
			uint32_t end = i;
			while (end < dirty_to && pages[end].dirty) {
				pages[end].dirty = false;
				end++;
			}
			rd->buffer_update(buffer, i * PAGE_SIZE, (end - i) * PAGE_SIZE, shadow.ptr() + i * PAGE_SIZE);
			i = end;
		}
	}
	dirty_from = UINT32_MAX;
	dirty_to = 0;

	if (_is_set_due()) {
		if (is_set_valid()) {
			rd->free_rid(uniform_set);
		}
		RD::Uniform u;
		u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
		u.binding = 0;
		u.append_id(buffer);
		uniform_set = textures.create_uniform_set(shader, set_index, false, Vector<RD::Uniform>{ u });
		set_version = textures.get_version();
		set_builds++;
		ERR_FAIL_COND_MSG(!uniform_set.is_valid(), "The uniform set of the material table could not be created.");
		rd->set_resource_name(uniform_set, "Material Table Set");
	}
}
