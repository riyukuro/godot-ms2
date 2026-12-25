/**************************************************************************/
/*  test_skeleton_3d.cpp                                                  */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_skeleton_3d)

#ifndef _3D_DISABLED

#include "scene/3d/skeleton_3d.h"
#include "scene/3d/skeleton_modifier_3d.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"

#if !defined(DISABLE_DEPRECATED) && !defined(PHYSICS_3D_DISABLED)
#include "scene/3d/physics/physical_bone_3d.h"
#include "scene/3d/physics/physical_bone_simulator_3d.h"
#endif // !DISABLE_DEPRECATED && !PHYSICS_3D_DISABLED

namespace TestSkeleton3D {

TEST_CASE("[Skeleton3D] Test per-bone meta") {
	Skeleton3D *skeleton = memnew(Skeleton3D);
	skeleton->add_bone("root");
	skeleton->set_bone_rest(0, Transform3D());

	// Adding meta to bone.
	skeleton->set_bone_meta(0, "key1", "value1");
	skeleton->set_bone_meta(0, "key2", 12345);
	CHECK_MESSAGE(skeleton->get_bone_meta(0, "key1") == "value1", "Bone meta missing.");
	CHECK_MESSAGE(skeleton->get_bone_meta(0, "key2") == Variant(12345), "Bone meta missing.");

	// Rename bone and check if meta persists.
	skeleton->set_bone_name(0, "renamed_root");
	CHECK_MESSAGE(skeleton->get_bone_meta(0, "key1") == "value1", "Bone meta missing.");
	CHECK_MESSAGE(skeleton->get_bone_meta(0, "key2") == Variant(12345), "Bone meta missing.");

	// Retrieve list of keys.
	List<StringName> keys;
	skeleton->get_bone_meta_list(0, &keys);
	CHECK_MESSAGE(keys.size() == 2, "Wrong number of bone meta keys.");
	CHECK_MESSAGE(keys.find("key1"), "key1 not found in bone meta list");
	CHECK_MESSAGE(keys.find("key2"), "key2 not found in bone meta list");

	// Removing meta.
	skeleton->set_bone_meta(0, "key1", Variant());
	skeleton->set_bone_meta(0, "key2", Variant());
	CHECK_MESSAGE(!skeleton->has_bone_meta(0, "key1"), "Bone meta key1 should be deleted.");
	CHECK_MESSAGE(!skeleton->has_bone_meta(0, "key2"), "Bone meta key2 should be deleted.");
	List<StringName> should_be_empty_keys;
	skeleton->get_bone_meta_list(0, &should_be_empty_keys);
	CHECK_MESSAGE(should_be_empty_keys.size() == 0, "Wrong number of bone meta keys.");

	// Deleting non-existing key should succeed.
	skeleton->set_bone_meta(0, "non-existing-key", Variant());
	memdelete(skeleton);
}

static Skeleton3D *make_skeleton() {
	Skeleton3D *skeleton = memnew(Skeleton3D);
	skeleton->add_bone("root");
	skeleton->add_bone("arm");
	skeleton->set_bone_parent(1, 0);
	return skeleton;
}

TEST_CASE("[SceneTree][Skeleton3D] Only a skeleton with a modifier asks for frames") {
	Skeleton3D *skeleton = make_skeleton();
	SceneTree::get_singleton()->get_root()->add_child(skeleton);
	CHECK(skeleton->get_child_count(true) == 0);
	CHECK_FALSE(skeleton->is_processing_internal());
	CHECK_FALSE(skeleton->is_physics_processing_internal());

	SkeletonModifier3D *first = memnew(SkeletonModifier3D);
	SkeletonModifier3D *second = memnew(SkeletonModifier3D);
	skeleton->add_child(first);
	skeleton->add_child(second);
	CHECK(skeleton->is_processing_internal());
	skeleton->set_modifier_callback_mode_process(Skeleton3D::MODIFIER_CALLBACK_MODE_PROCESS_PHYSICS);
	CHECK_FALSE(skeleton->is_processing_internal());
	CHECK(skeleton->is_physics_processing_internal());

	skeleton->remove_child(first);
	CHECK(skeleton->is_physics_processing_internal());
	skeleton->remove_child(second);
	CHECK_FALSE(skeleton->is_physics_processing_internal());

	memdelete(first);
	memdelete(second);
	memdelete(skeleton);
}

#if !defined(DISABLE_DEPRECATED) && !defined(PHYSICS_3D_DISABLED)
static PhysicalBone3D *add_physical_bone(Skeleton3D *p_skeleton, const String &p_bone) {
	PhysicalBone3D *bone = memnew(PhysicalBone3D);
	bone->set_bone_name(p_bone);
	p_skeleton->add_child(bone);
	return bone;
}

static PhysicalBoneSimulator3D *simulator_of(Skeleton3D *p_skeleton) {
	PhysicalBoneSimulator3D *found = nullptr;
	for (int i = 0; i < p_skeleton->get_child_count(true); i++) {
		PhysicalBoneSimulator3D *sim = Object::cast_to<PhysicalBoneSimulator3D>(p_skeleton->get_child(i, true));
		if (sim) {
			CHECK_MESSAGE(!found, "More than one simulator.");
			found = sim;
		}
	}
	return found;
}

TEST_CASE("[SceneTree][Skeleton3D] Physical bones get their simulator whenever they come") {
	Window *root = SceneTree::get_singleton()->get_root();
	Skeleton3D *skeleton = make_skeleton();
	TypedArray<StringName> all;

	SUBCASE("Before the skeleton enters the tree") {
		PhysicalBone3D *bone = add_physical_bone(skeleton, "arm");
		root->add_child(skeleton);
		REQUIRE(simulator_of(skeleton));
		CHECK(simulator_of(skeleton)->get_physical_bone(1) == bone);
		skeleton->physical_bones_start_simulation_on(all);
		CHECK(bone->is_simulating_physics());
		skeleton->physical_bones_stop_simulation();
		CHECK_FALSE(bone->is_simulating_physics());

		// Out of the tree and back.
		root->remove_child(skeleton);
		root->add_child(skeleton);
		REQUIRE(simulator_of(skeleton));
		CHECK(simulator_of(skeleton)->get_physical_bone(1) == bone);
	}

	SUBCASE("In the tree") {
		root->add_child(skeleton);
		CHECK_FALSE(simulator_of(skeleton));
		skeleton->set_animate_physical_bones(false); // Kept for the simulator that comes.
		PhysicalBone3D *arm = add_physical_bone(skeleton, "arm");
		PhysicalBone3D *base = add_physical_bone(skeleton, "root");
		REQUIRE(simulator_of(skeleton));
		CHECK_FALSE(simulator_of(skeleton)->is_active());
		CHECK(simulator_of(skeleton)->get_physical_bone(0) == base);
		CHECK(simulator_of(skeleton)->get_physical_bone(1) == arm);
		CHECK(skeleton->is_processing_internal());
		skeleton->physical_bones_start_simulation_on(all);
		CHECK(arm->is_simulating_physics());
		CHECK(base->is_simulating_physics());
	}

	SUBCASE("After the simulation was started") {
		root->add_child(skeleton);
		skeleton->physical_bones_start_simulation_on(all);
		REQUIRE(simulator_of(skeleton));
		CHECK(simulator_of(skeleton)->is_simulating_physics());
		PhysicalBone3D *bone = add_physical_bone(skeleton, "arm");
		CHECK(simulator_of(skeleton)->get_physical_bone(1) == bone);
	}

	SUBCASE("In a copy") {
		add_physical_bone(skeleton, "arm")->set_owner(skeleton);
		root->add_child(skeleton);
		Skeleton3D *copy = Object::cast_to<Skeleton3D>(skeleton->duplicate());
		REQUIRE(copy);
		root->add_child(copy);
		REQUIRE(simulator_of(copy));
		CHECK(simulator_of(copy) != simulator_of(skeleton));
		CHECK(simulator_of(copy)->get_physical_bone(1));
		memdelete(copy);
	}

	memdelete(skeleton);
}
#endif // !DISABLE_DEPRECATED && !PHYSICS_3D_DISABLED

} // namespace TestSkeleton3D

#endif // _3D_DISABLED
