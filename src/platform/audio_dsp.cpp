// The DSP running JAudio's microcode, implemented on the CPU: the mailbox
// protocol of JAudio's DSP driver, and voice decoding, resampling, filtering,
// mixing and effect lines over the channel blocks in main memory.
#include "platform/audio_dsp.hpp"
#include "platform/audio_wave.hpp"

#include "starlet/ar/ar.hpp"
#include "starlet/os/game_memory.hpp"
#include "starlet/os/guest_cpu.hpp"
#include "starlet/os/host_allocation.hpp"
#include "starlet/os/thread_name.hpp"

#include "Dolphin/dsp.h"
#include "Dolphin/os.h"
#include "JSystem/JAudio/DSP.h"
#include "JSystem/JAudio/JAS/JASDsp.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>

static_assert(sizeof(JASDsp::TChannel) == p2::platform::dsp::channel_bytes, "JAudio channel block size");
static_assert(offsetof(JASDsp::TChannel, mSampleOffset) == 0x70, "JAudio channel block layout");
static_assert(offsetof(JASDsp::TChannel, mDataOffset) == 0x118, "JAudio channel block layout");
static_assert(offsetof(JASDsp::TChannel, mDistFilter) == 0x150, "JAudio channel block layout");

namespace p2::platform {
namespace {

using dsp::subframe_samples;

// Unsupported microcode features are reported once each; the voice or effect
// line that needs one stops or is left out.
enum class Problem : unsigned {
    wave_format,
    oscillator,
    aram_range,
    loop_bounds,
    remaining,
    fir_length,
    mixer_delay,
    bus,
    automatic_pan,
    automatic_gain,
    effect_config,
    effect_bus,
    mixer_level,
    command,
    unread_mail,
};
std::atomic<std::uint32_t> reported{0};

void report_once(Problem problem, const char* format, ...) {
    const auto bit = std::uint32_t{1} << static_cast<unsigned>(problem);
    if (reported.fetch_or(bit) & bit) return;
    va_list args;
    va_start(args, format);
    std::fprintf(stderr, "p2: dsp: ");
    std::vfprintf(stderr, format, args);
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
    va_end(args);
}

[[noreturn]] void protocol_error(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::fprintf(stderr, "p2: dsp protocol: ");
    std::vfprintf(stderr, format, args);
    std::fprintf(stderr, "\n");
    std::fflush(nullptr);
    va_end(args);
    std::abort();
}

std::int16_t saturate(std::int64_t value) {
    return static_cast<std::int16_t>(std::clamp<std::int64_t>(value, -32768, 32767));
}

// The channel block (JASDsp::TChannel) as the microcode uses it. The CPU writes
// it in native byte order. Fields the CPU only clears hold the DSP's own state.
namespace field {
constexpr std::size_t finished = 0x002;
constexpr std::size_t pitch = 0x004;          // Q12 source samples per output sample.
constexpr std::size_t start = 0x008;          // Set by playStart; the DSP resets the voice and clears it.
constexpr std::size_t pause = 0x00C;
constexpr std::size_t mixers = 0x010;         // Six rows: bus, target volume, current volume, delay.
constexpr std::size_t auto_pan = 0x050;       // Pan << 8 | front/back.
constexpr std::size_t auto_send = 0x052;      // Q15 effect send.
constexpr std::size_t auto_volume = 0x054;    // Current.
constexpr std::size_t auto_target = 0x056;
constexpr std::size_t auto_mixer = 0x058;
constexpr std::size_t phase = 0x060;          // Resampler fraction (Q12) or oscillator phase.
constexpr std::size_t cached = 0x064;         // Decoded samples left in the cache.
constexpr std::size_t flags = 0x066;
constexpr std::size_t start_position = 0x068;
constexpr std::size_t read_address = 0x070;   // ARAM address of the next encoded byte.
constexpr std::size_t remaining = 0x074;      // Samples to the current end, not counting the cache.
constexpr std::size_t resample_history = 0x078;
constexpr std::size_t filter_history = 0x080;
constexpr std::size_t afc_history = 0x0A8;
constexpr std::size_t cache = 0x0B0;
constexpr std::size_t frame_size = 0x100;     // AFC frame bytes, PCM bits per sample, or oscillator type.
constexpr std::size_t loop = 0x102;
constexpr std::size_t loop_newest = 0x104;
constexpr std::size_t loop_older = 0x106;
constexpr std::size_t filter_mode = 0x108;    // FIR taps in bits 0-4, biquad in bit 5.
constexpr std::size_t stop = 0x10A;
constexpr std::size_t tail = 0x10C;
constexpr std::size_t loop_start = 0x110;
constexpr std::size_t end = 0x114;
constexpr std::size_t base = 0x118;           // ARAM address of the wave; zero for an oscillator.
constexpr std::size_t fir = 0x120;
constexpr std::size_t iir = 0x148;
constexpr std::size_t distortion = 0x150;
}

class Block {
public:
    explicit Block(std::uint8_t* data) : data_(data) {}
    template <class T>
    T get(std::size_t offset) const {
        T value;
        std::memcpy(&value, data_ + offset, sizeof value);
        return value;
    }
    template <class T>
    void set(std::size_t offset, T value) {
        std::memcpy(data_ + offset, &value, sizeof value);
    }

private:
    std::uint8_t* data_;
};

enum class Source { afc4, afc2, pcm8, pcm16, oscillator, unsupported };

Source source_of(const Block& block) {
    if (!block.get<u32>(field::base)) return Source::oscillator;
    switch (block.get<u16>(field::frame_size)) {
    case 9: return Source::afc4;
    case 5: return Source::afc2;
    case 8: return Source::pcm8;
    case 16: return Source::pcm16;
    default: return Source::unsupported;
    }
}

// Flags word bits.
constexpr u16 converted = 1;  // The voice has been resampled; it stays on the filtered path.
constexpr u16 ended = 2;      // The source ran out; the resampler drains its history.
constexpr u16 exhausted = 4;  // The drained history is silent.

// Filter history slots: the FIR's previous seven inputs (oldest first), the
// biquad's x[n-1], x[n-2], y[n-1], y[n-2], and the distortion stage's x[n-1], y[n-1].
constexpr unsigned fir_history = 0, biquad_history = 7, distortion_history = 11;

// The voice state the microcode keeps in the block, loaded for one subframe.
struct Voice {
    u16 cached = 0;
    s32 remaining = 0;
    u32 read_address = 0;
    audio::AfcHistory afc;
    std::int16_t cache[16] = {};
    u16 phase = 0;
    u16 flags = 0;
    u32 tail = 0;
    std::int16_t history[4] = {};
    std::int16_t filter[20] = {};
};

Voice load(const Block& block) {
    Voice v;
    v.cached = block.get<u16>(field::cached);
    v.remaining = block.get<s32>(field::remaining);
    v.read_address = block.get<u32>(field::read_address);
    v.afc.newest = block.get<s16>(field::afc_history);
    v.afc.older = block.get<s16>(field::afc_history + 2);
    for (unsigned i = 0; i < 16; ++i) v.cache[i] = block.get<s16>(field::cache + 2 * i);
    v.phase = block.get<u16>(field::phase);
    v.flags = block.get<u16>(field::flags);
    v.tail = block.get<u32>(field::tail);
    for (unsigned i = 0; i < 4; ++i) v.history[i] = block.get<s16>(field::resample_history + 2 * i);
    for (unsigned i = 0; i < 20; ++i) v.filter[i] = block.get<s16>(field::filter_history + 2 * i);
    return v;
}

void store(Block& block, const Voice& v) {
    block.set<u16>(field::cached, v.cached);
    block.set<s32>(field::remaining, v.remaining);
    block.set<u32>(field::read_address, v.read_address);
    block.set<s16>(field::afc_history, v.afc.newest);
    block.set<s16>(field::afc_history + 2, v.afc.older);
    for (unsigned i = 0; i < 16; ++i) block.set<s16>(field::cache + 2 * i, v.cache[i]);
    block.set<u16>(field::phase, v.phase);
    block.set<u16>(field::flags, v.flags);
    block.set<u32>(field::tail, v.tail);
    for (unsigned i = 0; i < 4; ++i) block.set<s16>(field::resample_history + 2 * i, v.history[i]);
    for (unsigned i = 0; i < 20; ++i) block.set<s16>(field::filter_history + 2 * i, v.filter[i]);
}

const std::uint8_t* aram_at(u32 address, u32 bytes) {
    if (std::uint64_t(address) + bytes > starlet::ar::bytes()) return nullptr;
    return starlet::ar::memory() + address;
}

// A wave voice's source. setWaveInfo folds an AFC start offset into the base
// address and the loop points; positions here count from the wave's first
// sample, so starts and loops inside a frame decode that frame and skip ahead.
class WaveReader {
public:
    WaveReader(Block& block, Source source, Voice& voice, const u16* adpcm)
        : block_(block), voice_(voice), adpcm_(adpcm), source_(source) {
        afc_ = source == Source::afc4 || source == Source::afc2;
        bytes_ = source == Source::afc4 ? 9 : source == Source::afc2 ? 5 : source == Source::pcm16 ? 2 : 1;
        shift_ = afc_ ? block.get<u32>(field::start_position) : 0;
        origin_ = block.get<u32>(field::base) - (afc_ ? (shift_ * bytes_) >> 4 : 0);
    }

