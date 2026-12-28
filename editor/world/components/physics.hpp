#pragma once

#include <penumbra/physics.hpp>
#include <penumbra/base.h>

namespace penumbra
{

struct rigidbody_component
{
	physicsBodyDesc desc;
	physicsBody handle;
};

struct sphere_collider_component
{
	physicsSphere desc;
};

struct capsule_collider_component
{
	physicsCapsule desc;
};

struct box_collider_component
{
	Vec3f half_size;
};

}
