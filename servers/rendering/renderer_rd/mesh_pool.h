/**************************************************************************/
/*  mesh_pool.h                                                           */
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

#include "core/os/mutex.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_enums.h"

// Shared vertex and index buffers for many small surfaces of one format. Surfaces of a page need no buffer binding
// between them, so their draws can go into one indirect call. A page has the layout of one large surface: all
// positions, then all normals and tangents, in the vertex buffer; attributes, skin and indices in their own buffers.
// A surface has the same vertex range in all of them.
class MeshPool {
public:
	// The first page of a layout is small, each further one twice the size of the one before, up to the largest.
	constexpr static uint32_t MIN_PAGE_VERTICES = 8192;
	constexpr static uint32_t MAX_PAGE_VERTICES = 32768;
	constexpr static uint32_t INDICES_PER_VERTEX = 5;
	constexpr static uint32_t MAX_VERTICES = MAX_PAGE_VERTICES / 2;
	constexpr static uint32_t MAX_INDICES = MAX_VERTICES * INDICES_PER_VERTEX;

	struct Layout {
		uint64_t format = 0;
		RSE::PrimitiveType primitive = RSE::PRIMITIVE_MAX;
		uint32_t position_stride = 0;
		uint32_t normal_stride = 0;
		uint32_t attribute_stride = 0;
		uint32_t skin_stride = 0;

		bool operator==(const Layout &p_other) const {
			return format == p_other.format && primitive == p_other.primitive && position_stride == p_other.position_stride && normal_stride == p_other.normal_stride && attribute_stride == p_other.attribute_stride && skin_stride == p_other.skin_stride;
		}
	};

	struct Page;

	// The place of one surface. page is null for a surface with buffers of its own.
	struct Slice {
		Page *page = nullptr;
		uint32_t vertex = 0;
		uint32_t vertex_count = 0;
		uint32_t index = 0;
		uint32_t index_count = 0;
	};

	struct Page {
		// Never 0 and never used twice at the same time; draws with equal ids can be merged.
		uint32_t id = 0;
		Layout layout;
		uint32_t vertices = 0; // Room for so many, and INDICES_PER_VERTEX times as many indices.
		RID vertex_buffer;
		RID attribute_buffer;
		RID skin_buffer;
		RID index_buffer; // 16 bit indices, relative to the slice.
		RID index_array;

		struct Range {
			uint32_t from = 0;
			uint32_t count = 0;
		};
		LocalVector<Range> free_vertices; // Sorted, no two touch.
		LocalVector<Range> free_indices;
		uint32_t used = 0;

		struct Version {
			uint64_t input_mask = 0;
			bool motion_vectors = false;
			RD::VertexFormatID vertex_format = 0;
			RID vertex_array;
		};
		LocalVector<Version> versions;

		uint32_t normal_offset() const { return layout.position_stride * vertices; }
	};

	// Buffers of new pages get these bits besides what the format asks for.
	void set_buffer_bits(BitField<RD::BufferCreationBits> p_bits) { buffer_bits = p_bits; }

	// False when the surface is too large to share a page. Any thread; the data reaches the device with the next flush.
	bool allocate(const Layout &p_layout, uint32_t p_vertex_count, uint32_t p_index_count, const Vector<uint8_t> &p_vertices, const Vector<uint8_t> &p_attributes, const Vector<uint8_t> &p_skin, const Vector<uint8_t> &p_indices, Slice &r_slice);
	void free(Slice &r_slice);

	// Render thread, not inside a draw list.
	void flush();
	bool has_uploads() const { return upload_count.is_set(); }

	uint32_t get_page_count() const { return page_count; }

	void clear();

private:
	struct Upload {
		Page *page = nullptr;
		RID buffer;
		Vector<uint8_t> data; // Shared with the caller, not a copy.
		uint32_t from = 0;
		uint32_t offset = 0;
		uint32_t size = 0;
	};

	Mutex mutex;
	BitField<RD::BufferCreationBits> buffer_bits = {};
	LocalVector<Page *> pages; // By id - 1, null where a page was given back.
	uint32_t page_count = 0;
	LocalVector<Upload> uploads;
	SafeFlag upload_count;

	static bool _take(LocalVector<Page::Range> &r_ranges, uint32_t p_count, uint32_t &r_from);
	static void _give(LocalVector<Page::Range> &r_ranges, uint32_t p_from, uint32_t p_count);
	Page *_create_page(const Layout &p_layout, uint32_t p_vertices);
	void _free_page(Page *p_page);
	void _queue(Page *p_page, RID p_buffer, const Vector<uint8_t> &p_data, uint32_t p_from, uint32_t p_offset, uint32_t p_size);
};