    // Positions the voice at its start (playStart).
    bool start() {
        const u32 begin = block_.get<u32>(field::start_position);
        const u32 end = block_.get<u32>(field::end) + shift_;
        if (begin > end || end - begin > u32(std::numeric_limits<s32>::max())) {
            report_once(Problem::loop_bounds, "voice start %u is past its end %u", begin, end);
            return false;
        }
        voice_.remaining = s32(end - begin);
        voice_.cached = 0;
        voice_.afc = {};
        if (!afc_) {
            voice_.read_address = origin_ + begin * bytes_;
            return true;
        }
        // A start at the loop point continues from the loop's decoder history.
        if (begin && block_.get<u16>(field::loop) && begin == block_.get<u32>(field::loop_start) + shift_)
            voice_.afc = {block_.get<s16>(field::loop_newest), block_.get<s16>(field::loop_older)};
        voice_.read_address = origin_ + begin / 16 * bytes_;
        return begin % 16 == 0 || decode(begin % 16);
    }

    // The next source sample; false at the end of the wave or on an error.
    bool next(std::int16_t& sample) {
        for (;;) {
            if (voice_.cached) {
                sample = voice_.cache[16 - voice_.cached--];
                return true;
            }
            if (voice_.remaining < 0) {
                report_once(Problem::remaining, "voice has %d samples remaining", voice_.remaining);
                failed_ = true;
                return false;
            }
            if (voice_.remaining > 0) {
                if (afc_) {
                    if (!decode(0)) return false;
                    continue;
                }
                const auto* data = read(bytes_);
                if (!data) return false;
                sample = source_ == Source::pcm16 ? audio::pcm16_sample(data) : audio::pcm8_sample(data);
                voice_.read_address += bytes_;
                --voice_.remaining;
                return true;
            }
            if (!block_.get<u16>(field::loop) || !loop()) return false;
        }
    }

