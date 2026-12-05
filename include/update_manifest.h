#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace Update {
using Version = std::array<unsigned, 3>;
Version ParseVersion(std::string text);
struct Asset {
    std::string version, name, sha256;
    std::uint64_t size;
};
Asset VerifyManifest(const std::string& manifest, const std::string& signature,
                     const std::string& key, const std::string& tag, const std::string& platform);
std::string Digest(const std::filesystem::path& path);
}
