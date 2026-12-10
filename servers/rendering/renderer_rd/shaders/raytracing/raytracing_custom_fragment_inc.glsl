// Custom shader fragment setup for RT hit groups (closest-hit and any-hit).
// Include inside main() under #ifdef RT_CUSTOM_HIT_GROUP.
//
// Required variables before inclusion:
//   uint  rt_geometry_idx   -- geometry/material index
//   vec3  rt_hit_pos        -- world-space hit position
//   vec2  rt_uv             -- interpolated UV
//   vec2  rt_uv2            -- interpolated UV2
//   vec3  rt_normal         -- world-space geometry normal (flipped like raster DO_SIDE_CHECK)
//   vec3  rt_tangent        -- world-space tangent
//   vec3  rt_bitangent      -- world-space bitangent
//   bool  rt_front_face     -- FRONT_FACING equivalent
//
// Required bindings/types:
//   rt_entry_material(), CustomMaterialUniforms, scene_data_block

rt_mat = rt_entry_material(rt_geometry_idx);
material = CustomMaterialUniforms(rt_mat.uniform_address);

// Matrices.
mat4 rt_view_matrix = transpose(mat4(scene_data_block.data.view_matrix[0],
		scene_data_block.data.view_matrix[1],
		scene_data_block.data.view_matrix[2],
		vec4(0.0, 0.0, 0.0, 1.0)));

GeometryData rt_geom = geometries[rt_geometry_idx];
#ifdef RT_USES_INSTANCE_CUSTOM
instance_custom = fetch_instance_custom(rt_geom, uint(gl_PrimitiveID));
#endif
#ifdef CUSTOM0_USED
{
	uint rt_c0_i0, rt_c0_i1, rt_c0_i2;
	get_triangle_indices(rt_geom, rt_c0_i0, rt_c0_i1, rt_c0_i2);
	custom0_attrib = fetch_custom0(rt_geom, rt_c0_i0, rt_c0_i1, rt_c0_i2, vec3(1.0 - attribs.x - attribs.y, attribs.x, attribs.y));
}
#endif
read_model_matrix = mat4(gl_ObjectToWorldEXT);
// Matches the rasterizer's uniform-scale case; instance scale flags that would
// select the inverse-transpose form are not available to hit shaders.
model_normal_matrix = mat3(read_model_matrix);
read_view_matrix = rt_view_matrix;
inv_view_matrix = transpose(mat4(scene_data_block.data.inv_view_matrix[0],
		scene_data_block.data.inv_view_matrix[1],
		scene_data_block.data.inv_view_matrix[2],
		vec4(0.0, 0.0, 0.0, 1.0)));
projection_matrix = scene_data_block.data.projection_matrix;
inv_projection_matrix = scene_data_block.data.inv_projection_matrix;
read_viewport_size = scene_data_block.data.viewport_size;
global_time = scene_data_block.data.time;

