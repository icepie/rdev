#include "../host/transfer/TransferPath.h"
#include <cstdio>
#include <cstdlib>
#include <set>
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

void testValidTransferIds() {
    using namespace tv::transfer_path;
    CHECK(isValidTransferId("abc123"));
    CHECK(isValidTransferId("tr-1700000000_abCD"));
    CHECK(isValidTransferId(std::string(48, 'a')));

    CHECK(!isValidTransferId(""));
    CHECK(!isValidTransferId(std::string(49, 'a')));
    CHECK(!isValidTransferId("../escape"));
    CHECK(!isValidTransferId("a/b"));
    CHECK(!isValidTransferId("a\\b"));
    CHECK(!isValidTransferId("id.with.dot"));
    CHECK(!isValidTransferId("id with space"));
    CHECK(!isValidTransferId("id:colon"));
}

void testValidRelativePaths() {
    using namespace tv::transfer_path;

    auto simple = parseSafeRelativePath("photo.png");
    CHECK(simple.has_value());
    CHECK(simple->size() == 1 && (*simple)[0] == "photo.png");

    auto nested = parseSafeRelativePath("MyFolder/sub/file.txt");
    CHECK(nested.has_value());
    CHECK(nested->size() == 3);
    CHECK(joinPosixRelativePath(*nested) == "MyFolder/sub/file.txt");

    auto encoded = parseSafeRelativePath("My%20Folder/%E6%96%87%E6%A1%A3/caf%C3%A9.pdf");
    CHECK(encoded.has_value());
    CHECK(encoded->size() == 3);
    CHECK((*encoded)[0] == "My Folder");
    CHECK((*encoded)[1] == "\xE6\x96\x87\xE6\xA1\xA3");
    CHECK((*encoded)[2] == "caf\xC3\xA9.pdf");

    auto backslash = parseSafeRelativePath("dir\\sub\\a.bin", /*percentDecode=*/false);
    CHECK(backslash.has_value());
    CHECK(backslash->size() == 3);
    CHECK(joinPosixRelativePath(*backslash) == "dir/sub/a.bin");

    // Non-reserved names containing reserved prefixes
    CHECK(parseSafeRelativePath("console.log").has_value());
    CHECK(parseSafeRelativePath("COM10.txt").has_value());
    CHECK(parseSafeRelativePath("LPT0.txt").has_value());
    CHECK(parseSafeRelativePath("folder/null.json").has_value());

    // Exact max depth 32
    std::string depth32;
    for (int i = 0; i < 32; ++i) {
        if (i > 0) depth32 += '/';
        depth32 += 'a';
    }
    auto d32 = parseSafeRelativePath(depth32);
    CHECK(d32.has_value() && d32->size() == 32);
}

void testTraversalAndAbsoluteRejection() {
    using namespace tv::transfer_path;

    // Empty & whitespace
    CHECK(!parseSafeRelativePath("").has_value());
    CHECK(!parseSafeRelativePath("/").has_value());
    CHECK(!parseSafeRelativePath("\\").has_value());

    // Traversal
    CHECK(!parseSafeRelativePath("..").has_value());
    CHECK(!parseSafeRelativePath(".").has_value());
    CHECK(!parseSafeRelativePath("../secret.txt").has_value());
    CHECK(!parseSafeRelativePath("a/../b.txt").has_value());
    CHECK(!parseSafeRelativePath("a/./b.txt").has_value());
    CHECK(!parseSafeRelativePath("%2e%2e/secret.txt").has_value());
    CHECK(!parseSafeRelativePath("a/%2e%2e/b").has_value());
    CHECK(!parseSafeRelativePath("a\\..\\b").has_value());

    // Absolute & UNC & drive letters
    CHECK(!parseSafeRelativePath("/etc/passwd").has_value());
    CHECK(!parseSafeRelativePath("\\Windows\\System32\\cmd.exe").has_value());
    CHECK(!parseSafeRelativePath("C:\\Windows\\win.ini").has_value());
    CHECK(!parseSafeRelativePath("C:/Users/test.txt").has_value());
    CHECK(!parseSafeRelativePath("C:relative.txt").has_value());
    CHECK(!parseSafeRelativePath("\\\\server\\share\\file.txt").has_value());
    CHECK(!parseSafeRelativePath("file.txt:Zone.Identifier").has_value());

    // Empty segments / trailing slash
    CHECK(!parseSafeRelativePath("a//b.txt").has_value());
    CHECK(!parseSafeRelativePath("a/b/").has_value());
    CHECK(!parseSafeRelativePath("a/b\\").has_value());

    // Invalid percent-encoding
    CHECK(!parseSafeRelativePath("bad%2").has_value());
    CHECK(!parseSafeRelativePath("bad%ZZname").has_value());
}

