#include <iostream>
#include <fstream>
#include <vector>
#include <filesystem>
#include <string>
#include <cstdint>

namespace fs = std::filesystem;

// FNV-1a 64-bit hash
constexpr uint64_t fnv1a_hash(const std::string& str) {
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (char c : str) {
        hash ^= static_cast<uint64_t>(c);
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

struct AssetEntry {
    uint64_t id;
    uint64_t offset;
    uint64_t size;
    uint32_t flags;
    uint32_t padding;
};

struct PackageHeader {
    uint32_t magic;      // 'PKGP' -> 0x50474B50
    uint32_t version;
    uint64_t entry_count;
    uint64_t index_offset;
};

int main(int argc, char* argv[]) {
    if (argc < 3) {
        std::cerr << "Usage: asset_packer <data_dir> <output_pkg>" << std::endl;
        return 1;
    }

    fs::path data_dir = argv[1];
    fs::path output_pkg = argv[2];
    
    std::vector<AssetEntry> index;
    std::vector<std::vector<char>> file_data;

    // First pass: collect files and calculate offsets
    uint64_t current_data_offset = sizeof(PackageHeader);
    
    for (const auto& entry : fs::recursive_directory_iterator(data_dir)) {
        if (entry.is_regular_file()) {
            std::string path = fs::relative(entry.path(), data_dir).string();
            uint64_t size = fs::file_size(entry);
            
            AssetEntry asset;
            std::cout << "Packing " << output_pkg.stem().string() << "://" << path << std::endl;
	    asset.id = fnv1a_hash(output_pkg.stem().string() + "://" + path);
            asset.size = size;
            asset.flags = 0; // Logic for type identification
            
            index.push_back(asset);
            
            std::ifstream file(entry.path(), std::ios::binary);
            std::vector<char> buffer(size);
            file.read(buffer.data(), size);
            file_data.push_back(std::move(buffer));
        }
    }

    // Update offsets
    uint64_t index_array_size = index.size() * sizeof(AssetEntry);
    current_data_offset += index_array_size;
    for (auto& asset : index) {
        asset.offset = current_data_offset;
        current_data_offset += asset.size;
    }

    // Write package
    std::ofstream pkg(output_pkg, std::ios::binary);
    PackageHeader header = { 0x50474B50, 1, (uint64_t)index.size(), sizeof(PackageHeader) };
    pkg.write(reinterpret_cast<const char*>(&header), sizeof(PackageHeader));
    pkg.write(reinterpret_cast<const char*>(index.data()), index_array_size);
    for (const auto& data : file_data) {
        pkg.write(data.data(), data.size());
    }

    std::cout << "Packed " << index.size() << " files into " << output_pkg << std::endl;
    return 0;
}
