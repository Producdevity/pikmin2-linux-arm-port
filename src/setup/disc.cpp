#include "setup/disc.hpp"
#include "setup/sha1.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pikmin2::setup {
namespace {
constexpr std::uint32_t compression_none = 0, compression_zstd = 5, gamecube = 1;
constexpr std::uint64_t sector = 0x8000, min_large_chunk = 0x200000, max_chunk = 64u << 20;

std::uint32_t be32(const std::uint8_t* p) {
    return std::uint32_t{p[0]} << 24 | std::uint32_t{p[1]} << 16 | std::uint32_t{p[2]} << 8 | p[3];
}
std::uint64_t be64(const std::uint8_t* p) { return std::uint64_t{be32(p)} << 32 | be32(p + 4); }
bool digest_matches(const std::uint8_t* data, std::size_t size, const std::uint8_t* expected) {
    Sha1 hash;
    hash.update(data, size);
    const auto digest = hash.finish();
    return std::equal(digest.begin(), digest.end(), expected);
}
bool ends_with_lower(const std::string& text, const char* suffix) {
    const auto n = std::strlen(suffix);
    if (text.size() < n) return false;
    for (std::size_t i = 0; i < n; ++i) {
        auto c = text[text.size() - n + i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != suffix[i]) return false;
    }
    return true;
}
}

JunkGenerator::JunkGenerator(const std::uint8_t* seed) {
    for (unsigned i = 0; i < 17; ++i) buffer_[i] = be32(seed + i * 4);
    for (unsigned i = 17; i < buffer_.size(); ++i)
        buffer_[i] = (buffer_[i - 17] << 23) ^ (buffer_[i - 16] >> 9) ^ buffer_[i - 1];
    for (unsigned i = 0; i < 4; ++i) forward();
}
void JunkGenerator::forward() {
    for (unsigned i = 0; i < 32; ++i) buffer_[i] ^= buffer_[i + buffer_.size() - 32];
    for (unsigned i = 32; i < buffer_.size(); ++i) buffer_[i] ^= buffer_[i - 32];
}
void JunkGenerator::generate(std::uint8_t* output, std::size_t bytes) {
    static constexpr unsigned shifts[4] = {24, 18, 8, 0};
    for (std::size_t i = 0; i < bytes; ++i) {
        const auto word = buffer_[position_ / 4];
        if (output) output[i] = static_cast<std::uint8_t>(word >> shifts[position_ % 4]);
        if (++position_ == buffer_.size() * 4) { forward(); position_ = 0; }
    }
}
void JunkGenerator::skip(std::size_t bytes) { generate(nullptr, bytes); }

ImageFile::ImageFile(const std::string& path) : fd_(::open(path.c_str(), O_RDONLY | O_CLOEXEC)) {
    struct stat info {};
    if (fd_ < 0 || ::fstat(fd_, &info) || !S_ISREG(info.st_mode)) {
        if (fd_ >= 0) ::close(fd_);
        throw SetupError("cannot open the disc image");
    }
    size_ = static_cast<std::uint64_t>(info.st_size);
}
ImageFile::~ImageFile() { ::close(fd_); }

void ImageFile::read(std::uint64_t offset, std::uint8_t* output, std::size_t size) const {
    if (offset > size_ || size > size_ - offset) throw SetupError("disc image is truncated");
    std::size_t done = 0;
    while (done < size) {
        const auto count = ::pread(fd_, output + done, size - done, static_cast<off_t>(offset + done));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw SetupError("cannot read the disc image");
        done += static_cast<std::size_t>(count);
    }
}

