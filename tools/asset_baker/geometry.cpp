#include <penumbra/asset_baker/geometry.hpp>

#include <penumbra/format/geometry.hpp>
#include <penumbra/renderer_geometry.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/base.h>
#include <penumbra/math.h>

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

namespace penumbra::asset_baker
{

namespace
{

struct geometry_full_lod
{
	s32 vertex_offset;
	u32 vertex_count;
	u32 index_offset;
	u32 index_count;
};

constexpr u32 geometry_max_lod_count = 8;

const f32 sign_not_zero(f32 v)
{
	return (v >= 0.0f) ? 1.0f : -1.0f;
}

u32 vec3f_to_oct_snorm(Vec3f input)
{
	u16 projected[2];

	const f32 invl1norm = (1.0f) / (std::abs(input.x) + std::abs(input.y) + std::abs(input.z));

	auto pack_snorm16 = [](f32 f) -> u16
	{
		return static_cast<u16>(std::round(std::clamp(f, -1.0f, 1.0f) * 32767.0f));
	};

	if(input.z < 0.0f)
	{
		projected[0] = pack_snorm16((1.0f - std::abs(input.y * invl1norm)) * sign_not_zero(input.x));
		projected[1] = pack_snorm16((1.0f - std::abs(input.x * invl1norm)) * sign_not_zero(input.y));
	}
	else
	{
		projected[0] = pack_snorm16(input.x * invl1norm);
		projected[1] = pack_snorm16(input.y * invl1norm);
	}

	//TODO: verify if correct
	return ((u32)projected[1] << 16) | projected[0];
}

float encode_diamond(Vec2f p)
{
	const f32 sum = std::abs(p.x) + std::abs(p.y);
	if(!std::isfinite(sum) || sum <= 1e-12f)
		return 0.5f;

	const f32 x = p.x / sum;

	auto sgn = [](f32 v) -> f32
	{
		return (v > 0.0f) - (v < 0.0f);
	};

	const f32 py_sign = sgn(p.y);
	return -py_sign * 0.25f * x + 0.5f + py_sign * 0.25f;
}

u32 encode_tangent(Vec3f normal, Vec3f tangent, bool flip)
{
	Vec3f t1;
	if(std::abs(normal.y) > std::abs(normal.z))
		t1 = Vec3f{normal.y, -normal.x, 0.0f};
	else
		t1 = Vec3f{normal.z, 0.0f, -normal.x};

	const Vec3f nt1 = vec3f_normalize(t1);

	const Vec3f t2 = vec3f_cross(nt1, normal);
	const Vec2f packed_tangent = Vec2f{vec3f_dot(tangent, nt1), vec3f_dot(tangent, t2)};
	const f32 diamond = encode_diamond(packed_tangent);

	u32 fbits = std::bit_cast<u32>(diamond);
	if(flip)
		fbits |= 1u;
	else
		fbits &= (~1u);

	return fbits;
}

bool tangent_is_valid(const Vec4f& tan)
{
	if(!std::isfinite(tan.x) || !std::isfinite(tan.y) || !std::isfinite(tan.z) || !std::isfinite(tan.w))
		return false;

	return vec3f_dot(tan.xyz, tan.xyz) > 1e-12f;
}

void generate_missing_tangents(std::vector<geometry_vertex>& vertices, std::span<const u32> indices)
{
	const usize vertex_count = vertices.size();
	std::vector<Vec3f> tangent_sum(vertex_count, Vec3f{0.0f, 0.0f, 0.0f});
	std::vector<Vec3f> bitangent_sum(vertex_count, Vec3f{0.0f, 0.0f, 0.0f});

	for(usize i = 0; i + 2 < indices.size(); i += 3)
	{
		const u32 i0 = indices[i];
		const u32 i1 = indices[i + 1];
		const u32 i2 = indices[i + 2];
		const geometry_vertex& v0 = vertices[i0];
		const geometry_vertex& v1 = vertices[i1];
		const geometry_vertex& v2 = vertices[i2];

		const Vec3f e1 = v1.pos - v0.pos;
		const Vec3f e2 = v2.pos - v0.pos;
		const Vec2f duv1{v1.uv.x - v0.uv.x, v1.uv.y - v0.uv.y};
		const Vec2f duv2{v2.uv.x - v0.uv.x, v2.uv.y - v0.uv.y};

		const f32 det = duv1.x * duv2.y - duv2.x * duv1.y;
		if(std::abs(det) <= 1e-12f)
			continue;

		const f32 inv_det = 1.0f / det;
		const Vec3f tangent = (e1 * duv2.y - e2 * duv1.y) * inv_det;
		const Vec3f bitangent = (e2 * duv1.x - e1 * duv2.x) * inv_det;

		tangent_sum[i0] += tangent;
		tangent_sum[i1] += tangent;
		tangent_sum[i2] += tangent;

		bitangent_sum[i0] += bitangent;
		bitangent_sum[i1] += bitangent;
		bitangent_sum[i2] += bitangent;
	}

	for(usize i = 0; i < vertex_count; i++)
	{
		if(tangent_is_valid(vertices[i].tan))
			continue;

		Vec3f n = vec3f_normalize(vertices[i].nrm);
		if(vec3f_dot(n, n) <= 1e-12f)
			n = Vec3f{0.0f, 0.0f, 1.0f};

		Vec3f t = tangent_sum[i] - n * vec3f_dot(n, tangent_sum[i]);
		const f32 t_len_sq = vec3f_dot(t, t);
		if(t_len_sq > 1e-12f)
		{
			t = t / std::sqrt(t_len_sq);
		}
		else
		{
			if(std::abs(n.y) > std::abs(n.z))
				t = Vec3f{n.y, -n.x, 0.0f};
			else
				t = Vec3f{n.z, 0.0f, -n.x};
			t = vec3f_normalize(t);
		}

		const Vec3f b = bitangent_sum[i] - n * vec3f_dot(n, bitangent_sum[i]);
		const f32 handedness = vec3f_dot(vec3f_cross(n, t), b) < 0.0f ? -1.0f : 1.0f;
		vertices[i].tan = Vec4f{t, handedness};
	}
}

std::vector<geometry_vertex> geometry_prepare(std::vector<geometry_vertex>& vertices, std::vector<u32>& indices)
{
	std::vector<geometry_vertex> remap_vertices;
	std::vector<u32> remap_table(indices.size());
	usize vertex_count = meshopt_generateVertexRemap(remap_table.data(), indices.data(), indices.size(), vertices.data(), vertices.size(), sizeof(geometry_vertex));

	meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap_table.data());
	remap_vertices.resize(vertex_count);
	meshopt_remapVertexBuffer(remap_vertices.data(), vertices.data(), vertices.size(), sizeof(geometry_vertex), remap_table.data());

	meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), remap_vertices.size());
	meshopt_optimizeOverdraw(indices.data(), indices.data(), indices.size(), &remap_vertices[0].pos.x, remap_vertices.size(), sizeof(geometry_vertex), 1.01f);
	meshopt_optimizeVertexFetch(remap_vertices.data(), indices.data(), indices.size(), remap_vertices.data(), remap_vertices.size(), sizeof(geometry_vertex));

	return remap_vertices;
}

bool convert_indices(geometry_topology type, std::span<const u32> raw, std::vector<u32>& out, std::string& error)
{
	switch(type)
	{
	case geometry_topology::triangles:
		out.assign(raw.begin(), raw.end());
		return true;
	case geometry_topology::triangle_strip:
		for(usize i = 0; i + 2 < raw.size(); i++)
		{
			if((i % 2) == 0)
				out.insert(out.end(), {raw[i], raw[i + 1], raw[i + 2]});
			else
				out.insert(out.end(), {raw[i + 1], raw[i], raw[i + 2]});
		}
		return true;
	case geometry_topology::triangle_fan:
		for(usize i = 1; i + 1 < raw.size(); i++)
			out.insert(out.end(), {raw[0], raw[i], raw[i + 1]});
		return true;
	default:
		error = "unsupported primitive topology (only triangle lists/strips/fans are supported)";
		return false;
	}
}

template<typename T>
std::span<const u8> bytes_of(const T* data, usize count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

}

