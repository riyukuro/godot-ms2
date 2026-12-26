/**************************************************************************/
/*  ms2_capsule_sweep.cpp                                                 */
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

#include "ms2_capsule_sweep.h"

#include "godot_body_3d.h"
#include "godot_physics_server_3d.h"
#include "godot_shape_3d.h"
#include "godot_space_3d.h"
#include "ms2_capsule_cast.h"

#include "core/os/thread.h"
#include "core/templates/local_vector.h"

namespace {

using ms2cast::V;

// touches closer together than this along the sweep count as one: neighbour triangles that share the edge that is met
constexpr double SAME = 1e-3;

// the shapes near the sweep; grown when a query fills them, so none is left out
LocalVector<GodotCollisionObject3D *> found;
LocalVector<int> found_shape;
MS2CapsuleSweep::Counters counters;

// A shape's transform, from the capsule's centre at the start of the sweep.
struct Frame {
	V x, y, z, o;

	Frame(const Transform3D &p_t, const V &p_from) {
		const Basis &b = p_t.basis;
		x = { b.rows[0].x, b.rows[1].x, b.rows[2].x };
		y = { b.rows[0].y, b.rows[1].y, b.rows[2].y };
		z = { b.rows[0].z, b.rows[1].z, b.rows[2].z };
		o = V{ p_t.origin.x, p_t.origin.y, p_t.origin.z } - p_from;
	}

	V point(const Vector3 &p) const { return o + x * p.x + y * p.y + z * p.z; }
};

struct Sweep {
	ms2cast::Cast cast;
	ms2cast::Touch best;
	V face; // the touched triangle's normal
	double facing = 0; // face . dir
	int found_at = -1;
	int32_t flags = 0;
	// the mesh being tested
	const Frame *frame = nullptr;
	bool two_sided = false;
	int index = -1;

	void triangle(const GodotFaceShape3D *p_face) {
		counters.triangles++;
		V a = frame->point(p_face->vertex[0]), b = frame->point(p_face->vertex[1]), c = frame->point(p_face->vertex[2]);
		V n = (c - a).cross(b - a); // the front of Godot's winding
		double l2 = n.len2();
		if (!(l2 > 0)) {
			return;
		}
		n = n * (1 / Math::sqrt(l2));
		double rate = n.dot(cast.dir);
		if (rate > 0) {
			if (!two_sided) {
				return;
			}
			n = -n;
			rate = -rate;
		}
		// a neighbour met at the same place still counts for the face normal, so the search goes a little past the best
		ms2cast::Touch t = best;
		t.t += SAME;
		if (!ms2cast::cast_triangle(cast, a, b, c, n, two_sided, t)) {
			return;
		}
		bool same = best.hit && Math::abs(t.t - best.t) <= SAME;
		if (!best.hit || t.t < best.t) {
			best = t;
			if (same && facing < rate && (flags & MS2CapsuleSweep::TOUCH_MESH)) {
				return; // nearer by a hair, but the face met before faces the sweep more
			}
		} else if (!same || rate >= facing || !(flags & MS2CapsuleSweep::TOUCH_MESH)) {
			return;
		}
		face = n;
		facing = rate;
		found_at = index;
		flags = MS2CapsuleSweep::TOUCH_MESH | (two_sided ? MS2CapsuleSweep::TOUCH_TWO_SIDED : 0);
	}

	static bool on_triangle(void *p_self, GodotShape3D *p_face) {
		static_cast<Sweep *>(p_self)->triangle(static_cast<const GodotFaceShape3D *>(p_face));
		return false;
	}

	void solid(bool p_flat) {
		face = best.normal;
		found_at = index;
		flags = p_flat ? MS2CapsuleSweep::TOUCH_FLAT : 0;
	}

	// The touch lies flat on the face of that normal: not on an edge or corner that sticks out of its neighbours.
	bool flat_on(const V &p_normal) const { return best.normal.cross(p_normal).len2() < 2e-8 * p_normal.len2(); }
};

void put(float *r_to, const V &p_v) {
	r_to[0] = float(p_v.x);
	r_to[1] = float(p_v.y);
	r_to[2] = float(p_v.z);
}

} // namespace

// The class the physics server lets in to its bodies.
struct MS2CapsuleSweepAccess {
	static GodotBody3D *body(uint64_t p_id) {
		GodotPhysicsServer3D *server = GodotPhysicsServer3D::godot_singleton;
		if (!server) {
			return nullptr;
		}
		server->_update_shapes(); // shapes added or moved since the last call
		return server->body_owner.get_or_null(RID::from_uint64(p_id));
	}

	static bool present() { return GodotPhysicsServer3D::godot_singleton != nullptr; }
};

