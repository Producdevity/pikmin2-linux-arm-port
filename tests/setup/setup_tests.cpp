#include "setup/fst.hpp"
#include "setup/prepare.hpp"
#include "setup/sha1.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <zstd.h>

using namespace pikmin2::setup;

namespace {
void require(bool value, const char* why) {
    if (!value) { std::fprintf(stderr, "setup: %s\n", why); std::exit(1); }
}
using Bytes = std::vector<std::uint8_t>;
void put32(Bytes& b, std::size_t at, std::uint32_t v) { for (unsigned i = 0; i < 4; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (24 - 8 * i)); }
void put64(Bytes& b, std::size_t at, std::uint64_t v) { put32(b, at, static_cast<std::uint32_t>(v >> 32)); put32(b, at + 4, static_cast<std::uint32_t>(v)); }
void append32(Bytes& b, std::uint32_t v) { b.resize(b.size() + 4); put32(b, b.size() - 4, v); }
void append(Bytes& b, const Bytes& more) { b.insert(b.end(), more.begin(), more.end()); }
std::array<std::uint8_t, 20> digest(const std::uint8_t* data, std::size_t size) { Sha1 h; h.update(data, size); return h.finish(); }
std::string hex(const Bytes& b) { Sha1 h; h.update(b.data(), b.size()); return h.hex(); }
void fill(Bytes& b, std::size_t at, std::size_t size, unsigned salt) {
    for (std::size_t i = 0; i < size; ++i) b[at + i] = static_cast<std::uint8_t>((i * 31 + salt) ^ (i >> 7));
}
Bytes read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}
void write_file(const std::string& path, const Bytes& bytes) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
bool exists(const std::string& path) { struct stat info {}; return ::lstat(path.c_str(), &info) == 0; }
bool is_directory(const std::string& path) { struct stat info {}; return ::stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode); }
Bytes zstd(const Bytes& data) {
    Bytes out(ZSTD_compressBound(data.size()));
    const auto size = ZSTD_compress(out.data(), out.size(), data.data(), data.size(), 3);
    require(!ZSTD_isError(size), "Zstandard compression");
    out.resize(size);
    return out;
}
template <class F> std::string failure(F&& f) {
    try { f(); } catch (const SetupError& e) { return e.what(); }
    return {};
}

void sha1_vectors() {
    Sha1 empty;
    require(empty.hex() == "da39a3ee5e6b4b0d3255bfef95601890afd80709", "SHA-1 of empty input");
    Sha1 abc;
    abc.update("abc", 3);
    require(abc.hex() == "a9993e364706816aba3e25717850c26c9cd0d89d", "SHA-1 of abc");
    Sha1 million;
    const std::string chunk(1000, 'a');
    for (unsigned i = 0; i < 1000; ++i) million.update(chunk.data(), 7), million.update(chunk.data() + 7, chunk.size() - 7);
    require(million.hex() == "34aa973cd4c4daa4f61eeb2bdbad27316534016f", "SHA-1 of a million a across splits");
}

void junk_offsets() {
    std::uint8_t seed[68];
    for (unsigned i = 0; i < 68; ++i) seed[i] = static_cast<std::uint8_t>(i * 7 + 1);
    JunkGenerator full(seed);
    Bytes stream(5000);
    full.generate(stream.data(), stream.size());
    JunkGenerator skipped(seed);
    skipped.skip(2085);
    Bytes tail(5000 - 2085);
    skipped.generate(tail.data(), tail.size());
    require(std::equal(tail.begin(), tail.end(), stream.begin() + 2085), "skipping matches generating, across a refill");
}

void zstd_bounds() {
    Bytes data(100000);
    fill(data, 0, data.size(), 5);
    const auto frame = zstd(data);
    const auto decoder = make_zstd_decompressor();
    require(decoder->decompress(frame.data(), frame.size(), data.size()) == data, "a frame that fills its bound exactly");
    require(failure([&] { decoder->decompress(frame.data(), frame.size(), data.size() - 1); }) ==
            "disc image data decompresses beyond its bound", "a frame larger than its bound");
    require(failure([&] { decoder->decompress(frame.data(), frame.size() - 8, data.size()); }) ==
            "disc image data is truncated (Zstandard)", "a cut frame");
}