bool build_geometry_resource(const geometry_input& input, std::vector<u8>& out, std::string& error)
{
	if(input.vertices.empty())
	{
		error = "primitive has no vertices";
		return false;
	}

	std::vector<geometry_vertex> vertices(input.vertices.begin(), input.vertices.end());

	std::vector<u32> raw_indices;
	if(input.indices.empty())
	{
		raw_indices.resize(vertices.size());
		std::iota(raw_indices.begin(), raw_indices.end(), 0u);
	}
	else
	{
		raw_indices.assign(input.indices.begin(), input.indices.end());
	}

	for(u32 index : raw_indices)
	{
		if(index >= vertices.size())
		{
			error = "primitive index is out of range";
			return false;
		}
	}

	std::vector<u32> indices;
	if(!convert_indices(input.topology, raw_indices, indices, error))
		return false;

	if(indices.empty())
	{
		error = "primitive has no triangles";
		return false;
	}

	bool needs_tangents = false;
	for(const auto& vertex : vertices)
	{
		if(!tangent_is_valid(vertex.tan))
		{
			needs_tangents = true;
			break;
		}
	}
	if(needs_tangents)
		generate_missing_tangents(vertices, indices);

	auto remap_vertices = geometry_prepare(vertices, indices);

	std::array<geometry_full_lod, geometry_max_lod_count> lods{};
	lods[0] = {0, static_cast<u32>(remap_vertices.size()), 0u, static_cast<u32>(indices.size())};
	u32 num_lods = 1;

	std::vector<geometry_vertex> tmplod_vtx(lods[0].vertex_count);
	std::vector<u32> tmplod(lods[0].index_count);

	s32 voffset = lods[0].vertex_count;
	u32 offset = lods[0].index_count;

	f32 vweights[3] = {0.5f, 0.5f, 0.5f};

	for(u32 l = 1; l < geometry_max_lod_count; l++)
	{
		tmplod_vtx.clear();
		tmplod.clear();
		u32 options = 0;
		const f32 target_error = 1e-2f;
		usize target_index_count = (usize(f64(lods[l - 1].index_count) * 0.65) / 3) * 3;
		if(target_index_count < 128)
			options = meshopt_SimplifyLockBorder;

		f32 lod_error = 0.0f;
		u32 lod_size = meshopt_simplifyWithAttributes(
			tmplod.data(),
			indices.data() + lods[l - 1].index_offset,
			lods[l - 1].index_count,
			&remap_vertices[lods[l - 1].vertex_offset].pos.x,
			lods[l - 1].vertex_count,
			sizeof(geometry_vertex),
			&remap_vertices[lods[l - 1].vertex_offset].nrm.x,
			sizeof(geometry_vertex),
			vweights,
			3,
			nullptr,
			target_index_count,
			target_error,
			options,
			&lod_error);

		if(lods[l - 1].index_count == lod_size || lod_size == 0)
			break;

		if(lod_size >= usize(f64(lods[l - 1].index_count) * 0.95))
			break;

		u32 vtx_size = meshopt_optimizeVertexFetch(
			tmplod_vtx.data(),
			tmplod.data(),
			lod_size,
			&remap_vertices[lods[l - 1].vertex_offset].pos.x,
			lods[l - 1].vertex_count,
			sizeof(geometry_vertex));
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
	const f32 cone_weight = 0.25f;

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
			sizeof(geometry_vertex),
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

				u32 ntx = vec3f_to_oct_snorm(remap_vertices[vidx].nrm);
				u32 nty = encode_tangent(remap_vertices[vidx].nrm, remap_vertices[vidx].tan.xyz, flipn);
				vertex_pos.push_back(remap_vertices[vidx].pos);
				vertex_uv.push_back(remap_vertices[vidx].uv);
				vertex_nor_tan.push_back(((u64)nty << 32) | ntx);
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
				sizeof(geometry_vertex));

			cluster.push_back
			({
				s32(exp_vcount),
				meshlet.vertex_count,
				exp_icount,
				meshlet.triangle_count * 3,
				Vec4f{bounds.center[0], bounds.center[1], bounds.center[2], bounds.radius},
				Vec4f{bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2], bounds.cone_cutoff}
			});

			exp_vcount += meshlet.vertex_count;
			exp_icount += meshlet.triangle_count * 3;
		}

		lod.push_back({exp_ccount, lod_cluster_counts[l]});
		exp_ccount += lod_cluster_counts[l];
	}

	auto mbounds = meshopt_computeSphereBounds(&remap_vertices[0].pos.x, lods[0].vertex_count, sizeof(geometry_vertex), nullptr, 0);
	Vec4f msphere{mbounds.center[0], mbounds.center[1], mbounds.center[2], mbounds.radius};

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
