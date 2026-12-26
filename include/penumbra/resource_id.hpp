#pragma once

#include <penumbra/types.hpp>
#include <utility>

namespace penumbra
{

enum resource_type : u16
{
        RESOURCE_TYPE_GEOMETRY,
        RESOURCE_TYPE_TEXTURE,
        RESOURCE_TYPE_MATERIAL,
        RESOURCE_TYPE_AUDIO,
	RESOURCE_TYPE_ANIMATION,
	RESOURCE_TYPE_SKELETON,
	RESOURCE_TYPE_SCRIPT,
        RESOURCE_TYPE_LEVEL_MANIFEST,
        RESOURCE_TYPE_COUNT
};

using ResourceID = u64;

constexpr ResourceID resource_id_new(resource_type type, u16 generation, u32 handle)
{
        return static_cast<u64>(std::to_underlying(type)) << 48 | static_cast<u64>(generation) << 32 | handle;
}

constexpr resource_type resource_id_type(ResourceID res)
{
        return resource_type(static_cast<u16>(res >> 48));
}

constexpr u16 resource_id_generation(ResourceID res)
{
        return (res >> 32) & 0xFFFF;
}

constexpr u32 resource_id_handle(ResourceID res)
{
        return res & 0xFFFFFFFF;
}

}