// A small GameCube disc: header, bi2, apploader, main.dol, FST, then files
// that cross 32 KiB groups, a file followed by generated padding, zero areas
// and a file that ends at the end of the disc.
struct Disc {
    static constexpr std::uint32_t size = 0x5c000, dol_at = 0x4000, dol_size = 0x380, fst_at = 0x5000,
                                   junk_at = 0x30100, junk_end = 0x38000;
    struct File { const char* path; std::uint32_t offset, length; };
    static constexpr File files[] = {{"files/Data/Sub/zero.bin", 0, 0}, {"files/Data/b.arc", 0x10000, 0x9000},
                                     {"files/a.bin", 0x7ff0, 0x1234}, {"files/c.bin", 0x30000, 0x100},
                                     {"files/d.bin", 0x5a000, 0x2000}};
    Bytes bytes = Bytes(size);
    std::uint32_t fst_size = 0;
    std::uint8_t seed[68];
    std::string dol_digest;

    explicit Disc(const char* id = "GPVE01", std::uint8_t disc = 0, std::uint8_t revision = 0) {
        std::memcpy(bytes.data(), id, 6);
        bytes[6] = disc;
        bytes[7] = revision;
        put32(bytes, 0x1c, 0xc2339f3d);
        std::memcpy(bytes.data() + 0x20, "PIKMIN 2", 8);
        fill(bytes, 0x440, 0x2000, 9);
        std::memcpy(bytes.data() + 0x2440, "2004/02/02", 10);
        put32(bytes, 0x2450, 0x81200000); put32(bytes, 0x2454, 0x1000); put32(bytes, 0x2458, 0x200);
        fill(bytes, 0x2460, 0x1200, 11);
        // main.dol: one text and one data section after the 0x100-byte header.
        put32(bytes, dol_at, 0x100); put32(bytes, dol_at + 0x48, 0x80003100); put32(bytes, dol_at + 0x90, 0x200);
        put32(bytes, dol_at + 0x1c, 0x300); put32(bytes, dol_at + 0x64, 0x80400000); put32(bytes, dol_at + 0xac, 0x80);
        put32(bytes, dol_at + 0xe0, 0x80003100);
        fill(bytes, dol_at + 0x100, dol_size - 0x100, 13);
        // Root: Data/{Sub/zero.bin, b.arc}, Empty/, a.bin, c.bin, d.bin.
        const char names[] = "Data\0Sub\0zero.bin\0b.arc\0Empty\0a.bin\0c.bin\0d.bin";
        const std::uint32_t count = 9, strings = count * 12;
        Bytes fst(strings + sizeof names);
        const auto entry = [&](unsigned i, std::uint8_t type, std::uint32_t name, std::uint32_t a, std::uint32_t b) {
            put32(fst, i * 12, std::uint32_t{type} << 24 | name);
            put32(fst, i * 12 + 4, a);
            put32(fst, i * 12 + 8, b);
        };
        entry(0, 1, 0, 0, count);
        entry(1, 1, 0, 0, 5);
        entry(2, 1, 5, 1, 4);
        entry(3, 0, 9, files[0].offset, files[0].length);
        entry(4, 0, 18, files[1].offset, files[1].length);
        entry(5, 1, 24, 0, 6);
        entry(6, 0, 30, files[2].offset, files[2].length);
        entry(7, 0, 36, files[3].offset, files[3].length);
        entry(8, 0, 42, files[4].offset, files[4].length);
        std::memcpy(fst.data() + strings, names, sizeof names);
        fst_size = static_cast<std::uint32_t>(fst.size());
        put32(bytes, 0x420, dol_at); put32(bytes, 0x424, fst_at); put32(bytes, 0x428, fst_size); put32(bytes, 0x42c, fst_size);
        std::copy(fst.begin(), fst.end(), bytes.begin() + fst_at);
        for (unsigned i = 1; i < std::size(files); ++i) fill(bytes, files[i].offset, files[i].length, 20 + i);
        for (unsigned i = 0; i < 68; ++i) seed[i] = static_cast<std::uint8_t>(0xa5 ^ i);
        JunkGenerator junk(seed);
        junk.skip(junk_at % 0x8000);
        junk.generate(bytes.data() + junk_at, junk_end - junk_at);
        dol_digest = hex(dol());
    }
    Bytes span(std::uint32_t offset, std::uint32_t length) const { return Bytes(bytes.begin() + offset, bytes.begin() + offset + length); }
    Bytes dol() const { return span(dol_at, dol_size); }
    Manifest manifest() const {
        Manifest m{{"sys/boot.bin", hex(span(0, 0x440))}, {"sys/bi2.bin", hex(span(0x440, 0x2000))},
                   {"sys/apploader.img", hex(span(0x2440, 0x1220))}, {"sys/fst.bin", hex(span(fst_at, fst_size))},
                   {"sys/main.dol", hex(dol())}};
        for (const auto& file : files) m[file.path] = hex(span(file.offset, file.length));
        return m;
    }
    // Valid while this disc exists.
    SupportedDisc supported() const { return {"GPVE01", 0, 0, dol_digest.c_str()}; }
    std::string iso(const std::string& path, std::uint32_t cut = 0) const {
        write_file(path, Bytes(bytes.begin(), bytes.end() - cut));
        return path;
    }

