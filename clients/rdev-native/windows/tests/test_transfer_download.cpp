#include "TailHTTP.h"
#include "WinFs.h"
#include "transfer/Transfer.h"
#include "transfer/TransferInternal.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++gFailures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

std::wstring makeTempDir(const wchar_t* tag) {
    std::wstring base = tv::fs::join(
        tv::fs::tempDirectory(),
        std::wstring(L"tr-dl-test-") + tag + L"-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()));
    tv::fs::createDirectories(base);
    return base;
}

bool writeAllFile(const std::wstring& path, const std::string& content) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
    return ok && written == content.size();
}

void testOpenDownloadValidAndResponseStream() {
    std::wstring dir = makeTempDir(L"valid");
    std::wstring filePath = tv::fs::join(dir, L"文件 café.png");
    const std::string payload = "tailremote-download-payload-0123456789";
    CHECK(writeAllFile(filePath, payload));

    tv::Transfer transfer(dir);
    CHECK(!transfer.openDownload("").has_value());
    CHECK(!transfer.openDownload("nonexistent").has_value());

    auto opened = transfer.openDownload("known");
    CHECK(opened.has_value());
    if (opened) {
        CHECK(opened->handle != INVALID_HANDLE_VALUE);
        CHECK(opened->name == "文件 café.png");
        CHECK(opened->size == payload.size());

        tv::http::Response res;
        CHECK(res.file(opened->handle, "application/octet-stream"));
        CHECK(res.fileSize == payload.size());
        CHECK(res.provider != nullptr);
        std::string streamed;
        if (res.provider) {
            CHECK(res.provider([&](const char* data, size_t len) {
                streamed.append(data, len);
                return true;
            }));
        }
        CHECK(streamed == payload);
    }

    tv::fs::removeAll(dir);
}

void testOpenDownloadRejectsMissingDirAndSymlink() {
    std::wstring dir = makeTempDir(L"reject");
    std::wstring target = tv::fs::join(dir, L"文件 café.png");

    tv::Transfer transfer(dir);
    // Missing file
    CHECK(!transfer.openDownload("known").has_value());

    // Directory at registered path
    CHECK(CreateDirectoryW(target.c_str(), nullptr) != FALSE);
    CHECK(!transfer.openDownload("known").has_value());
    CHECK(RemoveDirectoryW(target.c_str()) != FALSE);

    // Symlink at registered path (when unprivileged symlink creation is allowed)
    std::wstring realFile = tv::fs::join(dir, L"real.txt");
    CHECK(writeAllFile(realFile, "secret"));
    if (CreateSymbolicLinkW(target.c_str(), realFile.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        CHECK(!transfer.openDownload("known").has_value());
        DeleteFileW(target.c_str());
    }

    // Invalid handles to TailHTTP::Response::file
    tv::http::Response res;
    CHECK(!res.file(INVALID_HANDLE_VALUE, "application/octet-stream"));
    CHECK(!res.file(static_cast<HANDLE>(nullptr), "application/octet-stream"));

    tv::fs::removeAll(dir);
}

void testParseClipboardFileLines() {
    using tv::transfer_detail::parseClipboardFileLines;

    const std::string raw =
        "C:\\Users\\lewis\\Desktop\\a.txt\r\n"
        "\n"
        "C:\\Users\\lewis\\Desktop\\文件 café.png\n"
        "bad\x01path.txt\n"
        "bad\x7Fpath.txt\n"
        "C:\\temp\\last.bin";

    auto parsed = parseClipboardFileLines(raw, 64);
    CHECK(parsed.size() == 3);
    if (parsed.size() == 3) {
        CHECK(parsed[0] == L"C:\\Users\\lewis\\Desktop\\a.txt");
        CHECK(parsed[1] == L"C:\\Users\\lewis\\Desktop\\文件 café.png");
        CHECK(parsed[2] == L"C:\\temp\\last.bin");
    }

    auto capped = parseClipboardFileLines(raw, 2);
    CHECK(capped.size() == 2);
}

void testUploadFilenameStripsBidiControlsAndPreservesUnicode() {
    std::wstring dir = makeTempDir(L"bidi");
    tv::Transfer transfer(dir);

    auto closeUpload = [](tv::Transfer::UploadFile& up) {
        if (up.handle != INVALID_HANDLE_VALUE) {
            CloseHandle(up.handle);
            up.handle = INVALID_HANDLE_VALUE;
        }
    };

    {
        tv::Transfer::UploadFile up{};
        std::string err;
        int status = 0;
        CHECK(transfer.createUploadFile("invoice_\xE2\x80\xAEgpj.exe", "downloads", up, &err, "", "", &status));
        CHECK(up.relativePath == "invoice_gpj.exe");
        closeUpload(up);
    }

    {
        tv::Transfer::UploadFile up{};
        std::string err;
        int status = 0;
        const std::string allBidi =
            "a\xD8\x9C\xE2\x80\x8E\xE2\x80\x8F"
            "\xE2\x80\xAA\xE2\x80\xAB\xE2\x80\xAC\xE2\x80\xAD\xE2\x80\xAE"
            "\xE2\x81\xA6\xE2\x81\xA7\xE2\x81\xA8\xE2\x81\xA9"
            "b.txt";
        CHECK(transfer.createUploadFile(allBidi, "downloads", up, &err, "", "", &status));
        CHECK(up.relativePath == "ab.txt");
        closeUpload(up);
    }

    {
        tv::Transfer::UploadFile up{};
        std::string err;
        int status = 0;
        CHECK(transfer.createUploadFile("测试_ملف.txt", "downloads", up, &err, "", "", &status));
        CHECK(up.relativePath == "测试_ملف.txt");
        closeUpload(up);
    }

    {
        tv::Transfer::UploadFile up{};
        std::string err;
        int status = 0;
        CHECK(transfer.createUploadFile("ignored.txt", "downloads", up, &err, "sub/invoice_\xE2\x80\xAEgpj.exe", "", &status));
        CHECK(up.relativePath == "sub/invoice_gpj.exe");
        closeUpload(up);
    }

    {
        tv::Transfer::UploadFile up{};
        std::string err;
        int status = 0;
        CHECK(!transfer.createUploadFile("ignored.txt", "downloads", up, &err, "sub/.\xE2\x80\xAE.", "", &status));
        CHECK(status == 400);
        closeUpload(up);
    }

    tv::fs::removeAll(dir);
}

} // namespace

int main() {
    testOpenDownloadValidAndResponseStream();
    testOpenDownloadRejectsMissingDirAndSymlink();
    testParseClipboardFileLines();
    testUploadFilenameStripsBidiControlsAndPreservesUnicode();
    if (gFailures > 0) {
        std::fprintf(stderr, "%d test(s) failed.\n", gFailures);
        return 1;
    }
    std::printf("All TransferDownload tests passed.\n");
    return 0;
}
