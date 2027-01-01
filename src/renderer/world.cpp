#include <renderer/world.h>
#include <renderer/resource.h>
#include <renderer/timing.h>
#include <penumbra/gpu.h>
#include <penumbra/renderer.h>
#include <penumbra/resource.h>
#include <penumbra/renderer_geometry.h>
#include <penumbra/renderer_material.h>
#include <penumbra/anim.hpp>
#include <penumbra/config.h>
#include <penumbra/cvar.h>
#include <penumbra/log.h>
#include <penumbra/base.h>
#include <penumbra/math.h>

#include <tracy/Tracy.hpp>


namespace penumbra
{

enum renderview_flags {
	RENDER_VIEW_FRUSTUM_CULL = 0x1,
	RENDER_VIEW_CONE_CULL = 0x2,
	RENDER_VIEW_CONTRIBUTION_CULL = 0x4,
	RENDER_VIEW_OCCLUSION_CULL = 0x8,
	RENDER_VIEW_ORTHOGRAPHIC = 0x10,
};

struct renderview_cbuffer {
	Mat4f viewmat;
	Vec4f cam_pos;
	Vec4f frustum_planes[4];
	f32 lod_base;
	f32 lod_step;
	f32 znear;
	f32 zfar;
	f32 projX;
	f32 projY;
	f32 min_contrib;
	u32 flags;
	u32 lod_bias;
};

struct render_view {
	u32 primitive_capacity;

	GPUPointer visible_meshlets[config::renderer_frames_in_flight];
	GPUPointer counters[config::renderer_frames_in_flight];
	GPUPointer dispatch_args[config::renderer_frames_in_flight];

	GPUPointer meshlet_instances[config::renderer_frames_in_flight];
	GPUPointer indirect_commands[config::renderer_frames_in_flight];
	GPUPointer bucket_counters[config::renderer_frames_in_flight];

	GPUPointer buckets[config::renderer_frames_in_flight];
	GPUPointer cbuffer[config::renderer_frames_in_flight];

	u32 flags;
	u32 lod_bias;
	bool is_shadow;
	bool freeze_culling;
};

enum renderobject_flags {
	RENDER_OBJECT_DISABLED 	= 0x1,
};

enum renderlight_flags {
	RENDER_LIGHT_POINT 	= 0x1, 
	RENDER_LIGHT_SPOT 	= 0x2,
	RENDER_LIGHT_DISABLED 	= 0x4,
	RENDER_LIGHT_SHADOWCAST = 0x8 
};

struct render_object_data {
	Mat4f transform;
	Vec4f sphere;
	f32 cull_scale;
	u32 material_offset;
	u32 geom_lod_offset;
	u32 pack_bucket_lod_count;
	u32 geom_vtx_offset;
	u32 geom_idx_offset;
	u32 geom_cluster_offset;
	u32 flags;
};

struct render_light_data {
	Vec4f pos_ic; 
	Vec4f color_rad; 
	Vec4f dir_oc; 
	u32 flags;
	u32 unused[3];
};

struct render_object_meta {
	render_bucket bucket{RENDER_BUCKET_DEFAULT};
	u32 l0_cluster_count{0u};
	bool skinned{false};
	renderer_skinned_geometry_instance sg{};
};

struct GPUWorldMeshlet {
	u32 renderable_index;
	u32 bucket;
	u32 lod;
	u32 meshlet_index;
};

struct GPUWorldMeshletInstance {
	u32 renderable_index;
	u32 meshlet_index;
};

struct GPUWorldCounters {
	u32 visible_meshlets;
	u32 threadgroup_count;
};

struct render_world {
	u32 object_capacity;
	u32 object_high_water;

	u32 light_capacity;
	u32 light_high_water;

	Array<u64> id_alloc_bitmap;
	Array<u64> light_id_alloc_bitmap;

	Array<u16> object_gens;
	Array<u16> light_gens;

	Array<render_object_data> cpu_objects;
	Array<render_light_data> cpu_lights;

	GPUPointer objects;
	GPUPointer lights;

	Array<u32> dirty_objects;
	Array<u32> dirty_lights;

	Array<render_object_meta> object_meta;

	Array<render_view> views;
	