    struct Wia {
        bool rvz = true, zstd = false, damage = false, wrong_size = false;
        std::uint32_t chunk = 0x8000, disc_type = 1;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> raws{{0x80, 0x40000}, {0x40000, size}};
    };
    // Groups alternate between Zstandard and stored when compressing; RVZ
    // groups holding the padding are packed and all-zero groups are empty.
    std::string wia(const std::string& path, const Wia& o) const {
        Bytes file(0x200), groups, raws;
        std::uint32_t group_count = 0;
        const auto group = [&](const Bytes& stored, std::uint32_t size_field, std::uint32_t packed) {
            while (file.size() % 4) file.push_back(0);
            append32(groups, static_cast<std::uint32_t>(file.size() / 4));
            append32(groups, size_field);
            if (o.rvz) append32(groups, packed);
            append(file, stored);
            ++group_count;
        };
        for (const auto& [start, end] : o.raws) {
            const auto first = group_count;
            for (std::uint32_t at = start & ~0x7fffu; at < end; at += o.chunk) {
                const auto stop = std::min(at + o.chunk, end);
                auto data = span(at, stop - at);
                if (o.rvz && std::all_of(data.begin(), data.end(), [](std::uint8_t b) { return b == 0; })) {
                    group({}, 0, 0);
                    continue;
                }
                std::uint32_t packed = 0;
                if (o.rvz && at < junk_end && stop > junk_at) {
                    Bytes runs;
                    const auto run = [&](std::uint32_t from, std::uint32_t to) {
                        if (from >= to) return;
                        append32(runs, to - from);
                        append(runs, span(from, to - from));
                    };
                    run(at, std::max(at, junk_at));
                    append32(runs, 0x80000000u | (std::min(stop, junk_end) - std::max(at, junk_at)));
                    runs.insert(runs.end(), seed, seed + 68);
                    run(std::min(stop, junk_end), stop);
                    data = runs;
                    packed = static_cast<std::uint32_t>(data.size());
                }
                if (o.zstd && (packed || group_count % 2 == 0)) {
                    data = zstd(data);
                    group(data, static_cast<std::uint32_t>(data.size()) | 0x80000000u, packed);
                } else {
                    group(data, static_cast<std::uint32_t>(data.size()), packed);
                }
            }
            raws.resize(raws.size() + 0x18);
            put64(raws, raws.size() - 0x18, start); put64(raws, raws.size() - 0x10, end - start);
            put32(raws, raws.size() - 8, first); put32(raws, raws.size() - 4, group_count - first);
        }
        const auto table = [&](const Bytes& bytes) {
            while (file.size() % 4) file.push_back(0);
            const std::pair<std::uint64_t, Bytes> placed{file.size(), o.zstd ? zstd(bytes) : bytes};
            append(file, placed.second);
            return placed;
        };
        const auto raw_table = table(raws), group_table = table(groups);
        const std::size_t d = 0x48;
        put32(file, d, o.disc_type); put32(file, d + 4, o.zstd ? 5 : 0); put32(file, d + 0x0c, o.chunk);
        std::copy(bytes.begin(), bytes.begin() + 0x80, file.begin() + d + 0x10);
        put32(file, d + 0x94, 0x30);
        const auto parts_hash = digest(file.data(), 0);
        std::copy(parts_hash.begin(), parts_hash.end(), file.begin() + d + 0xa0);
        put32(file, d + 0xb4, static_cast<std::uint32_t>(o.raws.size())); put64(file, d + 0xb8, raw_table.first);
        put32(file, d + 0xc0, static_cast<std::uint32_t>(raw_table.second.size()));
        put32(file, d + 0xc4, group_count); put64(file, d + 0xc8, group_table.first);
        put32(file, d + 0xd0, static_cast<std::uint32_t>(group_table.second.size()));
        std::memcpy(file.data(), o.rvz ? "RVZ\x01" : "WIA\x01", 4);
        put32(file, 4, 0x01000000); put32(file, 8, o.rvz ? 0x00030000 : 0x00090000); put32(file, 0x0c, 0xdc);
        const auto disc_hash = digest(file.data() + d, 0xdc);
        std::copy(disc_hash.begin(), disc_hash.end(), file.begin() + 0x10);
        put64(file, 0x24, size); put64(file, 0x2c, file.size() + (o.wrong_size ? 1 : 0));
        const auto head_hash = digest(file.data(), 0x34);
        std::copy(head_hash.begin(), head_hash.end(), file.begin() + 0x34);
        if (o.damage) file[0x30] ^= 1;
        write_file(path, file);
        return path;
    }
};

