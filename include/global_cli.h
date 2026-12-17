#pragma once

#include <nlohmann/json_fwd.hpp>
#include <functional>
#include <optional>

namespace GlobalCli
{
    using Json = nlohmann::json;
    Json Status();
    Json SetEnabled(std::optional<bool> enabled);
    void Remove();

    // A null preference queries without changing platform state.
    Json PlatformEntry(std::optional<bool> enabled, Json& state, const std::function<void()>& save);
}
