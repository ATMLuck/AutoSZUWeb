// Synthetic campus connectivity for the offline Windows upgrade rehearsal.
#include "web.h"
#include <chrono>
#include <thread>

bool Login(const std::string&, const std::string&) { return true; }
bool Login(const std::string&, const std::string&, std::string& message)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    message = "宿舍区认证成功";
    return true;
}