static int32_t _sweep(uint64_t p_body, uint64_t p_ignore, const double *p_from, const double *p_dir, double p_length, MS2CapsuleSweep::Touch *r_touch) {
	ERR_FAIL_COND_V(!Thread::is_main_thread(), -1); // the lists above are shared
	GodotBody3D *body = MS2CapsuleSweepAccess::body(p_body);
	ERR_FAIL_NULL_V(body, -1);
	GodotSpace3D *space = body->get_space();
	ERR_FAIL_NULL_V(space, -1);
	ERR_FAIL_COND_V(space->is_locked(), -1);
	ERR_FAIL_COND_V_MSG(body->get_shape_count() < 1 || body->get_shape(0)->get_type() != PS3DE::SHAPE_CAPSULE, -1, "The body's first shape is no capsule.");
	counters.sweeps++;

	const GodotCapsuleShape3D *capsule = static_cast<const GodotCapsuleShape3D *>(body->get_shape(0));
	const Transform3D &local = body->get_shape_transform(0);
	const Vector3 half = local.basis.get_column(1) * (capsule->get_height() * 0.5f - capsule->get_radius());
	const V from = V{ p_from[0], p_from[1], p_from[2] } + V{ local.origin.x, local.origin.y, local.origin.z };

	Sweep s;
	s.cast.half = { half.x, half.y, half.z };
	s.cast.radius = capsule->get_radius();
	s.cast.dir = { p_dir[0], p_dir[1], p_dir[2] };
	double l2 = s.cast.dir.len2();
	if (!(l2 > 0) || !(p_length >= 0) || !Math::is_finite(l2 + p_length + from.len2())) {
		return 0; // no way, or a place that is no number
	}
	s.cast.dir = s.cast.dir * (1 / Math::sqrt(l2));
	s.cast.length = p_length;

	// the box round the whole sweep, with room for the rounding of the world's floats
	const Vector3 start(from.x, from.y, from.z);
	const V way = s.cast.dir * s.cast.length;
	const Vector3 reach = half.abs() + Vector3(1, 1, 1) * (capsule->get_radius() + 0.02f);
	AABB box(start - reach, reach * 2);
	box.merge_with(AABB(start + Vector3(way.x, way.y, way.z) - reach, reach * 2));

	if (found.is_empty()) {
		found.resize(512);
		found_shape.resize(512);
	}
	int amount = 0;
	while ((amount = space->get_broadphase()->cull_aabb(box, found.ptr(), found.size(), found_shape.ptr())) >= int(found.size())) {
		found.resize(found.size() * 2);
		found_shape.resize(found.size());
	}
	for (int i = 0; i < amount; i++) {
		if (found[i] == body || found[i]->get_type() != GodotCollisionObject3D::TYPE_BODY) {
			continue;
		}
		const GodotBody3D *other = static_cast<const GodotBody3D *>(found[i]);
		if (!body->collides_with(found[i]) || other->get_self().get_id() == p_ignore || other->has_exception(body->get_self()) || body->has_exception(other->get_self())) {
			continue;
		}
		const int index = found_shape[i];
		if (other->is_shape_disabled(index)) {
			continue;
		}
		const GodotShape3D *shape = other->get_shape(index);
		const Transform3D at = other->get_transform() * other->get_shape_transform(index);
		const Frame frame(at, from);
		counters.shapes++;
		s.index = i;
		switch (shape->get_type()) {
			case PS3DE::SHAPE_BOX: {
				const Vector3 e = static_cast<const GodotBoxShape3D *>(shape)->get_half_extents();
				const V axes[3] = { frame.x * e.x, frame.y * e.y, frame.z * e.z };
				if (ms2cast::cast_box(s.cast, frame.o, axes, s.best)) {
					s.solid(s.flat_on(frame.x) || s.flat_on(frame.y) || s.flat_on(frame.z));
				}
			} break;
			case PS3DE::SHAPE_CAPSULE: {
				const GodotCapsuleShape3D *c = static_cast<const GodotCapsuleShape3D *>(shape);
				if (ms2cast::cast_capsule(s.cast, frame.o, frame.y * (c->get_height() * 0.5 - c->get_radius()), c->get_radius(), s.best)) {
					s.solid(false);
				}
			} break;
			case PS3DE::SHAPE_CONCAVE_POLYGON: {
				const GodotConcavePolygonShape3D *mesh = static_cast<const GodotConcavePolygonShape3D *>(shape);
				s.frame = &frame;
				s.two_sided = mesh->backface_collision;
				mesh->cull(at.affine_inverse().xform(box), &Sweep::on_triangle, &s, false);
			} break;
			default:
				ERR_PRINT_ONCE("MS2CapsuleSweep passes every solid that is no box, capsule or triangle mesh.");
				break;
		}
	}
	if (!s.best.hit) {
		return 0;
	}
	r_touch->collider = uint64_t(found[s.found_at]->get_instance_id());
	r_touch->distance = s.best.t;
	put(r_touch->normal, s.best.normal);
	put(r_touch->face_normal, s.face);
	r_touch->shape = found_shape[s.found_at];
	r_touch->flags = s.flags;
	if ((s.flags & MS2CapsuleSweep::TOUCH_MESH) && s.flat_on(s.face)) {
		r_touch->flags |= MS2CapsuleSweep::TOUCH_FLAT;
	}
	return 1;
}

int64_t MS2CapsuleSweep::get_api() {
	static const Api api = { API_VERSION, int32_t(sizeof(Touch)), &_sweep, &counters };
	return MS2CapsuleSweepAccess::present() ? int64_t(&api) : 0;
}

void MS2CapsuleSweep::_bind_methods() {
	ClassDB::bind_static_method("MS2CapsuleSweep", D_METHOD("get_api"), &MS2CapsuleSweep::get_api);
}
