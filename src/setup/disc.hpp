#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace pikmin2::setup {

class SetupError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Decompressor {
public:
    virtual ~Decompressor() = default;
    // One complete frame; fails if the output would exceed limit bytes.
    virtual std::vector<std::uint8_t> decompress(const std::uint8_t* data, std::size_t size, std::size_t limit) = 0;
};
// Defined only in builds that link Zstandard.
std::unique_ptr<Decompressor> make_zstd_decompressor();

// GameCube/Wii padding generator: lagged Fibonacci, f = xor, j = 32, k = 521.
class JunkGenerator {
public:
    explicit JunkGenerator(const std::uint8_t* seed);
    void skip(std::size_t bytes);
    void generate(std::uint8_t* output, std::size_t bytes);

private:
    void forward();
    std::array<std::uint32_t, 521> buffer_{};
    std::size_t position_ = 0;
};

class ImageFile {
public:
    explicit ImageFile(const std::string& path);
    ~ImageFile();
    ImageFile(const ImageFile&) = delete;
    ImageFile& operator=(const ImageFile&) = delete;
    std::uint64_t size() const noexcept { return size_; }
    void read(std::uint64_t offset, std::uint8_t* output, std::size_t size) const;

private:
    int fd_ = -1;
    std::uint64_t size_ = 0;
};

// Byte-addressed GameCube disc contents, whatever the container.
class DiscImage {
public:
    virtual ~DiscImage() = default;
    // The size of the original disc.
    virtual std::uint64_t size() const noexcept = 0;
    virtual void read(std::uint64_t offset, std::uint8_t* output, std::size_t size) = 0;
};

// A plain disc copy (.iso, .gcm). A trimmed copy is shorter than the disc.
class IsoImage final : public DiscImage {
public:
    explicit IsoImage(const std::string& path) : file_(path) {}
    std::uint64_t size() const noexcept override { return file_.size(); }
    void read(std::uint64_t offset, std::uint8_t* output, std::size_t size) override { file_.read(offset, output, size); }

private:
    ImageFile file_;
};

// WIA 1.00 and RVZ images of GameCube discs (Dolphin docs/WiaAndRvz.md). A
// GameCube disc has no partitions: everything after the 0x80-byte header copy
// is raw data.
class WiaImage final : public DiscImage {
public:
    WiaImage(const std::string& path, std::unique_ptr<Decompressor> decompressor);
    bool rvz() const noexcept { return rvz_; }
    std::uint64_t size() const noexcept override { return disc_size_; }
    void read(std::uint64_t offset, std::uint8_t* output, std::size_t size) override;

private:
    struct Group { std::uint32_t offset4 = 0, size = 0, packed = 0; };
    struct Raw { std::uint64_t offset = 0, size = 0; std::uint32_t group = 0, groups = 0; };
    std::vector<std::uint8_t> table(std::uint64_t offset, std::uint32_t stored, std::size_t expected);
    const std::vector<std::uint8_t>& group(std::uint32_t index, std::uint64_t disc_offset, std::size_t expected);

    ImageFile file_;
    std::uint64_t disc_size_ = 0;
    bool rvz_ = false;
    std::uint32_t compression_ = 0, chunk_size_ = 0;
    std::array<std::uint8_t, 0x80> header_{};
    std::vector<Raw> raw_;
    std::vector<Group> groups_;
    std::unique_ptr<Decompressor> decompressor_;
    std::uint32_t cached_index_ = ~0u;
    std::vector<std::uint8_t> cached_;
};

// WIA/RVZ by signature or extension, otherwise a plain disc copy.
std::unique_ptr<DiscImage> open_disc_image(const std::string& path, std::unique_ptr<Decompressor> decompressor);

} // namespace pikmin2::setup
