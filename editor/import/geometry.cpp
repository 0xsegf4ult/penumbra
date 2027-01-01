#include <import/resource.hpp>
#include <penumbra/resource_id.h>
#include <penumbra/renderer.h>
#include <penumbra/renderer_geometry.h>
#include <penumbra/base.h>
#include <penumbra/math.h>
#include <penumbra/transform.h>

#include <meshoptimizer.h>

namespace penumbra
{

const f32 signNotZero(f32 v)
{
	return (v >= 0.0f) ? 1.0f : -1.0f;
}

u32 vec3f_to_oct_snorm(Vec3f input)
{
	u16 projected[2];

	const f32 invl1norm = (1.0f) / (f32_abs(input.x) + f32_abs(input.y) + f32_abs(input.z));

	auto packSnorm16 = [](f32 f) -> u16 
	{
		return static_cast<u16>(roundf(f32_clamp(f, -1.0f, 1.0f) * 32767.0f));
	};

	if(input.z < 0.0f)
	{
		projected[0] = packSnorm16((1.0f - f32_abs(input.y * invl1norm)) * signNotZero(input.x));
		projected[1] = packSnorm16((1.0f - f32_abs(input.x * invl1norm)) * signNotZero(input.y));
	}
	else
	{
		projected[0] = packSnorm16(input.x * invl1norm);
		projected[1] = packSnorm16(input.y * invl1norm);
	}

	return ((u32)projected[1] << 16) | projected[0];
}

f32 encode_diamond(Vec2f p)
{
	const f32 x = p.x / (f32_abs(p.x) + f32_abs(p.y));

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
	const Vec2f packed_tangent = Vec2f(vec3f_dot(tangent, nt1), vec3f_dot(tangent, t2));
	const f32 diamond = encode_diamond(packed_tangent);

	u32 fbits = 0;
	memcpy(&fbits, &diamond, sizeof(fbits));
	if(flip)
		fbits |= 1u;
	else
		fbits &= (~1u);

	return fbits;
}

Array<geometry_full_vertex> geometry_prepare(geometry_import_context& ctx)
{
	Array<geometry_full_vertex> remap_vertices{};
	if(ctx.indices.len == 0 || ctx.vertices.len == 0)
		return remap_vertices;

	u32* remap_table = arena_push<u32>(ctx.arena, ctx.indices.len);
	usize vertex_count = meshopt_generateVertexRemap(
		remap_table,
		ctx.indices.data,
		ctx.indices.len,
		ctx.vertices.data,
		ctx.vertices.len,
		sizeof(geometry_full_vertex));

	meshopt_remapIndexBuffer(ctx.indices.data, ctx.indices.data, ctx.indices.len, remap_table);
	remap_vertices = array_init<geometry_full_vertex>(ctx.arena, vertex_count);
	remap_vertices.len = vertex_count;
	meshopt_remapVertexBuffer(
		remap_vertices.data,
		ctx.vertices.data,
		ctx.vertices.len,
		sizeof(geometry_full_vertex),
		remap_table);

	meshopt_optimizeVertexCache(ctx.indices.data, ctx.indices.data, ctx.indices.len, remap_vertices.len);
	meshopt_optimizeOverdraw(ctx.indices.data, ctx.indices.data, ctx.indices.len, &remap_vertices.data[0].pos.x, remap_vertices.len, sizeof(geometry_full_vertex), 1.01f);
	meshopt_optimizeVertexFetch(remap_vertices.data, ctx.indices.data, ctx.indices.len, remap_vertices.data, remap_vertices.len, sizeof(geometry_full_vertex));

	return remap_vertices;
}

ResourceID geometry_meshletize_import(geometry_import_context& ctx, Slice<const geometry_full_lod> lods,
                                      Array<geometry_full_vertex>& remap_vertices)
{
	meshopt_Meshlet* lod_clusters[geometry_max_lod_count]{};
	u32* lod_cluster_vertices[geometry_max_lod_count]{};
	u8* lod_cluster_triangles[geometry_max_lod_count]{};
	u32 lod_cluster_counts[geometry_max_lod_count]{};

	const u32 max_vertices = 64u;
	const u32 max_triangles = 96u;
	const f32 cone_weight = 0.25f;

	for(usize l = 0; l < lods.len; l++)
	{
		usize ccount = meshopt_buildMeshletsBound(lods[l].index_count, max_vertices, max_triangles);
		lod_clusters[l] = arena_push<meshopt_Meshlet>(ctx.arena, ccount);
		lod_cluster_vertices[l] = arena_push<u32>(ctx.arena, ccount * max_vertices);
		lod_cluster_triangles[l] = arena_push<u8>(ctx.arena, ccount * max_triangles * 3);

		ccount = meshopt_buildMeshlets(
			lod_clusters[l],
			lod_cluster_vertices[l],
			lod_cluster_triangles[l],
			&ctx.indices.data[lods[l].index_offset],
			lods[l].index_count,
			&remap_vertices.data[lods[l].vertex_offset].pos.x,
			lods[l].vertex_count,
			sizeof(geometry_full_vertex),
			max_vertices,
			max_triangles,
			cone_weight);

		lod_cluster_counts[l] = static_cast<u32>(ccount);

		for(u32 m = 0; m < ccount; m++)
		{
			auto& meshlet = lod_clusters[l][m];
			meshopt_optimizeMeshlet(&lod_cluster_vertices[l][meshlet.vertex_offset], &lod_cluster_triangles[l][meshlet.triangle_offset], meshlet.triangle_count, meshlet.vertex_count);
		}
	}
	
	u32 exp_vcount = 0;
	u32 exp_icount = 0;
	u32 exp_ccount = 0;
	
	for(usize l = 0; l < lods.len; l++)
	{
		for(u32 m = 0; m < lod_cluster_counts[l]; m++)
		{
			auto& meshlet = lod_clusters[l][m];
			for(u32 i = 0; i < meshlet.vertex_count; i++)
			{
				u32 vidx = lod_cluster_vertices[l][meshlet.vertex_offset + i] + lods[l].vertex_offset;
				bool flipn = remap_vertices.data[vidx].tan.w < 0.0f;

				u32 ntx = vec3f_to_oct_snorm(remap_vertices.data[vidx].nrm);
				u32 nty = encode_tangent(remap_vertices.data[vidx].nrm, remap_vertices.data[vidx].tan.xyz, flipn);
				
				if(ctx.is_skinned)
				{/*
					u16 oct_normal;
					memcpy(&oct_normal, &nor_tan.x, sizeof(u32));
					u32 joints = ((remap_vertices[vidx].joints[3] & 0xFF) << 24) |
							  ((remap_vertices[vidx].joints[2] & 0xFF) << 16) |
							  ((remap_vertices[vidx].joints[1] & 0xFF) << 8) | 
							  (remap_vertices[vidx].joints[0] & 0xFF);
					
					array_push(&ctx.vertex_skinned,
					({
						remap_vertices[vidx].pos,
						__builtin_bit_cast(float, nty),
						remap_vertices[vidx].uv,
						oct_normal,
						joints,
						remap_vertices[vidx].weights
					});*/
				}
				else
				{
					array_push(&ctx.vertex_pos, remap_vertices.data[vidx].pos);
					array_push(&ctx.vertex_uv, remap_vertices.data[vidx].uv);
					array_push(&ctx.vertex_nor_tan, ((u64)nty << 32) | ntx);
				}
			}

			const u32 index_count = meshlet.triangle_count * 3u;
			u8* index_dst = array_push_uninit(&ctx.index, index_count);
			if(index_count)
				memcpy(index_dst, &lod_cluster_triangles[l][meshlet.triangle_offset], index_count);

			auto bounds = meshopt_computeMeshletBounds(
				&lod_cluster_vertices[l][meshlet.vertex_offset],
				&lod_cluster_triangles[l][meshlet.triangle_offset],
				meshlet.triangle_count,
				&remap_vertices.data[lods[l].vertex_offset].pos.x,
				lods[l].vertex_count,
				sizeof(geometry_full_vertex));

			array_push(&ctx.cluster, geom_cluster_format{
				s32(exp_vcount),
				meshlet.vertex_count,
				exp_icount,
				index_count,
				Vec4f{bounds.center[0], bounds.center[1], bounds.center[2], bounds.radius},
				Vec4f{bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2], bounds.cone_cutoff}
			});

			exp_vcount += meshlet.vertex_count;
			exp_icount += index_count;
		}

		array_push(&ctx.lod, geom_lod_format{
			exp_ccount,
			lod_cluster_counts[l]
		});

		exp_ccount += lod_cluster_counts[l];	
	}

