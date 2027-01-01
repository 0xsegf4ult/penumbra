#pragma once

export T getDescriptorFromHandle<T>(DescriptorHandle<T> handle) where T : IOpaqueDescriptor
{
        switch(T.kind)
        {
        case DescriptorKind.Sampler:
                return __getDynamicResourceHeap<T>(0)[((uint2)handle).x];
        case DescriptorKind.Texture:
        {
                if(T.descriptorAccess == DescriptorAccess.Read)
                        return __getDynamicResourceHeap<T>(1)[((uint2)handle).x];
                else
                        return __getDynamicResourceHeap<T>(2)[((uint2)handle).x];
        }
        default:
                // should never happen
                return __getDynamicResourceHeap<T>(3)[0];
        }
}

struct ResourceHandle<T> where T: IOpaqueDescriptor
{
        private uint inner;

	__init()
	{
		inner = 0;
	}

	__init(uint value)
	{
		inner = value;
	}

	bool valid()
	{
		return inner > 0;
	}

        property DescriptorHandle<T> desc
        {
                get {
                        return (DescriptorHandle<T>)uint2(inner, 0);
                }

        }
};

#define SAMPLER_LINEAR_REPEAT 0u
#define SAMPLER_LINEAR_CLAMP 1u
#define SAMPLER_NEAREST_REPEAT 2u
#define SAMPLER_NEAREST_CLAMP 3u
#define SAMPLER_ANISO_REPEAT 4u
#define SAMPLER_ANISO_CLAMP 5u
#define SAMPLER_SHADOW_COMPARE 6u

uint SubgroupID()
{
	return spirv_asm
	{
		result: $$uint = OpLoad builtin(SubgroupId:uint);
	};
}

uint WavePrefixInclusiveAdd(uint sum)
{
	return spirv_asm
	{
		OpCapability GroupNonUniformArithmetic;
		OpGroupNonUniformIAdd $$uint result Subgroup 1 $sum;
	};
}

uint pack_rgba(float4 value)
{
        uint result = 0;
        result |= (uint)(value.x * 255.0) << 0u;
        result |= (uint)(value.y * 255.0) << 8u;
        result |= (uint)(value.z * 255.0) << 16u;
        result |= (uint)(value.w * 255.0) << 24u;
        return result;
}

float4 unpack_rgba(uint value)
{
        float4 result;
        result.r = (float)((value >> 0u) & 0xFF) / 255.0;
        result.g = (float)((value >> 8u) & 0xFF) / 255.0;
        result.b = (float)((value >> 16u) & 0xFF) / 255.0;
        result.a = (float)((value >> 24u) & 0xFF) / 255.0;
        return result;
}

float3 apply_srgb_curve(float3 x)
{
        return select(x < 0.0031308, 12.92 * x, 1.13005 * sqrt(x - 0.00228) - 0.13488 * x + 0.005719);
}

float3 remove_srgb_curve(float3 x)
{
        return select(x < 0.04045, x / 12.92, -7.43605 * x - 31.24297 * sqrt(-0.53792 * x + 1.279924) + 35.34864);
}

uint2 remap_lane_8x8(uint lane)
{
        return uint2 (
                bitfieldInsert(bitfieldExtract(lane, 2, 3), lane, 0, 1),
                bitfieldInsert(bitfieldExtract(lane, 3, 3), bitfieldExtract(lane, 1, 2), 0, 2)
        );
}

float pow5(float x)
{
	float x2 = x * x;
	return x2 * x2 * x;
}

uint rng_rotl(uint x, uint k)
{
	return (x << k) | (x >> (32 - k));
}

uint rng_hash(uint seed)
{
	seed = (seed ^ 61) ^ (seed >> 16);
	seed *= 9;
	seed = seed ^ (seed >> 4);
	seed *= 0x27d4eb2d;
	seed = seed ^ (seed >> 15);
	return seed;
}

struct RNGState
{
	uint s0;
	uint s1;

	__init(uint2 id, uint frame)
	{
		s0 = rng_hash((id.x << 16) | id.y);
		s1 = rng_hash(frame);
		next();
	}

	[mutating]
	uint next()
	{
		uint result = s0 * 0x9e3779bb;

		s1 ^= s0;
		s0 = rng_rotl(s0, 26) ^ s1 ^ (s1 << 9);
		s1 = rng_rotl(s1, 13);

		return result;
	}

	[mutating]
	float next_float()
	{
		uint u = 0x3f800000 | (next() >> 9);
		return reinterpret<float>(u) - 1.0;
	}
};
