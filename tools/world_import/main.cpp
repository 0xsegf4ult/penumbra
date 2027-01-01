#include <penumbra/asset_baker/asset_store.hpp>
#include <penumbra/asset_baker/geometry.hpp>
#include <penumbra/asset_baker/manifest.hpp>
#include <penumbra/asset_baker/material.hpp>
#include <penumbra/asset_baker/texture.hpp>

#include <penumbra/renderer_material.h>
#include <penumbra/resource.h>
#include <penumbra/resource_format.h>
#include <penumbra/base.h>
#include <penumbra/math.h>
#include <penumbra/transform.h>
#include <penumbra/file.h>

#include <fastgltf/core.hpp>
#include <fastgltf/tools.hpp>
#include <fastgltf/types.hpp>

#include <stdio.h>

template<>
struct fastgltf::ElementTraits<Vec2f> : fastgltf::ElementTraitsBase<Vec2f, fastgltf::AccessorType::Vec2, float> {};

template<>
struct fastgltf::ElementTraits<Vec3f> : fastgltf::ElementTraitsBase<Vec3f, fastgltf::AccessorType::Vec3, float> {};

template<>
struct fastgltf::ElementTraits<Vec4f> : fastgltf::ElementTraitsBase<Vec4f, fastgltf::AccessorType::Vec4, float> {};

namespace penumbra::world_import
{

namespace
{

void set_error(String* error, const char* message)
{
	if(error)
		*error = str_from_cstr(message);
}

void set_error(String* error, String message)
{
	if(error)
		*error = message;
}

String pmr_to_string(Arena* arena, const auto& str)
{
	return str_push_copy(arena, String{str.data(), str.size()});
}

String join_path(Arena* arena, String base, String rel)
{
	if(base.len == 0)
		return rel;

	if(base.data[base.len - 1] == '/')
		return str_pushf(arena, STR_PRI STR_PRI, STR_FMT(base), STR_FMT(rel));

	return str_pushf(arena, STR_PRI "/" STR_PRI, STR_FMT(base), STR_FMT(rel));
}

float ior_to_reflectivity(float ior)
{
	const f32 ref_pct = ((ior - 1.0f) * (ior - 1.0f)) / ((ior + 1.0f) * (ior + 1.0f));
	return sqrtf(ref_pct / 0.16f);
}

struct imported_mesh
{
	String geometry_path;
	String material_path;
	Mat4f transform;
};

struct cache_entry
{
	u64 key;
	String value;
};

struct converter_context
{
	fastgltf::Asset& asset;
	String base_dir;
	asset_baker::asset_store* store;
	Arena* arena;
	Arena* build_arena;

	Array<cache_entry> geometry_cache;
	Array<cache_entry> material_cache;
	Array<cache_entry> texture_cache;