void image_search(const std::string& dir) {
    const auto folder = dir + "/gamefiles";
    const auto touch = [&](const char* name) { std::ofstream(folder + "/" + name) << "x"; };
    require(failure([&] { find_disc_image(folder); }) == folder + " is missing", "a missing folder is named");
    require(::mkdir(folder.c_str(), 0755) == 0, "gamefiles folder");
    touch("README.txt");
    touch("._game.rvz");
    const auto ask = "copy your Pikmin 2 (USA) disc image (RVZ, WIA, ISO or GCM) to " + folder;
    require(failure([&] { find_disc_image(folder); }) == ask + ", then launch the game again", "the README and hidden files don't count");
    touch("Pikmin 2.7z");
    require(failure([&] { find_disc_image(folder); }) == ask + "; Pikmin 2.7z is not a disc image", "an archive is named");
    require(::mkdir((folder + "/Pikmin 2").c_str(), 0755) == 0, "subfolder");
    require(failure([&] { find_disc_image(folder); }) == ask + "; Pikmin 2.7z is not a disc image", "the first entry is reported");
    touch("Pikmin 2.nkit.iso");
    require(failure([&] { find_disc_image(folder); }) == "Pikmin 2.nkit.iso: only RVZ, WIA, ISO or GCM disc images are supported",
            "NKit named");
    touch("Pikmin 2.GCM");
    require(find_disc_image(folder) == folder + "/Pikmin 2.GCM", "extensions ignore case and win over other formats");
    touch("Pikmin 2.rvz");
    require(failure([&] { find_disc_image(folder); }) == "put only one disc image in " + folder, "two images rejected");
}

