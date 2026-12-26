/**************************************************************************/
/*  ms2_capsule_sweep.h                                                   */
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

#include "core/object/class_db.h"
#include "core/object/object.h"

/// The exact sweep of a body's own capsule through its physics space, for character movement: one call gives the first touch
/// with the boxes, triangle meshes and capsules the body collides with (its mask and its exceptions), found in closed form
/// (ms2_capsule_cast.h) from one query of the broadphase. PhysicsServer3D.body_test_motion answers the same question by
/// pushing the body free, bisecting and collecting contacts, which costs far more and can miss a touch.
///
/// Rules: a shape (of a mesh: a triangle) the capsule starts in gives no touch; a triangle of a mesh without backface
/// collision is passed from behind. Shapes of other kinds are left out.
///
/// The functions are plain pointers (get_api), so a caller in C# reaches them without a Variant call or an allocation. Main
/// thread only, outside the physics step, as body_test_motion.
class MS2CapsuleSweep : public Object {
	GDCLASS(MS2CapsuleSweep, Object);

public:
	enum : int32_t {
		API_VERSION = 1,
		TOUCH_MESH = 1, // a triangle of a mesh; face_normal is its own normal, to the side that was met
		TOUCH_TWO_SIDED = 2, // that mesh has backface collision
		TOUCH_FLAT = 4, // flat on a box's side or a triangle's face; not set for an edge or corner, nor for a capsule
	};

	struct Touch {
		uint64_t collider; // the ObjectID of the body's node
		double distance; // along the sweep
		float normal[3]; // from the surface to the capsule
		float face_normal[3]; // of the triangles that share the touch the one that faces the sweep most; a box's or capsule's: normal
		int32_t shape; // the shape's index on its body
		int32_t flags;
	};

	struct Counters { // since the start, never reset
		uint64_t sweeps;
		uint64_t shapes;
		uint64_t triangles;
	};

	struct Api {
		int32_t version;
		int32_t touch_size;
		// 1: a touch, 0: none, -1: an error, printed (no such body, its first shape is no capsule, not on the main thread).
		// from: the body's place, three doubles, as dir; ignore: a body left out (0: none).
		int32_t (*sweep)(uint64_t body, uint64_t ignore, const double *from, const double *dir, double length, Touch *r_touch);
		const Counters *counters;
	};

protected:
	static void _bind_methods();

public:
	/// The address of the Api; 0 where the running physics server is not Godot's own.
	static int64_t get_api();
};
