#include "world_import.hpp"

#include <penumbra/math/vector.hpp>
#include <penumbra/format/geometry.hpp>
#include <penumbra/renderer_geometry.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/types.hpp>

#include <fastgltf/tools.hpp>
#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

using std::memcpy;

template<>
struct fastgltf::ElementTraits<penumbra::vec2> : fastgltf::ElementTraitsBase<penumbra::vec2, fastgltf::AccessorType::Vec2, float> {};

template<>
struct fastgltf::ElementTraits<penumbra::vec3> : fastgltf::ElementTraitsBase<penumbra::vec3, fastgltf::AccessorType::Vec3, float> {};

template<>
struct fastgltf::ElementTraits<penumbra::vec4> : fastgltf::ElementTraitsBase<penumbra::vec4, fastgltf::AccessorType::Vec4, float> {};

namespace penumbra::world_import
{

namespace
{

struct geometry_full_vertex
{
	vec3 pos;
	vec3 nrm;
	vec4 tan;
	vec2 uv;
	uvec4 joints;
	vec4 weights;
};

struct geometry_full_lod
{
	s32 vertex_offset;
	u32 vertex_count;
	u32 index_offset;
	u32 index_count;
};

constexpr u32 geometry_max_lod_count = 8;

const float sign_not_zero(float v)
{
	return (v >= 0.0f) ? 1.0f : -1.0f;
}

u32 vec3_to_oct_snorm(const vec3& input)
{
	Vector<u16, 2> projected;

	const float invl1norm = (1.0f) / (std::abs(input.x) + std::abs(input.y) + std::abs(input.z));

	auto pack_snorm16 = [](float f) -> u16
	{
		return static_cast<u16>(std::round(std::clamp(f, -1.0f, 1.0f) * 32767.0f));
	};

	if(input.z < 0.0f)
	{
		projected.x = pack_snorm16((1.0f - std::abs(input.y * invl1norm)) * sign_not_zero(input.x));
		projected.y = pack_snorm16((1.0f - std::abs(input.x * invl1norm)) * sign_not_zero(input.y));
	}
	else
	{
		projected.x = pack_snorm16(input.x * invl1norm);
		projected.y = pack_snorm16(input.y * invl1norm);
	}

	return std::bit_cast<u32>(projected);
}

float encode_diamond(const vec2& p)
{
	const float x = p.x / (std::abs(p.x) + std::abs(p.y));

	auto sgn = [](float v) -> float
	{
		return (v > 0.0f) - (v < 0.0f);
	};

	const float py_sign = sgn(p.y);
	return -py_sign * 0.25f * x + 0.5f + py_sign * 0.25f;
}

u32 encode_tangent(const vec3& normal, const vec3& tangent, bool flip)
{
	vec3 t1;
	if(std::abs(normal.y) > std::abs(normal.z))
		t1 = vec3{normal.y, -normal.x, 0.0f};
	else
		t1 = vec3{normal.z, 0.0f, -normal.x};

	const vec3 nt1 = vec3::normalize(t1);

	const vec3 t2 = vec3::cross(nt1, normal);
	const vec2 packed_tangent = vec2{vec3::dot(tangent, nt1), vec3::dot(tangent, t2)};
	const float diamond = encode_diamond(packed_tangent);

	u32 fbits = std::bit_cast<u32>(diamond);
	if(flip)
		fbits |= 1u;
	else
		fbits &= (~1u);

	return fbits;
}

std::vector<geometry_full_vertex> geometry_prepare(std::vector<geometry_full_vertex>& vertices, std::vector<u32>& indices)
{
	std::vector<geometry_full_vertex> remap_vertices;
	std::vector<u32> remap_table(indices.size());
	size_t vertex_count = meshopt_generateVertexRemap(remap_table.data(), indices.data(), indices.size(), vertices.data(), vertices.size(), sizeof(geometry_full_vertex));

	meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap_table.data());
	remap_vertices.resize(vertex_count);
	meshopt_remapVertexBuffer(remap_vertices.data(), vertices.data(), vertices.size(), sizeof(geometry_full_vertex), remap_table.data());

	meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), remap_vertices.size());
	meshopt_optimizeOverdraw(indices.data(), indices.data(), indices.size(), &remap_vertices[0].pos.x, remap_vertices.size(), sizeof(geometry_full_vertex), 1.01f);
	meshopt_optimizeVertexFetch(remap_vertices.data(), indices.data(), indices.size(), remap_vertices.data(), remap_vertices.size(), sizeof(geometry_full_vertex));

	return remap_vertices;
}

