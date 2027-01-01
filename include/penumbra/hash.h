#pragma once

#include <penumbra/base.h>

namespace penumbra {

constexpr u64 fnv1a_hash(String str)
{
	u64 hash = 0xcbf29ce484222325ULL;

	for(usize i = 0; i < str.len; i++) {
		hash ^= static_cast<u64>(static_cast<unsigned char>(str.data[i]));
		hash *= 0x100000001b3ULL;
	}

	return hash;
}

}
