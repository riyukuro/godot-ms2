/**************************************************************************/
/*  mesh_pool.cpp                                                         */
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

#include "mesh_pool.h"

bool MeshPool::_take(LocalVector<Page::Range> &r_ranges, uint32_t p_count, uint32_t &r_from) {
	for (uint32_t i = 0; i < r_ranges.size(); i++) {
		Page::Range &range = r_ranges[i];
		if (range.count < p_count) {
			continue;
		}
		r_from = range.from;
		range.from += p_count;
		range.count -= p_count;
		if (range.count == 0) {
			r_ranges.remove_at(i);
		}
		return true;
	}
	return false;
}

void MeshPool::_give(LocalVector<Page::Range> &r_ranges, uint32_t p_from, uint32_t p_count) {
	uint32_t i = 0;
	while (i < r_ranges.size() && r_ranges[i].from < p_from) {
		i++;
	}
	const bool joins_previous = i > 0 && r_ranges[i - 1].from + r_ranges[i - 1].count == p_from;
	const bool joins_next = i < r_ranges.size() && p_from + p_count == r_ranges[i].from;
	if (joins_previous && joins_next) {
		r_ranges[i - 1].count += p_count + r_ranges[i].count;
		r_ranges.remove_at(i);
	} else if (joins_previous) {
		r_ranges[i - 1].count += p_count;
	} else if (joins_next) {
		r_ranges[i].from = p_from;
		r_ranges[i].count += p_count;
	} else {
		Page::Range range;
		range.from = p_from;
		range.count = p_count;
		r_ranges.insert(i, range);
	}
}

MeshPool::Page *MeshPool::_create_page(const Layout &p_layout, uint32_t p_vertices) {
	RD *rd = RD::get_singleton();
	Page *page = memnew(Page);
	page->layout = p_layout;
	page->vertices = p_vertices;
	const uint32_t indices = p_vertices * INDICES_PER_VERTEX;

	// The normals of a format without tangents are read with four components at a stride of two: see mesh_add_surface.
	const uint32_t vertex_size = (p_layout.position_stride + p_layout.normal_stride) * p_vertices + sizeof(uint16_t) * 2;
	page->vertex_buffer = rd->vertex_buffer_create(vertex_size, Vector<uint8_t>(), buffer_bits);
	rd->set_resource_name(page->vertex_buffer, "Mesh Pool Vertices");
	if (p_layout.attribute_stride > 0) {
		page->attribute_buffer = rd->vertex_buffer_create(p_layout.attribute_stride * p_vertices, Vector<uint8_t>(), buffer_bits);
		rd->set_resource_name(page->attribute_buffer, "Mesh Pool Attributes");
	}
	if (p_layout.skin_stride > 0) {
		page->skin_buffer = rd->vertex_buffer_create(p_layout.skin_stride * p_vertices, Vector<uint8_t>(), buffer_bits);
		rd->set_resource_name(page->skin_buffer, "Mesh Pool Skin");
	}
	page->index_buffer = rd->index_buffer_create(indices, RD::INDEX_BUFFER_FORMAT_UINT16, Vector<uint8_t>(), false, buffer_bits);
	rd->set_resource_name(page->index_buffer, "Mesh Pool Indices");
	page->index_array = rd->index_array_create(page->index_buffer, 0, indices);

	Page::Range all;
	all.count = p_vertices;
	page->free_vertices.push_back(all);
	all.count = indices;
	page->free_indices.push_back(all);

	uint32_t slot = 0;
	while (slot < pages.size() && pages[slot] != nullptr) {
		slot++;
	}
	if (slot == pages.size()) {
		pages.push_back(page);
	} else {
		pages[slot] = page;
	}
	page->id = slot + 1;
	page_count++;
	return page;
}

void MeshPool::_free_page(Page *p_page) {
	for (uint32_t i = 0; i < uploads.size();) {
		if (uploads[i].page == p_page) {
			uploads.remove_at(i);
		} else {
			i++;
		}
	}
	RD *rd = RD::get_singleton();
	// The arrays go with their buffers.
	rd->free_rid(p_page->vertex_buffer);
	if (p_page->attribute_buffer.is_valid()) {
		rd->free_rid(p_page->attribute_buffer);
	}
	if (p_page->skin_buffer.is_valid()) {
		rd->free_rid(p_page->skin_buffer);
	}
	rd->free_rid(p_page->index_buffer);
	pages[p_page->id - 1] = nullptr;
	page_count--;
	memdelete(p_page);
}