    // The source has nothing left to play and does not loop.
    bool finished() const { return !voice_.cached && !voice_.remaining && !block_.get<u16>(field::loop); }
    bool failed() const { return failed_; }

private:
    const std::uint8_t* read(u32 bytes) {
        const auto* data = aram_at(voice_.read_address, bytes);
        if (!data) {
            report_once(Problem::aram_range, "voice reads ARAM 0x%x past its end", voice_.read_address);
            failed_ = true;
        }
        return data;
    }

    // Decodes the AFC frame at the read address into the cache, dropping its first
    // skip samples and anything past the current end.
    bool decode(unsigned skip) {
        const auto* frame = read(bytes_);
        if (!frame) return false;
        std::int16_t samples[16];
        audio::decode_afc_frame(frame, source_ == Source::afc2, adpcm_, voice_.afc, samples);
        const unsigned count = std::min<std::uint32_t>(16 - skip, u32(voice_.remaining));
        std::copy(samples + skip, samples + skip + count, voice_.cache + 16 - count);
        voice_.cached = u16(count);
        voice_.remaining -= s32(count);
        voice_.read_address += bytes_;
        return true;
    }

    bool loop() {
        // setWaveInfo subtracted the start offset modulo 2^32; adding it back undoes that.
        const u32 start = block_.get<u32>(field::loop_start) + shift_;
        const u32 end = block_.get<u32>(field::end) + shift_;
        if (start >= end || end - start > u32(std::numeric_limits<s32>::max())) {
            report_once(Problem::loop_bounds, "voice loops from %u to %u", start, end);
            failed_ = true;
            return false;
        }
        voice_.remaining = s32(end - start);
        if (!afc_) {
            voice_.read_address = origin_ + start * bytes_;
            return true;
        }
        // The history is the decoder's state before the frame holding the loop start.
        voice_.afc = {block_.get<s16>(field::loop_newest), block_.get<s16>(field::loop_older)};
        voice_.read_address = origin_ + start / 16 * bytes_;
        return decode(start % 16);
    }

