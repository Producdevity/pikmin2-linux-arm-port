#include "setup/prepare.hpp"
#include "setup/fst.hpp"
#include "setup/sha1.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <ftw.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

#ifndef PIKMIN2_GPVE01_DOL_SHA1
#error "PIKMIN2_GPVE01_DOL_SHA1 must name the decomp's main.dol SHA-1"
#endif

namespace pikmin2::setup {

const SupportedDisc pikmin2_usa{"GPVE01", 0, 0, PIKMIN2_GPVE01_DOL_SHA1};

namespace {
constexpr std::size_t copy_block = 1 << 20;
constexpr std::uint32_t gamecube_magic = 0xc2339f3d, wii_magic = 0x5d1c9ea3;
constexpr std::uint64_t boot_size = 0x440, bi2_size = 0x2000, apploader_at = 0x2440;

std::uint32_t be32(const std::uint8_t* p) {
    return std::uint32_t{p[0]} << 24 | std::uint32_t{p[1]} << 16 | std::uint32_t{p[2]} << 8 | p[3];
}
bool exists(const std::string& path) { struct stat info {}; return ::lstat(path.c_str(), &info) == 0; }
void make_directory(const std::string& path) {
    if (::mkdir(path.c_str(), 0755)) throw SetupError("cannot create " + path + ": " + std::strerror(errno));
}
void remove_tree(const std::string& path) {
    if (!exists(path)) return;
    const auto removed = ::nftw(path.c_str(), [](const char* name, const struct stat*, int, struct FTW*) {
        return ::remove(name);
    }, 16, FTW_DEPTH | FTW_PHYS);
    if (removed) throw SetupError("cannot remove " + path);
}
class Output {
public:
    explicit Output(const std::string& path) : path_(path), fd_(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644)) {
        if (fd_ < 0) throw SetupError("cannot create " + path + ": " + std::strerror(errno));
    }
    ~Output() { if (fd_ >= 0) ::close(fd_); }
    void write(const std::uint8_t* data, std::size_t size) {
        hash_.update(data, size);
        while (size) {
            const auto count = ::write(fd_, data, size);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw SetupError("cannot write " + path_ + " (is the card full?)");
            data += count; size -= static_cast<std::size_t>(count);
        }
    }
    std::string close() {
        const auto fd = fd_;
        fd_ = -1;
        if (::close(fd)) throw SetupError("cannot finish writing " + path_);
        return hash_.hex();
    }
private:
    std::string path_;
    int fd_;
    Sha1 hash_;
};
std::string lower(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}
bool ends_with(const std::string& text, const char* suffix) {
    const auto n = std::strlen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}
std::string describe(const std::uint8_t* boot) {
    std::string id;
    for (unsigned i = 0; i < 6; ++i) id += boot[i] >= 0x20 && boot[i] < 0x7f ? static_cast<char>(boot[i]) : '?';
    return id + (boot[6] ? " disc " + std::to_string(boot[6] + 1) : std::string()) + " revision " + std::to_string(boot[7]);
}
// A span of the disc that becomes one output file.
struct Span {
    std::string path;
    std::uint64_t offset = 0, size = 0;
    bool directory = false;
};
}

std::string find_disc_image(const std::string& directory) {
    DIR* dir = ::opendir(directory.c_str());
    if (!dir) throw SetupError(directory + " is missing");
    std::vector<std::string> supported, other, unknown;
    while (const auto* entry = ::readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.empty() || name[0] == '.' || name == "README.txt") continue;
        const auto path = directory + "/" + name;
        struct stat info {};
        if (::stat(path.c_str(), &info)) continue;
        const auto key = lower(name);
        if (S_ISDIR(info.st_mode)) unknown.push_back(name + "/");
        else if (!S_ISREG(info.st_mode)) continue;
        else if (ends_with(key, ".nkit.iso") || ends_with(key, ".nkit.gcz") || ends_with(key, ".ciso") ||
                 ends_with(key, ".gcz") || ends_with(key, ".wbfs") || ends_with(key, ".tgc"))
            other.push_back(name);
        else if (ends_with(key, ".rvz") || ends_with(key, ".wia") || ends_with(key, ".iso") || ends_with(key, ".gcm"))
            supported.push_back(path);
        else unknown.push_back(name);
    }
    ::closedir(dir);
    if (supported.size() > 1) throw SetupError("put only one disc image in " + directory);
    if (supported.empty() && !other.empty())
        throw SetupError(other.front() + ": only RVZ, WIA, ISO or GCM disc images are supported");
    if (supported.empty()) {
        std::sort(unknown.begin(), unknown.end());
        throw SetupError("copy your Pikmin 2 (USA) disc image (RVZ, WIA, ISO or GCM) to " + directory +
                         (unknown.empty() ? std::string(", then launch the game again") : "; " + unknown.front() + " is not a disc image"));
    }
    return supported.front();
}

Manifest parse_manifest(const std::string& text) {
    Manifest manifest;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.empty()) continue;
        if (line.size() < 43 || line[40] != ' ' || line[41] != ' ' ||
            !std::all_of(line.begin(), line.begin() + 40, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
            throw SetupError("damaged file manifest");
        if (!manifest.emplace(line.substr(42), line.substr(0, 40)).second) throw SetupError("duplicate file manifest entry");
    }
    return manifest;
}

std::string prepared_marker(const SupportedDisc& disc) {
    return std::string(disc.id) + " revision " + std::to_string(disc.revision) + ", setup 1\n";
}

