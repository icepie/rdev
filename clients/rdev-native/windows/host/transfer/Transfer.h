#pragma once
#include <windows.h>
#include "TransferPath.h"
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tv {
class Transfer {
public:
    static constexpr size_t kMaxClipboardTextBytes = 2 * 1024 * 1024;
    static constexpr size_t kMaxInlineClipboardBytes = 64 * 1024;

    struct DownloadEntry {
        std::wstring path;
        std::string name;
    };

    struct OpenedDownload {
        HANDLE handle = INVALID_HANDLE_VALUE;
        std::string name;
        uint64_t size = 0;
    };

    struct UploadFile {
        HANDLE handle = INVALID_HANDLE_VALUE;
        std::wstring path;
        std::string relativePath;
        std::wstring folderLeaseKey;
    };

    // A fixture directory isolates uploads and supplies a known download without clipboard writes.
    explicit Transfer(const std::wstring& fixtureDirectory = {});
    void syncSequence();
    std::string clipboardText() const;
    bool setClipboardText(const std::string& text, std::string* err = nullptr);
    bool setClipboardHtml(const std::string& html, const std::string& text = {}, std::string* err = nullptr);
    bool setClipboardFiles(const std::vector<std::string>& filenames, std::string* err = nullptr);
    bool registerProbedFolder(const std::string& utf8Path) const;
    void releaseProbedFolderLease(const std::wstring& leaseKey) const;
    bool createUploadFile(const std::string& rawFilename, const std::string& destination,
                          UploadFile& out, std::string* err = nullptr,
                          const std::string& rawRelativePath = {},
                          const std::string& transferId = {},
                          int* httpStatus = nullptr,
                          const std::string& rawDestinationPath = {}) const;
    bool createUploadDirectory(const std::string& rawFilename, const std::string& destination,
                               UploadFile& out, std::string* err = nullptr,
                               const std::string& rawRelativePath = {},
                               const std::string& transferId = {},
                               int* httpStatus = nullptr,
                               const std::string& rawDestinationPath = {}) const;
    std::optional<OpenedDownload> openDownload(const std::string& token) const;
    std::optional<std::vector<uint8_t>> pollClipboard();
    static int runReadClipboardFilesHelper();

private:
    struct ProbedFolderEntry {
        std::wstring key;
        uint64_t expiresAtMs = 0;
        int activeCount = 0;
    };

    bool validateFolderDestination(const std::string& rawDestinationPath, std::wstring& outCanonical,
                                   std::string* err, int* httpStatus,
                                   bool acquireLease = false, std::wstring* outLeaseKey = nullptr) const;
    bool createUploadEntry(bool isDirectory, const std::string& rawFilename, const std::string& destination,
                           UploadFile& out, std::string* err,
                           const std::string& rawRelativePath,
                           const std::string& transferId,
                           int* httpStatus,
                           const std::string& rawDestinationPath) const;

    std::optional<std::vector<uint8_t>> registerClipboardFiles(const std::vector<std::wstring>& paths);

    std::wstring fixtureDirectory_;
    mutable std::mutex clipboardMutex_;
    mutable std::mutex mutex_;
    mutable std::mutex dirReservationMutex_;
    mutable transfer_path::TopDirReservationTable dirReservations_;
    mutable std::mutex probedFoldersMutex_;
    mutable std::vector<ProbedFolderEntry> probedFolders_;
    DWORD lastSeq_ = 0;
    std::vector<std::pair<std::string, DownloadEntry>> downloads_;
};
}
