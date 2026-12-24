#pragma once
#include <string>

namespace tv::updater::detail {

std::wstring selfExecutablePath();
std::wstring selfExecutableDir();
std::string toLowerAscii(std::string s);
bool isValidSha256Hex(const std::string& s);
bool pathsEquivalent(const std::wstring& a, const std::wstring& b);

} // namespace tv::updater::detail