void formats(const std::string& dir) {
    const Disc disc;
    const auto manifest = disc.manifest();
    const auto supported = disc.supported();
    Disc::Wia rvz, packed_zstd, wia;
    packed_zstd.zstd = true;
    packed_zstd.chunk = 0x10000;
    packed_zstd.raws = {{0x80, Disc::size}};
    wia.rvz = false;
    wia.chunk = 0x200000;
    wia.raws = {{0x80, Disc::size}};
    const std::string images[] = {disc.wia(dir + "/small.rvz", rvz), disc.wia(dir + "/zstd.rvz", packed_zstd),
                                  disc.wia(dir + "/plain.wia", wia), disc.iso(dir + "/game.iso")};
    unsigned n = 0;
    for (const auto& path : images) {
        const auto image = open_disc_image(path, make_zstd_decompressor());
        require(image->size() == Disc::size, "disc size");
        Bytes all(Disc::size);
        image->read(0, all.data(), all.size());
        require(all == disc.bytes, "whole disc decodes across raw entries, groups, packing and Zstandard");
        Bytes cross(0x100);
        image->read(0x3ff80, cross.data(), cross.size());
        require(cross == disc.span(0x3ff80, 0x100), "read across raw data entries");

        const auto work = dir + "/work" + std::to_string(n++);
        std::uint64_t reported = 0, expected_total = 0;
        const auto game = extract_game(*image, work, &manifest, [&](std::uint64_t done, std::uint64_t total) {
            reported = done;
            expected_total = total;
        }, supported);
        require(game.files == 5 && game.bytes == 0x9000 + 0x1234 + 0x100 + 0x2000, "file count and size");
        require(reported == expected_total && reported == game.bytes + 0x440 + 0x2000 + 0x1220 + disc.fst_size + Disc::dol_size,
                "progress covers system and game files");
        for (const auto& file : Disc::files)
            require(read_file(work + "/gamedata/" + file.path) == disc.span(file.offset, file.length), "file extracted");
        require(exists(work + "/gamedata/files/Data/Sub/zero.bin"), "empty file written");
        require(is_directory(work + "/gamedata/files/Empty"), "empty directory written");
        require(read_file(work + "/gamedata/sys/main.dol") == disc.dol(), "main.dol written");
        require(read_file(work + "/gamedata/sys/apploader.img") == disc.span(0x2440, 0x1220), "apploader written");
    }
}

