#include "setup/disc.hpp"

#include <algorithm>
#include <zstd.h>

namespace pikmin2::setup {
namespace {
class Zstd final : public Decompressor {
public:
    Zstd() : stream_(ZSTD_createDStream()) {
        if (!stream_) throw SetupError("cannot allocate the Zstandard decoder");
    }
    ~Zstd() override { ZSTD_freeDStream(stream_); }
    std::vector<std::uint8_t> decompress(const std::uint8_t* data, std::size_t size, std::size_t limit) override {
        if (ZSTD_isError(ZSTD_DCtx_reset(stream_, ZSTD_reset_session_only))) throw SetupError("Zstandard reset failed");
        // One spare byte lets the decoder finish a frame that fills the limit exactly.
        const auto capacity = limit + 1;
        std::vector<std::uint8_t> output(std::min<std::size_t>(capacity, 0x40000));
        ZSTD_inBuffer in{data, size, 0};
        ZSTD_outBuffer out{output.data(), output.size(), 0};
        while (true) {
            const auto status = ZSTD_decompressStream(stream_, &out, &in);
            if (ZSTD_isError(status)) throw SetupError("disc image data is damaged (Zstandard)");
            if (!status) break;
            if (out.pos == out.size) {
                if (output.size() >= capacity) throw SetupError("disc image data decompresses beyond its bound");
                output.resize(std::min(capacity, output.size() * 2));
                out.dst = output.data();
                out.size = output.size();
            } else if (in.pos == in.size) {
                throw SetupError("disc image data is truncated (Zstandard)");
            }
        }
        if (out.pos > limit) throw SetupError("disc image data decompresses beyond its bound");
        output.resize(out.pos);
        return output;
    }

private:
    ZSTD_DStream* stream_;
};
}

std::unique_ptr<Decompressor> make_zstd_decompressor() { return std::make_unique<Zstd>(); }

} // namespace pikmin2::setup
