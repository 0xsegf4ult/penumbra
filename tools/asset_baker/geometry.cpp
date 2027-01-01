#include <penumbra/asset_baker/geometry.hpp>

#include <penumbra/format/geometry.h>
#include <penumbra/renderer_geometry.h>
#include <penumbra/resource.h>
#include <penumbra/resource_format.h>
#include <penumbra/base.h>
#include <penumbra/math.h>

#include <meshoptimizer.h>

namespace penumbra::asset_baker
{

namespace
{

void set_error(String* error, const char* message)
{
	if(error)
		*error = str_from_cstr(message);
}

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

u32 f32_to_bits(f32 v)
{
	u32 bits = 0;
	memcpy(&bits, &v, sizeof(bits));
	return bits;
}

u32 vec3f_to_oct_snorm(Vec3f input)
{
	u16 projected[2];

	const f32 invl1norm = (1.0f) / (f32_abs(input.x) + f32_abs(input.y) + f32_abs(input.z));

	auto pack_snorm16 = [](f32 f) -> u16
	{
		return static_cast<u16>(roundf(f32_clamp(f, -1.0f, 1.0f) * 32767.0f));
	};

	if(input.z < 0.0f)
	{
		projected[0] = pack_snorm16((1.0f - f32_abs(input.y * invl1norm)) * sign_not_zero(input.x));
		projected[1] = pack_snorm16((1.0f - f32_abs(input.x * invl1norm)) * sign_not_zero(input.y));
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
	const f32 sum = f32_abs(p.x) + f32_abs(p.y);
	if(!isfinite(sum) || sum <= 1e-12f)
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
	if(f32_abs(normal.y) > f32_abs(normal.z))
		t1 = Vec3f{normal.y, -normal.x, 0.0f};
	else
		t1 = Vec3f{normal.z, 0.0f, -normal.x};

	const Vec3f nt1 = vec3f_normalize(t1);

	const Vec3f t2 = vec3f_cross(nt1, normal);
	const Vec2f packed_tangent = Vec2f{vec3f_dot(tangent, nt1), vec3f_dot(tangent, t2)};
	const f32 diamond = encode_diamond(packed_tangent);

	u32 fbits = f32_to_bits(diamond);
	if(flip)
		fbits |= 1u;
	else
		fbits &= (~1u);

	return fbits;
}

bool tangent_is_valid(const Vec4f& tan)
{
	if(!isfinite(tan.x) || !isfinite(tan.y) || !isfinite(tan.z) || !isfinite(tan.w))
		return false;

	return vec3f_dot(tan.xyz, tan.xyz) > 1e-12f;
}

void generate_missing_tangents(
	Arena* arena,
	geometry_vertex* vertices,
	usize vertex_count,
	Slice<const u32> indices)
{
	Vec3f* tangent_sum = arena_push<Vec3f>(arena, vertex_count);
	Vec3f* bitangent_sum = arena_push<Vec3f>(arena, vertex_count);

	for(usize i = 0; i + 2 < indices.len; i += 3)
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
		if(f32_abs(det) <= 1e-12f)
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
			t = t / sqrtf(t_len_sq);
		}
		else
		{
			if(f32_abs(n.y) > f32_abs(n.z))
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

void geometry_prepare(
	Arena* arena,
	geometry_vertex* vertices,
	usize vertex_count,
	u32* indices,
	usize index_count,
	geometry_vertex** out_vertices,
	usize* out_vertex_count)
{
	u32* remap_table = arena_push<u32>(arena, index_count);
	const usize remap_vertex_count = meshopt_generateVertexRemap(
		remap_table,
		indices,
		index_count,
		vertices,
		vertex_count,
		sizeof(geometry_vertex));

	meshopt_remapIndexBuffer(indices, indices, index_count, remap_table);
	geometry_vertex* remap_vertices = arena_push<geometry_vertex>(arena, remap_vertex_count);
	meshopt_remapVertexBuffer(remap_vertices, vertices, vertex_count, sizeof(geometry_vertex), remap_table);

	meshopt_optimizeVertexCache(indices, indices, index_count, remap_vertex_count);
	meshopt_optimizeOverdraw(indices, indices, index_count, &remap_vertices[0].pos.x, remap_vertex_count, sizeof(geometry_vertex), 1.01f);
	meshopt_optimizeVertexFetch(remap_vertices, indices, index_count, remap_vertices, remap_vertex_count, sizeof(geometry_vertex));

	*out_vertices = remap_vertices;
	*out_vertex_count = remap_vertex_count;
}

bool convert_indices(
	Arena* arena,
	geometry_topology type,
	Slice<const u32> raw,
	Array<u32>* out,
	String* error)
{
	(void)arena;

	switch(type)
	{
	case geometry_topology::triangles:
	{
		u32* dst = array_push_uninit(out, raw.len);
		memcpy(dst, raw.data, raw.len * sizeof(u32));
		return true;
	}
	case geometry_topology::triangle_strip:
		for(usize i = 0; i + 2 < raw.len; i++)
		{
			if((i % 2) == 0)
			{
				array_push(out, raw[i]);
				array_push(out, raw[i + 1]);
				array_push(out, raw[i + 2]);
			}
			else
			{
				array_push(out, raw[i + 1]);
				array_push(out, raw[i]);
				array_push(out, raw[i + 2]);
			}
		}
		return true;
	case geometry_topology::triangle_fan:
		for(usize i = 1; i + 1 < raw.len; i++)
		{
			array_push(out, raw[0]);
			array_push(out, raw[i]);
			array_push(out, raw[i + 1]);
		}
		return true;
	default:
		set_error(error, "unsupported primitive topology (only triangle lists/strips/fans are supported)");
		return false;
	}
}

template<typename T>
Slice<const u8> bytes_of(const T* data, usize count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

}

bool build_geometry_resource(
	Arena* arena,
	const geometry_input& input,
	Slice<u8>* out,
	String* error)
{
	if(input.vertices.len == 0)
	{
		set_error(error, "primitive has no vertices");
		return false;
	}

	const usize vertex_len = input.vertices.len;
	geometry_vertex* vertices = arena_push<geometry_vertex>(arena, vertex_len);
	memcpy(vertices, input.vertices.data, vertex_len * sizeof(geometry_vertex));

	Array<u32> raw_indices = array_init<u32>(arena, input.indices.len ? input.indices.len : vertex_len);
	if(input.indices.len == 0)
	{
		for(usize i = 0; i < vertex_len; i++)
			array_push(&raw_indices, static_cast<u32>(i));
	}
	else
	{
		u32* dst = array_push_uninit(&raw_indices, input.indices.len);
		memcpy(dst, input.indices.data, input.indices.len * sizeof(u32));
	}

	for(usize i = 0; i < raw_indices.len; i++)
	{
		if(raw_indices[i] >= vertex_len)
		{
			set_error(error, "primitive index is out of range");
			return false;
		}
	}

	Array<u32> indices = array_init<u32>(arena, raw_indices.len);
	if(!convert_indices(arena, input.topology, {raw_indices.data, raw_indices.len}, &indices, error))
		return false;

	if(indices.len == 0)
	{
		set_error(error, "primitive has no triangles");
		return false;
	}

	bool needs_tangents = false;
	for(usize i = 0; i < vertex_len; i++)
	{
		if(!tangent_is_valid(vertices[i].tan))
		{
			needs_tangents = true;
			break;
		}
	}
	if(needs_tangents)
		generate_missing_tangents(arena, vertices, vertex_len, {indices.data, indices.len});

	geometry_vertex* prepared_vertices = nullptr;
	usize prepared_vertex_count = 0;
	geometry_prepare(
		arena,
		vertices,
		vertex_len,
		indices.data,
		indices.len,
		&prepared_vertices,
		&prepared_vertex_count);

	Array<geometry_vertex> remap_vertices = {
		arena,
		prepared_vertices,
		prepared_vertex_count,
		prepared_vertex_count
	};

	geometry_full_lod lods[geometry_max_lod_count]{};
	lods[0] = {0, static_cast<u32>(remap_vertices.len), 0u, static_cast<u32>(indices.len)};
	u32 num_lods = 1;

	geometry_vertex* tmplod_vtx = arena_push<geometry_vertex>(arena, lods[0].vertex_count);
	u32* tmplod = arena_push<u32>(arena, lods[0].index_count);

	s32 voffset = lods[0].vertex_count;
	u32 offset = lods[0].index_count;

	f32 vweights[3] = {0.5f, 0.5f, 0.5f};

	for(u32 l = 1; l < geometry_max_lod_count; l++)
	{
		u32 options = 0;
		const f32 target_error = 1e-2f;
		usize target_index_count = (usize(f64(lods[l - 1].index_count) * 0.65) / 3) * 3;
		if(target_index_count < 128)
			options = meshopt_SimplifyLockBorder;

		f32 lod_error = 0.0f;
		u32 lod_size = meshopt_simplifyWithAttributes(
			tmplod,
			indices.data + lods[l - 1].index_offset,
			lods[l - 1].index_count,
			&remap_vertices.data[lods[l - 1].vertex_offset].pos.x,
			lods[l - 1].vertex_count,
			sizeof(geometry_vertex),
			&remap_vertices.data[lods[l - 1].vertex_offset].nrm.x,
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
			tmplod_vtx,
			tmplod,
			lod_size,
			&remap_vertices.data[lods[l - 1].vertex_offset].pos.x,
			lods[l - 1].vertex_count,
			sizeof(geometry_vertex));
		lods[l] = {voffset, vtx_size, offset, lod_size};
		voffset += vtx_size;
		offset += lod_size;

		geometry_vertex* new_vertices = array_push_uninit(&remap_vertices, vtx_size);
		memcpy(new_vertices, tmplod_vtx, vtx_size * sizeof(geometry_vertex));
		u32* new_indices = array_push_uninit(&indices, lod_size);
		memcpy(new_indices, tmplod, lod_size * sizeof(u32));
		num_lods++;
	}

	meshopt_Meshlet* lod_clusters[geometry_max_lod_count]{};
	u32* lod_cluster_vertices[geometry_max_lod_count]{};
	u8* lod_cluster_triangles[geometry_max_lod_count]{};
	u32 lod_cluster_counts[geometry_max_lod_count]{};

	const u32 max_vertices = 64u;
	const u32 max_triangles = 96u;
	const f32 cone_weight = 0.25f;

	for(u32 l = 0; l < num_lods; l++)
	{
		usize ccount = meshopt_buildMeshletsBound(lods[l].index_count, max_vertices, max_triangles);
		lod_clusters[l] = arena_push<meshopt_Meshlet>(arena, ccount);
		lod_cluster_vertices[l] = arena_push<u32>(arena, ccount * max_vertices);
		lod_cluster_triangles[l] = arena_push<u8>(arena, ccount * max_triangles * 3);

		ccount = meshopt_buildMeshlets(
			lod_clusters[l],
			lod_cluster_vertices[l],
			lod_cluster_triangles[l],
			&indices[lods[l].index_offset],
			lods[l].index_count,
			&remap_vertices[lods[l].vertex_offset].pos.x,
			lods[l].vertex_count,
			sizeof(geometry_vertex),
			max_vertices,
			max_triangles,
			cone_weight);

		lod_cluster_counts[l] = static_cast<u32>(ccount);

		for(u32 m = 0; m < lod_cluster_counts[l]; m++)
		{
			auto& meshlet = lod_clusters[l][m];
			meshopt_optimizeMeshlet(
				&lod_cluster_vertices[l][meshlet.vertex_offset],
				&lod_cluster_triangles[l][meshlet.triangle_offset],
				meshlet.triangle_count,
				meshlet.vertex_count);
		}
	}

	Array<geom_position_format> vertex_pos = array_init<geom_position_format>(arena, 256);
	Array<geom_uv_format> vertex_uv = array_init<geom_uv_format>(arena, 256);
	Array<geom_nor_tan_format> vertex_nor_tan = array_init<geom_nor_tan_format>(arena, 256);
	Array<geom_index_format> export_indices = array_init<geom_index_format>(arena, 256);
	Array<geom_cluster_format> cluster = array_init<geom_cluster_format>(arena, 64);
	geom_lod_format lod[geometry_max_lod_count]{};
	u32 lod_count = 0;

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
				array_push(&vertex_pos, remap_vertices[vidx].pos);
				array_push(&vertex_uv, remap_vertices[vidx].uv);
				array_push(&vertex_nor_tan, ((u64)nty << 32) | ntx);
			}

			const usize index_bytes = meshlet.triangle_count * 3;
			u8* dst_indices = array_push_uninit(&export_indices, index_bytes);
			memcpy(dst_indices, &lod_cluster_triangles[l][meshlet.triangle_offset], index_bytes);

			auto bounds = meshopt_computeMeshletBounds(
				&lod_cluster_vertices[l][meshlet.vertex_offset],
				&lod_cluster_triangles[l][meshlet.triangle_offset],
				meshlet.triangle_count,
				&remap_vertices[lods[l].vertex_offset].pos.x,
				lods[l].vertex_count,
				sizeof(geometry_vertex));

			array_push(&cluster, geom_cluster_format{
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

		lod[lod_count++] = {exp_ccount, lod_cluster_counts[l]};
		exp_ccount += lod_cluster_counts[l];
	}

	auto mbounds = meshopt_computeSphereBounds(&remap_vertices[0].pos.x, lods[0].vertex_count, sizeof(geometry_vertex), nullptr, 0);
	Vec4f msphere{mbounds.center[0], mbounds.center[1], mbounds.center[2], mbounds.radius};

	format::geometry_meta meta{};
	meta.vertex_format = static_cast<u32>(format::geometry_vertex_format::static_mesh);
	meta.vertex_count = exp_vcount;
	meta.index_count = exp_icount;
	meta.cluster_count = exp_ccount;
	meta.lod_count = lod_count;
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
		{format::RESOURCE_SECTION_GEOMETRY_LOD, 0u, bytes_of(lod, lod_count)},
		{format::RESOURCE_SECTION_GEOMETRY_CLUSTER, 0u, bytes_of(cluster.data, cluster.len)},
		{format::RESOURCE_SECTION_GEOMETRY_VERTEX_POS, 0u, bytes_of(vertex_pos.data, vertex_pos.len)},
		{format::RESOURCE_SECTION_GEOMETRY_VERTEX_UV, 0u, bytes_of(vertex_uv.data, vertex_uv.len)},
		{format::RESOURCE_SECTION_GEOMETRY_VERTEX_NOR_TAN, 0u, bytes_of(vertex_nor_tan.data, vertex_nor_tan.len)},
		{format::RESOURCE_SECTION_GEOMETRY_INDEX, 0u, bytes_of(export_indices.data, export_indices.len)}
	};

	if(!format::write_resource(
		RESOURCE_TYPE_GEOMETRY,
		format::geometry_schema_version,
		sections,
		arena,
		out,
		error))
	{
		if(error && error->len == 0)
			set_error(error, "failed to write geometry resource");
		return false;
	}

	return true;
}

}