    Block& block_;
    Voice& voice_;
    const u16* adpcm_;
    Source source_;
    bool afc_ = false;
    bool failed_ = false;
    u32 bytes_ = 0;
    u32 shift_ = 0;
    u32 origin_ = 0;
};

using Samples = std::array<std::int16_t, subframe_samples>;

// Resamples with the microcode's 4-tap, 64-phase filter. A voice that has only
// ever played at exactly unit pitch passes its samples through. After the source
// ends, zeros drain the four-sample history before the voice is exhausted.
bool resample(Block& block, Source source, Voice& voice, const u16* resample_taps, const u16* adpcm,
              Samples& out, bool& done) {
    WaveReader reader(block, source, voice, adpcm);
    const u16 pitch = block.get<u16>(field::pitch);
    const auto pull = [&] {
        std::int16_t sample = 0;
        if (reader.next(sample)) {
            voice.tail = 4;
        } else {
            voice.flags |= ended;
            if (voice.tail) --voice.tail;
            if (!voice.tail) voice.flags |= exhausted;
        }
        std::copy(voice.history + 1, voice.history + 4, voice.history);
        voice.history[3] = sample;
        return sample;
    };
    for (auto& sample : out) {
        if (reader.failed()) break;
        if (!(voice.flags & converted) && pitch == 4096) {
            sample = pull();
            continue;
        }
        voice.flags |= converted;
        unsigned fraction = (voice.phase & 0xFFF) + pitch;
        for (unsigned step = fraction >> 12; step; --step) pull();
        fraction &= 0xFFF;
        voice.phase = u16(fraction);
        const u16* taps = resample_taps + (fraction >> 6) * 4;
        std::int64_t sum = 0;
        for (unsigned k = 0; k < 4; ++k) sum += std::int64_t(voice.history[k]) * static_cast<s16>(taps[k]);
        sample = saturate(sum >> 15);
    }
    if (reader.failed()) return false;
    done = (voice.flags & converted) ? (voice.flags & exhausted) != 0 : reader.finished();
    return true;
}

// Oscillators run at the output rate with the pitch as phase step, one period per
// 32 samples at unit pitch: type 0 is a square wave and type 3 one with a quarter
// duty cycle, both at +-0x4000, and type 1 a full-scale saw.
// Pattern oscillators play one of the 64-sample patterns that follow the
// resampler taps in DSPRES_FILTER: type 7 the sine, type 4 the triangle, type 11
// the pattern the DSP rewrites every frame (Mixer::begin_frame). The position
// holds the entry in bits 16-21, advances by pitch << 5 per sample (two entries at
// unit pitch) and selects without interpolation.
const std::int16_t* oscillator_pattern(u16 type, const u16* resample, const std::int16_t* evolving) {
    switch (type) {
    case 7: return reinterpret_cast<const std::int16_t*>(resample + 256);
    case 4: return reinterpret_cast<const std::int16_t*>(resample + 320);
    case 11: return evolving;
    default: return nullptr;
    }
}

bool oscillate(Block& block, Voice& voice, Samples& out, const u16* resample, const std::int16_t* evolving) {
    const u16 type = block.get<u16>(field::frame_size);
    const u16 pitch = block.get<u16>(field::pitch);
    if (const std::int16_t* pattern = oscillator_pattern(type, resample, evolving)) {
        std::uint32_t position = std::uint32_t(voice.phase) << 6;
        for (auto& sample : out) {
            sample = pattern[(position >> 16) & 63];
            position = (position + (std::uint32_t(pitch) << 5)) & 0x3FFFFF;
        }
        voice.phase = u16(position >> 6);
        return true;
    }
    if (type == 1) {
        for (auto& sample : out) {
            sample = static_cast<std::int16_t>(voice.phase);
            voice.phase = u16(voice.phase + (pitch >> 1));
        }
        return true;
    }
    if (type != 0 && type != 3) {
        report_once(Problem::oscillator, "oscillator type %u is not implemented", type);
        return false;
    }
    const unsigned shift = type == 0 ? 1 : 2, mask = (1u << shift) - 1;
    std::uint32_t position = std::uint32_t(voice.phase) << shift;
    for (auto& sample : out) {
        sample = (position >> 16) & mask ? std::int16_t(-0x4000) : std::int16_t(0x4000);
        position += std::uint32_t(pitch) << (shift - 1);
    }
    voice.phase = u16(position >> shift);
    return true;
}

// Per-voice filters, in order: distortion, FIR, biquad, each saturating to s16.
void filter(const Block& block, Voice& voice, Samples& samples) {
    const u16 distortion = block.get<u16>(field::distortion);
    const u16 mode = block.get<u16>(field::filter_mode);
    unsigned taps = mode & 0x1F;
    if (taps > 8) {
        // JASTrack only selects JAudio's eight-coefficient FIR.
        report_once(Problem::fir_length, "FIR with %u taps is not implemented", taps);
        taps = 0;
    }
    std::int16_t fir[8];
    for (unsigned i = 0; i < 8; ++i) fir[i] = block.get<s16>(field::fir + 2 * i);
    std::int16_t iir[4];
    for (unsigned i = 0; i < 4; ++i) iir[i] = block.get<s16>(field::iir + 2 * i);
    const bool biquad = mode & 0x20;
    const bool identity = iir[0] == 0x7FFF && !iir[1] && !iir[2] && !iir[3];
    std::int16_t* h = voice.filter;
    for (auto& x : samples) {
        // y[n] = y[n-1] + (x[n] - x[n-1]) * c / 128: gain c/128 that clips loud input.
        if (distortion) {
            std::int16_t* d = h + distortion_history;
            const auto y = saturate(d[1] + ((std::int64_t(x) - d[0]) * distortion >> 7));
            d[0] = x;
            d[1] = y;
            x = y;
        }
        // N taps over the newest N inputs, c[0] on the oldest.
        if (taps) {
            std::int16_t* f = h + fir_history;
            std::int64_t sum = std::int64_t(fir[taps - 1]) * x;
            for (unsigned k = 0; k + 1 < taps; ++k) sum += std::int64_t(fir[k]) * f[8 - taps + k];
            std::copy(f + 1, f + 7, f);
            f[6] = x;
            x = saturate(sum >> 15);
        }
        // y[n] = (c0 x[n-1] + c1 x[n-2] + c2 y[n-1] + c3 y[n-2]) >> 15; the identity
        // set {0x7fff, 0, 0, 0} passes samples through without the delay.
        if (biquad && !identity) {
            std::int16_t* b = h + biquad_history;
            std::int64_t sum = 0;
            for (unsigned k = 0; k < 4; ++k) sum += std::int64_t(iir[k]) * b[k];
            const auto y = saturate(sum >> 15);
            b[3] = b[2];
            b[2] = y;
            b[1] = b[0];
            b[0] = x;
            x = y;
        }
    }
}

// Mixing buses: main left and right, then the inputs of effect lines 0-3.
int bus_slot(u16 address) {
    switch (address) {
    case 0x0D00: return 0;
    case 0x0D60: return 1;
    case 0x0DC0: return 2;
    case 0x0E20: return 3;
    case 0x0E80: return 4;
    case 0x0EE0: return 5;
    default: return -1;
    }
}

s32 ramp(s32 from, s32 to, unsigned index) {
    return from == to ? from : from + (to - from) * s32(index + 1) / s32(subframe_samples);
}

// The automatic mixer's gain for a pan position 0-127, from the quarter sine.
std::int64_t pan_gain(const u16* resample_taps, unsigned pan) {
    const u16* quarter = resample_taps + 512;
    const auto at = [&](unsigned i) -> std::int64_t { return i >= 128 ? 32768 : quarter[i]; };
    const unsigned position = pan * 128, index = position / 127, fraction = position % 127;
    return (at(index) * (127 - fraction) + at(index + 1) * fraction + 63) / 127;
}

}

namespace dsp {

void Mixer::setup(const DspTables& tables) {
    tables_ = tables;
    lines_ = {};
    for (unsigned i = 0; i < evolving_.size(); ++i)
        evolving_[i] = tables.resample ? static_cast<std::int16_t>(tables.resample[384 + i]) : 0;
}

std::int32_t wrap32(std::int64_t value) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(value)); }