#ifdef RT_USES_TEXTURE_QUERY_LOD
// Ray cone texture LOD (Akenine-Moller et al., "Improved Shader and Texture Level of Detail
// Using Ray Cones", JCGT 2021): UV/world area ratio of the triangle, cone width at the hit
// and the incidence angle. The cone spreads one launch pixel; bounce rays measure it from
// their own origin, which errs toward sharper mips.
if ((rt_geom.flags & FLAG_PROCEDURAL) == 0u && rt_geom.vertex_address != 0ul &&
		rt_geom.uv_byte_offset != OFFSET_NONE && rt_geom.attribute_address != 0ul) {
	uint rt_lod_i0, rt_lod_i1, rt_lod_i2;
	get_triangle_indices(rt_geom, rt_lod_i0, rt_lod_i1, rt_lod_i2);
	vec3 rt_lod_p0 = gl_ObjectToWorldEXT * vec4(rt_fetch_object_position(rt_geom, rt_lod_i0), 1.0);
	vec3 rt_lod_p1 = gl_ObjectToWorldEXT * vec4(rt_fetch_object_position(rt_geom, rt_lod_i1), 1.0);
	vec3 rt_lod_p2 = gl_ObjectToWorldEXT * vec4(rt_fetch_object_position(rt_geom, rt_lod_i2), 1.0);
	vec2 rt_lod_t0 = fetch_uv_vertex(rt_geom, rt_geom.uv_byte_offset, rt_geom.uv_scale_packed, rt_lod_i0);
	vec2 rt_lod_t1 = fetch_uv_vertex(rt_geom, rt_geom.uv_byte_offset, rt_geom.uv_scale_packed, rt_lod_i1);
	vec2 rt_lod_t2 = fetch_uv_vertex(rt_geom, rt_geom.uv_byte_offset, rt_geom.uv_scale_packed, rt_lod_i2);
	float rt_lod_world_area = length(cross(rt_lod_p1 - rt_lod_p0, rt_lod_p2 - rt_lod_p0));
	vec2 rt_lod_e1 = rt_lod_t1 - rt_lod_t0;
	vec2 rt_lod_e2 = rt_lod_t2 - rt_lod_t0;
	float rt_lod_uv_area = abs(rt_lod_e1.x * rt_lod_e2.y - rt_lod_e2.x * rt_lod_e1.y);
	// One pixel's angle (perspective) or width (orthogonal); both are 2 / (P[1][1] * height).
	float rt_lod_pixel = 2.0 / (abs(projection_matrix[1][1]) * float(gl_LaunchSizeEXT.y));
	// Perspective: a launch pixel off the view axis by theta spans cos^2(theta) of the centre pixel's angle, as the
	// raster derivatives do (a camera facing plane then gets the same LOD across the screen). Taken from this launch
	// pixel's primary ray, so bounce rays get it too and err further toward sharper mips.
	vec2 rt_lod_ndc = (vec2(gl_LaunchIDEXT.xy) + 0.5) / vec2(gl_LaunchSizeEXT.xy) * 2.0 - 1.0;
	vec4 rt_lod_view = inv_projection_matrix * vec4(rt_lod_ndc, 0.0, 1.0);
	float rt_lod_axis_cos = abs(normalize(rt_lod_view.xyz / rt_lod_view.w).z);
	float rt_lod_width = projection_matrix[3][3] != 0.0 ? rt_lod_pixel : rt_lod_pixel * rt_lod_axis_cos * rt_lod_axis_cos * gl_HitTEXT;
	float rt_lod_cos = max(abs(dot(rt_normal, gl_WorldRayDirectionEXT)), 1e-3);
	if (rt_lod_world_area > 0.0 && rt_lod_uv_area > 0.0 && rt_lod_width > 0.0) {
		rt_texture_lod_base = 0.5 * log2(rt_lod_uv_area / rt_lod_world_area) + log2(rt_lod_width / rt_lod_cos);
	}
}
#endif

mat4 rt_world_to_object = mat4(gl_WorldToObjectEXT);

vertex = (rt_world_to_object * vec4(rt_hit_pos, 1.0)).xyz;
normal = mat3(rt_world_to_object) * rt_normal;
tangent = mat3(rt_world_to_object) * rt_tangent;
binormal = mat3(rt_world_to_object) * rt_bitangent;
uv_interp = rt_uv;
uv2_interp = rt_uv2;
color_interp = rt_color * fetch_instance_color(rt_geom, uint(gl_PrimitiveID));
// VIEW is view-space in the rasterizer; rotate the incoming ray to match.
view = -normalize(mat3(rt_view_matrix) * gl_WorldRayDirectionEXT);
rt_front_facing = rt_front_face;
rt_screen_uv = vec2(gl_LaunchIDEXT.xy) / vec2(gl_LaunchSizeEXT.xy);
rt_frag_coord = vec4(gl_LaunchIDEXT.xy, 0.0, 1.0);

mat4 rt_default_modelview_matrix = rt_view_matrix * read_model_matrix;
rt_modelview_matrix = rt_default_modelview_matrix;
rt_modelview_normal_matrix = mat3(rt_modelview_matrix);

// Captured geometry already went through vertex(); re-running it must only produce the varyings.
bool rt_captured = (rt_geom.flags & FLAG_CAPTURED) != 0u;
vec3 rt_captured_vertex = vertex;
vec3 rt_captured_normal = normal;
vec3 rt_captured_tangent = tangent;
vec3 rt_captured_binormal = binormal;

// Run vertex shader (computes varyings, may modify built-ins).
/* RT_CUSTOM_VERTEX_CALL */

if (rt_captured) {
	vertex = rt_captured_vertex;
	normal = rt_captured_normal;
	tangent = rt_captured_tangent;
	binormal = rt_captured_binormal;
	rt_modelview_matrix = rt_default_modelview_matrix;
	rt_modelview_normal_matrix = mat3(rt_modelview_matrix);
}

// Post-vertex transform: object-space -> view-space (mirrors rasterizer post-vertex,
// honoring MODELVIEW_MATRIX overrides from the vertex code).
vertex = (rt_modelview_matrix * vec4(vertex, 1.0)).xyz;
normal = normalize(rt_modelview_normal_matrix * normal);
tangent = normalize(rt_modelview_normal_matrix * tangent);
binormal = normalize(rt_modelview_normal_matrix * binormal);

#ifdef RT_USES_SCENE_DEPTH
rt_scene_depth = payload_peel_scene_depth(payload);
#endif

// Fragment outputs are globals, reset per invocation.
light_vertex = vertex;

// A call so that `discard` (rewritten to `return`) only exits the fragment code.
rt_run_fragment_shader();
