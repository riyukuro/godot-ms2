/**************************************************************************/
/*  sort_sphere.h                                                           */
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

#include "core/math/transform_3d.h"
#include "core/templates/local_vector.h"

// The sphere a transparent instance is sorted by (RenderingServer::instance_set_sort_sphere), and its making from one sphere
// for each bone that moves the instance.
struct SortSphere {
	Vector3 center;
	float radius = 0;

	// The size of a transform with one scale for all axes, below 0 when it mirrors.
	static _FORCE_INLINE_ float scale_of(const Basis &p_basis) {
		const float scale = p_basis.get_column(Vector3::AXIS_X).length();
		return p_basis.determinant() < 0 ? -scale : scale;
	}

	_FORCE_INLINE_ SortSphere xform(const Transform3D &p_transform) const {
		return { p_transform.xform(center), scale_of(p_transform.basis) * radius };
	}

	// The smallest sphere around this one and p_other. The result depends on the order several are merged in.
	void merge(const SortSphere &p_other) {
		const Vector3 between = center - p_other.center;
		const float distance_squared = between.length_squared();
		const float larger = p_other.radius - radius;
		if (larger * larger >= distance_squared) { // One holds the other.
			if (larger >= 0) {
				*this = p_other;
			}
			return;
		}
		const float distance = Math::sqrt(distance_squared);
		if (distance > 1e-6f) {
			center = p_other.center + between * ((distance - larger) / (2.0f * distance));
		}
		radius = 0.5f * (p_other.radius + distance + radius);
	}
};

// The spheres of an instance's bones, each in the space of its bone, merged in their order; `frame` takes the result to the
// space of the instance.
struct SortBones {
	struct Bone {
		int32_t index = 0; // On a skeleton: the skin's bind.
		SortSphere sphere;
		// On a skeleton: the bone's x axis before the bind and whether the bind mirrors, for the bone's own scale.
		Vector3 axis = Vector3(1, 0, 0);
		float sign = 1;
	};
	LocalVector<Bone> bones;
	Transform3D frame;
};
