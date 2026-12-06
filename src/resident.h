#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>

namespace Resident
{
    std::optional<bool> Running();
    bool Ready();
    void ClearStaleReadiness();
    void Start();
    void Stop(); // caller owns the maintenance lock

    class Control
    {
    public:
        Control();
        ~Control();
        Control(const Control&) = delete;
        Control& operator=(const Control&) = delete;
        bool ShouldStop() const;
        void Wait(std::chrono::milliseconds interval) const;
    private:
        std::filesystem::path directory_;
        std::string token_;
    };
}