	auto mbounds = meshopt_computeSphereBounds(&remap_vertices.data[0].pos.x, lods[0].vertex_count, sizeof(geometry_full_vertex), nullptr, 0);
	Vec4f msphere = Vec4f{mbounds.center[0], mbounds.center[1], mbounds.center[2], mbounds.radius};

	geometry_import_desc desc{};
	desc.vertex_pos = ctx.is_skinned ? nullptr : ctx.vertex_pos.data;
	desc.vertex_uv = ctx.is_skinned ? nullptr : ctx.vertex_uv.data;
	desc.vertex_nor_tan = ctx.is_skinned ? nullptr : ctx.vertex_nor_tan.data;
	desc.vertex_skinned = ctx.is_skinned ? ctx.vertex_skinned.data : nullptr;
	desc.index = ctx.index.data;
	desc.cluster = ctx.cluster.data;
	desc.lod = ctx.lod.data;
	desc.vertex_count = static_cast<u32>(ctx.is_skinned ? ctx.vertex_skinned.len : ctx.vertex_pos.len);
	desc.index_count = static_cast<u32>(ctx.index.len);
	desc.cluster_count = static_cast<u32>(ctx.cluster.len);
	desc.lod_count = static_cast<u32>(ctx.lod.len);
	desc.l0_cluster_count = ctx.lod.len == 0 ? 0u : static_cast<u32>(ctx.lod.data[0].cluster_count);
	desc.sphere = msphere;

	return renderer_create_runtime_geometry(desc);
}

}