// Pattern 2 changes once per frame: each pair of entries is rewritten from the two
// entries before it, as they were before this frame's rewrite; the last pair
// seeds the first. Arithmetic is 32-bit and wraps, results keep the high halves.
void Mixer::begin_frame() {
    std::int32_t older = evolving_[62], old = evolving_[63];
    for (unsigned i = 0; i < evolving_.size(); i += 2) {
        const std::int32_t a = evolving_[i], b = evolving_[i + 1];
        const std::int32_t even = wrap32(std::int64_t(older) * old - (std::int64_t(a) << 16));
        const std::int32_t odd = wrap32(2 * std::int64_t(wrap32(std::int64_t(old) * a + (std::int64_t(b) << 16))));
        evolving_[i] = static_cast<std::int16_t>(even >> 16);
        evolving_[i + 1] = static_cast<std::int16_t>(odd >> 16);
        older = a;
        old = b;
    }
}

void Mixer::begin_subframe() {
    for (auto& bus : buses_) bus.fill(0);
    effect_returns();
}

void Mixer::mix_group(unsigned group, std::uint16_t active_map) {
    for (unsigned i = 0; i < group_voices; ++i) {
        const unsigned index = group * group_voices + i;
        if (!(active_map & (0x8000u >> i))) continue;
        if (index >= tables_.voices) protocol_error("group %u releases voice %u of %u", group, index, tables_.voices);
        mix_voice(index);
    }
}

void Mixer::mix_voice(unsigned index) {
    Block block(static_cast<std::uint8_t*>(tables_.channels) + index * channel_bytes);
    if (block.get<u16>(field::finished)) return;  // Until the CPU acknowledges.
    const bool starting = block.get<u16>(field::start) != 0;
    const Source source = source_of(block);
    Voice voice = starting ? Voice{} : load(block);
    bool ok = true;
    if (source == Source::unsupported) {
        report_once(Problem::wave_format, "wave with %u-byte blocks of %u samples is not implemented",
                    block.get<u16>(field::frame_size), block.get<u16>(field::cached));
        ok = false;
    } else if (starting && source != Source::oscillator) {
        ok = WaveReader(block, source, voice, tables_.adpcm).start();
    }

    const bool stopping = block.get<u16>(field::stop) != 0;
    const bool paused = block.get<u16>(field::pause) != 0;
    bool done = false;
    Samples samples{};
    if (ok && !paused) {
        ok = source == Source::oscillator ? oscillate(block, voice, samples, tables_.resample, evolving_.data())
                                          : resample(block, source, voice, tables_.resample, tables_.adpcm, samples, done);
        if (ok) filter(block, voice, samples);
    }

    const bool automatic = block.get<u16>(field::auto_mixer) != 0;
    if (ok && !paused && automatic) {
        unsigned pan = block.get<u16>(field::auto_pan) >> 8;
        const unsigned rear = block.get<u16>(field::auto_pan) & 0xFF;
        if (pan > 127 || rear) {
            report_once(Problem::automatic_pan, "automatic mixer position %u/%u: rear positions are not implemented", pan, rear);
            pan = std::min(pan, 127u);
        }
        s32 send = block.get<u16>(field::auto_send);
        s32 from = block.get<u16>(field::auto_volume);
        s32 to = stopping ? 0 : block.get<u16>(field::auto_target);
        if (send > 32767 || from > 32767 || to > 32767) {
            report_once(Problem::automatic_gain, "automatic mixer gains %d/%d/%d exceed Q15", send, from, to);
            send = std::min(send, 32767);
            from = std::min(from, 32767);
            to = std::min(to, 32767);
        }
        const std::int64_t left = pan_gain(tables_.resample, 127 - pan), right = pan_gain(tables_.resample, pan);
        for (unsigned i = 0; i < subframe_samples; ++i) {
            const std::int64_t scaled = std::int64_t(samples[i]) * ramp(from, to, i);
            const std::int64_t front_left = (scaled * left) >> 15, front_right = (scaled * right) >> 15;
            buses_[0][i] += front_left;
            buses_[1][i] += front_right;
            // The effect send feeds lines 2 and 3.
            if (send) {
                buses_[4][i] += (front_left * send) >> 15;
                buses_[5][i] += (front_right * send) >> 15;
            }
        }
    } else if (ok && !paused) {
        for (unsigned row = 0; row < 6; ++row) {
            const std::size_t at = field::mixers + row * 8;
            const u16 bus = block.get<u16>(at);
            const s32 to = stopping ? 0 : block.get<s16>(at + 2);
            const s32 from = block.get<s16>(at + 4);
            if (!bus || (!to && !from)) continue;
            const int slot = bus_slot(bus);
            if (slot < 0) {
                report_once(Problem::bus, "mixing to bus 0x%04x is not implemented", bus);
                continue;
            }
            if (const u16 delay = block.get<u16>(at + 6))
                report_once(Problem::mixer_delay, "mixer delay 0x%04x is not implemented", delay);
            for (unsigned i = 0; i < subframe_samples; ++i)
                buses_[slot][i] += std::int64_t(samples[i]) * ramp(from, to, i);
        }
    }

    // Gains reach their targets at the end of the subframe; a forced stop fades to zero.
    if (automatic) {
        block.set<u16>(field::auto_volume, stopping ? 0 : block.get<u16>(field::auto_target));
    } else {
        for (unsigned row = 0; row < 6; ++row) {
            const std::size_t at = field::mixers + row * 8;
            block.set<s16>(at + 4, stopping ? 0 : block.get<s16>(at + 2));
        }
    }
    store(block, voice);
    block.set<u16>(field::start, 0);
    if (!ok || stopping || done) block.set<u16>(field::finished, 1);
}