void checks(const std::string& dir) {
    const Disc disc;
    const auto supported = disc.supported();
    const auto iso = disc.iso(dir + "/checks.iso");
    auto manifest = disc.manifest();
    {
        IsoImage image(iso);
        const SupportedDisc other{"GPVE01", 0, 0, "0000000000000000000000000000000000000000"};
        require(failure([&] { extract_game(image, dir + "/unknown-dol", &manifest, {}, other); }) ==
                    "main.dol of GPVE01 revision 0 is not the supported release (SHA-1 " + hex(disc.dol()) + ")",
                "an unknown main.dol is named");
        require(!exists(dir + "/unknown-dol"), "main.dol is checked before anything is written");
    }
    const std::pair<Disc, const char*> wrong[] = {
        {Disc("GPVP01"), "this is not Pikmin 2 (USA): found GPVP01 revision 0"},
        {Disc("GPVE01", 0, 1), "this is not Pikmin 2 (USA): found GPVE01 revision 1"},
        {Disc("GPVE01", 1, 0), "this is not Pikmin 2 (USA): found GPVE01 disc 2 revision 0"},
        {Disc("RMGE01"), "this is not Pikmin 2 (USA): found RMGE01 revision 0"},
    };
    for (const auto& [other, message] : wrong) {
        IsoImage image(other.iso(dir + "/other.iso"));
        require(failure([&] { extract_game(image, dir + "/other", nullptr, {}, supported); }) == message, "other discs named");
    }
    {
        Disc wii;
        put32(wii.bytes, 0x1c, 0);
        put32(wii.bytes, 0x18, 0x5d1c9ea3);
        IsoImage image(wii.iso(dir + "/wii.iso"));
        require(failure([&] { extract_game(image, dir + "/wii", nullptr, {}, supported); }) ==
                "this is a Wii disc image, not Pikmin 2 (USA)", "Wii disc rejected");
        put32(wii.bytes, 0x18, 0);
        IsoImage other(wii.iso(dir + "/data.iso"));
        require(failure([&] { extract_game(other, dir + "/wii", nullptr, {}, supported); }) == "not a GameCube disc image",
                "non-disc data rejected");
    }
    {
        IsoImage cut(disc.iso(dir + "/cut.iso", 0x1000));
        require(failure([&] { extract_game(cut, dir + "/cut", nullptr, {}, supported); }) ==
                "the disc image is incomplete: files/d.bin lies past its end", "a short image is rejected");
        require(!exists(dir + "/cut"), "a short image is rejected before anything is written");
    }

    manifest["files/a.bin"] = std::string(40, '0');
    {
        IsoImage image(iso);
        require(failure([&] { extract_game(image, dir + "/mismatch", &manifest, {}, supported); }) ==
                "extracted file does not match the reference: files/a.bin", "manifest mismatch rejected");
    }
    manifest = disc.manifest();
    manifest.erase("files/c.bin");
    {
        IsoImage image(iso);
        require(failure([&] { extract_game(image, dir + "/unlisted", &manifest, {}, supported); }) ==
                "extracted file does not match the reference: files/c.bin", "an unlisted file rejected");
    }
    manifest = disc.manifest();
    manifest["files/missing.bin"] = std::string(40, '0');
    {
        IsoImage image(iso);
        require(failure([&] { extract_game(image, dir + "/missing", &manifest, {}, supported); }) ==
                "disc image lacks files listed in the reference", "a missing file rejected");
    }

    Disc::Wia options;
    options.damage = true;
    require(failure([&] { WiaImage(disc.wia(dir + "/damaged.rvz", options), nullptr); }) == "disc image header is damaged",
            "damaged header rejected");
    options = {};
    options.wrong_size = true;
    require(failure([&] { WiaImage(disc.wia(dir + "/short.rvz", options), nullptr); }) ==
            "disc image size fields are inconsistent (incomplete copy?)", "incomplete copy rejected");
    options = {};
    options.disc_type = 2;
    require(failure([&] { WiaImage(disc.wia(dir + "/wii.rvz", options), nullptr); }) == "not a GameCube disc image",
            "Wii RVZ rejected");
    options = {};
    options.zstd = true;
    require(failure([&] { WiaImage(disc.wia(dir + "/zstd-only.rvz", options), nullptr); }) ==
            "this build cannot decompress Zstandard", "Zstandard needs a decoder");
    require(failure([&] { open_disc_image(iso + ".missing", nullptr); }) == "cannot open the disc image", "missing image");

    {
        Disc unsafe;
        std::memcpy(unsafe.bytes.data() + Disc::fst_at + 9 * 12 + 42, "..\0\0\0", 5);
        IsoImage image(unsafe.iso(dir + "/unsafe.iso"));
        require(failure([&] { extract_game(image, dir + "/unsafe", nullptr, {}, supported); }) ==
                "unsafe name in the game file table", "a parent-directory name is rejected");
        std::memcpy(unsafe.bytes.data() + Disc::fst_at + 9 * 12 + 24, "A.bin", 5);
        std::memcpy(unsafe.bytes.data() + Disc::fst_at + 9 * 12 + 42, "d.bin", 5);
        IsoImage folded(unsafe.iso(dir + "/folded.iso"));
        require(failure([&] { extract_game(folded, dir + "/folded", nullptr, {}, supported); }) ==
                "game file table repeats the name a.bin", "names that differ only in case are rejected");
    }
    {
        // c.bin renamed to Shift-JIS "ソ" (0x83 0x5C) followed by "bin".
        Disc japanese;
        std::memcpy(japanese.bytes.data() + Disc::fst_at + 9 * 12 + 36, "\x83\x5c" "bin", 5);
        IsoImage image(japanese.iso(dir + "/japanese.iso"));
        extract_game(image, dir + "/japanese", nullptr, {}, supported);
        require(read_file(dir + "/japanese/gamedata/files/%83%5Cbin") == japanese.span(0x30000, 0x100),
                "a Shift-JIS name is written escaped");
    }
    require(failure([&] { parse_manifest("not a manifest\n"); }) == "damaged file manifest", "manifest syntax checked");
}

