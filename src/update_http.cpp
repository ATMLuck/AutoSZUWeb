#include "update_http.h"
#include "build_version.h"
#include <curl/curl.h>
#include <memory>
#include <ostream>
#include <stdexcept>

namespace Update {
struct Sink {
    std::ostream& out;
    size_t remaining;
};
size_t Receive(char* data, size_t size, size_t count, void* opaque)
{
    auto& sink = *static_cast<Sink*>(opaque);
    if (size && count > sink.remaining / size) return 0;
    const size_t n = size*count;
    if (!sink.out.write(data, n)) return 0;
    sink.remaining -= n;
    return n;
}
void Fetch(const std::string& url, std::ostream& out, size_t limit)
{
    static const bool initialized = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!initialized || !curl) throw std::runtime_error("无法初始化更新网络连接");
    auto* c = curl.get();
    Sink sink{out,limit};
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    const std::string agent = std::string("AutoSZUWeb/")+Build::Version;
    curl_easy_setopt(c, CURLOPT_USERAGENT, agent.c_str());
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, limit > 1024*1024 ? 300L : 30L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef _WIN32
    curl_easy_setopt(c, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_NATIVE_CA));
#elif defined(__APPLE__)
    curl_easy_setopt(c, CURLOPT_CAINFO, "/etc/ssl/cert.pem");
#endif
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, Receive);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
    auto code = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (code != CURLE_OK || status != 200)
        throw std::runtime_error("GitHub HTTP "+std::to_string(status)+" / "+curl_easy_strerror(code));
}
}
