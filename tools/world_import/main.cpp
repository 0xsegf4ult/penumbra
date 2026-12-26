#include "world_import.hpp"

#include <penumbra/hash.hpp>
#include <penumbra/math/transform.hpp>
#include <penumbra/renderer_material.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/format/material.hpp>
#include <penumbra/world/manifest.hpp>

#include <fastgltf/core.hpp>
#include <fastgltf/types.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

using std::memcpy;

namespace penumbra::world_import
{

namespace
{

constexpr u64 fnv_basis = 0xcbf29ce484222325ULL;
constexpr u64 fnv_prime = 0x100000001b3ULL;

u64 fnv_append(u64 hash, const u8* data, size_t size)
{
	for(size_t i = 0; i < size; i++)
	{
		hash ^= static_cast<u64>(data[i]);
		hash *= fnv_prime;
	}
	return hash;
}

template<typename StringLike>
std::string pmr_to_string(const StringLike& str)
{
	return std::string{str.data(), str.size()};
}

void append_bytes(std::vector<u8>& out, const void* data, size_t size)
{
	if(size == 0)
		return;

	const auto* bytes = static_cast<const u8*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

}

u64 hash_bytes(std::span<const u8> bytes)
{
	return fnv_append(fnv_basis, bytes.data(), bytes.size());
}

u64 hash_content(std::string_view tag, std::span<const u8> bytes)
{
	u64 hash = hash_bytes(std::span{reinterpret_cast<const u8*>(tag.data()), tag.size()});
	return fnv_append(hash, bytes.data(), bytes.size());
}

std::string sanitize_name(std::string_view name, std::string_view fallback)
{
	std::string out;
	out.reserve(name.size());

	for(unsigned char ch : name)
	{
		if(std::isalnum(ch) || ch == '_' || ch == '-')
			out.push_back(static_cast<char>(ch));
		else if(!out.empty() && out.back() != '_')
			out.push_back('_');
	}

	while(!out.empty() && out.front() == '_')
		out.erase(out.begin());
	while(!out.empty() && out.back() == '_')
		out.pop_back();

	if(out.empty())
		out = std::string{fallback};

	if(out.size() > 48)
		out.resize(48);
	while(!out.empty() && out.back() == '_')
		out.pop_back();

	if(out.empty())
		out = "asset";

	return out;
}

asset_store::asset_store(std::filesystem::path root)
	: root_(std::move(root))
{
	constexpr const char* categories[] = {"geometry", "materials", "textures"};
	for(const char* category : categories)
	{
		std::error_code ec;
		std::filesystem::create_directories(root_ / category, ec);
		if(ec)
		{
			std::cerr << "world_import: failed to create directory " << (root_ / category).string()
			          << ": " << ec.message() << "\n";
			failed_ = true;
		}
	}
}

std::string relative_ref(std::string_view from_dir, std::string_view target)
{
	if(from_dir.empty())
		return std::string{target};

	const std::string prefix = std::format("{}/", from_dir);
	if(target.starts_with(prefix))
		return std::string{target.substr(prefix.size())};

	return std::format("../{}", target);
}

stored_asset asset_store::store(std::string_view category, std::string_view base_name, std::span<const u8> bytes)
{
	const u64 content_hash = hash_content(category, bytes);
	const std::string base = sanitize_name(base_name, "asset");
	const std::string candidate = std::format("{}/{}", category, base);

	std::string rel_path;
	for(u32 attempt = 0; attempt < 1024; attempt++)
	{
		rel_path = attempt == 0 ? candidate : std::format("{}_{}", candidate, attempt + 1u);

		if(auto it = written_.find(rel_path); it != written_.end())
		{
			if(it->second == content_hash)
				return stored_asset{rel_path};
			continue;
		}

		break;
	}

	if(rel_path.empty() || written_.contains(rel_path))
	{
		std::cerr << "world_import: failed to allocate a unique path for asset " << candidate << "\n";
		failed_ = true;
		return {};
	}

	const std::filesystem::path full_path = root_ / rel_path;

	std::ofstream out(full_path, std::ios::binary | std::ios::trunc);
	if(!out)
	{
		std::cerr << "world_import: failed to open " << full_path.string() << " for writing\n";
		failed_ = true;
		return {};
	}

	if(!bytes.empty())
		out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	if(!out)
	{
		std::cerr << "world_import: failed to write " << full_path.string() << "\n";
		failed_ = true;
		return {};
	}

	written_[rel_path] = content_hash;
	stats_[std::string{category}].written++;
	return stored_asset{rel_path};
}

u32 asset_store::count_for(std::string_view category) const
{
	auto it = stats_.find(std::string{category});
	return it == stats_.end() ? 0u : it->second.written;
}

namespace
{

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
	asset_store& store;

