#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>
#include <penumbra/transform.h>
#include <box3d/box3d.h>
#include <limits>

namespace penumbra
{

using physicsBody = b3BodyId;
using physicsShape = b3ShapeId;
using physicsHullData = b3HullData;
using physicsMeshData = b3MeshData;
using physicsCompoundData = b3CompoundData;
using physicsCastCallback = b3CastResultFcn;
using physicsPlaneCallback = b3PlaneResultFcn;
using physicsShapeProxy = b3ShapeProxy;
using physicsCollisionPlane = b3CollisionPlane;
using physicsPlaneResult = b3PlaneResult;
using physicsPlaneSolverResult = b3PlaneSolverResult;

enum physicsBodyType : u8
{
	PHYSICS_BODY_STATIC,
	PHYSICS_BODY_KINEMATIC,
	PHYSICS_BODY_DYNAMIC
};

enum physicsMotionType : u8
{
	PHYSICS_MOTION_DISCRETE,
	PHYSICS_MOTION_CCD
};

enum physicsShapeType : u8
{
	PHYSICS_SHAPE_SPHERE,
	PHYSICS_SHAPE_CAPSULE,
	PHYSICS_SHAPE_BOX,
	PHYSICS_SHAPE_HULL,
	PHYSICS_SHAPE_MESH,
	PHYSICS_SHAPE_COMPOUND
};

struct physicsBodyDesc
{
	physicsBodyType type{PHYSICS_BODY_DYNAMIC};
	physicsMotionType motion{PHYSICS_MOTION_DISCRETE};
	Vec3f position{0.0f, 0.0f, 0.0f,};
	Quatf rotation{0.0f, 0.0f, 0.0f, 1.0f};
};

struct physicsShapeDesc
{
	u64 userdata{0u};
};

struct physicsSphere
{
	Vec3f center;
	f32 radius;
};

struct physicsCapsule
{
	Vec3f center1;
	Vec3f center2;
	f32 radius;
};

struct physicsHull
{
	const Vec3f* points;
	s32 num_points;
};

struct physicsCompoundPart
{
	const physicsHullData* hull;
	Vec3f position;
	Quatf rotation;
};

struct physicsQueryFilter
{
	u64 category{std::numeric_limits<u64>::max()};
	u64 mask{std::numeric_limits<u64>::max()};
};

struct physicsRayResult
{
	physicsShape shape;
	Vec3f point;
	Vec3f normal;
	f32 fraction;
	bool hit;
};

struct physicsMoveTrace
{
	f32 fraction;
	Vec3f normal;
};

void physics_init();
void physics_shutdown();

void physics_world_simulate(f32 dt, s32 substeps);

physicsBody physics_create_body(const physicsBodyDesc& desc);
void physics_destroy_body(physicsBody body);
bool physics_body_is_valid(physicsBody body);

physicsShape physics_create_sphere(physicsBody body, const physicsShapeDesc& desc, const physicsSphere& sphere);
physicsShape physics_create_capsule(physicsBody body, const physicsShapeDesc& desc, const physicsCapsule& capsule);
physicsShape physics_create_box(physicsBody body, const physicsShapeDesc& desc, Vec3f half_sizes);
physicsShape physics_create_hull(physicsBody body, const physicsShapeDesc& desc, const physicsHullData* hull);
physicsShape physics_create_mesh(physicsBody body, const physicsShapeDesc& desc, const physicsMeshData* mesh, Vec3f scale);
physicsShape physics_create_compound(physicsBody body, const physicsShapeDesc& desc, const physicsCompoundData* compound);

void physics_world_cast_ray(Vec3f origin, Vec3f translation, physicsQueryFilter filter, physicsCastCallback callback, void* callback_context);
physicsRayResult physics_world_cast_ray_closest(Vec3f origin, Vec3f translation, physicsQueryFilter filter);
void physics_world_cast_shape(Vec3f origin, const physicsShapeProxy& proxy, Vec3f translation, physicsQueryFilter filter, physicsCastCallback callback, void* callback_context);
float physics_world_cast_mover(Vec3f origin, const physicsCapsule& capsule, Vec3f translation, physicsQueryFilter filter);
void physics_world_collide_mover(Vec3f origin, const physicsCapsule& capsule, physicsQueryFilter filter, physicsPlaneCallback callback, void* context);
physicsPlaneSolverResult physics_solve_planes(Vec3f target_delta, physicsCollisionPlane* planes, s32 count);
Vec3f physics_clip_vector(Vec3f vector, const physicsCollisionPlane* planes, s32 count);

void physics_body_set_target_transform(physicsBody body, Vec3f position, Quatf rotation, f32 timestep, bool wake);

u64 physics_shape_get_userdata(physicsShape shape);

physicsHullData* physics_bake_hull(const physicsHull& hull, s32 max_vertices);
void physics_destroy_hull(physicsHullData* hull);
usize physics_serialize_hull(physicsHullData* hull, u8* out_buffer, usize out_size);
physicsHullData* physics_load_hull(u8* buffer, usize size);

physicsCompoundData* physics_bake_compound(const physicsCompoundPart* parts, u32 count);
void physics_destroy_compound(physicsCompoundData* compound);

// Destroys input compound shape
usize physics_serialize_compound(physicsCompoundData* compound, u8* out_buffer, usize out_size);

// Buffer must stay alive as long as the compound shape is in use
// Buffer must be mutable
const physicsCompoundData* physics_load_compound(u8* buffer, usize size);

}
