#include "network.h"
bool NetworkCheck(int) { return true; }
bool ProbeTcpEndpoint(const std::string&, int, int) { return true; }
std::string GetLocalIp() { return "127.0.0.1"; }