	u32 bucket_sizes[RENDER_BUCKET_COUNT];
	u32 bucket_offsets[RENDER_BUCKET_COUNT];
};

static render_world* world = nullptr;

static GPUPipeline skinning_cs;
static GPUPipeline vis_phase1_cs;
static GPUPipeline vis_phase2_cs;

static void set_fcull_cv(cvar_t* cvar)
{
	if(cvar->int_v)
		world->views[0].flags |= RENDER_VIEW_FRUSTUM_CULL;
       	else
		world->views[0].flags &= ~RENDER_VIEW_FRUSTUM_CULL;
}	

static cvar_t fcull_cv {
	.name = "r_frustumcull",
	.type = CVAR_TYPE_INT,
	.int_defv = 1,
	.int_v = 1,
	.callback = set_fcull_cv
};

static void set_ctcull_cv(cvar_t* cvar)
{
	if(cvar->int_v)
		world->views[0].flags |= RENDER_VIEW_CONTRIBUTION_CULL;
	else
		world->views[0].flags &= ~RENDER_VIEW_CONTRIBUTION_CULL;
}

static cvar_t ctcull_cv {
	.name = "r_contribcull",
	.type = CVAR_TYPE_INT,
	.int_defv = 1,
	.int_v = 1,
	.callback = set_ctcull_cv
};

static void set_frcull_cv(cvar_t* cvar)
{
	world->views[0].freeze_culling = (cvar->int_v > 0);
}

static cvar_t frcull_cv {
	.name = "r_freezeculling",
	.type = CVAR_TYPE_INT,
	.int_defv = 0,
	.int_v = 0,
	.callback = set_frcull_cv
};

void renderer_world_init(Arena* arena)
{
	world = arena_push<render_world>(arena);

	cvar_register(&fcull_cv);
	cvar_register(&frcull_cv);
	cvar_register(&ctcull_cv);

	auto scratch = scratch_get();

	skinning_cs = gpu_create_compute_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/geometry_skinning"));
	gpu_set_pipeline_debug_name(skinning_cs, "geometry_skinning");
	vis_phase1_cs = gpu_create_compute_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/vis_phase1"));
	gpu_set_pipeline_debug_name(vis_phase1_cs, "vis_phase1");
	vis_phase2_cs = gpu_create_compute_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/vis_phase2"));
	gpu_set_pipeline_debug_name(vis_phase2_cs, "vis_phase2");

	scratch_end(scratch);
	world->object_capacity = 16384u;
	world->object_high_water = 0u;
	world->light_capacity = 1024u;
	world->light_high_water = 0u;

	world->objects = gpu_allocate_memory(sizeof(render_object_data) * world->object_capacity);
	world->lights = gpu_allocate_memory(sizeof(render_light_data) * world->light_capacity);

	world->cpu_objects = array_init<render_object_data>(arena, world->object_capacity);
	world->cpu_objects.len = world->object_capacity;
	world->cpu_lights = array_init<render_light_data>(arena, world->light_capacity);
	world->cpu_lights.len = world->light_capacity;

	const u32 object_bitmap_words = (world->object_capacity + 63u) / 64u;
	world->id_alloc_bitmap = array_init<u64>(arena, object_bitmap_words);
	world->id_alloc_bitmap.len = object_bitmap_words;
	for(auto& word : world->id_alloc_bitmap)
		word = ~(0ull);
	if(world->object_capacity % 64u)
		world->id_alloc_bitmap[object_bitmap_words - 1] = (1ull << (world->object_capacity % 64u)) - 1ull;

	const u32 light_bitmap_words = (world->light_capacity + 63u) / 64u;
	world->light_id_alloc_bitmap = array_init<u64>(arena, light_bitmap_words);
	world->light_id_alloc_bitmap.len = light_bitmap_words;
	for(auto& word : world->light_id_alloc_bitmap)
		word = ~(0ull);
	if(world->light_capacity % 64u)
		world->light_id_alloc_bitmap[light_bitmap_words - 1] = (1ull << (world->light_capacity % 64u)) - 1ull;

	world->object_gens = array_init<u16>(arena, world->object_capacity);
	world->object_gens.len = world->object_capacity;
	world->light_gens = array_init<u16>(arena, world->light_capacity);
	world->light_gens.len = world->light_capacity;

	world->object_meta = array_init<render_object_meta>(arena, world->object_capacity);
	world->object_meta.len = world->object_capacity;

	world->views = array_init<render_view>(arena, 32);
	
	world->dirty_objects = array_init<u32>(arena, 1024);
	world->dirty_lights = array_init<u32>(arena, 64);
}

static void renderer_destroy_view(render_view& view)
{
	for(int i = 0; i < config::renderer_frames_in_flight; i++) {
		gpu_free_memory(view.cbuffer[i]);
		gpu_free_memory(view.buckets[i]);
		gpu_free_memory(view.bucket_counters[i]);
		gpu_free_memory(view.indirect_commands[i]);
		gpu_free_memory(view.dispatch_args[i]);
		gpu_free_memory(view.counters[i]);
		gpu_free_memory(view.visible_meshlets[i]);
		gpu_free_memory(view.meshlet_instances[i]);
	}
}

void renderer_world_cleanup()
{
	for(auto& view : world->views)
		renderer_destroy_view(view);

	gpu_free_memory(world->lights);
	gpu_free_memory(world->objects);
	
	gpu_destroy_pipeline(vis_phase2_cs);
	gpu_destroy_pipeline(vis_phase1_cs);
	gpu_destroy_pipeline(skinning_cs);
}

renderViewID renderer_create_view(const render_view_desc& desc)
{
	auto* view = array_push(&world->views);
	view->primitive_capacity = 65536u;
       	view->lod_bias = 0u;	
	view->freeze_culling = false;

	for(int i = 0; i < config::renderer_frames_in_flight; i++) {
		view->meshlet_instances[i] = gpu_allocate_memory(sizeof(GPUWorldMeshletInstance) * view->primitive_capacity);
		view->visible_meshlets[i] = gpu_allocate_memory(sizeof(GPUWorldMeshlet) * view->primitive_capacity);
		view->dispatch_args[i] = gpu_allocate_memory(sizeof(GPUExtent3D), GPU_MEMORY_PRIVATE, GPU_BUFFER_INDIRECT);
		view->counters[i] = gpu_allocate_memory(sizeof(GPUWorldCounters));
		view->bucket_counters[i] = gpu_allocate_memory(sizeof(u32) * RENDER_BUCKET_COUNT, GPU_MEMORY_PRIVATE, GPU_BUFFER_INDIRECT);
		view->indirect_commands[i] = gpu_allocate_memory(sizeof(GPUIndexedIndirectCommand) * view->primitive_capacity, GPU_MEMORY_PRIVATE, GPU_BUFFER_INDIRECT);
		view->cbuffer[i] = gpu_allocate_memory(sizeof(renderview_cbuffer), GPU_MEMORY_MAPPED, GPU_BUFFER_UNIFORM);
		view->buckets[i] = gpu_allocate_memory(sizeof(u32) * RENDER_BUCKET_COUNT, GPU_MEMORY_MAPPED);
	}

	view->is_shadow = desc.is_shadow;
	view->flags = RENDER_VIEW_FRUSTUM_CULL | RENDER_VIEW_CONTRIBUTION_CULL;
	if(!desc.is_shadow)
		view->flags |= RENDER_VIEW_CONE_CULL;

	return renderViewID{static_cast<u32>(world->views.len)};
}

static bool view_handle_valid(renderViewID view)
{
	return view && view <= world->views.len;
}

void renderer_update_view(renderViewID id, const render_camera_data& cam)
{
	ZoneScoped;

	if(!view_handle_valid(id)) {
		log_warn("render_world: invalid view handle [%u]", id);
		return;
	}

	auto& view = world->views[id - 1];

	if(view.freeze_culling)
		return;

	auto* cbuffer = reinterpret_cast<renderview_cbuffer*>(gpu_map_memory(view.cbuffer[renderer_gfx_frame_index()]));
	cbuffer->viewmat = cam.view;
	cbuffer->cam_pos = Vec4f{cam.position, 1.0f};

	Mat4f projT = mat4f_transpose(cam.proj);

	// Plane described in Vec4f -> x,y,z - normal, w - distance
	auto normalize_plane = [](Vec4f plane_eq) -> Vec4f
	{
		const f32 magnitude = vec3f_length(plane_eq.xyz);
		return plane_eq / magnitude;
	};

	if(!view.is_shadow) {
		const Vec4f frustumX = normalize_plane(projT[3] + projT[0]);
		const Vec4f frustumY = normalize_plane(projT[3] + projT[1]);
		cbuffer->frustum_planes[0] = {frustumX.x, frustumX.z, frustumY.y, frustumY.z};
	} else {
		cbuffer->frustum_planes[0] = normalize_plane(projT[3] + projT[0]);
		cbuffer->frustum_planes[1] = normalize_plane(projT[3] - projT[0]);
		cbuffer->frustum_planes[2] = normalize_plane(projT[3] + projT[1]);
		cbuffer->frustum_planes[3] = normalize_plane(projT[3] - projT[1]);
	}

	cbuffer->znear = cam.znear;
	cbuffer->zfar = cam.zfar;
	cbuffer->projX = cam.proj[0][0];
	cbuffer->projY = cam.proj[1][1];
	cbuffer->min_contrib = 0.01f;
	if(id == 2)
		cbuffer->min_contrib = 0.005f;
	if(id == 3)
		cbuffer->min_contrib = 0.0005f;
	if(id == 4)
		cbuffer->min_contrib = 0.0001f;
}

static render_bucket determine_bucket(u32 mtl_flags)
{
	if(mtl_flags & MATERIAL_ALPHA_MASK) {
		if(mtl_flags & MATERIAL_DOUBLE_SIDED)
			return RENDER_BUCKET_ALPHA_MASKED_DOUBLE_SIDED;

		return RENDER_BUCKET_ALPHA_MASKED;
	}

	if(mtl_flags & MATERIAL_ALPHA_BLEND) {
		if(mtl_flags & MATERIAL_DOUBLE_SIDED)
			return RENDER_BUCKET_TRANSPARENT_DOUBLE_SIDED;

		return RENDER_BUCKET_TRANSPARENT;
	}

	if(mtl_flags & MATERIAL_DOUBLE_SIDED)
		return RENDER_BUCKET_DOUBLE_SIDED;

	return RENDER_BUCKET_DEFAULT;
}

static u32 id_alloc_slot(Slice<u64> bitmap)
{
	for(usize i = 0; i < bitmap.len; i++) {
		u64 word = bitmap[i];
		if(word == 0)
			continue;

		int bit = __builtin_ctzll(word);
		bitmap[i] &= ~(1ull << bit);
		return static_cast<u32>(i * 64 + bit) + 1;
	}

	return 0;
}

static bool id_slot_live(Slice<u64> bitmap, u32 index)
{
	u32 raw = index - 1;
	return ((bitmap[raw / 64] >> (raw % 64)) & 1ull) == 0;
}

static void id_free_slot(Slice<u64> bitmap, u32 index)
{
	u32 raw = index - 1;
	bitmap[raw / 64] |= (1ull << (raw % 64));
}

static constexpr u32 handle_slot(u32 handle)
{
	return handle & 0xFFFFu;
}

static constexpr u32 handle_generation(u32 handle)
{
	return handle >> 16;
}

static constexpr u32 make_handle(u32 slot, u16 generation)
{
	return (static_cast<u32>(generation) << 16) | slot;
}

static bool object_handle_valid(renderObjectID object)
{
	const u32 slot = handle_slot(object);
	if(!slot || slot > world->object_capacity)
		return false;

	if(!id_slot_live(world->id_alloc_bitmap, slot))
		return false;

	return world->object_gens[slot - 1] == handle_generation(object);
}

static render_object_data* object_slot(renderObjectID object)
{
	if(!object_handle_valid(object)) {
		log_warn("render_world: invalid object handle [%u]", object);
		return nullptr;
	}

	return world->cpu_objects.data + (handle_slot(object) - 1);
}

static bool light_handle_valid(renderLightID light)
{
	const u32 slot = handle_slot(light);
	if(!slot || slot > world->light_capacity)
		return false;

	if(!id_slot_live(world->light_id_alloc_bitmap, slot))
		return false;

	return world->light_gens[slot - 1] == handle_generation(light);
}

static render_light_data* light_slot(renderLightID light)
{
	if(!light_handle_valid(light)) {
		log_warn("render_world: invalid light handle [%u]", light);
		return nullptr;
	}

	return world->cpu_lights.data + (handle_slot(light) - 1);
}

static u16 advance_generation(u16& generation)
{
	generation = static_cast<u16>(generation + 1);
	if(generation == 0)
		generation = 1;

	return generation;
}

static bool light_desc_valid(const render_light_desc& desc)
{
	if(desc.type != RENDER_LIGHT_TYPE_POINT && desc.type != RENDER_LIGHT_TYPE_SPOT) {
		log_warn("render_world: invalid light type [%u]", static_cast<u32>(desc.type));
		return false;
	}

	return true;
}

static render_light_data pack_light(const render_light_desc& desc)
{
	const bool is_spot = desc.type == RENDER_LIGHT_TYPE_SPOT;

	render_light_data data{};
	data.pos_ic = {desc.position, is_spot ? desc.inner_cone : 0.0f};
	data.color_rad = {desc.color * desc.intensity, desc.radius};
	data.dir_oc = {is_spot ? desc.direction : vec3f_zero(), is_spot ? desc.outer_cone : 0.0f};
	data.flags = (is_spot ? RENDER_LIGHT_SPOT : RENDER_LIGHT_POINT) | (desc.shadowcast ? RENDER_LIGHT_SHADOWCAST : 0u);

	return data;
}

renderObjectID renderer_world_insert_object(const render_object_desc& desc)
{
	ZoneScoped;

	if(!resource_id_handle(desc.geometry)) {
		log_warn("render_world: invalid geometry resource on object insert");
		return renderObjectID{0};
	}

	auto* geom_data = (geometry_resource*)resource_manager_get(desc.geometry, RESOURCE_TYPE_GEOMETRY);
	if(!geom_data->lod_count) {
		log_warn("render_world: geometry has no LODs on object insert");
		return renderObjectID{0};
	}

	const u32 slot = id_alloc_slot(world->id_alloc_bitmap);

	if(!slot) {
		log_warn("render_world: object storage capacity [%u] exceeded", world->object_capacity);
		return renderObjectID{0};
	}
	
	if(slot > world->object_high_water)
		world->object_high_water = slot;

	render_object_data* obj = &world->cpu_objects[slot - 1];
	auto& meta = world->object_meta[slot - 1];
	meta = render_object_meta{};

	obj->transform = desc.transform;

	const Vec3f scale = {
		vec3f_length(desc.transform.cols[0].xyz),
		vec3f_length(desc.transform.cols[1].xyz),
		vec3f_length(desc.transform.cols[2].xyz)
	};
	obj->cull_scale = f32_max(f32_max(f32_abs(scale.x), f32_abs(scale.y)), f32_abs(scale.z));

	bool is_skinned = resource_id_handle(desc.skeleton);
	
	u32 vtx_offset = geom_data->vertex_offset;
	if(is_skinned) {
		auto sg_instance = renderer_geometry_instantiate_skin(vtx_offset, geom_data->vertex_count, ((skeleton_resource*)resource_manager_get(desc.skeleton, RESOURCE_TYPE_SKELETON))->bone_count);
		if(sg_instance.bone_offset == ~0u) {
			meta = render_object_meta{};
			obj->flags = RENDER_OBJECT_DISABLED;
			array_push(&world->dirty_objects, slot);
			if(slot == world->object_high_water)
				world->object_high_water--;
			id_free_slot(world->id_alloc_bitmap, slot);
			return renderObjectID{0};
		}

		vtx_offset = sg_instance.vertex_offset;
		meta.skinned = true;
		meta.sg = sg_instance;
	}

	obj->sphere = geom_data->sphere;
	obj->material_offset = resource_id_handle(desc.material);
	render_bucket bucket = RENDER_BUCKET_DEFAULT;
	if(obj->material_offset) {
		auto* mtl_data = (material_resource*)resource_manager_get(desc.material, RESOURCE_TYPE_MATERIAL);
		bucket = determine_bucket(mtl_data->flags);
	}

	obj->geom_lod_offset = geom_data->lod_offset; 
	obj->pack_bucket_lod_count = (bucket << 16) | geom_data->lod_count;
	obj->geom_vtx_offset = vtx_offset;
	obj->geom_idx_offset = geom_data->index_offset;
	obj->geom_cluster_offset = geom_data->cluster_offset;
	obj->flags = 0;

	meta.bucket = bucket;
	meta.l0_cluster_count = geom_data->l0_cluster_count;

	world->bucket_sizes[bucket] += geom_data->l0_cluster_count;

	array_push(&world->dirty_objects, slot);

	return make_handle(slot, advance_generation(world->object_gens[slot - 1]));
}

void renderer_world_update_object(renderObjectID object, const Mat4f& transform)
{
	ZoneScoped;

	auto* data = object_slot(object);
	if(!data)
		return;

	data->transform = transform;
	const Vec3f scale = {
		vec3f_length(transform.cols[0].xyz),
		vec3f_length(transform.cols[1].xyz),
		vec3f_length(transform.cols[2].xyz)
	};
	data->cull_scale = f32_max(f32_max(f32_abs(scale.x), f32_abs(scale.y)), f32_abs(scale.z));

	array_push(&world->dirty_objects, handle_slot(object));
}

void renderer_world_set_object_visible(renderObjectID object, bool visible)
{
	auto* data = object_slot(object);
	if(!data)
		return;

	if(visible)
		data->flags &= (~RENDER_OBJECT_DISABLED);
	else
		data->flags |= RENDER_OBJECT_DISABLED;

	array_push(&world->dirty_objects, handle_slot(object));
}

void renderer_world_remove_object(renderObjectID object)
{
	auto* data = object_slot(object);
	if(!data)
		return;

	data->flags |= RENDER_OBJECT_DISABLED;
	const u32 slot = handle_slot(object);
	array_push(&world->dirty_objects, slot);

	auto& meta = world->object_meta[slot - 1];
	world->bucket_sizes[meta.bucket] -= meta.l0_cluster_count;
	meta.l0_cluster_count = 0;

	if(meta.skinned) {
		renderer_geometry_release_skin(meta.sg);
		meta.skinned = false;
		meta.sg = {};
	}

	if(slot == world->object_high_water)
		world->object_high_water--;

	id_free_slot(world->id_alloc_bitmap, slot);
}

void renderer_world_update_skin(renderObjectID object, const Mat4f* bones, u16 count)
{
	ZoneScoped;

	if(!object_handle_valid(object)) {
		log_warn("render_world: invalid object handle [%u]", object);
		return;
	}

	const u32 slot = handle_slot(object);
	auto& meta = world->object_meta[slot - 1];
	if(!meta.skinned)
		return;

	if(count > meta.sg.bone_count) {
		log_warn("render_world: bone update [%u] exceeds instance bone count [%u]", count, meta.sg.bone_count);
		count = static_cast<u16>(meta.sg.bone_count);
	}

	renderer_write_bones(meta.sg.bone_offset, bones, count);
}

renderLightID renderer_world_insert_light(const render_light_desc& desc)
{
	ZoneScoped;

	if(!light_desc_valid(desc))
		return renderLightID{0};

	const u32 slot = id_alloc_slot(world->light_id_alloc_bitmap);

	if(!slot) {
		log_warn("render_world: light storage capacity [%u] exceeded", world->light_capacity);
		return renderLightID{0};
	}

	if(slot > world->light_high_water)
		world->light_high_water = slot;

	world->cpu_lights[slot - 1] = pack_light(desc);
	array_push(&world->dirty_lights, slot);

	return renderLightID{make_handle(slot, advance_generation(world->light_gens[slot - 1]))};
}

void renderer_world_update_light(renderLightID light, const render_light_desc& desc)
{
	ZoneScoped;

	if(!light_desc_valid(desc))
		return;

	auto* slot = light_slot(light);
	if(!slot)
		return;

	const u32 disabled = slot->flags & RENDER_LIGHT_DISABLED;
	*slot = pack_light(desc);
	slot->flags |= disabled;

	array_push(&world->dirty_lights, handle_slot(light));
}

void renderer_world_set_light_visible(renderLightID light, bool visible)
{
	auto* slot = light_slot(light);
	if(!slot)
		return;

	if(visible)
		slot->flags &= ~RENDER_LIGHT_DISABLED;
	else
		slot->flags |= RENDER_LIGHT_DISABLED;

	array_push(&world->dirty_lights, handle_slot(light));
}

void renderer_world_remove_light(renderLightID light)
{
	auto* slot = light_slot(light);
	if(!slot)
		return;

	slot->flags |= RENDER_LIGHT_DISABLED;
	const u32 index = handle_slot(light);
	array_push(&world->dirty_lights, index);

	if(index == world->light_high_water)
		world->light_high_water--;

	id_free_slot(world->light_id_alloc_bitmap, index);
}

static void renderer_world_skinning(GPUCommandBuffer cmd)
{
	ZoneScoped;

	auto geometry_storage = renderer_geometry_get_storage();
	GPUDevicePointer skv = gpu_host_to_device_pointer(geometry_storage.vertex_skin);
	GPUDevicePointer vpos = gpu_host_to_device_pointer(geometry_storage.vertex_pos);
	GPUDevicePointer vuv = gpu_host_to_device_pointer(geometry_storage.vertex_uv);
	GPUDevicePointer vnorm = gpu_host_to_device_pointer(geometry_storage.vertex_nor_tan);
	GPUDevicePointer bone = gpu_host_to_device_pointer(renderer_bones_get_storage());

	struct SkinningData {
		GPUDevicePointer vertex_skinned;
		GPUDevicePointer vertex_pos;
		GPUDevicePointer vertex_uv;
		GPUDevicePointer vertex_nor_tan;
		GPUDevicePointer bone;
		u32 vertex_count;
	} shader_data;

	gpu_set_pipeline(cmd, skinning_cs);
	for(auto& meta : world->object_meta) {
		if(!meta.skinned)
			continue;

		auto& sm = meta.sg;
		shader_data.vertex_skinned = skv + (sm.vertex_skinned_offset * sizeof(geom_skinned_format));
		shader_data.vertex_pos = vpos + (sm.vertex_offset * sizeof(geom_position_format));
		shader_data.vertex_uv = vuv + (sm.vertex_offset * sizeof(geom_uv_format));
		shader_data.vertex_nor_tan = vnorm + (sm.vertex_offset * sizeof(geom_nor_tan_format));
		shader_data.bone = bone + (sm.bone_offset * sizeof(Mat4f));
		shader_data.vertex_count = sm.vertex_count;

		gpu_dispatch(cmd, &shader_data, {(sm.vertex_count + 31u) / 32u, 1u, 1u});
	}
}

static bool upload_dirty_ranges(GPUCommandBuffer cmd, const void* cpu, const GPUPointer& device,
	Array<u32>& dirty, u32 count, usize stride)
{
	if(!dirty.len)
		return false;

	slice_sort<u32>(dirty, [](u32 lhs, u32 rhs)
	{
		return lhs < rhs;
	});

	if(dirty.len > 1) {
		usize write = 1;
		for(usize read = 1; read < dirty.len; ++read) {
			if(dirty[read] != dirty[write - 1]) {
				if(write != read)
					dirty[write] = dirty[read];
				++write;
			}
		}
		dirty.len = write;
	}

	const auto* cpu_mem = reinterpret_cast<const u8*>(cpu);

	if(dirty.len == static_cast<usize>(count))
	{
		renderer_staging_upload(cmd, device, cpu_mem, count * stride);
		dirty.len = 0;
		return true;
	}

	u32 run_start = dirty[0];
	u32 run_end = run_start;

	for(usize i = 1; i < dirty.len; i++) {
		const u32 slot = dirty[i];
		if(slot == run_end + 1u) {
			run_end = slot;
			continue;
		}

		const usize offset = (run_start - 1u) * stride;
		const usize bytes = (run_end - run_start + 1u) * stride;
		renderer_staging_upload(cmd, device + offset, cpu_mem + offset, bytes);
		run_start = run_end = slot;
	}

	const usize offset = (run_start - 1u) * stride;
	const usize bytes = (run_end - run_start + 1u) * stride;
	renderer_staging_upload(cmd, device + offset, cpu_mem + offset, bytes);
	dirty.len = 0;

	return true;
}

void renderer_world_update(GPUCommandBuffer cmd)
{
	ZoneScoped;

	render_gpu_pass_begin(cmd, RENDER_GPU_PASS_UPDATE);

	bool copied = renderer_bones_flush(cmd);
	copied |= upload_dirty_ranges(cmd, world->cpu_objects.data, world->objects,
		world->dirty_objects, world->object_high_water, sizeof(render_object_data));
	copied |= upload_dirty_ranges(cmd, world->cpu_lights.data, world->lights,
		world->dirty_lights, world->light_high_water, sizeof(render_light_data));

	if(copied)
		gpu_barrier(cmd, GPU_STAGE_TRANSFER, GPU_STAGE_COMPUTE | GPU_STAGE_VERTEX_SHADER);

	renderer_world_skinning(cmd);

	gpu_barrier(cmd, GPU_STAGE_COMPUTE, GPU_STAGE_COMPUTE | GPU_STAGE_VERTEX_SHADER);

	render_gpu_pass_end(cmd, RENDER_GPU_PASS_UPDATE);
}

static void renderer_world_vis_prepare(GPUCommandBuffer cmd)
{
	u32 total_clusters = 0u;
	for(int i = 0; i < RENDER_BUCKET_COUNT; i++) {
		world->bucket_offsets[i] = total_clusters;
		total_clusters += world->bucket_sizes[i];
	}

	static bool capacity_warned = false;
	if(!capacity_warned && world->views.len && total_clusters > world->views[0].primitive_capacity) {
		capacity_warned = true;
		log_warn("render_world: scene needs [%u] L0 cluster slots but views hold [%u]", total_clusters, world->views[0].primitive_capacity);
	}

	const u32 frame = renderer_gfx_frame_index();
	for(auto& view : world->views) {
		auto* cbuffer = reinterpret_cast<renderview_cbuffer*>(gpu_map_memory(view.cbuffer[frame]));
		cbuffer->lod_base = 10.0f;
		if(view.is_shadow) {
			cbuffer->flags = view.flags | RENDER_VIEW_ORTHOGRAPHIC;
			cbuffer->lod_step = 1.5f;
		} else {
			cbuffer->flags = view.flags;
			cbuffer->lod_step = 3.5f;
		}
		cbuffer->lod_bias = view.lod_bias;

		for(int i = 0; i < RENDER_BUCKET_COUNT; i++) {
			*(reinterpret_cast<u32*>(gpu_map_memory(view.buckets[frame])) + i) = world->bucket_offsets[i];
		}

		gpu_mem_clear(cmd, view.counters[frame], sizeof(GPUWorldCounters));
		gpu_mem_clear(cmd, view.bucket_counters[frame], sizeof(u32) * RENDER_BUCKET_COUNT);
	}
}

static void renderer_world_vis_phase1(GPUCommandBuffer cmd)
{
	gpu_set_pipeline(cmd, vis_phase1_cs);

	struct VisP1Data {
		GPUDevicePointer renderables;
		GPUDevicePointer lods;
		GPUDevicePointer counters;
		GPUDevicePointer visible_meshlets;
		GPUDevicePointer dispatch_args;
		u32 instance_count;
		u32 primitive_capacity;
	} shader_data;

	shader_data.renderables = gpu_host_to_device_pointer(world->objects);
	shader_data.lods = gpu_host_to_device_pointer(renderer_geometry_get_storage().lod);
	shader_data.instance_count = world->object_high_water;

	const u32 frame = renderer_gfx_frame_index();
	for(auto& view : world->views) {
		shader_data.counters = gpu_host_to_device_pointer(view.counters[frame]);
		shader_data.visible_meshlets = gpu_host_to_device_pointer(view.visible_meshlets[frame]);
		shader_data.dispatch_args = gpu_host_to_device_pointer(view.dispatch_args[frame]);
		shader_data.primitive_capacity = view.primitive_capacity;

		gpu_write_cbuffer_descriptor(cmd, view.cbuffer[frame]);
		gpu_dispatch(cmd, &shader_data, {(world->object_high_water + 63u) / 64u, 1u, 1u}); 
	}
}

static void renderer_world_vis_phase2(GPUCommandBuffer cmd)
{
	gpu_set_pipeline(cmd, vis_phase2_cs);

	struct VisP2Data {
		GPUDevicePointer renderables;
		GPUDevicePointer clusters;
		GPUDevicePointer counters;
		GPUDevicePointer visible_meshlets;
		GPUDevicePointer meshlet_instances;
		GPUDevicePointer buckets;
		GPUDevicePointer bucket_counters;
		GPUDevicePointer indirect_args;
		u32 primitive_capacity;
		u32 renderable_count;
	} shader_data;

	shader_data.renderables = gpu_host_to_device_pointer(world->objects);
	shader_data.clusters = gpu_host_to_device_pointer(renderer_geometry_get_storage().cluster);
	shader_data.renderable_count = world->object_high_water;

	const u32 frame = renderer_gfx_frame_index();
	for(auto& view : world->views) {
		shader_data.counters = gpu_host_to_device_pointer(view.counters[frame]);
		shader_data.visible_meshlets = gpu_host_to_device_pointer(view.visible_meshlets[frame]);
		shader_data.meshlet_instances = gpu_host_to_device_pointer(view.meshlet_instances[frame]);
		shader_data.buckets = gpu_host_to_device_pointer(view.buckets[frame]);
		shader_data.bucket_counters = gpu_host_to_device_pointer(view.bucket_counters[frame]);
		shader_data.indirect_args = gpu_host_to_device_pointer(view.indirect_commands[frame]);
		shader_data.primitive_capacity = view.primitive_capacity;

		gpu_write_cbuffer_descriptor(cmd, view.cbuffer[frame]);
		gpu_dispatch_indirect(cmd, &shader_data, view.dispatch_args[frame]);
	}
}

void renderer_world_determine_visibility(GPUCommandBuffer cmd)
{
	ZoneScopedN("r_viscull");

	render_gpu_pass_begin(cmd, RENDER_GPU_PASS_CULL);
	renderer_world_vis_prepare(cmd);
	gpu_barrier(cmd, GPU_STAGE_TRANSFER, GPU_STAGE_COMPUTE);

	renderer_world_vis_phase1(cmd);
	gpu_barrier(cmd, GPU_STAGE_COMPUTE, GPU_STAGE_COMPUTE | GPU_STAGE_COMMAND_PROCESSOR, GPU_HAZARD_MEMORY | GPU_HAZARD_INDIRECT_ARGS);

	renderer_world_vis_phase2(cmd);
	gpu_barrier(cmd, GPU_STAGE_COMPUTE, GPU_STAGE_COMMAND_PROCESSOR | GPU_STAGE_VERTEX_SHADER | GPU_STAGE_COMPUTE, GPU_HAZARD_MEMORY | GPU_HAZARD_INDIRECT_ARGS);

	render_gpu_pass_end(cmd, RENDER_GPU_PASS_CULL);
}

GPUPointer renderer_world_get_objects()
{
	return world->objects;
}

GPUPointer renderer_world_get_lights()
{
	return world->lights;
}

u32 renderer_world_get_light_count()
{
	return world->light_high_water;
}

render_bucket_draw renderer_world_get_drawcall(renderViewID id, render_bucket bucket)
{
	if(!view_handle_valid(id)) {
		log_warn("render_world: invalid view handle [%u]", id);
		return {};
	}

	auto& view = world->views[id - 1];
	const u32 frame = renderer_gfx_frame_index();

	return  {
		view.indirect_commands[frame] + (world->bucket_offsets[bucket] * sizeof(GPUIndexedIndirectCommand)),
		view.meshlet_instances[frame],
	};
}

render_bucket_mdi_draw renderer_world_get_mdi_drawcall(renderViewID id, render_bucket bucket)
{
	if(!view_handle_valid(id)) {
		log_warn("render_world: invalid view handle [%u]", id);
		return {};
	}

	auto& view = world->views[id - 1];

	const u32 offset = world->bucket_offsets[bucket];
	const u32 count = offset >= view.primitive_capacity
		? 0u
		: u32_min(world->bucket_sizes[bucket], view.primitive_capacity - offset);

	const u32 frame = renderer_gfx_frame_index();
	return {
		view.indirect_commands[frame] + (offset * sizeof(GPUIndexedIndirectCommand)),
		view.bucket_counters[frame] + (bucket * sizeof(u32)),
		view.meshlet_instances[frame],
		count
	};
}

}