// Effect lines delay their input by `blocks` subframes. Each subframe a line
// reads the block it wrote that long ago, preceded by the last eight samples of
// the previous one, runs its 8-tap Q15 filter over that window (status bit 0:
// before the two weighted outputs, bit 1: after), and seeds its own input bus
// with the result; voice sends add to the bus, which is written back as the
// newest block.
void Mixer::effect_returns() {
    for (unsigned index = 0; index < lines_.size(); ++index) {
        auto& line = lines_[index];
        line.active = false;
        if (!tables_.effects) continue;
        // JASDsp::setFXLine may change a line from another guest thread.
        JASDsp::Fxline& fx = tables_.effects[index];
        const u16 status = __atomic_load_n(&fx.mBufferStatus, __ATOMIC_RELAXED);
        if (!status) {
            line.history = nullptr;
            continue;
        }
        std::int16_t* history = __atomic_load_n(&fx.mAudioBuffer, __ATOMIC_RELAXED);
        const unsigned blocks = __atomic_load_n(&fx._02, __ATOMIC_RELAXED);
        if (status > 3 || !history || !blocks || blocks > 1024) {
            report_once(Problem::effect_config, "effect line %u with status %u and %u blocks is not implemented", index,
                        status, blocks);
            continue;
        }
        if (history != line.history || blocks != line.blocks) {
            line = {};
            line.history = history;
            line.blocks = blocks;
        }
        line.active = true;
        line.position %= blocks;
        std::int16_t window[subframe_samples + 8];
        std::copy(line.tail.begin(), line.tail.end(), window);
        std::copy(history + line.position * subframe_samples, history + (line.position + 1) * subframe_samples, window + 8);
        std::copy(window + subframe_samples, window + subframe_samples + 8, line.tail.begin());
        std::int16_t taps[8];
        for (unsigned k = 0; k < 8; ++k) taps[k] = static_cast<s16>(__atomic_load_n(&fx._10[k], __ATOMIC_RELAXED));
        const auto run_filter = [&] {
            for (unsigned i = 0; i < subframe_samples; ++i) {
                std::int64_t sum = 0;
                for (unsigned k = 0; k < 8; ++k) sum += std::int64_t(window[i + k]) * taps[k];
                window[i] = saturate(sum >> 15);
            }
        };
        if (status & 1) run_filter();
        const u16 outputs[2][2] = {{__atomic_load_n(&fx._08, __ATOMIC_RELAXED), __atomic_load_n(&fx._0A, __ATOMIC_RELAXED)},
                                   {__atomic_load_n(&fx._0C, __ATOMIC_RELAXED), __atomic_load_n(&fx._0E, __ATOMIC_RELAXED)}};
        for (const auto& output : outputs) {
            if (!output[0]) continue;
            const int slot = bus_slot(output[0]);
            if (slot < 0) {
                report_once(Problem::effect_bus, "effect line %u output to bus 0x%04x is not implemented (outputs 0x%04x x %d, 0x%04x x %d)",
                            index, output[0], outputs[0][0], static_cast<s16>(outputs[0][1]), outputs[1][0],
                            static_cast<s16>(outputs[1][1]));
                continue;
            }
            const std::int64_t gain = static_cast<s16>(output[1]);
            for (unsigned i = 0; i < subframe_samples; ++i) buses_[slot][i] += window[i] * gain;
        }
        if (status & 2) run_filter();
        for (unsigned i = 0; i < subframe_samples; ++i) buses_[2 + index][i] += std::int64_t(window[i]) * 32768;
    }
}

void Mixer::effect_writes() {
    for (unsigned index = 0; index < lines_.size(); ++index) {
        auto& line = lines_[index];
        if (!line.active) continue;
        std::int16_t* block = line.history + line.position * subframe_samples;
        for (unsigned i = 0; i < subframe_samples; ++i) block[i] = saturate(buses_[2 + index][i] >> 15);
        line.position = (line.position + 1) % line.blocks;
    }
}

// The mixer level is Q14: JAudio's default 0x4000 passes the main buses unchanged.
void Mixer::end_subframe(std::int16_t* left, std::int16_t* right, std::uint16_t mixer_level) {
    effect_writes();
    for (unsigned i = 0; i < subframe_samples; ++i) {
        left[i] = saturate(((buses_[0][i] >> 15) * mixer_level) >> 14);
        right[i] = saturate(((buses_[1][i] >> 15) * mixer_level) >> 14);
    }
}

}

namespace {

// Commands queued for the DSP thread, and mails queued for the CPU.
struct Command {
    enum class Kind { setup, frame, release } kind = Kind::release;
    DspTables tables;
    std::int16_t* left = nullptr;
    std::int16_t* right = nullptr;
    u32 subframes = 0;
    u16 level = 0;
    u32 group = 0;
    u16 map = 0;
};

constexpr u32 frame_done_mail = 0xF355FF00;

void deliver_mail();

class Dsp {
public:
    void start() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (thread_.joinable()) return;
        starlet::os::host_allocation_scope host;
        thread_ = std::thread([this] { run(); });
        thread_.detach();
    }