bool is_prepared(const std::string& port, const SupportedDisc& disc) {
    std::ifstream in(port + "/gamedata/.prepared", std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return in && text.str() == prepared_marker(disc);
}

PreparedGame extract_game(DiscImage& image, const std::string& work, const Manifest* manifest, const Progress& progress,
                          const SupportedDisc& disc) {
    std::uint8_t boot[boot_size];
    image.read(0, boot, sizeof boot);
    if (be32(boot + 0x1c) != gamecube_magic)
        throw SetupError(be32(boot + 0x18) == wii_magic ? "this is a Wii disc image, not Pikmin 2 (USA)" : "not a GameCube disc image");
    const auto found = describe(boot);
    if (std::memcmp(boot, disc.id, 6) || boot[6] != disc.disc || boot[7] != disc.revision)
        throw SetupError("this is not Pikmin 2 (USA): found " + found);

    const std::uint64_t dol = be32(boot + 0x420);
    std::uint8_t header[0x100];
    image.read(dol, header, sizeof header);
    std::uint64_t dol_size = sizeof header;
    for (unsigned s = 0; s < 18; ++s)
        if (be32(header + 0x90 + s * 4))
            dol_size = std::max<std::uint64_t>(dol_size, std::uint64_t{be32(header + s * 4)} + be32(header + 0x90 + s * 4));
    if (dol_size > 32u << 20) throw SetupError("damaged main.dol");
    std::vector<std::uint8_t> executable(dol_size);
    image.read(dol, executable.data(), executable.size());
    Sha1 dol_hash;
    dol_hash.update(executable.data(), executable.size());
    const auto dol_digest = dol_hash.hex();
    if (dol_digest != disc.dol_sha1)
        throw SetupError("main.dol of " + found + " is not the supported release (SHA-1 " + dol_digest + ")");

    const std::uint64_t fst_offset = be32(boot + 0x424), fst_size = be32(boot + 0x428);
    if (!fst_size || fst_size > 8u << 20) throw SetupError("damaged game file table");
    std::vector<std::uint8_t> fst(fst_size);
    image.read(fst_offset, fst.data(), fst.size());
    const FileTable table(fst);
    std::uint8_t loader[0x20];
    image.read(apploader_at, loader, sizeof loader);
    const std::uint64_t apploader_size = 0x20 + std::uint64_t{be32(loader + 0x14)} + be32(loader + 0x18);
    if (apploader_size > 4u << 20) throw SetupError("damaged apploader");

    std::vector<Span> spans{{"sys/boot.bin", 0, boot_size},
                            {"sys/bi2.bin", boot_size, bi2_size},
                            {"sys/apploader.img", apploader_at, apploader_size},
                            {"sys/fst.bin", fst_offset, fst_size},
                            {"sys/main.dol", dol, dol_size}};
    for (std::uint32_t i = 1; i < table.size(); ++i) {
        const auto& entry = table.entry(i);
        spans.push_back({"files" + table.host_path(i), entry.offset, entry.length, entry.directory});
    }
    std::uint64_t total = 0;
    for (const auto& span : spans) {
        if (span.directory) continue;
        if (span.offset > image.size() || span.size > image.size() - span.offset)
            throw SetupError("the disc image is incomplete: " + span.path + " lies past its end");
        total += span.size;
    }
    const auto slash = work.find_last_of('/');
    struct statvfs space {};
    if (::statvfs(slash == std::string::npos ? "." : work.substr(0, slash).c_str(), &space) == 0 &&
        std::uint64_t{space.f_bavail} * space.f_frsize < total + (64u << 20))
        throw SetupError("not enough free space: " + std::to_string((total >> 20) + 64) + " MiB needed");

    make_directory(work);
    make_directory(work + "/gamedata");
    make_directory(work + "/gamedata/sys");
    make_directory(work + "/gamedata/files");
    PreparedGame result;
    std::vector<std::uint8_t> block(copy_block);
    std::uint64_t written = 0, done = 0;
    for (const auto& span : spans) {
        const auto path = work + "/gamedata/" + span.path;
        if (span.directory) { make_directory(path); continue; }
        Output out(path);
        for (std::uint64_t at = 0; at < span.size;) {
            const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(block.size(), span.size - at));
            image.read(span.offset + at, block.data(), take);
            out.write(block.data(), take);
            at += take;
            done += take;
            if (progress) progress(done, total);
        }
        const auto digest = out.close();
        if (manifest) {
            const auto expected = manifest->find(span.path);
            if (expected == manifest->end() || expected->second != digest)
                throw SetupError("extracted file does not match the reference: " + span.path);
        }
        ++written;
        if (span.path.compare(0, 6, "files/") == 0) { ++result.files; result.bytes += span.size; }
    }
    if (manifest && written != manifest->size()) throw SetupError("disc image lacks files listed in the reference");
    return result;
}

PreparedGame install_game(DiscImage& image, const std::string& port, const Manifest* manifest, const Progress& progress,
                          const SupportedDisc& disc) {
    const auto work = port + "/.setup-work", target = port + "/gamedata", old = port + "/.setup-old-gamedata";
    remove_tree(work);
    try {
        const auto game = extract_game(image, work, manifest, progress, disc);
        {
            std::ofstream out(work + "/gamedata/.prepared", std::ios::binary);
            out << prepared_marker(disc);
            if (!out.flush()) throw SetupError("cannot write the preparation marker");
        }
        ::sync();
        remove_tree(old);
        if (exists(target) && ::rename(target.c_str(), old.c_str())) throw SetupError("cannot replace " + target);
        if (::rename((work + "/gamedata").c_str(), target.c_str())) {
            if (!exists(target)) ::rename(old.c_str(), target.c_str());
            throw SetupError("cannot publish " + target);
        }
        remove_tree(old);
        remove_tree(work);
        ::sync();
        return game;
    } catch (...) {
        try { remove_tree(work); } catch (const SetupError&) {}
        throw;
    }
}

} // namespace pikmin2::setup