bool convert_indices(fastgltf::PrimitiveType type, std::vector<u32> raw, std::vector<u32>& out, std::string& error)
{
	switch(type)
	{
	case fastgltf::PrimitiveType::Triangles:
		out = std::move(raw);
		return true;
	case fastgltf::PrimitiveType::TriangleStrip:
		for(size_t i = 0; i + 2 < raw.size(); i++)
		{
			if((i % 2) == 0)
				out.insert(out.end(), {raw[i], raw[i + 1], raw[i + 2]});
			else
				out.insert(out.end(), {raw[i + 1], raw[i], raw[i + 2]});
		}
		return true;
	case fastgltf::PrimitiveType::TriangleFan:
		for(size_t i = 1; i + 1 < raw.size(); i++)
			out.insert(out.end(), {raw[0], raw[i], raw[i + 1]});
		return true;
	default:
		error = "unsupported primitive topology (only triangle lists/strips/fans are supported)";
		return false;
	}
}

template<typename T>
std::span<const u8> bytes_of(const T* data, size_t count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

}

bool build_geometry_resource(fastgltf::Asset& asset, fastgltf::Primitive& prim, std::vector<u8>& out, std::string& error)
{
	auto* pos_attr = prim.findAttribute("POSITION");
	if(pos_attr == prim.attributes.end())
	{
		error = "primitive has no POSITION attribute";
		return false;
	}

	if(pos_attr->accessorIndex >= asset.accessors.size())
	{
		error = "primitive POSITION accessor is out of range";
		return false;
	}

	auto& pos_accessor = asset.accessors[pos_attr->accessorIndex];
	if(pos_accessor.count == 0)
	{
		error = "primitive has no vertices";
		return false;
	}

	std::vector<geometry_full_vertex> vertices(pos_accessor.count);
	std::memset(vertices.data(), 0, vertices.size() * sizeof(geometry_full_vertex));

	fastgltf::iterateAccessorWithIndex<vec3>(asset, pos_accessor, [&vertices](vec3 data, size_t idx)
	{
		vertices[idx].pos = data;
	});

	auto* uv_attr = prim.findAttribute("TEXCOORD_0");
	if(uv_attr != prim.attributes.end())
	{
		auto& uv_accessor = asset.accessors[uv_attr->accessorIndex];
		fastgltf::iterateAccessorWithIndex<vec2>(asset, uv_accessor, [&vertices](vec2 data, size_t idx)
		{
			vertices[idx].uv = data;
		});
	}

	auto* nrm_attr = prim.findAttribute("NORMAL");
	if(nrm_attr != prim.attributes.end())
	{
		auto& nrm_accessor = asset.accessors[nrm_attr->accessorIndex];
		fastgltf::iterateAccessorWithIndex<vec3>(asset, nrm_accessor, [&vertices](vec3 data, size_t idx)
		{
			vertices[idx].nrm = data;
		});
	}

	auto* tan_attr = prim.findAttribute("TANGENT");
	if(tan_attr != prim.attributes.end())
	{
		auto& tan_accessor = asset.accessors[tan_attr->accessorIndex];
		fastgltf::iterateAccessorWithIndex<vec4>(asset, tan_accessor, [&vertices](vec4 data, size_t idx)
		{
			vertices[idx].tan = data;
		});
	}

	std::vector<u32> raw_indices;
	if(prim.indicesAccessor.has_value())
	{
		auto& ind_accessor = asset.accessors[prim.indicesAccessor.value()];
		raw_indices.resize(ind_accessor.count);
		fastgltf::copyFromAccessor<u32>(asset, ind_accessor, raw_indices.data());
	}
	else
	{
		raw_indices.resize(vertices.size());
		std::iota(raw_indices.begin(), raw_indices.end(), 0u);
	}

	std::vector<u32> indices;
	if(!convert_indices(prim.type, std::move(raw_indices), indices, error))
		return false;

	if(indices.empty())
	{
		error = "primitive has no triangles";
		return false;
	}

	auto remap_vertices = geometry_prepare(vertices, indices);

	std::array<geometry_full_lod, geometry_max_lod_count> lods{};
	lods[0] = {0, static_cast<u32>(remap_vertices.size()), 0u, static_cast<u32>(indices.size())};
	u32 num_lods = 1;

	std::vector<geometry_full_vertex> tmplod_vtx(lods[0].vertex_count);
	std::vector<u32> tmplod(lods[0].index_count);

	s32 voffset = lods[0].vertex_count;
	u32 offset = lods[0].index_count;

	float vweights[3] = {0.5f, 0.5f, 0.5f};

	for(u32 l = 1; l < geometry_max_lod_count; l++)
	{
		tmplod_vtx.clear();
		tmplod.clear();
		u32 options = 0;
		const float target_error = 1e-2f;
		size_t target_index_count = (size_t(double(lods[l - 1].index_count) * 0.65) / 3) * 3;
		if(target_index_count < 128)
			options = meshopt_SimplifyLockBorder;

		float lod_error = 0.0f;
		u32 lod_size = meshopt_simplifyWithAttributes(
			tmplod.data(),
			indices.data() + lods[l - 1].index_offset,
			lods[l - 1].index_count,
			&remap_vertices[lods[l - 1].vertex_offset].pos.x,
			lods[l - 1].vertex_count,
			sizeof(geometry_full_vertex),
			&remap_vertices[lods[l - 1].vertex_offset].nrm.x,
			sizeof(geometry_full_vertex),
			vweights,
			3,
			nullptr,
			target_index_count,
			target_error,
			options,
			&lod_error);

		if(lods[l - 1].index_count == lod_size || lod_size == 0)
			break;

		if(lod_size >= size_t(double(lods[l - 1].index_count) * 0.95))
			break;

		u32 vtx_size = meshopt_optimizeVertexFetch(
			tmplod_vtx.data(),
			tmplod.data(),
			lod_size,
			&remap_vertices[lods[l - 1].vertex_offset].pos.x,
			lods[l - 1].vertex_count,
			sizeof(geometry_full_vertex));
		lods[l] = {voffset, vtx_size, offset, lod_size};
		voffset += vtx_size;
		offset += lod_size;
		remap_vertices.insert(remap_vertices.end(), tmplod_vtx.begin(), tmplod_vtx.begin() + vtx_size);
		indices.insert(indices.end(), tmplod.begin(), tmplod.begin() + lod_size);
		num_lods++;
	}

	std::array<std::vector<meshopt_Meshlet>, geometry_max_lod_count> lod_clusters;
	std::array<std::vector<u32>, geometry_max_lod_count> lod_cluster_vertices;
	std::array<std::vector<u8>, geometry_max_lod_count> lod_cluster_triangles;
	std::array<u32, geometry_max_lod_count> lod_cluster_counts{};

	const u32 max_vertices = 64u;
	const u32 max_triangles = 96u;
	const float cone_weight = 0.25f;

	for(u32 l = 0; l < num_lods; l++)
	{
		auto ccount = meshopt_buildMeshletsBound(lods[l].index_count, max_vertices, max_triangles);
		lod_clusters[l].resize(ccount);
		lod_cluster_vertices[l].resize(ccount * max_vertices);
		lod_cluster_triangles[l].resize(ccount * max_triangles * 3);

		ccount = meshopt_buildMeshlets(
			lod_clusters[l].data(),
			lod_cluster_vertices[l].data(),
			lod_cluster_triangles[l].data(),
			&indices[lods[l].index_offset],
			lods[l].index_count,
			&remap_vertices[lods[l].vertex_offset].pos.x,
			lods[l].vertex_count,
			sizeof(geometry_full_vertex),
			max_vertices,
			max_triangles,
			cone_weight);

		lod_cluster_counts[l] = ccount;

		for(u32 m = 0; m < ccount; m++)
		{
			auto& meshlet = lod_clusters[l][m];
			meshopt_optimizeMeshlet(
				&lod_cluster_vertices[l][meshlet.vertex_offset],
				&lod_cluster_triangles[l][meshlet.triangle_offset],
				meshlet.triangle_count,
				meshlet.vertex_count);
		}
	}

	std::vector<geom_position_format> vertex_pos;
	std::vector<geom_uv_format> vertex_uv;
	std::vector<geom_nor_tan_format> vertex_nor_tan;
	std::vector<geom_index_format> export_indices;
	std::vector<geom_cluster_format> cluster;
	std::vector<geom_lod_format> lod;

	u32 exp_vcount = 0;
	u32 exp_icount = 0;
	u32 exp_ccount = 0;

	for(u32 l = 0; l < num_lods; l++)
	{
		for(u32 m = 0; m < lod_cluster_counts[l]; m++)
		{
			auto& meshlet = lod_clusters[l][m];
			for(u32 i = 0; i < meshlet.vertex_count; i++)
			{
				u32 vidx = lod_cluster_vertices[l][meshlet.vertex_offset + i] + lods[l].vertex_offset;
				bool flipn = remap_vertices[vidx].tan.w < 0.0f;

				geom_nor_tan_format nor_tan{};
				nor_tan.x = vec3_to_oct_snorm(remap_vertices[vidx].nrm);
				nor_tan.y = encode_tangent(remap_vertices[vidx].nrm, remap_vertices[vidx].tan.demote<3>(), flipn);

				vertex_pos.push_back(remap_vertices[vidx].pos);
				vertex_uv.push_back(remap_vertices[vidx].uv);
				vertex_nor_tan.push_back(nor_tan);
			}

			export_indices.insert(
				export_indices.end(),
				&lod_cluster_triangles[l][meshlet.triangle_offset],
				&lod_cluster_triangles[l][meshlet.triangle_offset] + meshlet.triangle_count * 3);

			auto bounds = meshopt_computeMeshletBounds(
				&lod_cluster_vertices[l][meshlet.vertex_offset],
				&lod_cluster_triangles[l][meshlet.triangle_offset],
				meshlet.triangle_count,
				&remap_vertices[lods[l].vertex_offset].pos.x,
				lods[l].vertex_count,
				sizeof(geometry_full_vertex));

			cluster.push_back
			({
				s32(exp_vcount),
				meshlet.vertex_count,
				exp_icount,
				meshlet.triangle_count * 3,
				vec4{bounds.center[0], bounds.center[1], bounds.center[2], bounds.radius},
				vec4{bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2], bounds.cone_cutoff}
			});

			exp_vcount += meshlet.vertex_count;
			exp_icount += meshlet.triangle_count * 3;
		}

		lod.push_back({exp_ccount, lod_cluster_counts[l]});
		exp_ccount += lod_cluster_counts[l];
	}

	auto mbounds = meshopt_computeSphereBounds(&remap_vertices[0].pos.x, lods[0].vertex_count, sizeof(geometry_full_vertex), nullptr, 0);
	vec4 msphere{mbounds.center[0], mbounds.center[1], mbounds.center[2], mbounds.radius};

	format::geometry_meta meta{};
	meta.vertex_format = static_cast<u32>(format::geometry_vertex_format::static_mesh);
	meta.vertex_count = exp_vcount;
	meta.index_count = exp_icount;
	meta.cluster_count = exp_ccount;
	meta.lod_count = static_cast<u32>(lod.size());
	meta.l0_cluster_count = lod_cluster_counts[0];
	meta.index_width = sizeof(geom_index_format);
	meta.reserved = 0;
	meta.sphere[0] = msphere.x;
	meta.sphere[1] = msphere.y;
	meta.sphere[2] = msphere.z;
	meta.sphere[3] = msphere.w;

	const format::resource_section_input sections[] =
	{
		{format::RESOURCE_SECTION_GEOMETRY_META, 0u, bytes_of(&meta, 1)},
		{format::RESOURCE_SECTION_GEOMETRY_LOD, 0u, bytes_of(lod.data(), lod.size())},
		{format::RESOURCE_SECTION_GEOMETRY_CLUSTER, 0u, bytes_of(cluster.data(), cluster.size())},
		{format::RESOURCE_SECTION_GEOMETRY_VERTEX_POS, 0u, bytes_of(vertex_pos.data(), vertex_pos.size())},
		{format::RESOURCE_SECTION_GEOMETRY_VERTEX_UV, 0u, bytes_of(vertex_uv.data(), vertex_uv.size())},
		{format::RESOURCE_SECTION_GEOMETRY_VERTEX_NOR_TAN, 0u, bytes_of(vertex_nor_tan.data(), vertex_nor_tan.size())},
		{format::RESOURCE_SECTION_GEOMETRY_INDEX, 0u, bytes_of(export_indices.data(), export_indices.size())}
	};

	const char* write_error = nullptr;
	if(!format::write_resource(RESOURCE_TYPE_GEOMETRY, format::geometry_schema_version, sections, out, &write_error))
	{
		error = write_error ? write_error : "failed to write geometry resource";
		return false;
	}

	return true;
}

}
