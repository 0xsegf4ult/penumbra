#include <penumbra/physics.hpp>
#include <penumbra/log.h>
#include <penumbra/resource.hpp>
#include <penumbra/format/collision.hpp>
#include <box3d/box3d.h>

#include <cstring>
#include <vector>

#include <tracy/Tracy.hpp>

namespace penumbra
{

static b3WorldId world;
static Arena collision_data_arena;

static void impl_box3d_log(const char* message)
{
	log_info("physics_box3d: %s", message);
}

constexpr static physicsShapeType blob_kind_to_shape(u32 kind)
{
	switch(format::collision_blob_kind(kind))
	{
	case format::collision_blob_kind::hull:
		return PHYSICS_SHAPE_HULL;
	case format::collision_blob_kind::mesh:
		return PHYSICS_SHAPE_MESH;
	case format::collision_blob_kind::compound:
		return PHYSICS_SHAPE_COMPOUND;
	default:
		return PHYSICS_SHAPE_INVALID;
	}
}

static bool collision_on_load(u32 index, const format::resource_view& view, std::span<const ResourceID> dependencies, u8* out_buffer)
{
	(void)index;
	if(!dependencies.empty())
		return false;

	format::collision_meta meta{};
	if(!format::read_section_object(view, format::RESOURCE_SECTION_COLLISION_META, meta))
		return false;

	auto blob_size = meta.payload_bytes;
	const auto blob_section = view.section(format::RESOURCE_SECTION_COLLISION_DATA);
	Slice<u8> payload_dst = arena_push_slice<u8>(&collision_data_arena, blob_size);

	memcpy(payload_dst.data, blob_section.data(), blob_size);

	*(collision_resource*)out_buffer = 
	{
		.shape = blob_kind_to_shape(meta.kind),
		.blob = payload_dst
	};

	return true;
}

void physics_init()
{
	b3SetLogFcn(impl_box3d_log);
	
	b3WorldDef worldDef = b3DefaultWorldDef();
	worldDef.gravity = (b3Vec3){0.0f, -9.81f, 0.0f};

	world = b3CreateWorld(&worldDef);

	b3Version ver = b3GetVersion();
	log_info("physics: initialized backend Box3D v%u.%u.%u", ver.major, ver.minor, ver.revision);

	resource_manager_register_pool(RESOURCE_TYPE_COLLISION, sizeof(collision_resource), 65536, collision_on_load, nullptr);

	collision_data_arena = arena_alloc(16 * 1024 * 1024);
}

void physics_shutdown()
{
	b3DestroyWorld(world);
}

void physics_world_simulate(f32 dt, int substeps)
{
	ZoneScoped;
	b3World_Step(world, dt, substeps);
}

physicsBody physics_create_body(const physicsBodyDesc& desc)
{
	b3BodyDef def = b3DefaultBodyDef();
	def.position = (b3Vec3){desc.position.x, desc.position.y, desc.position.z};

	switch(desc.type)
	{
	case PHYSICS_BODY_STATIC:
		def.type = b3_staticBody;
		break;
	case PHYSICS_BODY_KINEMATIC:
		def.type = b3_kinematicBody;
		break;
	case PHYSICS_BODY_DYNAMIC:
		def.type = b3_dynamicBody;
		break;
	}

	return b3CreateBody(world, &def);
}

void physics_destroy_body(physicsBody body)
{
	b3DestroyBody(body);
}

bool physics_body_is_valid(physicsBody body)
{
	return b3Body_IsValid(body);
}

static b3ShapeDef parse_shapedef(const physicsShapeDesc& desc)
{
	auto def = b3DefaultShapeDef();
	def.userData = (void*)desc.userdata;
	return def;
}

physicsShape physics_create_sphere(physicsBody body, const physicsShapeDesc& desc, const physicsSphere& sphere)
{
	auto def = parse_shapedef(desc);
	return b3CreateSphereShape(body, &def, reinterpret_cast<const b3Sphere*>(&sphere));
}

physicsShape physics_create_capsule(physicsBody body, const physicsShapeDesc& desc, const physicsCapsule& capsule)
{
	auto def = parse_shapedef(desc);
	return b3CreateCapsuleShape(body, &def, reinterpret_cast<const b3Capsule*>(&capsule));
}

physicsShape physics_create_box(physicsBody body, const physicsShapeDesc& desc, Vec3f half_sizes)
{
	b3BoxHull box = b3MakeBoxHull(half_sizes.x, half_sizes.y, half_sizes.z);

	auto def = parse_shapedef(desc);
	return b3CreateHullShape(body, &def, &box.base);
}

physicsShape physics_create_hull(physicsBody body, const physicsShapeDesc& desc, const physicsHullData* hull)
{
	auto def = parse_shapedef(desc);
	return b3CreateHullShape(body, &def, hull);
}

physicsShape physics_create_mesh(physicsBody body, const physicsShapeDesc& desc, const physicsMeshData* mesh, Vec3f scale)
{
	auto def = parse_shapedef(desc);
	return b3CreateMeshShape(body, &def, mesh, (b3Vec3){scale.x, scale.y, scale.z});
}

physicsShape physics_create_compound(physicsBody body, const physicsShapeDesc& desc, const physicsCompoundData* compound)
{
	auto def = parse_shapedef(desc);
	return b3CreateBakedCompoundShape(body, &def, compound);
}

void physics_world_cast_ray(Vec3f origin, Vec3f translation, physicsQueryFilter filter, physicsCastCallback callback, void* callback_context)
{
	b3Pos b_origin = b3ToPos((b3Vec3){origin.x, origin.y, origin.z});
	b3Vec3 b_translation = (b3Vec3){translation.x, translation.y, translation.z};
	b3QueryFilter b_filter = b3DefaultQueryFilter();
	b_filter.categoryBits = filter.category;
	b_filter.maskBits = filter.mask;

	b3World_CastRay(world, b_origin, b_translation, b_filter, callback, callback_context);
}

physicsRayResult physics_world_cast_ray_closest(Vec3f origin, Vec3f translation, physicsQueryFilter filter)
{
	b3Pos b_origin = b3ToPos((b3Vec3){origin.x, origin.y, origin.z});
	b3Vec3 b_translation = (b3Vec3){translation.x, translation.y, translation.z};
	b3QueryFilter b_filter = b3DefaultQueryFilter();
	b_filter.categoryBits = filter.category;
	b_filter.maskBits = filter.mask;

	auto res = b3World_CastRayClosest(world, b_origin, b_translation, b_filter);
	return
	{
		res.shapeId,
		{res.point.x, res.point.y, res.point.z},
		{res.normal.x, res.normal.y, res.normal.z},
		res.fraction,
		res.hit
	};
}

void physics_world_cast_shape(Vec3f origin, const physicsShapeProxy& proxy, Vec3f translation, physicsQueryFilter filter, physicsCastCallback callback, void* callback_context)
{
	ZoneScoped;

	b3Pos b_origin = b3ToPos((b3Vec3){origin.x, origin.y, origin.z});
	b3Vec3 b_translation = (b3Vec3){translation.x, translation.y, translation.z};
	b3QueryFilter b_filter = b3DefaultQueryFilter();
	b_filter.categoryBits = filter.category;
	b_filter.maskBits = filter.mask;

	b3World_CastShape(world, b_origin, &proxy, b_translation, b_filter, callback, callback_context);
}

float physics_world_cast_mover(Vec3f origin, const physicsCapsule& capsule, Vec3f translation, physicsQueryFilter filter)
{
	ZoneScoped;

	b3Pos b_origin = b3ToPos((b3Vec3){origin.x, origin.y, origin.z});
	b3Vec3 b_translation = (b3Vec3){translation.x, translation.y, translation.z};
	b3QueryFilter b_filter = b3DefaultQueryFilter();
	b_filter.categoryBits = filter.category;
	b_filter.maskBits = filter.mask;

	const b3Capsule* b_capsule = reinterpret_cast<const b3Capsule*>(&capsule);
	return b3World_CastMover(world, b_origin, b_capsule, b_translation, b_filter, nullptr, nullptr); 
}

void physics_world_collide_mover(Vec3f origin, const physicsCapsule& capsule, physicsQueryFilter filter, physicsPlaneCallback callback, void* context)
{
	ZoneScoped;

	b3Pos b_origin = b3ToPos((b3Vec3){origin.x, origin.y, origin.z});
	b3QueryFilter b_filter = b3DefaultQueryFilter();
	b_filter.categoryBits = filter.category;
	b_filter.maskBits = filter.mask;

	const b3Capsule* b_capsule = reinterpret_cast<const b3Capsule*>(&capsule);
	b3World_CollideMover(world, b_origin, b_capsule, b_filter, callback, context);
}

physicsPlaneSolverResult physics_solve_planes(Vec3f target_delta, physicsCollisionPlane* planes, s32 count)
{
	ZoneScoped;
	return b3SolvePlanes((b3Vec3){target_delta.x, target_delta.y, target_delta.z}, planes, count);
}

Vec3f physics_clip_vector(Vec3f vector, const physicsCollisionPlane* planes, s32 count)
{
	ZoneScoped;
	b3Vec3 result = b3ClipVector((b3Vec3){vector.x, vector.y, vector.z}, planes, count);
	return {result.x, result.y, result.z};
}

void physics_body_set_target_transform(physicsBody body, Vec3f position, Quatf rotation, f32 timestep, bool wake)
{	
	b3WorldTransform target
	{
		.p = b3ToPos(b3Vec3{position.x, position.y, position.z}),
		.q = b3Quat{b3Vec3{rotation.x, rotation.y, rotation.z}, rotation.w}
	};
	
	b3Body_SetTargetTransform(body, target, timestep, wake);
}

u64 physics_shape_get_userdata(physicsShape shape)
{
	return (u64)b3Shape_GetUserData(shape);
}

physicsHullData* physics_bake_hull(const physicsHull& hull, s32 max_vertices)
{
	return b3CreateHull((b3Vec3*)hull.points, hull.num_points, max_vertices);
}

void physics_destroy_hull(physicsHullData* hull)
{
	b3DestroyHull(hull);
}

physicsCompoundData* physics_bake_compound(const physicsCompoundPart* parts, u32 count)
{
	if(!count)
	{
		log_error("physics_bake_compound: called with no child shapes");
		return nullptr;
	}

	std::vector<b3CompoundHullDef> hulls(count);

	for(u32 i = 0; i < count; i++)
	{	
		if(!parts[i].hull)
		{
			log_error("physics_bake_compound: hull %u invalid", i);
			return nullptr;
		}

		hulls[i].hull = parts[i].hull;
		hulls[i].transform = b3Transform
		{
			.p = b3Vec3{parts[i].position.x, parts[i].position.y, parts[i].position.z},
			.q = b3Quat{b3Vec3{parts[i].rotation.x, parts[i].rotation.y, parts[i].rotation.z}, parts[i].rotation.w}
		};
		hulls[i].material = b3DefaultSurfaceMaterial();
	}
		
	b3CompoundDef def;
	def.capsuleCount = 0;
	def.capsules = nullptr;
	def.hullCount = count;
	def.hulls = hulls.data();
	def.meshCount = 0;
	def.meshes = nullptr;
	def.sphereCount = 0;
	def.spheres = nullptr;

	return b3CreateCompound(&def);
}

void physics_destroy_compound(physicsCompoundData* compound)
{
	b3DestroyCompound(compound);
}

Slice<u8> physics_serialize_compound(Arena* arena, physicsCompoundData* compound)
{
	if(!compound || compound->byteCount <= 0)
		return {};

	usize byteCount = (usize)compound->byteCount;
	u8* dst = arena_push<u8>(arena, byteCount);
	memcpy(dst, compound, byteCount);
	
	b3DestroyCompound(compound);
	return {dst, byteCount};
}

}
