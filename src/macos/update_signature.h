#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace Update::Platform {
void RunUpdateTool(std::vector<std::string> args);
void VerifyUpdateSignature(const std::filesystem::path& installed, const std::filesystem::path& staged);
}