    void post(const Command& command) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (commands_.count == commands_.items.size()) protocol_error("the DSP command queue is full");
        commands_.push(command);
        wake_.notify_one();
    }

    bool mail_waiting() {
        std::lock_guard<std::mutex> lock(mail_mutex_);
        return mails_.count != 0;
    }

    u32 read_mail() {
        std::lock_guard<std::mutex> lock(mail_mutex_);
        if (!mails_.count) protocol_error("read from an empty DSP mailbox");
        ++mails_read_;
        return mails_.pop();
    }

    std::uint64_t mails_read() {
        std::lock_guard<std::mutex> lock(mail_mutex_);
        return mails_read_;
    }

    DspStats stats() {
        std::lock_guard<std::mutex> lock(mail_mutex_);
        return stats_;
    }

private:
    template <class T>
    struct Ring {
        std::array<T, 64> items{};
        unsigned head = 0, count = 0;
        void push(const T& item) { items[(head + count++) % items.size()] = item; }
        T pop() {
            T item = items[head];
            head = (head + 1) % items.size();
            --count;
            return item;
        }
    };

    void run() {
        starlet::os::name_thread("p2-dsp");
        for (;;) {
            Command command;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this] { return commands_.count != 0; });
                command = commands_.pop();
            }
            execute(command);
        }
    }

    void execute(const Command& command) {
        switch (command.kind) {
        case Command::Kind::setup:
            if (frame_) protocol_error("table setup during a frame");
            if (!command.tables.channels || !command.tables.voices || command.tables.voices > 64 ||
                !command.tables.resample || !command.tables.adpcm)
                protocol_error("invalid setup tables (%u voices)", command.tables.voices);
            mixer_.setup(command.tables);
            voices_ = command.tables.voices;
            send_mail(0xF3558100);
            break;
        case Command::Kind::frame:
            if (!voices_) protocol_error("frame before table setup");
            if (frame_) protocol_error("frame started before the previous one finished");
            if (!command.subframes || !command.left || !command.right) protocol_error("invalid frame");
            frame_ = true;
            subframes_ = command.subframes;
            completed_ = 0;
            group_ = 0;
            left_ = command.left;
            right_ = command.right;
            level_ = command.level;
            mixer_.begin_frame();
            break;
        case Command::Kind::release:
            if (!frame_) protocol_error("voice group %u released outside a frame", command.group);
            if (command.group != group_) protocol_error("voice group %u released, expected %u", command.group, group_);
            if (group_ == 0) mixer_.begin_subframe();
            mixer_.mix_group(group_, command.map);
            if (++group_ < 4) break;
            mixer_.end_subframe(left_ + completed_ * subframe_samples, right_ + completed_ * subframe_samples, level_);
            group_ = 0;
            {
                std::lock_guard<std::mutex> lock(mail_mutex_);
                ++stats_.subframes;
                if (++completed_ == subframes_) {
                    frame_ = false;
                    ++stats_.frames;
                }
            }
            send_mail(frame_done_mail);
            break;
        }
    }

    void send_mail(u32 mail) {
        {
            std::lock_guard<std::mutex> lock(mail_mutex_);
            if (mails_.count == mails_.items.size()) protocol_error("the DSP mailbox is full");
            mails_.push(mail);
            ++stats_.mails;
        }
        starlet::os::raise_interrupt(deliver_mail);
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    Ring<Command> commands_;
    std::thread thread_;

    // DSP thread state.
    dsp::Mixer mixer_;
    u32 voices_ = 0;
    bool frame_ = false;
    u32 subframes_ = 0, completed_ = 0, group_ = 0;
    std::int16_t* left_ = nullptr;
    std::int16_t* right_ = nullptr;
    u16 level_ = 0;

    std::mutex mail_mutex_;
    Ring<u32> mails_;
    std::uint64_t mails_read_ = 0;
    DspStats stats_{};
};

Dsp& dsp_unit() {
    static Dsp* unit = [] {
        starlet::os::host_allocation_scope host;
        return new Dsp;
    }();
    return *unit;
}

// Guest state: JAudio's request callback and the driver's pending work.
DSPTaskInfo audio_task;
bool booted = false;
u16 mixer_level = 0x4000;

struct Work {
    u16 command = 0;
    void (*callback)(u16) = nullptr;
};
Work work[16];
u32 work_read = 0, work_write = 0;

// The mailbox to the DSP: a word count (zero for a voice-group release, which is
// one word), then the words.
u32 words[8];
u32 words_expected = 0, words_received = 0;
u32 command_words = 0;  // Words of the command being executed.
bool release_pending = false;

template <class T>
T* guest_pointer(u32 address) {
    return static_cast<T*>(starlet::os::hardware_to_native(address, 1));
}

// The DSP interrupt for one mail: the callback reads it.
void deliver_mail() {
    const auto before = dsp_unit().mails_read();
    if (audio_task.req_cb) audio_task.req_cb(&audio_task);
    if (dsp_unit().mails_read() == before) {
        const u32 mail = dsp_unit().read_mail();
        report_once(Problem::unread_mail, "the DSP callback left mail 0x%08x unread", mail);
    }
}