void host_names() {
    require(host_name("gameConfig.ini") == "gameConfig.ini", "ASCII names are kept");
    require(host_name("\x83v\x83\x8d\x83_\x83N\x83ggameConfig.ini") == "%83v%83%8D%83_%83N%83ggameConfig.ini",
            "Shift-JIS bytes are escaped");
    require(host_name("100%.txt") == "100%25.txt" && host_name("a:b*c?\"<>|\\") == "a%3Ab%2Ac%3F%22%3C%3E%7C%5C",
            "the escape and characters FAT forbids are escaped");
    require(host_name("name.") == "name%2E" && host_name("name ") == "name%20" && host_name("a b.c") == "a b.c",
            "a final dot or space is escaped");
    require(host_name(std::string("\x01\x7f", 2)) == "%01%7F", "control bytes are escaped");
}

void install(const std::string& dir) {
    const Disc disc;
    const auto supported = disc.supported();
    const auto manifest = disc.manifest();
    const auto port = dir + "/port";
    require(::mkdir(port.c_str(), 0755) == 0 && ::mkdir((port + "/gamedata").c_str(), 0755) == 0, "port folder");
    write_file(port + "/gamedata/stale.bin", {1, 2, 3});
    require(!is_prepared(port, supported), "an unmarked folder is not prepared");
    IsoImage image(disc.iso(dir + "/install.iso"));
    install_game(image, port, &manifest, {}, supported);
    require(is_prepared(port, supported), "installed data is marked");
    require(read_file(port + "/gamedata/.prepared") == Bytes{'G', 'P', 'V', 'E', '0', '1', ' ', 'r', 'e', 'v', 'i', 's', 'i', 'o', 'n',
                                                             ' ', '0', ',', ' ', 's', 'e', 't', 'u', 'p', ' ', '1', '\n'},
            "marker text");
    require(!exists(port + "/gamedata/stale.bin") && !exists(port + "/.setup-work") && !exists(port + "/.setup-old-gamedata"),
            "the old folder and staging are removed");
    require(read_file(port + "/gamedata/files/d.bin") == disc.span(0x5a000, 0x2000), "installed file");

    auto wrong = manifest;
    wrong["files/d.bin"] = std::string(40, '0');
    require(::remove((port + "/gamedata/.prepared").c_str()) == 0, "unmark");
    require(failure([&] { install_game(image, port, &wrong, {}, supported); }) ==
            "extracted file does not match the reference: files/d.bin", "failed install reported");
    require(!exists(port + "/.setup-work"), "a failed install removes its partial output");
    require(read_file(port + "/gamedata/files/d.bin") == disc.span(0x5a000, 0x2000), "a failed install keeps the previous data");

    require(std::strlen(pikmin2_usa.dol_sha1) == 40 && std::string(pikmin2_usa.dol_sha1) == PIKMIN2_GPVE01_DOL_SHA1 &&
            !std::strcmp(pikmin2_usa.id, "GPVE01") && pikmin2_usa.disc == 0 && pikmin2_usa.revision == 0,
            "the supported disc comes from the decomp");
    require(prepared_marker() == "GPVE01 revision 0, setup 1\n", "default marker");
}
}

int main() {
    sha1_vectors();
    junk_offsets();
    zstd_bounds();
    host_names();
    char dir[] = "/tmp/pikmin2-setup-XXXXXX";
    require(::mkdtemp(dir) != nullptr, "temporary directory");
    formats(dir);
    checks(dir);
    install(dir);
    image_search(dir);
    std::string cleanup = std::string("rm -rf '") + dir + "'";
    std::system(cleanup.c_str());
    std::puts("setup tests passed");
    return 0;
}
