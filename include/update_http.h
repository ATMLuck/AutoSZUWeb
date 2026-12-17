#pragma once
#include <cstddef>
#include <iosfwd>
#include <string>

namespace Update {
void Fetch(const std::string& url, std::ostream& out, std::size_t limit);
}