void MeshPool::_queue(Page *p_page, RID p_buffer, const Vector<uint8_t> &p_data, uint32_t p_from, uint32_t p_offset, uint32_t p_size) {
	if (p_size == 0) {
		return;
	}
	Upload upload;
	upload.page = p_page;
	upload.buffer = p_buffer;
	upload.data = p_data;
	upload.from = p_from;
	upload.offset = p_offset;
	upload.size = p_size;
	uploads.push_back(upload);
}

bool MeshPool::allocate(const Layout &p_layout, uint32_t p_vertex_count, uint32_t p_index_count, const Vector<uint8_t> &p_vertices, const Vector<uint8_t> &p_attributes, const Vector<uint8_t> &p_skin, const Vector<uint8_t> &p_indices, Slice &r_slice) {
	if (p_vertex_count == 0 || p_index_count == 0 || p_vertex_count > MAX_VERTICES || p_index_count > MAX_INDICES) {
		return false;
	}
	// An even count keeps the start of each index range on 4 bytes, as the path tracer reads them.
	const uint32_t index_space = p_index_count + (p_index_count & 1);

	MutexLock lock(mutex);
	Page *page = nullptr;
	uint32_t vertex = 0;
	uint32_t index = 0;
	uint32_t page_vertices = MIN_PAGE_VERTICES;
	for (Page *candidate : pages) {
		if (candidate == nullptr || !(candidate->layout == p_layout)) {
			continue;
		}
		page_vertices = MIN(MAX(page_vertices, candidate->vertices * 2), MAX_PAGE_VERTICES);
		if (!_take(candidate->free_vertices, p_vertex_count, vertex)) {
			continue;
		}
		if (!_take(candidate->free_indices, index_space, index)) {
			_give(candidate->free_vertices, vertex, p_vertex_count);
			continue;
		}
		page = candidate;
		break;
	}
	if (page == nullptr) {
		while (page_vertices < p_vertex_count || page_vertices * INDICES_PER_VERTEX < index_space) {
			page_vertices *= 2;
		}
		page = _create_page(p_layout, page_vertices);
		_take(page->free_vertices, p_vertex_count, vertex);
		_take(page->free_indices, index_space, index);
	}
	page->used++;

	r_slice.page = page;
	r_slice.vertex = vertex;
	r_slice.vertex_count = p_vertex_count;
	r_slice.index = index;
	r_slice.index_count = p_index_count;

	const uint32_t positions = p_layout.position_stride * p_vertex_count;
	_queue(page, page->vertex_buffer, p_vertices, 0, p_layout.position_stride * vertex, positions);
	_queue(page, page->vertex_buffer, p_vertices, positions, page->normal_offset() + p_layout.normal_stride * vertex, p_layout.normal_stride * p_vertex_count);
	_queue(page, page->attribute_buffer, p_attributes, 0, p_layout.attribute_stride * vertex, p_layout.attribute_stride * p_vertex_count);
	_queue(page, page->skin_buffer, p_skin, 0, p_layout.skin_stride * vertex, p_layout.skin_stride * p_vertex_count);
	_queue(page, page->index_buffer, p_indices, 0, sizeof(uint16_t) * index, sizeof(uint16_t) * p_index_count);
	upload_count.set();
	return true;
}

void MeshPool::free(Slice &r_slice) {
	if (r_slice.page == nullptr) {
		return;
	}
	MutexLock lock(mutex);
	Page *page = r_slice.page;
	_give(page->free_vertices, r_slice.vertex, r_slice.vertex_count);
	_give(page->free_indices, r_slice.index, r_slice.index_count + (r_slice.index_count & 1));
	page->used--;
	if (page->used == 0) {
		_free_page(page);
	}
	r_slice = Slice();
}

void MeshPool::flush() {
	if (!upload_count.is_set()) {
		return;
	}
	MutexLock lock(mutex);
	RD *rd = RD::get_singleton();
	for (const Upload &upload : uploads) {
		// Copies of index data have to end on 4 bytes; the range has room for it.
		if (upload.size % 4 != 0) {
			Vector<uint8_t> padded;
			padded.resize_initialized(upload.size + 4 - upload.size % 4);
			memcpy(padded.ptrw(), upload.data.ptr() + upload.from, upload.size);
			rd->buffer_update(upload.buffer, upload.offset, padded.size(), padded.ptr());
		} else {
			rd->buffer_update(upload.buffer, upload.offset, upload.size, upload.data.ptr() + upload.from);
		}
	}
	uploads.clear();
	upload_count.clear();
}

void MeshPool::clear() {
	MutexLock lock(mutex);
	for (uint32_t i = 0; i < pages.size(); i++) {
		if (pages[i] != nullptr) {
			_free_page(pages[i]);
		}
	}
	pages.clear();
	uploads.clear();
}
