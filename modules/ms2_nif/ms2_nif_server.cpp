/**************************************************************************/
/*  ms2_nif_server.cpp                                                    */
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

#include "ms2_nif_server.h"

#include "core/object/class_db.h"

static Vector3 vector_at(const float *p_from, int p_vertex) {
	return Vector3(p_from[p_vertex * 3], p_from[p_vertex * 3 + 1], p_from[p_vertex * 3 + 2]);
}

template <typename T>
static Vector<T> copy_of(const float *p_from, int p_count) {
	static_assert(sizeof(T) % sizeof(float) == 0);
	Vector<T> v;
	v.resize(p_count);
	memcpy((void *)v.ptrw(), p_from, sizeof(T) * p_count);
	return v;
}

int64_t MS2NifServer::get_api() {
	static const ServerApi a = { ms2nif::api(), int32_t(sizeof(SurfaceRequest)), 0 };
	return int64_t(&a);
}

Ref<ArrayMesh> MS2NifServer::make_mesh(int64_t p_request) {
	const SurfaceRequest *q = reinterpret_cast<const SurfaceRequest *>(p_request);
	ERR_FAIL_COND_V(!q || !q->mesh, Ref<ArrayMesh>());
	const ms2nif::Api *a = ms2nif::api();
	ms2nif::Info info;
	a->mesh_info(q->mesh, &info);
	const int nv = info.vertices;
	if (nv == 0 || info.counts[ms2nif::PART_INDEX] < 3) {
		return Ref<ArrayMesh>();
	}
	// null: the mesh has no such part, or one of another size than its vertices ask for
	const auto part = [&](int p_part, int p_width) { return info.counts[p_part] == nv * p_width ? static_cast<const float *>(a->mesh_part(q->mesh, p_part)) : nullptr; };
	const float *position = part(ms2nif::PART_POSITION, 3);
	ERR_FAIL_NULL_V(position, Ref<ArrayMesh>());

	Array arrays;
	arrays.resize(Mesh::ARRAY_MAX);
	static_assert(sizeof(Vector3) == 12 && sizeof(Vector2) == 8 && sizeof(Color) == 16);
	arrays[Mesh::ARRAY_VERTEX] = copy_of<Vector3>(position, nv);
	const float *normal = part(ms2nif::PART_NORMAL, 3), *tangent = part(ms2nif::PART_TANGENT, 3), *binormal = part(ms2nif::PART_BINORMAL, 3);
	if (normal) {
		arrays[Mesh::ARRAY_NORMAL] = copy_of<Vector3>(normal, nv);
	}
	{
		PackedFloat32Array t;
		t.resize(nv * 4);
		float *w = t.ptrw();
		for (int i = 0; i < nv; i++, w += 4) {
			const Vector3 n = normal ? vector_at(normal, i) : Vector3(0, 1, 0);
			Vector3 at;
			w[3] = 1;
			if (tangent) {
				at = vector_at(tangent, i);
				if (normal && binormal && n.cross(at).dot(vector_at(binormal, i)) < 0) {
					w[3] = -1;
				}
			} else {
				at = n.cross(Math::abs(n.y) < 0.9f ? Vector3(0, 1, 0) : Vector3(1, 0, 0)).normalized();
			}
			w[0] = at.x;
			w[1] = at.y;
			w[2] = at.z;
		}
		arrays[Mesh::ARRAY_TANGENT] = t;
	}
	if (const float *uv = part(ms2nif::PART_UV0, 2)) {
		arrays[Mesh::ARRAY_TEX_UV] = copy_of<Vector2>(uv, nv);
	}
	if (const float *uv = (q->flags & SURFACE_UV2) ? part(ms2nif::PART_UV1, 2) : nullptr) {
		arrays[Mesh::ARRAY_TEX_UV2] = copy_of<Vector2>(uv, nv);
	}
	if (const float *color = (q->flags & SURFACE_COLOR) ? part(ms2nif::PART_COLOR, 4) : nullptr) {
		arrays[Mesh::ARRAY_COLOR] = copy_of<Color>(color, nv);
	}
	if (q->flags & (SURFACE_SKIN | SURFACE_ON_BONE)) {
		PackedInt32Array bones;
		PackedFloat32Array weights;
		bones.resize(nv * 4);
		weights.resize(nv * 4);
		int32_t *b = bones.ptrw();
		float *w = weights.ptrw();
		if (q->flags & SURFACE_SKIN) {
			const float *weight = part(ms2nif::PART_WEIGHTS, 4);
			ERR_FAIL_COND_V(info.counts[ms2nif::PART_JOINTS] != nv * 4 || !weight, Ref<ArrayMesh>());
			const int32_t *joints = static_cast<const int32_t *>(a->mesh_part(q->mesh, ms2nif::PART_JOINTS));
			for (int i = 0; i < nv * 4; i++) {
				ERR_FAIL_INDEX_V(joints[i], q->joint_count, Ref<ArrayMesh>());
				b[i] = q->joint_map[joints[i]];
			}
			memcpy(w, weight, sizeof(float) * nv * 4);
		} else {
			ERR_FAIL_COND_V(q->joint_count < 1, Ref<ArrayMesh>());
			memset(b, 0, sizeof(int32_t) * nv * 4);
			memset(w, 0, sizeof(float) * nv * 4);
			for (int i = 0; i < nv; i++) {
				b[i * 4] = q->joint_map[0];
				w[i * 4] = 1;
			}
		}
		arrays[Mesh::ARRAY_BONES] = bones;
		arrays[Mesh::ARRAY_WEIGHTS] = weights;
	}
	{
		PackedInt32Array index;
		index.resize(info.counts[ms2nif::PART_INDEX]);
		int32_t *w = index.ptrw();
		memcpy(w, a->mesh_part(q->mesh, ms2nif::PART_INDEX), sizeof(int32_t) * index.size());
		for (int i = 0; i + 2 < index.size(); i += 3) {
			SWAP(w[i + 1], w[i + 2]);
		}
		arrays[Mesh::ARRAY_INDEX] = index;
	}
	Ref<ArrayMesh> mesh;
	mesh.instantiate();
	const uint64_t format = (q->flags & SURFACE_SHARED) ? uint64_t(RSE::ARRAY_FLAG_SHARED_BUFFERS) : 0;
	mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, TypedArray<Array>(), Dictionary(), BitField<Mesh::ArrayFormat>(format));
	return mesh->get_surface_count() ? mesh : Ref<ArrayMesh>();
}

void MS2NifServer::_bind_methods() {
	ClassDB::bind_static_method("MS2NifServer", D_METHOD("get_api"), &MS2NifServer::get_api);
	ClassDB::bind_static_method("MS2NifServer", D_METHOD("make_mesh", "request"), &MS2NifServer::make_mesh);
}
