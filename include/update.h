#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <nlohmann/json_fwd.hpp>
#include "single_instance.h"

namespace Update {
namespace fs = std::filesystem;
fs::path Directory();
fs::path MaintenanceLock();
std::unique_ptr<Runtime::SingleInstanceGuard> WaitForMaintenance();
void Log(const std::string& message);
std::string Check();
nlohmann::json CheckDetails();
bool CheckAtStartup();
#ifdef __APPLE__
void ShowUpdateNotice(const std::string& tag);
#endif
#ifdef _WIN32
bool RecoverAtStartup();
int Apply(bool recover);
void ConfirmStartup();
bool TrialIsExpected();
std::string ReadSmall(const fs::path& path, size_t limit);
void WriteAtomic(const fs::path& path, const std::string& bytes);

namespace Platform {
std::string Name();
fs::path Target();
bool RouteStartup(bool explicitResident = false);
void StartHelper(bool recover);
void ArmRecovery(const fs::path& staged);
void DisarmRecovery();
void StartResident();
bool Trial(const std::function<bool()>& healthy);
void Stage(const fs::path& payload, const fs::path& staged, const std::string& version);
void Install(const fs::path& staged, const fs::path& backup);
void Restore(const fs::path& backup);
std::string InstalledVersion();
}
#endif
}