	Array<imported_mesh> meshes;
};

bool cache_find(const Array<cache_entry>& cache, u64 key, String* out)
{
	for(usize i = 0; i < cache.len; i++)
	{
		if(cache.data[i].key == key)
		{
			*out = cache.data[i].value;
			return true;
		}
	}
	return false;
}

void cache_put(Arena* arena, Array<cache_entry>* cache, u64 key, String value)
{
	(void)arena;
	array_push(cache, cache_entry{key, value});
}

bool copy_byte_span(Arena* arena, const void* data, usize size, Slice<u8>* out)
{
	u8* dst = arena_push<u8>(arena, size);
	if(size > 0)
		memcpy(dst, data, size);
	*out = {dst, size};
	return true;
}

bool read_image_buffer_view(
	converter_context& ctx,
	usize buffer_view_index,
	Slice<u8>* out,
	String* error)
{
	const auto& asset = ctx.asset;
	if(buffer_view_index >= asset.bufferViews.size())
	{
		set_error(error, "image bufferView index is out of range");
		return false;
	}

	const auto& bv = asset.bufferViews[buffer_view_index];
	if(bv.bufferIndex >= asset.buffers.size())
	{
		set_error(error, "image bufferView references an invalid buffer");
		return false;
	}

	const auto& buffer = asset.buffers[bv.bufferIndex];
	bool handled = false;

	std::visit([&](const auto& source)
	{
		using T = std::decay_t<decltype(source)>;

		if constexpr(std::is_same_v<T, fastgltf::sources::Array>)
		{
			if(bv.byteOffset + bv.byteLength > source.bytes.size())
			{
				set_error(error, "image bufferView is out of bounds");
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			copy_byte_span(ctx.build_arena, ptr, bv.byteLength, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Vector>)
		{
			if(bv.byteOffset + bv.byteLength > source.bytes.size())
			{
				set_error(error, "image bufferView is out of bounds");
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			copy_byte_span(ctx.build_arena, ptr, bv.byteLength, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::ByteView>)
		{
			if(bv.byteOffset + bv.byteLength > source.bytes.size())
			{
				set_error(error, "image bufferView is out of bounds");
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			copy_byte_span(ctx.build_arena, ptr, bv.byteLength, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::URI>)
		{
			if(!source.uri.isLocalPath())
			{
				set_error(error, "unsupported non-local buffer URI");
				return;
			}
			const auto uri_view = source.uri.string();
			const String rel{uri_view.data(), uri_view.size()};
			const String full = join_path(ctx.build_arena, ctx.base_dir, rel);
			handled = file_read_slice(
				ctx.build_arena,
				full,
				source.fileByteOffset + bv.byteOffset,
				bv.byteLength,
				out,
				error);
		}
	}, buffer.data);

	if(!handled && (!error || error->len == 0))
		set_error(error, "unsupported buffer data source");

	return handled;
}

bool load_image_bytes(
	converter_context& ctx,
	usize image_index,
	Slice<u8>* out,
	String* error)
{
	const auto& asset = ctx.asset;
	if(image_index >= asset.images.size())
	{
		set_error(error, "image index is out of range");
		return false;
	}

	const auto& image = asset.images[image_index];
	bool handled = false;

	std::visit([&](const auto& source)
	{
		using T = std::decay_t<decltype(source)>;

		if constexpr(std::is_same_v<T, fastgltf::sources::BufferView>)
		{
			handled = read_image_buffer_view(ctx, source.bufferViewIndex, out, error);
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Array>)
		{
			copy_byte_span(ctx.build_arena, source.bytes.data(), source.bytes.size(), out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Vector>)
		{
			copy_byte_span(ctx.build_arena, source.bytes.data(), source.bytes.size(), out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::ByteView>)
		{
			copy_byte_span(ctx.build_arena, source.bytes.data(), source.bytes.size(), out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::URI>)
		{
			if(!source.uri.isLocalPath())
			{
				set_error(error, "unsupported non-local image URI");
				return;
			}
			const auto uri_view = source.uri.string();
			const String rel{uri_view.data(), uri_view.size()};
			const String full = join_path(ctx.build_arena, ctx.base_dir, rel);
			handled = file_read_all(ctx.build_arena, full, out, error);
		}
	}, image.data);

	if(!handled && (!error || error->len == 0))
		set_error(error, "unsupported image data source");

	return handled;
}

String resolve_texture(
	converter_context& ctx,
	usize material_index,
	const fastgltf::TextureInfo* info,
	asset_baker::texture_kind kind)
{
	if(!info)
		return {};

	auto& gltf = ctx.asset;

	if(info->textureIndex >= gltf.textures.size())
	{
		fprintf(stderr, "world_import: material %zu references an invalid texture\n", material_index);
		return {};
	}

	auto& texture = gltf.textures[info->textureIndex];
	if(!texture.imageIndex.has_value() || texture.imageIndex.value() >= gltf.images.size())
	{
		fprintf(stderr, "world_import: texture %zu has no valid image\n", info->textureIndex);
		return {};
	}

	const usize image_index = texture.imageIndex.value();
	const u64 cache_key = (static_cast<u64>(image_index) << 8) | static_cast<u64>(static_cast<u32>(kind));

	String cached{};
	if(cache_find(ctx.texture_cache, cache_key, &cached))
		return cached;

	arena_reset(ctx.build_arena);

	Slice<u8> file_bytes{};
	String error{};
	if(!load_image_bytes(ctx, image_index, &file_bytes, &error))
	{
		fprintf(stderr, "world_import: failed to read image %zu: " STR_PRI "\n", image_index, STR_FMT(error));
		cache_put(ctx.arena, &ctx.texture_cache, cache_key, {});
		return {};
	}

	Slice<u8> bytes{};
	if(!asset_baker::build_texture_resource_from_image(
		ctx.build_arena,
		{file_bytes.data, file_bytes.len},
		kind,
		&bytes,
		&error))
	{
		fprintf(stderr, "world_import: failed to convert image %zu: " STR_PRI "\n", image_index, STR_FMT(error));
		cache_put(ctx.arena, &ctx.texture_cache, cache_key, {});
		return {};
	}

	const auto& image = gltf.images[image_index];
	String base_name;
	if(!image.name.empty())
	{
		base_name = pmr_to_string(ctx.build_arena, image.name);
	}
	else
	{
		String material_name;
		if(material_index < gltf.materials.size() && !gltf.materials[material_index].name.empty())
			material_name = pmr_to_string(ctx.build_arena, gltf.materials[material_index].name);
		else
			material_name = str_pushf(ctx.build_arena, "material_%zu", material_index);

		base_name = str_pushf(
			ctx.build_arena,
			STR_PRI "_%s",
			STR_FMT(material_name),
			asset_baker::texture_kind_names[static_cast<u32>(kind)]);
	}

	auto stored = asset_baker::asset_store_store(
		ctx.store,
		str_from_cstr("textures"),
		base_name,
		{bytes.data, bytes.len});
	cache_put(ctx.arena, &ctx.texture_cache, cache_key, stored.rel_path);
	return stored.rel_path;
}

String resolve_material(converter_context& ctx, usize material_index)
{
	auto& gltf = ctx.asset;

	if(material_index >= gltf.materials.size())
	{
		fprintf(stderr, "world_import: invalid material index %zu\n", material_index);
		return {};
	}

	String cached{};
	if(cache_find(ctx.material_cache, material_index, &cached))
		return cached;

	auto& material = gltf.materials[material_index];

	u32 flags = 0u;
	if(material.alphaMode == fastgltf::AlphaMode::Mask)
		flags |= MATERIAL_ALPHA_MASK;
	else if(material.alphaMode == fastgltf::AlphaMode::Blend)
		flags |= MATERIAL_ALPHA_BLEND;

	if(material.doubleSided)
		flags |= MATERIAL_DOUBLE_SIDED;

	if(material.clearcoat)
		flags |= MATERIAL_CLEARCOAT;

	if(material.anisotropy)
		fprintf(stderr, "world_import: material %zu uses anisotropy (ignored)\n", material_index);

	const String albedo_path = resolve_texture(
		ctx,
		material_index,
		material.pbrData.baseColorTexture.has_value() ? &material.pbrData.baseColorTexture.value() : nullptr,
		asset_baker::texture_kind::albedo);
	const String mro_path = resolve_texture(
		ctx,
		material_index,
		material.pbrData.metallicRoughnessTexture.has_value() ? &material.pbrData.metallicRoughnessTexture.value() : nullptr,
		asset_baker::texture_kind::mro);
	const String normalmap_path = resolve_texture(
		ctx,
		material_index,
		material.normalTexture.has_value() ? &material.normalTexture.value() : nullptr,
		asset_baker::texture_kind::normalmap);
	const String emissive_path = resolve_texture(
		ctx,
		material_index,
		material.emissiveTexture.has_value() ? &material.emissiveTexture.value() : nullptr,
		asset_baker::texture_kind::emissive);

	const String materials_dir = str_from_cstr("materials");
	const String albedo_dep = albedo_path.len == 0 ? String{} : asset_baker::relative_ref(ctx.arena, materials_dir, albedo_path);
	const String mro_dep = mro_path.len == 0 ? String{} : asset_baker::relative_ref(ctx.arena, materials_dir, mro_path);
	const String normalmap_dep = normalmap_path.len == 0 ? String{} : asset_baker::relative_ref(ctx.arena, materials_dir, normalmap_path);
	const String emissive_dep = emissive_path.len == 0 ? String{} : asset_baker::relative_ref(ctx.arena, materials_dir, emissive_path);

	asset_baker::material_desc desc{};
	desc.albedo = {
		material.pbrData.baseColorFactor.x(),
		material.pbrData.baseColorFactor.y(),
		material.pbrData.baseColorFactor.z(),
		material.pbrData.baseColorFactor.w()};
	desc.roughness = material.pbrData.roughnessFactor;
	desc.metallic = material.pbrData.metallicFactor;
	desc.normal = material.normalTexture.has_value() ? material.normalTexture.value().scale : 1.0f;
	desc.reflectivity = ior_to_reflectivity(material.ior);
	desc.alpha_cutoff = material.alphaCutoff;
	desc.emissive = {
		material.emissiveFactor.x() * material.emissiveStrength,
		material.emissiveFactor.y() * material.emissiveStrength,
		material.emissiveFactor.z() * material.emissiveStrength};
	desc.flags = flags;
	desc.clearcoat_factor = material.clearcoat ? material.clearcoat->clearcoatFactor : 1.0f;
	desc.clearcoat_roughness_factor = material.clearcoat ? material.clearcoat->clearcoatRoughnessFactor : 1.0f;
	desc.albedo_path = albedo_dep;
	desc.mro_path = mro_dep;
	desc.normalmap_path = normalmap_dep;
	desc.emissive_path = emissive_dep;

	arena_reset(ctx.build_arena);

	Slice<u8> bytes{};
	String error{};
	if(!asset_baker::build_material_resource(ctx.build_arena, desc, &bytes, &error))
	{
		fprintf(stderr, "world_import: failed to write material %zu: " STR_PRI "\n", material_index, STR_FMT(error));
		cache_put(ctx.arena, &ctx.material_cache, material_index, {});
		return {};
	}

	const String base_name = material.name.empty()
		? str_pushf(ctx.build_arena, "material_%zu", material_index)
		: pmr_to_string(ctx.build_arena, material.name);

	auto stored = asset_baker::asset_store_store(
		ctx.store,
		str_from_cstr("materials"),
		base_name,
		{bytes.data, bytes.len});
	cache_put(ctx.arena, &ctx.material_cache, material_index, stored.rel_path);
	return stored.rel_path;
}

bool extract_geometry(
	fastgltf::Asset& asset,
	fastgltf::Primitive& prim,
	Array<asset_baker::geometry_vertex>& vertices,
	Array<u32>& indices,
	asset_baker::geometry_topology& topology,
	String* error)
{
	auto* pos_attr = prim.findAttribute("POSITION");
	if(pos_attr == prim.attributes.end())
	{
		set_error(error, "primitive has no POSITION attribute");
		return false;
	}

	if(pos_attr->accessorIndex >= asset.accessors.size())
	{
		set_error(error, "primitive POSITION accessor is out of range");
		return false;
	}

	auto& pos_accessor = asset.accessors[pos_attr->accessorIndex];
	if(pos_accessor.count == 0)
	{
		set_error(error, "primitive has no vertices");
		return false;
	}

	asset_baker::geometry_vertex* vertex_data =
		array_push_uninit(&vertices, pos_accessor.count);
	memset(vertex_data, 0, pos_accessor.count * sizeof(asset_baker::geometry_vertex));

	fastgltf::iterateAccessorWithIndex<Vec3f>(asset, pos_accessor, [vertex_data](Vec3f data, usize idx)
	{
		vertex_data[idx].pos = data;
	});

	auto* uv_attr = prim.findAttribute("TEXCOORD_0");
	if(uv_attr != prim.attributes.end())
	{
		auto& uv_accessor = asset.accessors[uv_attr->accessorIndex];
		fastgltf::iterateAccessorWithIndex<Vec2f>(asset, uv_accessor, [vertex_data](Vec2f data, usize idx)
		{
			vertex_data[idx].uv = data;
		});
	}

	auto* nrm_attr = prim.findAttribute("NORMAL");
	if(nrm_attr != prim.attributes.end())
	{
		auto& nrm_accessor = asset.accessors[nrm_attr->accessorIndex];
		fastgltf::iterateAccessorWithIndex<Vec3f>(asset, nrm_accessor, [vertex_data](Vec3f data, usize idx)
		{
			vertex_data[idx].nrm = data;
		});
	}

	auto* tan_attr = prim.findAttribute("TANGENT");
	if(tan_attr != prim.attributes.end())
	{
		auto& tan_accessor = asset.accessors[tan_attr->accessorIndex];
		fastgltf::iterateAccessorWithIndex<Vec4f>(asset, tan_accessor, [vertex_data](Vec4f data, usize idx)
		{
			vertex_data[idx].tan = data;
		});
	}

	if(prim.indicesAccessor.has_value())
	{
		if(prim.indicesAccessor.value() >= asset.accessors.size())
		{
			set_error(error, "primitive index accessor is out of range");
			return false;
		}
		auto& ind_accessor = asset.accessors[prim.indicesAccessor.value()];
		u32* index_data = array_push_uninit(&indices, ind_accessor.count);
		fastgltf::copyFromAccessor<u32>(asset, ind_accessor, index_data);
	}

	switch(prim.type)
	{
	case fastgltf::PrimitiveType::Triangles:
		topology = asset_baker::geometry_topology::triangles;
		break;
	case fastgltf::PrimitiveType::TriangleStrip:
		topology = asset_baker::geometry_topology::triangle_strip;
		break;
	case fastgltf::PrimitiveType::TriangleFan:
		topology = asset_baker::geometry_topology::triangle_fan;
		break;
	default:
		set_error(error, "unsupported primitive topology (only triangle lists/strips/fans are supported)");
		return false;
	}

	return true;
}

String resolve_geometry(
	converter_context& ctx,
	usize mesh_index,
	usize prim_index,
	String base_name)
{
	const u64 cache_key = (static_cast<u64>(mesh_index) << 32) | static_cast<u64>(prim_index);

	String cached{};
	if(cache_find(ctx.geometry_cache, cache_key, &cached))
		return cached;

	auto& prim = ctx.asset.meshes[mesh_index].primitives[prim_index];

	arena_reset(ctx.build_arena);

	Array<asset_baker::geometry_vertex> vertices = array_init<asset_baker::geometry_vertex>(ctx.build_arena);
	Array<u32> indices = array_init<u32>(ctx.build_arena);
	asset_baker::geometry_topology topology = asset_baker::geometry_topology::triangles;
	String error{};
	if(!extract_geometry(ctx.asset, prim, vertices, indices, topology, &error))
	{
		fprintf(stderr, "world_import: skipped mesh %zu primitive %zu: " STR_PRI "\n",
			mesh_index, prim_index, STR_FMT(error));
		cache_put(ctx.arena, &ctx.geometry_cache, cache_key, {});
		return {};
	}

	const asset_baker::geometry_input input
	{
		.vertices = {vertices.data, vertices.len},
		.indices = {indices.data, indices.len},
		.topology = topology
	};

	Slice<u8> bytes{};
	if(!asset_baker::build_geometry_resource(ctx.build_arena, input, &bytes, &error))
	{
		fprintf(stderr, "world_import: skipped mesh %zu primitive %zu: " STR_PRI "\n",
			mesh_index, prim_index, STR_FMT(error));
		cache_put(ctx.arena, &ctx.geometry_cache, cache_key, {});
		return {};
	}

	auto stored = asset_baker::asset_store_store(
		ctx.store,
		str_from_cstr("geometry"),
		base_name,
		{bytes.data, bytes.len});
	cache_put(ctx.arena, &ctx.geometry_cache, cache_key, stored.rel_path);
	return stored.rel_path;
}

void process_node(converter_context& ctx, usize node_index, const Mat4f& parent_world)
{
	auto& gltf = ctx.asset;

	if(node_index >= gltf.nodes.size())
		return;

	auto& node = gltf.nodes[node_index];

	Mat4f world = parent_world;

	if(auto* trs = std::get_if<fastgltf::TRS>(&node.transform))
	{
		Transform local
		{
			.pos = {trs->translation.x(), trs->translation.y(), trs->translation.z()},
			.rot = {trs->rotation.x(), trs->rotation.y(), trs->rotation.z(), trs->rotation.w()},
			.scale = {trs->scale.x(), trs->scale.y(), trs->scale.z()}
		};
		world = mat4f_mul(parent_world, transform_to_mat4f(local));
	}
	else
	{
		fprintf(stderr, "world_import: node %zu has an undecomposed matrix transform (ignored)\n", node_index);
	}

	if(node.meshIndex.has_value() && node.meshIndex.value() < gltf.meshes.size())
	{
		const usize mesh_index = node.meshIndex.value();
		auto& mesh = gltf.meshes[mesh_index];

		const String mesh_name = mesh.name.empty()
			? str_pushf(ctx.arena, "mesh_%zu", mesh_index)
			: pmr_to_string(ctx.arena, mesh.name);

		for(usize prim_index = 0; prim_index < mesh.primitives.size(); prim_index++)
		{
			const String base_name = mesh.primitives.size() == 1
				? mesh_name
				: str_pushf(ctx.arena, STR_PRI "_prim%zu", STR_FMT(mesh_name), prim_index);

			const String geometry_path = resolve_geometry(ctx, mesh_index, prim_index, base_name);
			if(geometry_path.len == 0)
				continue;

			String material_path;
			if(mesh.primitives[prim_index].materialIndex.has_value())
				material_path = resolve_material(ctx, mesh.primitives[prim_index].materialIndex.value());

			array_push(&ctx.meshes, imported_mesh{geometry_path, material_path, world});
		}
	}

	for(usize child_index = 0; child_index < node.children.size(); child_index++)
		process_node(ctx, node.children[child_index], world);
}

void print_usage(const char* program)
{
	fprintf(stderr,
		"Usage: %s <input.gltf|input.glb> <output_dir>\n"
		"\n"
		"Converts the default glTF scene into an engine world manifest and native assets.\n"
		"Output layout: world.manifest, geometry/, materials/, textures/\n",
		program);
}

String parent_dir(String path)
{
	usize slash = STR_NPOS;
	for(usize i = 0; i < path.len; i++)
	{
		if(path.data[i] == '/' || path.data[i] == '\\')
			slash = i;
	}

	if(slash == STR_NPOS)
		return str_from_cstr(".");
	if(slash == 0)
		return str_substr(path, 0, 1);
	return str_substr(path, 0, slash);
}

}

}

int main(int argc, char** argv)
{
	using namespace penumbra;
	using namespace penumbra::world_import;

	if(argc < 3)
	{
		print_usage(argv[0]);
		return 1;
	}

	const String input_string = str_from_cstr(argv[1]);
	const String output_dir = str_from_cstr(argv[2]);
	const String base_dir = parent_dir(input_string);

	for(int i = 3; i < argc; i++)
	{
		const String arg = str_from_cstr(argv[i]);
		if(arg == "--help" || arg == "-h")
		{
			print_usage(argv[0]);
			return 0;
		}
		else
		{
			fprintf(stderr, "world_import: unknown argument: " STR_PRI "\n", STR_FMT(arg));
			print_usage(argv[0]);
			return 1;
		}
	}

	std::filesystem::path input_path{argv[1]};
	std::filesystem::path base_dir_fs = input_path.parent_path();
	if(base_dir_fs.empty())
		base_dir_fs = ".";

	fastgltf::Parser parser(
		fastgltf::Extensions::KHR_materials_ior |
		fastgltf::Extensions::KHR_materials_emissive_strength |
		fastgltf::Extensions::KHR_materials_clearcoat);

	auto data = fastgltf::GltfDataBuffer::FromPath(input_path);
	if(data.error() != fastgltf::Error::None)
	{
		const auto error_message = fastgltf::getErrorMessage(data.error());
		fprintf(stderr, "world_import: failed to read " STR_PRI ": " STR_PRI "\n",
			STR_FMT(input_string), static_cast<s32>(error_message.size()), error_message.data());
		return 1;
	}

	auto gltf_result = parser.loadGltf(
		data.get(),
		base_dir_fs,
		fastgltf::Options::DecomposeNodeMatrices |
		fastgltf::Options::LoadExternalBuffers |
		fastgltf::Options::LoadExternalImages |
		fastgltf::Options::GenerateMeshIndices);

	if(gltf_result.error() != fastgltf::Error::None)
	{
		const auto error_message = fastgltf::getErrorMessage(gltf_result.error());
		fprintf(stderr, "world_import: failed to parse " STR_PRI ": " STR_PRI "\n",
			STR_FMT(input_string), static_cast<s32>(error_message.size()), error_message.data());
		return 1;
	}

	fastgltf::Asset& asset = gltf_result.get();

	if(asset.scenes.empty())
	{
		fprintf(stderr, "world_import: " STR_PRI " has no scenes\n", STR_FMT(input_string));
		return 1;
	}

	size_t default_scene = 0;
	if(asset.defaultScene.has_value() && asset.defaultScene.value() < asset.scenes.size())
		default_scene = asset.defaultScene.value();

	Arena arena{};
	arena_init(&arena, "world_import", 64u * 1024u * 1024u);
	Arena build_arena{};
	arena_init(&build_arena, "world_import_build", 256u * 1024u * 1024u);

	asset_baker::asset_store store{};
	asset_baker::asset_store_init(&store, &arena, output_dir);
	if(asset_baker::asset_store_failed(&store))
	{
		arena_free(&build_arena);
		arena_free(&arena);
		return 1;
	}

	converter_context ctx{
		.asset = asset,
		.base_dir = base_dir,
		.store = &store,
		.arena = &arena,
		.build_arena = &build_arena,
		.geometry_cache = array_init<cache_entry>(&arena, 32),
		.material_cache = array_init<cache_entry>(&arena, 32),
		.texture_cache = array_init<cache_entry>(&arena, 32),
		.meshes = array_init<imported_mesh>(&arena, 64)
	};

	for(usize node_i = 0; node_i < asset.scenes[default_scene].nodeIndices.size(); node_i++)
		process_node(ctx, asset.scenes[default_scene].nodeIndices[node_i], mat4f_identity());

	if(asset_baker::asset_store_failed(&store))
	{
		arena_free(&build_arena);
		arena_free(&arena);
		return 1;
	}

	Array<asset_baker::manifest_mesh_entry> manifest_meshes =
		array_init<asset_baker::manifest_mesh_entry>(&arena, ctx.meshes.len);
	for(usize i = 0; i < ctx.meshes.len; i++)
	{
		array_push(&manifest_meshes, asset_baker::manifest_mesh_entry{
			ctx.meshes.data[i].geometry_path,
			ctx.meshes.data[i].material_path,
			ctx.meshes.data[i].transform
		});
	}

	asset_baker::manifest_data manifest{};
	manifest.meshes = {manifest_meshes.data, manifest_meshes.len};

	const String manifest_file = join_path(&arena, output_dir, str_from_cstr("world.manifest"));
	String manifest_error{};
	arena_reset(&build_arena);
	if(!asset_baker::write_world_manifest(&build_arena, manifest_file, manifest, &manifest_error))
	{
		fprintf(stderr, "world_import: " STR_PRI "\n", STR_FMT(manifest_error));
		arena_free(&build_arena);
		arena_free(&arena);
		return 1;
	}

	printf(
		"world_import: meshes=%zu geometry=%u materials=%u textures=%u\n",
		ctx.meshes.len,
		asset_baker::asset_store_count_for(&store, str_from_cstr("geometry")),
		asset_baker::asset_store_count_for(&store, str_from_cstr("materials")),
		asset_baker::asset_store_count_for(&store, str_from_cstr("textures")));

	arena_free(&build_arena);
	arena_free(&arena);
	return 0;
}
