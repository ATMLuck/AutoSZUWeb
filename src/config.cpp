#include "config.h"
#include "single_instance.h"
#include "sys.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <random>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace Config
{
    Json Read(const fs::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("无法读取配置文件");
        Json data;
        try { data = Json::parse(input); }
        catch (const Json::exception&) { throw std::runtime_error("配置文件格式错误"); }
        if (!data.is_object()) throw std::runtime_error("配置文件格式错误");
        return data;
    }

    void WriteAtomic(const fs::path& path, const std::string& bytes)
    {
        fs::path tmp = path;
        tmp += ".tmp." + std::to_string(std::random_device{}());
        try
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), bytes.size());
            out.close();
            if (!out) throw std::runtime_error("无法写入临时文件");
#ifdef _WIN32
            if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                throw std::system_error(GetLastError(), std::system_category(), "无法替换文件");
#else
            if (fs::exists(path)) fs::permissions(tmp, fs::status(path).permissions());
            fs::rename(tmp, path);
#endif
        }
        catch (...)
        {
            std::error_code ignored;
            fs::remove(tmp, ignored);
            throw;
        }
    }

    void Modify(const fs::path& path, bool create, const std::function<void(Json&)>& edit)
    {
        if (path.empty()) throw std::runtime_error("无法确定配置路径");
        if (create) fs::create_directories(path.parent_path());
        for (int attempt = 0; attempt < 100; ++attempt)
        {
            Runtime::SingleInstanceGuard lock(path.parent_path() / "config-write.lock");
            if (lock.IsPrimary())
            {
                Json data = create && !fs::exists(path) ? Json::object() : Read(path);
                edit(data);
                WriteAtomic(path, data.dump(2));
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        throw std::runtime_error("配置正在被其他进程修改");
    }

    void SaveCredentials(const fs::path& path, const std::string& account, const std::string& password)
    {
        Modify(path, true, [&](Json& data) {
            const auto encryptedAccount = EncryptStr(account);
            if (encryptedAccount.empty()) throw std::runtime_error("账号加密失败：" + GetCredentialError());
            const auto encryptedPassword = EncryptStr(password);
            if (encryptedPassword.empty()) throw std::runtime_error("密码加密失败：" + GetCredentialError());
            data["Account"] = encryptedAccount;
            data["Password"] = encryptedPassword;
        });
    }

    void LoadCredentials(const fs::path& path, std::string& account, std::string& password)
    {
        const auto data = Read(path);
        if (!data.contains("Account") || !data.at("Account").is_string() ||
            !data.contains("Password") || !data.at("Password").is_string())
            throw std::runtime_error("配置文件缺少账号或密码");
        account = DecryptStr(data.at("Account").get<std::string>());
        password = DecryptStr(data.at("Password").get<std::string>());
        if (account.empty() || password.empty())
            throw std::runtime_error("无法解密账号或密码，请重新保存凭据并确认系统凭据授权");
    }

    bool ReadAutoAuthEnabled(const fs::path& configPath)
    {
        try { return Read(configPath).value("AutoAuth", true); }
        catch (const std::exception&) { return true; }
    }

    bool WriteAutoAuthEnabled(const fs::path& configPath, bool enabled, std::string& error)
    {
        try
        {
            Modify(configPath, false, [enabled](Json& data) { data["AutoAuth"] = enabled; });
            return true;
        }
        catch (const std::exception& e)
        {
            error = e.what();
            return false;
        }
    }
}