void testWindowsReservedAndIllegalChars() {
    using namespace tv::transfer_path;

    // Reserved device names (case-insensitive, with or without extension)
    const char* reserved[] = {
        "CON", "con", "Con.txt", "PRN", "prn.log", "AUX", "NUL", "nul.tar.gz",
        "COM1", "com9.bin", "LPT1", "lpt9.pdf",
        "folder/CON/file.txt", "folder/sub/NUL.txt"
    };
    for (const char* name : reserved) {
        CHECK(!parseSafeRelativePath(name).has_value());
    }

    // Illegal Windows chars & control chars
    CHECK(!parseSafeRelativePath("a<b.txt").has_value());
    CHECK(!parseSafeRelativePath("a>b.txt").has_value());
    CHECK(!parseSafeRelativePath("a\"b.txt").has_value());
    CHECK(!parseSafeRelativePath("a|b.txt").has_value());
    CHECK(!parseSafeRelativePath("a?b.txt").has_value());
    CHECK(!parseSafeRelativePath("a*b.txt").has_value());
    CHECK(!parseSafeRelativePath("a%00b.txt").has_value());
    CHECK(!parseSafeRelativePath("a%0Ab.txt").has_value());
    CHECK(!parseSafeRelativePath("a%1Fb.txt").has_value());
    CHECK(!parseSafeRelativePath("a%7Fb.txt").has_value());

    // Trailing dot / trailing space
    CHECK(!parseSafeRelativePath("file.").has_value());
    CHECK(!parseSafeRelativePath("file ").has_value());
    CHECK(!parseSafeRelativePath("dir./file.txt").has_value());
    CHECK(!parseSafeRelativePath("dir /file.txt").has_value());

    // Depth > 32
    std::string depth33;
    for (int i = 0; i < 33; ++i) {
        if (i > 0) depth33 += '/';
        depth33 += 'a';
    }
    CHECK(!parseSafeRelativePath(depth33).has_value());

    // Path > 1024 bytes
    std::string tooLong = "dir/" + std::string(1025, 'x');
    CHECK(!parseSafeRelativePath(tooLong).has_value());
}

