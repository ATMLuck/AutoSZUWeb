#include "update_manifest.h"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <charconv>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace Update {
Version ParseVersion(std::string text)
{
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V'))
        text.erase(0, 1);
    Version version{};
    size_t start = 0;
    for (size_t i = 0; i < version.size(); ++i) {
        const size_t dot = text.find('.', start);
        const size_t end = dot == text.npos ? text.size() : dot;
        const auto result = std::from_chars(text.data()+start, text.data()+end, version[i]);
        if (result.ec != std::errc{} || result.ptr != text.data()+end ||
            (end-start > 1 && text[start] == '0'))
            throw std::runtime_error("无效版本号");
        if (dot == text.npos && i >= 1) return version;
        if (dot == text.npos) break;
        start = dot+1;
    }
    throw std::runtime_error("无效版本号");
}

static unsigned Nibble(char c)
{
    if (c >= '0' && c <= '9') return c-'0';
    if (c >= 'a' && c <= 'f') return c-'a'+10;
    if (c >= 'A' && c <= 'F') return c-'A'+10;
    throw std::runtime_error("无效十六进制数据");
}

Asset VerifyManifest(const std::string& manifest, const std::string& signature,
                     const std::string& key, const std::string& tag, const std::string& platform)
{
    if (key.size() != 64 || signature.size() != 64)
        throw std::runtime_error("缺少发布公钥或签名长度错误");
    unsigned char raw[32];
    for (size_t i = 0; i < sizeof(raw); ++i)
        raw[i] = static_cast<unsigned char>(Nibble(key[2*i])*16 + Nibble(key[2*i+1]));
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> publicKey(
        EVP_PKEY_new_raw_public_key(OBJ_txt2nid("1.3.101.112"), nullptr, raw, sizeof(raw)), EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!publicKey || !ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, publicKey.get()) != 1 ||
        EVP_DigestVerify(ctx.get(), reinterpret_cast<const unsigned char*>(signature.data()), signature.size(),
                         reinterpret_cast<const unsigned char*>(manifest.data()), manifest.size()) != 1)
        throw std::runtime_error("发布清单签名验证失败");
    const auto doc = nlohmann::json::parse(manifest);
    const auto version = doc.at("version").get<std::string>();
    if (doc.at("schema") != 1 || tag != "v"+version || ParseVersion(tag) != ParseVersion(version))
        throw std::runtime_error("清单版本与 Release 不符");
    const auto& entry = doc.at("assets").at(platform);
    Asset asset{version, entry.at("name"), entry.at("sha256"), entry.at("size").get<std::uint64_t>()};
    const std::string expected = "AutoSZUWeb-"+version+"-"+platform+
        (platform == "Windows-x64" ? ".exe" : ".dmg");
    if (asset.name != expected || asset.size == 0 || asset.size > 256ull*1024*1024 || asset.sha256.size() != 64)
        throw std::runtime_error("无效的更新包元数据");
    for (char c : asset.sha256) Nibble(c);
    return asset;
}

std::string Digest(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!stream || !ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("无法开始校验更新包");
    char buffer[65536];
    while (stream.read(buffer, sizeof(buffer)) || stream.gcount()) {
        if (EVP_DigestUpdate(ctx.get(), buffer, stream.gcount()) != 1)
            throw std::runtime_error("更新包校验出错");
    }
    unsigned char bytes[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (!stream.eof() || EVP_DigestFinal_ex(ctx.get(), bytes, &length) != 1 || length != 32)
        throw std::runtime_error("无法读取更新包");
    std::string result;
    for (unsigned i = 0; i < length; ++i) {
        constexpr char hex[] = "0123456789abcdef";
        result += hex[bytes[i] >> 4];
        result += hex[bytes[i] & 15];
    }
    return result;
}
}
