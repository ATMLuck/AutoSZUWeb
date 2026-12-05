// Linked only in the disposable offline rehearsal. The Release build always
// links src/update_http.cpp and has no runtime switch for alternate feeds.
#include "update_http.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <stdexcept>

namespace Update {
void Fetch(const std::string& url, std::ostream& out, size_t limit)
{
    if (const char* log = std::getenv("AUTOSZUWEB_FIXTURE_REQUEST_LOG"))
        std::ofstream(log, std::ios::app) << url << '\n';
    const std::filesystem::path feed = std::getenv("AUTOSZUWEB_FIXTURE_FEED");
    std::filesystem::path file;
    if (url == "https://api.github.com/repos/ATMLuck/AutoSZUWeb/releases/latest")
        file = feed/"release.json";
    else if (url.rfind("https://github.com/ATMLuck/AutoSZUWeb/releases/download/v",0) == 0)
        file = feed/url.substr(url.rfind('/')+1);
    else throw std::runtime_error("Unexpected fixture request");
    if (std::filesystem::file_size(file) > limit) throw std::runtime_error("Fixture exceeds download limit");
    std::ifstream in(file,std::ios::binary);
    out << in.rdbuf();
    if (!out) throw std::runtime_error("Fixture read failed");
}
}
