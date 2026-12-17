#pragma once

#include "cli.h"

namespace Commands
{
    int Run(const Cli::Parsed& parsed);
    int UsageError(bool json);
    bool Uninstall(std::string& error);
    void RefreshAutoStart();
}