WiaImage::WiaImage(const std::string& path, std::unique_ptr<Decompressor> decompressor)
    : file_(path), decompressor_(std::move(decompressor)) {
    std::uint8_t head[0x48];
    if (file_.size() < sizeof head) throw SetupError("not a WIA or RVZ disc image");
    file_.read(0, head, sizeof head);
    if (!std::memcmp(head, "RVZ\x01", 4)) rvz_ = true;
    else if (std::memcmp(head, "WIA\x01", 4)) throw SetupError("not a WIA or RVZ disc image");
    if (!digest_matches(head, 0x34, head + 0x34)) throw SetupError("disc image header is damaged");
    if (be32(head + 8) > 0x01000000) throw SetupError("disc image needs a newer reader");
    const auto disc_struct = be32(head + 0x0c);
    disc_size_ = be64(head + 0x24);
    if (disc_struct < 0xdc || disc_struct > 0x1000 || be64(head + 0x2c) != file_.size() ||
        disc_size_ < header_.size() || disc_size_ > std::uint64_t{1} << 32)
        throw SetupError("disc image size fields are inconsistent (incomplete copy?)");
    std::vector<std::uint8_t> disc(disc_struct);
    file_.read(0x48, disc.data(), disc.size());
    if (!digest_matches(disc.data(), disc.size(), head + 0x10)) throw SetupError("disc image description is damaged");
    if (be32(disc.data()) != gamecube || be32(disc.data() + 0x90) != 0) throw SetupError("not a GameCube disc image");
    compression_ = be32(disc.data() + 4);
    chunk_size_ = be32(disc.data() + 0x0c);
    if (compression_ != compression_none && !(rvz_ && compression_ == compression_zstd))
        throw SetupError("unsupported compression; convert the image to RVZ with Zstandard");
    if (compression_ != compression_none && !decompressor_) throw SetupError("this build cannot decompress Zstandard");
    const bool small = rvz_ && chunk_size_ >= sector && chunk_size_ < min_large_chunk && !(chunk_size_ & (chunk_size_ - 1));
    if (!small && (!chunk_size_ || chunk_size_ % min_large_chunk || chunk_size_ > max_chunk))
        throw SetupError("unsupported chunk size");
    std::memcpy(header_.data(), disc.data() + 0x10, header_.size());

    const auto raw_count = be32(disc.data() + 0xb4);
    if (!raw_count || raw_count > 0x1000) throw SetupError("unsupported raw data table");
    const auto raw = table(be64(disc.data() + 0xb8), be32(disc.data() + 0xc0), std::size_t{raw_count} * 0x18);
    const auto group_count = be32(disc.data() + 0xc4);
    if (group_count > disc_size_ / chunk_size_ + raw_count) throw SetupError("unsupported group table");
    const std::size_t group_bytes = rvz_ ? 12 : 8;
    const auto groups = table(be64(disc.data() + 0xc8), be32(disc.data() + 0xd0), std::size_t{group_count} * group_bytes);
    for (std::uint32_t i = 0; i < group_count; ++i) {
        const auto* p = groups.data() + std::size_t{i} * group_bytes;
        groups_.push_back({be32(p), be32(p + 4), rvz_ ? be32(p + 8) : 0});
    }
    for (std::uint32_t i = 0; i < raw_count; ++i) {
        const auto* p = raw.data() + std::size_t{i} * 0x18;
        Raw entry{be64(p), be64(p + 8), be32(p + 16), be32(p + 20)};
        if (entry.offset > disc_size_ || entry.size > disc_size_ - entry.offset || entry.group > group_count ||
            entry.groups > group_count - entry.group)
            throw SetupError("damaged raw data table");
        // The first entry starts at 0x80; groups begin on sector boundaries.
        const auto aligned = entry.offset & ~(sector - 1);
        entry.size += entry.offset - aligned;
        entry.offset = aligned;
        raw_.push_back(entry);
    }
}

std::vector<std::uint8_t> WiaImage::table(std::uint64_t offset, std::uint32_t stored, std::size_t expected) {
    if (compression_ == compression_none) {
        if (stored < expected) throw SetupError("disc image table is truncated");
        std::vector<std::uint8_t> bytes(expected);
        file_.read(offset, bytes.data(), bytes.size());
        return bytes;
    }
    if (stored > expected * 2 + 0x1000) throw SetupError("disc image table is damaged");
    std::vector<std::uint8_t> bytes(stored);
    file_.read(offset, bytes.data(), bytes.size());
    bytes = decompressor_->decompress(bytes.data(), bytes.size(), expected);
    if (bytes.size() != expected) throw SetupError("disc image table is truncated");
    return bytes;
}

