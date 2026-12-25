#include "globals.slang"
#include "render_world.slang"

struct CSInput
{
	Ptr<GPUWorldRenderable, Access.Read> renderables;
	Ptr<GeometryCluster, Access.Read> geom_clusters;
	Ptr<VisCounters, Access.ReadWrite> counters;
	Ptr<GPUWorldMeshlet, Access.Read> meshlets;
	Ptr<GPUWorldMeshletInstance, Access.ReadWrite> instances;
	Ptr<uint, Access.Read> buckets;
	Ptr<uint, Access.ReadWrite> bucket_counters;
	Ptr<DrawIndexedIndirectCommand, Access.ReadWrite> indirect_args;
	uint primitive_capacity;
	uint renderable_count;
};

ConstantBuffer<CullingData> culling_data;

float4 sphere_screen_extents(float3 pos, float rad, float projX, float projY)
{
	pos.z = -pos.z;
	if(pos.z <= rad)
		return float4(-1.0, -1.0, 1.0, 1.0);

	float4 res;
	float rad2 = rad * rad;
	float d = pos.z * rad;

	float hv = sqrt(pos.x * pos.x + pos.z * pos.z - rad2);
	float ha = pos.x * hv;
	float hb = pos.x * rad;
	float hc = pos.z * hv;
	res.x = (ha - d) * projX / (hc + hb);
	res.z = (ha + d) * projX / (hc - hb);
	
	float vv = sqrt(pos.y * pos.y + pos.z * pos.z - rad2);
	float va = pos.y * vv;
	float vb = pos.y * rad;
	float vc = pos.z * vv;
	res.y = (va - d) * projY / (vc + vb);
	res.w = (va + d) * projY / (vc - vb);
	
	return float4(min(res.xy, res.zw), max(res.xy, res.zw));
}

bool is_visible(float4 sphere, float radius, float3 cone, float cone_cutoff)
{
	bool visible = true;

	float3 center = mul(sphere, culling_data.viewmat).xyz;
	float3 cone_axis = mul(cone, float3x3(culling_data.viewmat));

	if(culling_data.flags & CullingFlags.FrustumCull)
	{
		if(culling_data.flags & CullingFlags.IsOrtho)
		{
			for(int i = 0; i < 4; i++)
				visible = visible && dot(culling_data.frustum_planes[i], float4(center, 1.0)) > -radius;
		}
		else
		{
			visible = visible && center.z * culling_data.frustum_planes[0].y - abs(center.x) * culling_data.frustum_planes[0].x > -radius;
			visible = visible && center.z * culling_data.frustum_planes[0].w - abs(center.y) * culling_data.frustum_planes[0].z > -radius;
			visible = visible && -center.z + radius > culling_data.znear && length(center) - radius < culling_data.zfar;
		}
	}

	if(visible && culling_data.flags & CullingFlags.ConeCull)
	{
		if(culling_data.flags & CullingFlags.IsOrtho)
			visible = visible && dot(center, cone_axis) < cone_cutoff;
		else
			visible = visible && dot(center, cone_axis) < cone_cutoff * length(center) + radius;
	}

	float4 sph_ext;
	if(culling_data.flags & CullingFlags.IsOrtho)
	{
		float2 ext = radius * abs(float2(culling_data.projX, culling_data.projY));
		float2 ctr = center.xy * float2(culling_data.projX, culling_data.projY);
		sph_ext = float4(ctr - ext, ctr + ext);
	}
	else
		sph_ext = sphere_screen_extents(center, radius, culling_data.projX, culling_data.projY);
 
	if(visible && culling_data.flags & CullingFlags.ContributionCull)
	{
		float fW = abs(sph_ext.z - sph_ext.x);
		float fH = abs(sph_ext.w - sph_ext.y);

		visible = visible && all(sph_ext.xy <= 1.0f);
		visible = visible && all(sph_ext.zw >= -1.0f);
		visible = visible && (max(fW, fH) > culling_data.min_contrib);
	}

	return visible;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint DTid: SV_DispatchThreadID, uint Gidx : SV_GroupIndex, uniform CSInput input)
{
	// the visible_meshlets counter can run past primitive_capacity when the scene
	// overflows; entries beyond the buffer must not be read
	if(DTid < input.counters.visible_meshlets && DTid < input.primitive_capacity)
	{
		Ptr<GPUWorldMeshlet, Access.Read> meshlet = input.meshlets + DTid;

		// stale entries (overflow clamped last frame, or a slot past a shrunk
		// high-water mark) must not dereference a renderable index
		if(meshlet->renderable_index >= input.renderable_count)
			return;

		Ptr<GPUWorldRenderable, Access.Read> renderable = input.renderables + (meshlet->renderable_index);
		Ptr<GeometryCluster, Access.Read> cluster = input.geom_clusters + meshlet->meshlet_index;
		float4 center = mul(float4(cluster->sphere.xyz, 1.0), renderable->transform);
		float radius = cluster->sphere.w * renderable->cull_scale;
		float3 cone_axis = mul(cluster->cone.xyz, float3x3(renderable->transform));

		if(is_visible(center, radius, cone_axis, cluster->cone.w))
		{
			uint idx;
			InterlockedAdd(input.bucket_counters[meshlet.bucket], 1u, idx);

			// bucket regions live in the instances/indirect_args buffers, both sized
			// by primitive_capacity; drop clusters that fall past the end
			uint slot = input.buckets[meshlet.bucket] + idx;
			if(slot >= input.primitive_capacity)
				return;

			Ptr<GPUWorldMeshletInstance, Access.ReadWrite> instance = input.instances + slot;
			instance->renderable_index = meshlet->renderable_index;
			instance->meshlet_index = meshlet->meshlet_index;

			Ptr<DrawIndexedIndirectCommand, Access.ReadWrite> command = input.indirect_args + slot;	
			command->index_count = cluster->index_count;
			command->instance_count = 1u;
			command->first_index = renderable->geom_idx_offset + cluster->index_offset;
			command->first_vertex = renderable->geom_vtx_offset + cluster->vertex_offset;
			command->first_instance = slot;
		}
	}	
}