	std::unordered_map<u64, std::string> geometry_cache;
	std::unordered_map<u64, std::string> material_cache;
	std::unordered_map<u64, std::string> texture_cache;

	std::vector<imported_mesh> meshes;
};

template<typename T>
std::span<const u8> bytes_of(const T* data, size_t count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

std::string resolve_texture(
	converter_context& ctx,
	size_t material_index,
	const fastgltf::TextureInfo* info,
	texture_kind kind)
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

	std::vector<u8> bytes;
	std::string error;
	if(!build_texture_resource(gltf, ctx.base_dir, image_index, kind, bytes, error))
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

		base_name = std::format("{}_{}", material_name, texture_kind_names[std::to_underlying(kind)]);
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
		texture_kind::albedo);
	const std::string mro_path = resolve_texture(
		ctx,
		material_index,
		material.pbrData.metallicRoughnessTexture.has_value() ? &material.pbrData.metallicRoughnessTexture.value() : nullptr,
		texture_kind::mro);
	const std::string normalmap_path = resolve_texture(
		ctx,
		material_index,
		material.normalTexture.has_value() ? &material.normalTexture.value() : nullptr,
		texture_kind::normalmap);
	const std::string emissive_path = resolve_texture(
		ctx,
		material_index,
		material.emissiveTexture.has_value() ? &material.emissiveTexture.value() : nullptr,
		texture_kind::emissive);

	format::material_meta meta{};
	meta.albedo[0] = material.pbrData.baseColorFactor.x();
	meta.albedo[1] = material.pbrData.baseColorFactor.y();
	meta.albedo[2] = material.pbrData.baseColorFactor.z();
	meta.albedo[3] = material.pbrData.baseColorFactor.w();
	meta.roughness = material.pbrData.roughnessFactor;
	meta.metallic = material.pbrData.metallicFactor;
	meta.normal = material.normalTexture.has_value() ? material.normalTexture.value().scale : 1.0f;
	meta.reflectivity = ior_to_reflectivity(material.ior);
	meta.alpha_cf = material.alphaCutoff;
	meta.emissive[0] = material.emissiveFactor.x() * material.emissiveStrength;
	meta.emissive[1] = material.emissiveFactor.y() * material.emissiveStrength;
	meta.emissive[2] = material.emissiveFactor.z() * material.emissiveStrength;
	meta.flags = flags;
	meta.albedo_dep = format::invalid_dependency;
	meta.mro_dep = format::invalid_dependency;
	meta.normalmap_dep = format::invalid_dependency;
	meta.emissive_dep = format::invalid_dependency;

	if(material.clearcoat)
	{
		meta.clearcoat_factor = material.clearcoat->clearcoatFactor;
		meta.clearcoat_roughness_factor = material.clearcoat->clearcoatRoughnessFactor;
	}
	else
	{
		meta.clearcoat_factor = 1.0f;
		meta.clearcoat_roughness_factor = 1.0f;
	}

	std::vector<format::dependency_entry> dependencies;
	std::vector<u8> strings;

	auto add_dependency = [&](const std::string& texture_rel_path, u32 tag) -> u32
	{
		if(texture_rel_path.empty())
			return format::invalid_dependency;

		const std::string dep_path = relative_ref("materials", texture_rel_path);
		if(strings.size() > UINT32_MAX || dep_path.size() > UINT32_MAX)
			return format::invalid_dependency;

		format::dependency_entry entry{};
		entry.kind = format::ref_kind::path;
		entry.tag = tag;
		entry.expected_type = RESOURCE_TYPE_TEXTURE;
		entry.flags = 0;
		entry.path_offset = static_cast<u32>(strings.size());
		entry.path_length = static_cast<u32>(dep_path.size());
		append_bytes(strings, dep_path.data(), dep_path.size());
		dependencies.push_back(entry);
		return static_cast<u32>(dependencies.size() - 1);
	};

