// DVD path resolution follows the SDK's DVDConvertPathToEntrynum rules.
#include "platform/dvd.hpp"

#include "Dolphin/dvd.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include <ftw.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

int failures = 0;

void expect_entry(const char* path, s32 expected) {
    std::string copy = path;
    const s32 entry = DVDConvertPathToEntrynum(copy.data());
    if (entry != expected) {
        std::printf("FAIL: \"%s\" resolved to %d, expected %d\n", path, int(entry), int(expected));
        ++failures;
    }
}

struct Record {
    bool directory;
    const char* name;
    std::uint32_t parent_or_offset, next_or_length;
};

// 0 /            4 /dir/Sub/
// 1 /b.bin       5 /dir/Sub/deep.bin
// 2 /dir/        6 /c.szs
// 3 /dir/x.bin
std::vector<std::uint8_t> table() {
    const Record records[] = {
        {true, "", 0, 7}, {false, "b.bin", 0x1000, 4}, {true, "dir", 0, 6}, {false, "x.bin", 0x2000, 4},
        {true, "Sub", 2, 6}, {false, "deep.bin", 0x3000, 4}, {false, "c.szs", 0x4000, 4},
    };
    std::vector<std::uint8_t> fst(sizeof records / sizeof *records * 12);
    std::string names;
    auto put = [&](std::size_t at, std::uint32_t value) {
        for (int i = 0; i < 4; ++i) fst[at + i] = std::uint8_t(value >> (24 - 8 * i));
    };
    for (std::size_t i = 0; i < sizeof records / sizeof *records; ++i) {
        const std::uint32_t name_offset = i ? std::uint32_t(names.size()) : 0;
        if (i) names += std::string(records[i].name) + '\0';
        put(i * 12, (records[i].directory ? 0x01000000u : 0u) | name_offset);
        put(i * 12 + 4, records[i].parent_or_offset);
        put(i * 12 + 8, records[i].next_or_length);
    }
    fst.insert(fst.end(), names.begin(), names.end());
    return fst;
}

int remove_entry(const char* path, const struct stat*, int, struct FTW*) { return std::remove(path); }

}

int main() {
    const char* tmp = std::getenv("TMPDIR");
    std::string root = std::string(tmp && *tmp ? tmp : "/tmp") + "/p2-dvd-XXXXXX";
    if (!mkdtemp(root.data()) || mkdir((root + "/sys").c_str(), 0755) != 0) {
        std::perror("temporary disc folder");
        return 1;
    }
    {
        const auto fst = table();
        std::ofstream(root + "/sys/fst.bin", std::ios::binary).write(reinterpret_cast<const char*>(fst.data()), std::streamsize(fst.size()));
    }
    p2::platform::initialize_dvd(root);

    expect_entry("/b.bin", 1);
    expect_entry("b.bin", 1);
    expect_entry("/dir/x.bin", 3);
    expect_entry("/DIR/X.BIN", 3);
    expect_entry("/dir/sub/deep.bin", 5);
    expect_entry("/dir/sub/", 4);
    expect_entry("/dir", 2);
    expect_entry("/", 0);
    expect_entry("", 0);
    // Every '/' restarts at the root: the game builds "dir//full/path" names.
    expect_entry("/dir//b.bin", 1);
    expect_entry("/dir/Sub///dir/x.bin", 3);
    expect_entry("/dir/../c.szs", 6);
    expect_entry("/dir/./x.bin", 3);
    expect_entry("/dir/sub/..", 2);
    expect_entry("/dir/.", 2);
    // A component followed by '/' names a directory.
    expect_entry("/dir/x.bin/", -1);
    expect_entry("/b.bin/x", -1);
    expect_entry("/missing", -1);
    expect_entry("/dir/b.bin", -1);
    expect_entry("/b.bi", -1);

    char dir[] = "/dir";
    if (!DVDChangeDir(dir)) {
        std::printf("FAIL: DVDChangeDir(/dir)\n");
        ++failures;
    }
    expect_entry("x.bin", 3);
    expect_entry("Sub/deep.bin", 5);
    expect_entry("..", 0);
    expect_entry("../b.bin", 1);
    expect_entry("/b.bin", 1);

    nftw(root.c_str(), remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    std::printf("%s\n", failures ? "dvd: failures" : "dvd: ok");
    return failures ? 1 : 0;
}
