#include <penumbra/asset_baker/asset_store.hpp>
#include <penumbra/asset_baker/geometry.hpp>
#include <penumbra/asset_baker/manifest.hpp>
#include <penumbra/asset_baker/material.hpp>
#include <penumbra/asset_baker/texture.hpp>

#include <penumbra/math/transform.hpp>
#include <penumbra/renderer_material.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/types.hpp>

#include <fastgltf/core.hpp>
#include <fastgltf/tools.hpp>
#include <fastgltf/types.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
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

std::string pmr_to_string(const auto& str)
{
	return std::string{str.data(), str.size()};
}

float ior_to_reflectivity(float ior)
{
	const float ref_pct = ((ior - 1.0f) * (ior - 1.0f)) / ((ior + 1.0f) * (ior + 1.0f));
	return std::sqrt(ref_pct / 0.16f);
}

struct imported_mesh
{
	std::string geometry_path;
	std::string material_path;
	mat4 transform;
};

struct converter_context
{
	fastgltf::Asset& asset;
	std::filesystem::path base_dir;
	asset_baker::asset_store& store;

	std::unordered_map<u64, std::string> geometry_cache;
	std::unordered_map<u64, std::string> material_cache;
	std::unordered_map<u64, std::string> texture_cache;

	std::vector<imported_mesh> meshes;
};

bool copy_file_bytes(const std::filesystem::path& path, std::vector<u8>& out, std::string& error)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if(!in)
	{
		error = std::format("failed to open image file {}", path.string());
		return false;
	}

	const auto size = in.tellg();
	if(size < 0)
	{
		error = std::format("failed to stat image file {}", path.string());
		return false;
	}

	out.resize(static_cast<size_t>(size));
	in.seekg(0);
	if(size > 0 && !in.read(reinterpret_cast<char*>(out.data()), size))
	{
		error = std::format("failed to read image file {}", path.string());
		return false;
	}

	return true;
}

bool copy_file_slice(const std::filesystem::path& path, u64 offset, size_t length, std::vector<u8>& out, std::string& error)
{
	std::ifstream in(path, std::ios::binary);
	if(!in)
	{
		error = std::format("failed to open buffer file {}", path.string());
		return false;
	}

	in.seekg(static_cast<std::streamoff>(offset));
	out.resize(length);
	if(length > 0 && !in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(length)))
	{
		error = std::format("failed to read buffer slice from {}", path.string());
		return false;
	}

	return true;
}

void copy_byte_span(std::span<const std::byte> bytes, std::vector<u8>& out)
{
	out.resize(bytes.size());
	if(!bytes.empty())
		memcpy(out.data(), bytes.data(), bytes.size());
}

bool read_image_buffer_view(const fastgltf::Asset& asset, const std::filesystem::path& base_dir, size_t buffer_view_index, std::vector<u8>& out, std::string& error)
{
	if(buffer_view_index >= asset.bufferViews.size())
	{
		error = "image bufferView index is out of range";
		return false;
	}

	const auto& bv = asset.bufferViews[buffer_view_index];
	if(bv.bufferIndex >= asset.buffers.size())
	{
		error = "image bufferView references an invalid buffer";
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
				error = "image bufferView is out of bounds";
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			out.assign(ptr, ptr + bv.byteLength);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Vector>)
		{
			if(bv.byteOffset + bv.byteLength > source.bytes.size())
			{
				error = "image bufferView is out of bounds";
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			out.assign(ptr, ptr + bv.byteLength);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::ByteView>)
		{
			if(bv.byteOffset + bv.byteLength > source.bytes.size())
			{
				error = "image bufferView is out of bounds";
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			out.assign(ptr, ptr + bv.byteLength);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::URI>)
		{
			if(!source.uri.isLocalPath())
			{
				error = "unsupported non-local buffer URI";
				return;
			}
			handled = copy_file_slice(base_dir / source.uri.fspath(), source.fileByteOffset + bv.byteOffset, bv.byteLength, out, error);
		}
	}, buffer.data);

	if(!handled && error.empty())
		error = "unsupported buffer data source";

	return handled;
}