const std::vector<std::uint8_t>& WiaImage::group(std::uint32_t index, std::uint64_t disc_offset, std::size_t expected) {
    if (index == cached_index_) return cached_;
    if (index >= groups_.size()) throw SetupError("disc image group index out of range");
    const auto& entry = groups_[index];
    const bool compressed = compression_ != compression_none && (!rvz_ || entry.size >> 31);
    const std::size_t stored = rvz_ ? entry.size & 0x7fffffff : entry.size;
    cached_index_ = ~0u;
    cached_.assign(expected, 0);
    if (!stored) { cached_index_ = index; return cached_; }
    const std::size_t needed = entry.packed ? entry.packed : expected;
    if (stored > expected * 2 + 0x10000 || needed > expected * 2 + 0x10000) throw SetupError("disc image group is damaged");
    std::vector<std::uint8_t> data(stored);
    file_.read(std::uint64_t{entry.offset4} * 4, data.data(), data.size());
    if (compressed) data = decompressor_->decompress(data.data(), data.size(), needed);
    if (data.size() < needed) throw SetupError("disc image group is truncated");
    if (entry.packed) {
        std::size_t at = 0, out = 0;
        while (out < expected) {
            if (needed - at < 4) throw SetupError("disc image packed data is truncated");
            const auto header = be32(data.data() + at);
            at += 4;
            const std::size_t size = header & 0x7fffffff;
            if (size > expected - out) throw SetupError("disc image packed data overruns its group");
            if (header >> 31) {
                if (needed - at < 68) throw SetupError("disc image padding seed is truncated");
                JunkGenerator junk(data.data() + at);
                at += 68;
                junk.skip((disc_offset + out) % sector);
                junk.generate(cached_.data() + out, size);
            } else {
                if (needed - at < size) throw SetupError("disc image packed data is truncated");
                std::memcpy(cached_.data() + out, data.data() + at, size);
                at += size;
            }
            out += size;
        }
    } else {
        std::memcpy(cached_.data(), data.data(), expected);
    }
    cached_index_ = index;
    return cached_;
}

void WiaImage::read(std::uint64_t offset, std::uint8_t* output, std::size_t size) {
    if (offset > disc_size_ || size > disc_size_ - offset) throw SetupError("read beyond the end of the disc");
    while (size) {
        if (offset < header_.size()) {
            const auto take = std::min<std::size_t>(size, header_.size() - offset);
            std::memcpy(output, header_.data() + offset, take);
            offset += take; output += take; size -= take;
            continue;
        }
        const auto raw = std::find_if(raw_.begin(), raw_.end(), [&](const Raw& r) {
            return offset >= r.offset && offset - r.offset < r.size;
        });
        if (raw == raw_.end()) throw SetupError("disc area is not stored in the image");
        const auto relative = offset - raw->offset;
        const auto index = relative / chunk_size_;
        if (index >= raw->groups) throw SetupError("disc image raw data group is missing");
        const auto start = index * chunk_size_;
        const auto expected = static_cast<std::size_t>(std::min<std::uint64_t>(chunk_size_, raw->size - start));
        const auto& data = group(raw->group + static_cast<std::uint32_t>(index), raw->offset + start, expected);
        const auto within = static_cast<std::size_t>(relative - start);
        const auto take = std::min<std::size_t>(size, expected - within);
        std::memcpy(output, data.data() + within, take);
        offset += take; output += take; size -= take;
    }
}

std::unique_ptr<DiscImage> open_disc_image(const std::string& path, std::unique_ptr<Decompressor> decompressor) {
    std::uint8_t magic[4] = {};
    {
        const ImageFile file(path);
        if (file.size() >= sizeof magic) file.read(0, magic, sizeof magic);
    }
    if (!std::memcmp(magic, "WIA\x01", 4) || !std::memcmp(magic, "RVZ\x01", 4) ||
        ends_with_lower(path, ".wia") || ends_with_lower(path, ".rvz"))
        return std::make_unique<WiaImage>(path, std::move(decompressor));
    return std::make_unique<IsoImage>(path);
}

} // namespace pikmin2::setup
