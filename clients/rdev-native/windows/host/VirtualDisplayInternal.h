#pragma once
#include <windows.h>
#include <string>
#include <vector>

namespace tv::vdd::detail {
bool runHiddenProcess(const std::wstring& exe, const std::wstring& cmdLine, DWORD timeoutMs, DWORD* exitCodeOut = nullptr);
bool extractAndVerifyDriverZip(const std::wstring& zipPath,
                               const std::wstring& extractDir,
                               std::wstring& driverDirOut,
                               std::string& errorOut,
                               std::string& detailOut);
int runInstallVddDetailed(const std::vector<std::wstring>& args, std::string* detailOut);
} // namespace tv::vdd::detail