void execute_mail() {
    if (release_pending) {
        dsp_release(words[0] >> 16, words[0] & 0xFFFF);
        return;
    }
    switch (words[0] >> 24) {
    case 0x81: {
        if (command_words != 5) protocol_error("setup command with %u words", command_words);
        DspTables tables;
        tables.voices = words[0] & 0xFFFF;
        tables.channels = guest_pointer<void>(words[1]);
        tables.resample = guest_pointer<const u16>(words[2]);
        tables.adpcm = guest_pointer<const u16>(words[3]);
        tables.effects = guest_pointer<JASDsp::Fxline>(words[4]);
        Command command;
        command.kind = Command::Kind::setup;
        command.tables = tables;
        dsp_unit().post(command);
        break;
    }
    case 0x82:
        if (command_words != 3) protocol_error("frame command with %u words", command_words);
        dsp_sync_frame((words[0] >> 16) & 0xFF, guest_pointer<std::int16_t>(words[1]), guest_pointer<std::int16_t>(words[2]),
                       u16(words[0] & 0xFFFF));
        break;
    default:
        report_once(Problem::command, "DSP command 0x%08x (%u words) is not implemented", words[0], command_words);
        break;
    }
}

void send_mail_to_dsp(u32 mail) {
    if (!words_expected) {
        if (mail > 8) protocol_error("DSP command of %u words", mail);
        release_pending = mail == 0;
        words_expected = mail ? mail : 1;
        words_received = 0;
        return;
    }
    words[words_received++] = mail;
    if (words_received < words_expected) return;
    command_words = words_expected;
    words_expected = 0;
    execute_mail();
}

}

void dsp_setup(const DspTables& tables, void (*acknowledged)(std::uint16_t)) {
    if (!booted) protocol_error("DSP command before DspBoot");
    if (acknowledged) DspStartWork(0x81000000 | tables.voices, acknowledged);
    Command command;
    command.kind = Command::Kind::setup;
    command.tables = tables;
    dsp_unit().post(command);
}

void dsp_sync_frame(std::uint32_t subframes, std::int16_t* left, std::int16_t* right, std::uint16_t level) {
    if (!booted) protocol_error("DSP command before DspBoot");
    Command command;
    command.kind = Command::Kind::frame;
    command.subframes = subframes;
    command.left = left;
    command.right = right;
    command.level = level;
    dsp_unit().post(command);
}

void dsp_release(std::uint32_t group, std::uint16_t active_map) {
    if (!booted) protocol_error("DSP command before DspBoot");
    Command command;
    command.kind = Command::Kind::release;
    command.group = group;
    command.map = active_map;
    dsp_unit().post(command);
}

DspStats dsp_stats() { return dsp_unit().stats(); }

}

using namespace p2::platform;

// JAudio's DSP driver (src/JSystem/JAudio/dsp). There are no other DSP tasks, so
// the audio task always runs and frames are never deferred.

// The setup acknowledgement; commands run in order, so DsetupTable need not wait for it.
static void setup_callback(u16) {}

void DspBoot(DSPCallback callback) {
    if (booted) protocol_error("DspBoot called twice");
    if (!callback) protocol_error("DspBoot without a request callback");
    for (auto& entry : work) entry = {};
    work_read = work_write = 0;
    audio_task = {};
    audio_task.priority = 0xF0;
    audio_task.req_cb = callback;
    booted = true;
    dsp_unit().start();
}

BOOL Dsp_Running_Check() { return booted; }

int DspStartWork(u32 command, void (*callback)(u16)) {
    const u32 slot = work_write;
    const u32 next = (slot + 1) & 15;
    if (next == work_read) return 0;
    work_write = next;
    work[slot].command = u16(command >> 16);
    work[slot].callback = callback;
    return int(slot + 1);
}

void DspFinishWork(u16 command) {
    if (command != work[work_read].command) return;
    if (work[work_read].callback) work[work_read].callback(u16(work_read));
    work_read = (work_read + 1) & 15;
}

int DSPSendCommands2(u32* mails, u32 count, void (*callback)(u16)) {
    if (!booted) protocol_error("DSP command before DspBoot");
    const BOOL enabled = OSDisableInterrupts();
    send_mail_to_dsp(count);
    if (!count) count = 1;
    int status = 0;
    if (callback) status = DspStartWork(mails[0], callback);
    for (u32 i = 0; i < count; ++i) send_mail_to_dsp(mails[i]);
    OSRestoreInterrupts(enabled);
    return status;
}

void DsetupTable(u32 voices, u32 channels, u32 resample, u32 adpcm, u32 effects) {
    u32 commands[5] = {(voices & 0xFFFF) | 0x81000000, channels, resample, adpcm, effects};
    DSPSendCommands2(commands, 5, setup_callback);
}

void DsetMixerLevel(f32 level) {
    const f32 scaled = 4096.0f * level;
    if (!(scaled >= 0.0f && scaled <= 65535.0f)) {
        report_once(Problem::mixer_level, "DSP mixer level %f is out of range", double(level));
        mixer_level = scaled > 0.0f ? 0xFFFF : 0;
        return;
    }
    mixer_level = u16(scaled);
}

void DsyncFrame(u32 subframes, u32 left, u32 right) {
    u32 mails[3] = {(subframes & 0xFF) << 16 | 0x82000000 | mixer_level, left, right};
    DSPSendCommands2(mails, 3, nullptr);
}

void DsyncFrame2(u32 subframes, u32 left, u32 right) { DsyncFrame(subframes, left, right); }

void DSPReleaseHalt2(u32 group) {
    u32 mail = (group << 16) | DSP_CreateMap2(group);
    DSPSendCommands2(&mail, 0, nullptr);
}

extern "C" {

u32 DSPCheckMailFromDSP() { return dsp_unit().mail_waiting() ? 1 : 0; }

u32 DSPReadMailFromDSP() { return dsp_unit().read_mail(); }

}