	meta.albedo_dep = add_dependency(albedo_path, static_cast<u32>(texture_kind::albedo));
	meta.mro_dep = add_dependency(mro_path, static_cast<u32>(texture_kind::mro));
	meta.normalmap_dep = add_dependency(normalmap_path, static_cast<u32>(texture_kind::normalmap));
	meta.emissive_dep = add_dependency(emissive_path, static_cast<u32>(texture_kind::emissive));

	std::vector<format::resource_section_input> sections;
	sections.push_back({format::RESOURCE_SECTION_MATERIAL_META, 0u, bytes_of(&meta, 1)});

	if(!dependencies.empty())
	{
		sections.push_back({
			format::RESOURCE_SECTION_DEPENDENCIES,
			0u,
			bytes_of(dependencies.data(), dependencies.size())
		});
		sections.push_back({
			format::RESOURCE_SECTION_STRINGS,
			0u,
			std::span<const u8>{strings.data(), strings.size()}
		});
	}

	std::vector<u8> bytes;
	const char* error = nullptr;
	if(!format::write_resource(RESOURCE_TYPE_MATERIAL, format::material_schema_version, sections, bytes, &error))
	{
		std::cerr << "world_import: failed to write material " << material_index << ": "
		          << (error ? error : "unknown error") << "\n";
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

std::string resolve_geometry(converter_context& ctx, size_t mesh_index, size_t prim_index, std::string_view base_name)
{
	const u64 cache_key = (static_cast<u64>(mesh_index) << 32) | static_cast<u64>(prim_index);

	if(auto it = ctx.geometry_cache.find(cache_key); it != ctx.geometry_cache.end())
		return it->second;

	auto& prim = ctx.asset.meshes[mesh_index].primitives[prim_index];

	std::vector<u8> bytes;
	std::string error;
	if(!build_geometry_resource(ctx.asset, prim, bytes, error))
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

struct manifest_strings
{
	std::vector<u8> bytes;
	std::unordered_map<std::string, world_path_ref> cache;

	world_path_ref add(std::string_view value)
	{
		if(value.empty())
			return {};

		std::string key{value};
		if(auto it = cache.find(key); it != cache.end())
			return it->second;

		const world_path_ref ref
		{
			static_cast<u32>(bytes.size()),
			static_cast<u32>(value.size())
		};
		append_bytes(bytes, value.data(), value.size());
		cache.emplace(std::move(key), ref);
		return ref;
	}
};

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

	asset_store store(output_dir);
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

	manifest_strings strings;
	std::vector<world_staticmesh_entry> meshes;
	meshes.reserve(ctx.meshes.size());

	for(const auto& mesh : ctx.meshes)
	{
		meshes.push_back
		({
			.geometry = strings.add(mesh.geometry_path),
			.material = strings.add(mesh.material_path),
			.transform = mesh.transform
		});
	}

	if(strings.bytes.size() > UINT32_MAX)
	{
		std::cerr << "world_import: manifest string table is too large\n";
		return 1;
	}

	world_manifest_header header{};
	header.magic = world_manifest_magic;
	header.version = world_manifest_version;
	header.mesh_count = static_cast<u32>(meshes.size());
	header.phys_count = 0;
	header.entity_count = 0;
	header.string_table_size = static_cast<u32>(strings.bytes.size());

	const std::filesystem::path manifest_path = output_dir / "world.manifest";
	std::ofstream out(manifest_path, std::ios::binary | std::ios::trunc);
	if(!out)
	{
		std::cerr << "world_import: failed to open " << manifest_path.string() << " for writing\n";
		return 1;
	}

	out.write(reinterpret_cast<const char*>(&header), sizeof(world_manifest_header));
	if(!strings.bytes.empty())
		out.write(reinterpret_cast<const char*>(strings.bytes.data()), static_cast<std::streamsize>(strings.bytes.size()));
	if(!meshes.empty())
		out.write(reinterpret_cast<const char*>(meshes.data()), static_cast<std::streamsize>(meshes.size() * sizeof(world_staticmesh_entry)));

	if(!out)
	{
		std::cerr << "world_import: failed to write " << manifest_path.string() << "\n";
		return 1;
	}

	std::cout << std::format(
		"world_import: meshes={} geometry={} materials={} textures={}\n",
		meshes.size(),
		store.count_for("geometry"),
		store.count_for("materials"),
		store.count_for("textures"));

	return 0;
}