void testTopDirReservationTable() {
    using namespace tv::transfer_path;
    TopDirReservationTable table;
    std::set<std::string> existing{"Project"};

    auto tryCreate = [&](const std::string& cand) {
        if (existing.count(cand)) return DirReserveResult::Exists;
        existing.insert(cand);
        return DirReserveResult::Created;
    };

    // First drop of "Project" collides with pre-existing "Project" -> gets "Project (1)"
    auto r1 = table.resolveOrReserve("downloads", "tr-1", "Project", tryCreate);
    CHECK(r1.has_value() && *r1 == "Project (1)");

    // Second file in same drop ("tr-1") reuses "Project (1)" without creating "Project (2)"
    auto r1b = table.resolveOrReserve("downloads", "tr-1", "Project", tryCreate);
    CHECK(r1b.has_value() && *r1b == "Project (1)");
    CHECK(!existing.count("Project (2)"));

    // Second independent drop ("tr-2") gets "Project (2)"
    auto r2 = table.resolveOrReserve("downloads", "tr-2", "Project", tryCreate);
    CHECK(r2.has_value() && *r2 == "Project (2)");

    // Different destination ("desktop") is keyed independently
    std::set<std::string> desktopExisting;
    auto tryCreateDesktop = [&](const std::string& cand) {
        if (desktopExisting.count(cand)) return DirReserveResult::Exists;
        desktopExisting.insert(cand);
        return DirReserveResult::Created;
    };
    auto r3 = table.resolveOrReserve("desktop", "tr-1", "Project", tryCreateDesktop);
    CHECK(r3.has_value() && *r3 == "Project");

    // 250 concurrent top-level folders in a single drop all keep their reservations intact
    {
        TopDirReservationTable bulk;
        std::set<std::string> dirs;
        auto mk = [&](const std::string& cand) {
            if (dirs.count(cand)) return DirReserveResult::Exists;
            dirs.insert(cand);
            return DirReserveResult::Created;
        };
        for (int i = 0; i < 250; ++i) {
            auto folder = "Folder-" + std::to_string(i);
            auto r = bulk.resolveOrReserve("downloads", "big-drop", folder, mk);
            CHECK(r.has_value() && *r == folder);
        }
        CHECK(bulk.size() == 250);
        // Second wave of files across all 250 folders must reuse exact reservations (no " (1)")
        for (int i = 0; i < 250; ++i) {
            auto folder = "Folder-" + std::to_string(i);
            auto r = bulk.resolveOrReserve("downloads", "big-drop", folder, mk);
            CHECK(r.has_value() && *r == folder);
        }
        CHECK(dirs.size() == 250);
    }

    // LRU refresh keeps hot key alive across cap & TTL prunes stale entries
    {
        TopDirReservationTable lru;
        const auto t0 = TopDirReservationTable::Clock::now();
        auto alwaysCreate = [](const std::string&) { return DirReserveResult::Created; };

        auto hot = lru.resolveOrReserve("downloads", "hot-job", "Hot", alwaysCreate, t0);
        CHECK(hot.has_value() && *hot == "Hot");

        // Fill up to kMaxEntries - 1 more entries
        for (size_t i = 0; i < TopDirReservationTable::kMaxEntries - 1; ++i) {
            auto r = lru.resolveOrReserve("downloads", "fill-" + std::to_string(i), "F", alwaysCreate, t0);
            CHECK(r.has_value());
        }
        CHECK(lru.size() == TopDirReservationTable::kMaxEntries);

        // Touch hot key so it moves to MRU before adding one more entry
        int createCalls = 0;
        auto hotHit = lru.resolveOrReserve("downloads", "hot-job", "Hot", [&](const std::string&) {
            ++createCalls;
            return DirReserveResult::Created;
        }, t0 + std::chrono::minutes(10));
        CHECK(hotHit.has_value() && *hotHit == "Hot" && createCalls == 0);

        // Insert one more entry -> evicts oldest ("fill-0"), NOT "hot-job"
        auto extra = lru.resolveOrReserve("downloads", "extra", "E", alwaysCreate, t0 + std::chrono::minutes(10));
        CHECK(extra.has_value());
        CHECK(lru.size() == TopDirReservationTable::kMaxEntries);

        auto stillHot = lru.resolveOrReserve("downloads", "hot-job", "Hot", [&](const std::string&) {
            ++createCalls;
            return DirReserveResult::Created;
        }, t0 + std::chrono::minutes(15));
        CHECK(stillHot.has_value() && *stillHot == "Hot" && createCalls == 0);

        // Advance past 1-hour TTL -> all stale entries pruned
        auto afterTtl = lru.resolveOrReserve(
            "downloads", "fresh", "New", alwaysCreate, t0 + std::chrono::hours(2));
        CHECK(afterTtl.has_value() && lru.size() == 1);
    }
}

} // namespace

int main() {
    testValidTransferIds();
    testValidRelativePaths();
    testTraversalAndAbsoluteRejection();
    testWindowsReservedAndIllegalChars();
    testTopDirReservationTable();
    if (gFailures > 0) {
        std::fprintf(stderr, "%d test(s) failed.\n", gFailures);
        return 1;
    }
    std::printf("All TransferPath tests passed.\n");
    return 0;
}
