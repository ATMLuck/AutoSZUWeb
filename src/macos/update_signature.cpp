#include "update_signature.h"
#include "build_version.h"
#include <stdexcept>

namespace Update::Platform {
void VerifyUpdateSignature(const std::filesystem::path& installed, const std::filesystem::path& staged)
{
    if (!*Build::TeamId)
        throw std::runtime_error("未配置 macOS 发布签名身份");
    const auto requirement = std::string("anchor apple generic and identifier \"com.autoszuweb.AutoSZUWeb\" and certificate leaf[subject.OU] = \"") +
        Build::TeamId + "\" and certificate leaf[field.1.2.840.113635.100.6.1.13] exists";
    for (const auto& app : {installed, staged})
        RunUpdateTool({"/usr/bin/codesign", "--verify", "--deep", "--strict", "-R", requirement, app.string()});
    RunUpdateTool({"/usr/sbin/spctl", "--assess", "--type", "execute", staged.string()});
}
}
