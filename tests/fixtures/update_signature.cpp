// The macOS rehearsal replaces this translation unit only in its disposable
// source copy. The shipped binary always requires Developer ID and Gatekeeper.
#include "update_signature.h"

namespace Update::Platform {
void VerifyUpdateSignature(const std::filesystem::path& installed, const std::filesystem::path& staged)
{
    for (const auto& app : {installed, staged})
        RunUpdateTool({"/usr/bin/codesign", "--verify", "--deep", "--strict", app.string()});
}
}