bool load_image_bytes(const fastgltf::Asset& asset, const std::filesystem::path& base_dir, size_t image_index, std::vector<u8>& out, std::string& error)
{
	if(image_index >= asset.images.size())
	{
		error = "image index is out of range";
		return false;
	}

	const auto& image = asset.images[image_index];
	bool handled = false;

	std::visit([&](const auto& source)
	{
		using T = std::decay_t<decltype(source)>;

		if constexpr(std::is_same_v<T, fastgltf::sources::BufferView>)
		{
			handled = read_image_buffer_view(asset, base_dir, source.bufferViewIndex, out, error);
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Array>)
		{
			copy_byte_span(std::span{source.bytes.data(), source.bytes.size()}, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Vector>)
		{
			copy_byte_span(std::span{source.bytes.data(), source.bytes.size()}, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::ByteView>)
		{
			copy_byte_span(source.bytes, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::URI>)
		{
			if(!source.uri.isLocalPath())
			{
				error = "unsupported non-local image URI";
				return;
			}
			handled = copy_file_bytes(base_dir / source.uri.fspath(), out, error);
		}
	}, image.data);

	if(!handled && error.empty())
		error = "unsupported image data source";

	return handled;
}

std::string resolve_texture(
	converter_context& ctx,
	size_t material_index,
	const fastgltf::TextureInfo* info,
	asset_baker::texture_kind kind)
{
	if(!info)
		return {};

	auto& gltf = ctx.asset;

	if(info->textureIndex >= gltf.textures.size())
	{
		std::cerr << "world_import: material " << material_index << " references an invalid texture\n";
		return {};
	}

	auto& texture = gltf.textures[info->textureIndex];
	if(!texture.imageIndex.has_value() || texture.imageIndex.value() >= gltf.images.size())
	{
		std::cerr << "world_import: texture " << info->textureIndex << " has no valid image\n";
		return {};
	}

	const size_t image_index = texture.imageIndex.value();
	const u64 cache_key = (static_cast<u64>(image_index) << 8) | static_cast<u64>(std::to_underlying(kind));

	if(auto it = ctx.texture_cache.find(cache_key); it != ctx.texture_cache.end())
		return it->second;

	std::vector<u8> file_bytes;
	std::string error;
	if(!load_image_bytes(gltf, ctx.base_dir, image_index, file_bytes, error))
	{
		std::cerr << "world_import: failed to read image " << image_index << ": " << error << "\n";
		ctx.texture_cache[cache_key] = {};
		return {};
	}

	std::vector<u8> bytes;
	if(!asset_baker::build_texture_resource_from_image(file_bytes, kind, bytes, error))
	{
		std::cerr << "world_import: failed to convert image " << image_index << ": " << error << "\n";
		ctx.texture_cache[cache_key] = {};
		return {};
	}

	const auto& image = gltf.images[image_index];
	std::string base_name;
	if(!image.name.empty())
	{
		base_name = pmr_to_string(image.name);
	}
	else
	{
		std::string material_name;
		if(material_index < gltf.materials.size() && !gltf.materials[material_index].name.empty())
			material_name = pmr_to_string(gltf.materials[material_index].name);
		else
			material_name = std::format("material_{}", material_index);

		base_name = std::format("{}_{}", material_name, asset_baker::texture_kind_names[std::to_underlying(kind)]);
	}

	auto stored = ctx.store.store("textures", base_name, bytes);
	ctx.texture_cache[cache_key] = stored.rel_path;
	return stored.rel_path;
}

std::string resolve_material(converter_context& ctx, size_t material_index)
{
	auto& gltf = ctx.asset;

	if(material_index >= gltf.materials.size())
	{
		std::cerr << "world_import: invalid material index " << material_index << "\n";
		return {};
	}

	if(auto it = ctx.material_cache.find(material_index); it != ctx.material_cache.end())
		return it->second;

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
		std::cerr << "world_import: material " << material_index << " uses anisotropy (ignored)\n";

	const std::string albedo_path = resolve_texture(
		ctx,
		material_index,
		material.pbrData.baseColorTexture.has_value() ? &material.pbrData.baseColorTexture.value() : nullptr,
		asset_baker::texture_kind::albedo);
	const std::string mro_path = resolve_texture(
		ctx,
		material_index,
		material.pbrData.metallicRoughnessTexture.has_value() ? &material.pbrData.metallicRoughnessTexture.value() : nullptr,
		asset_baker::texture_kind::mro);
	const std::string normalmap_path = resolve_texture(
		ctx,
		material_index,
		material.normalTexture.has_value() ? &material.normalTexture.value() : nullptr,
		asset_baker::texture_kind::normalmap);
	const std::string emissive_path = resolve_texture(
		ctx,
		material_index,
		material.emissiveTexture.has_value() ? &material.emissiveTexture.value() : nullptr,
		asset_baker::texture_kind::emissive);

	const std::string albedo_dep = albedo_path.empty() ? std::string{} : asset_baker::relative_ref("materials", albedo_path);
	const std::string mro_dep = mro_path.empty() ? std::string{} : asset_baker::relative_ref("materials", mro_path);
	const std::string normalmap_dep = normalmap_path.empty() ? std::string{} : asset_baker::relative_ref("materials", normalmap_path);
	const std::string emissive_dep = emissive_path.empty() ? std::string{} : asset_baker::relative_ref("materials", emissive_path);

	asset_baker::material_desc desc;
	desc.albedo = vec4{
		material.pbrData.baseColorFactor.x(),
		material.pbrData.baseColorFactor.y(),
		material.pbrData.baseColorFactor.z(),
		material.pbrData.baseColorFactor.w()};
	desc.roughness = material.pbrData.roughnessFactor;
	desc.metallic = material.pbrData.metallicFactor;
	desc.normal = material.normalTexture.has_value() ? material.normalTexture.value().scale : 1.0f;
	desc.reflectivity = ior_to_reflectivity(material.ior);
	desc.alpha_cutoff = material.alphaCutoff;
	desc.emissive = vec3{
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

	std::vector<u8> bytes;
	std::string error;
	if(!asset_baker::build_material_resource(desc, bytes, error))
	{
		std::cerr << "world_import: failed to write material " << material_index << ": " << error << "\n";
		ctx.material_cache[material_index] = {};
		return {};
	}

	const std::string base_name = material.name.empty()
		? std::format("material_{}", material_index)
		: pmr_to_string(material.name);

	auto stored = ctx.store.store("materials", base_name, bytes);
	ctx.material_cache[material_index] = stored.rel_path;
	return stored.rel_path;
}

bool extract_geometry(
	fastgltf::Asset& asset,
	fastgltf::Primitive& prim,
	std::vector<asset_baker::geometry_vertex>& vertices,
	std::vector<u32>& indices,
	asset_baker::geometry_topology& topology,
	std::string& error)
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

	vertices.resize(pos_accessor.count);
	std::memset(vertices.data(), 0, vertices.size() * sizeof(asset_baker::geometry_vertex));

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

	if(prim.indicesAccessor.has_value())
	{
		if(prim.indicesAccessor.value() >= asset.accessors.size())
		{
			error = "primitive index accessor is out of range";
			return false;
		}
		auto& ind_accessor = asset.accessors[prim.indicesAccessor.value()];
		indices.resize(ind_accessor.count);
		fastgltf::copyFromAccessor<u32>(asset, ind_accessor, indices.data());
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
		error = "unsupported primitive topology (only triangle lists/strips/fans are supported)";
		return false;
	}

	return true;
}

std::string resolve_geometry(converter_context& ctx, size_t mesh_index, size_t prim_index, std::string_view base_name)
{
	const u64 cache_key = (static_cast<u64>(mesh_index) << 32) | static_cast<u64>(prim_index);

	if(auto it = ctx.geometry_cache.find(cache_key); it != ctx.geometry_cache.end())
		return it->second;

	auto& prim = ctx.asset.meshes[mesh_index].primitives[prim_index];

	std::vector<asset_baker::geometry_vertex> vertices;
	std::vector<u32> indices;
	asset_baker::geometry_topology topology = asset_baker::geometry_topology::triangles;
	std::string error;
	if(!extract_geometry(ctx.asset, prim, vertices, indices, topology, error))
	{
		std::cerr << "world_import: skipped mesh " << mesh_index << " primitive " << prim_index
		          << ": " << error << "\n";
		ctx.geometry_cache[cache_key] = {};
		return {};
	}

	const asset_baker::geometry_input input
	{
		.vertices = std::span<const asset_baker::geometry_vertex>{vertices.data(), vertices.size()},
		.indices = std::span<const u32>{indices.data(), indices.size()},
		.topology = topology
	};

	std::vector<u8> bytes;
	if(!asset_baker::build_geometry_resource(input, bytes, error))
	{
		std::cerr << "world_import: skipped mesh " << mesh_index << " primitive " << prim_index
		          << ": " << error << "\n";
		ctx.geometry_cache[cache_key] = {};
		return {};
	}

	auto stored = ctx.store.store("geometry", base_name, bytes);
	ctx.geometry_cache[cache_key] = stored.rel_path;
	return stored.rel_path;
}

void process_node(converter_context& ctx, size_t node_index, const mat4& parent_world)
{
	auto& gltf = ctx.asset;

	if(node_index >= gltf.nodes.size())
		return;

	auto& node = gltf.nodes[node_index];

	mat4 world = parent_world;

	if(auto* trs = std::get_if<fastgltf::TRS>(&node.transform))
	{
		Transform local
		{
			vec3{trs->translation.x(), trs->translation.y(), trs->translation.z()},
			Quaternion{trs->rotation.x(), trs->rotation.y(), trs->rotation.z(), trs->rotation.w()},
			vec3{trs->scale.x(), trs->scale.y(), trs->scale.z()}
		};
		world = local.as_matrix() * parent_world;
	}
	else
	{
		std::cerr << "world_import: node " << node_index << " has an undecomposed matrix transform (ignored)\n";
	}

	if(node.meshIndex.has_value() && node.meshIndex.value() < gltf.meshes.size())
	{
		const size_t mesh_index = node.meshIndex.value();
		auto& mesh = gltf.meshes[mesh_index];

		const std::string mesh_name = mesh.name.empty()
			? std::format("mesh_{}", mesh_index)
			: pmr_to_string(mesh.name);

		for(size_t prim_index = 0; prim_index < mesh.primitives.size(); prim_index++)
		{
			const std::string base_name = mesh.primitives.size() == 1
				? mesh_name
				: std::format("{}_prim{}", mesh_name, prim_index);

			const std::string geometry_path = resolve_geometry(ctx, mesh_index, prim_index, base_name);
			if(geometry_path.empty())
				continue;

			std::string material_path;
			if(mesh.primitives[prim_index].materialIndex.has_value())
				material_path = resolve_material(ctx, mesh.primitives[prim_index].materialIndex.value());

			ctx.meshes.push_back
			({
				.geometry_path = geometry_path,
				.material_path = material_path,
				.transform = world
			});
		}
	}

	for(size_t child : node.children)
		process_node(ctx, child, world);
}

void print_usage(const char* program)
{
	std::cerr << "Usage: " << program << " <input.gltf|input.glb> <output_dir>\n"
	          << "\n"
	          << "Converts the default glTF scene into an engine world manifest and native assets.\n"
	          << "Output layout: world.manifest, geometry/, materials/, textures/\n";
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

	const std::filesystem::path input_path = argv[1];
	const std::filesystem::path output_dir = argv[2];

	for(int i = 3; i < argc; i++)
	{
		const std::string_view arg = argv[i];
		if(arg == "--help" || arg == "-h")
		{
			print_usage(argv[0]);
			return 0;
		}
		else
		{
			std::cerr << "world_import: unknown argument: " << arg << "\n";
			print_usage(argv[0]);
			return 1;
		}
	}

	fastgltf::Parser parser(
		fastgltf::Extensions::KHR_materials_ior |
		fastgltf::Extensions::KHR_materials_emissive_strength |
		fastgltf::Extensions::KHR_materials_clearcoat);

	auto data = fastgltf::GltfDataBuffer::FromPath(input_path);
	if(data.error() != fastgltf::Error::None)
	{
		std::cerr << "world_import: failed to read " << input_path.string()
		          << ": " << fastgltf::getErrorMessage(data.error()) << "\n";
		return 1;
	}

	std::filesystem::path base_dir = input_path.parent_path();
	if(base_dir.empty())
		base_dir = ".";

	auto gltf_result = parser.loadGltf(
		data.get(),
		base_dir,
		fastgltf::Options::DecomposeNodeMatrices |
		fastgltf::Options::LoadExternalBuffers |
		fastgltf::Options::LoadExternalImages |
		fastgltf::Options::GenerateMeshIndices);

	if(gltf_result.error() != fastgltf::Error::None)
	{
		std::cerr << "world_import: failed to parse " << input_path.string()
		          << ": " << fastgltf::getErrorMessage(gltf_result.error()) << "\n";
		return 1;
	}

	fastgltf::Asset& asset = gltf_result.get();

	if(asset.scenes.empty())
	{
		std::cerr << "world_import: " << input_path.string() << " has no scenes\n";
		return 1;
	}

	size_t default_scene = 0;
	if(asset.defaultScene.has_value() && asset.defaultScene.value() < asset.scenes.size())
		default_scene = asset.defaultScene.value();

	asset_baker::asset_store store(output_dir);
	if(store.failed())
		return 1;

	converter_context ctx
	{
		.asset = asset,
		.base_dir = base_dir,
		.store = store
	};

	for(size_t node_index : asset.scenes[default_scene].nodeIndices)
		process_node(ctx, node_index, mat4::identity());

	if(store.failed())
		return 1;

	asset_baker::manifest_data manifest;
	manifest.meshes.reserve(ctx.meshes.size());

	for(const auto& mesh : ctx.meshes)
	{
		manifest.meshes.push_back
		({
			.geometry = mesh.geometry_path,
			.material = mesh.material_path,
			.transform = mesh.transform
		});
	}

	std::string manifest_error;
	if(!asset_baker::write_world_manifest(output_dir / "world.manifest", manifest, manifest_error))
	{
		std::cerr << "world_import: " << manifest_error << "\n";
		return 1;
	}

	std::cout << std::format(
		"world_import: meshes={} geometry={} materials={} textures={}\n",
		manifest.meshes.size(),
		store.count_for("geometry"),
		store.count_for("materials"),
		store.count_for("textures"));

	return 0;
}
