// The audio layer against synthetic channel blocks: wave decoding, resampling,
// gains, filters, effect lines, the DSP frame protocol and AI DMA pacing.
#include "platform/aram.hpp"
#include "platform/audio_ai.hpp"
#include "platform/audio_dsp.hpp"
#include "platform/audio_wave.hpp"
#include "platform/guest_cpu.hpp"
#include "platform/os_core.hpp"

#include "Dolphin/ai.h"
#include "Dolphin/dsp.h"
#include "Dolphin/os.h"
#include "JSystem/JAudio/DSP.h"
#include "JSystem/JAudio/JAS/JASDsp.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

using namespace p2::platform;

// ARAM as src/platform/aram.cpp provides it to the DSP.
namespace p2::platform {
std::uint8_t* aram_memory() {
    static std::vector<std::uint8_t> memory(16u << 20);
    return memory.data();
}
std::size_t aram_bytes() { return 16u << 20; }
}

namespace {

int failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

template <class T>
void expect_eq(T actual, T expected, const char* what) {
    if (actual != expected) {
        std::printf("FAIL: %s (got %lld, expected %lld)\n", what, (long long)actual, (long long)expected);
        ++failures;
    }
}

s16 saturate(long long value) { return s16(std::clamp<long long>(value, -32768, 32767)); }

// Synthetic DSP tables. Resampling phase p interpolates linearly between the
// second and third of four history samples; the pan quarter-wave rises linearly.
u16 resample_table[640];
u16 adpcm_table[32];
alignas(32) JASDsp::TChannel channels[64];
alignas(32) JASDsp::Fxline effects[4];
dsp::Mixer mixer;

void make_tables() {
    for (unsigned p = 0; p < 64; ++p) {
        resample_table[p * 4 + 0] = 0;
        resample_table[p * 4 + 1] = u16(32767 - 512 * p);
        resample_table[p * 4 + 2] = u16(512 * p);
        resample_table[p * 4 + 3] = 0;
    }
    for (unsigned i = 0; i < 128; ++i) resample_table[512 + i] = u16(i * 256);
    std::memset(adpcm_table, 0, sizeof adpcm_table);
    adpcm_table[2] = 0x800;  // Predictor 1: y = y[n-1] + residual.
}

DspTables tables() {
    DspTables t;
    t.channels = channels;
    t.voices = 64;
    t.resample = resample_table;
    t.adpcm = adpcm_table;
    t.effects = effects;
    return t;
}

void reset_all() {
    std::memset(channels, 0, sizeof channels);
    std::memset(effects, 0, sizeof effects);
    mixer.setup(tables());
}

u16 active_map(unsigned group) {
    u16 map = 0;
    for (unsigned i = 0; i < 16; ++i) map = u16(map << 1 | (channels[group * 16 + i].mIsActive ? 1 : 0));
    return map;
}

void subframe(s16* left, s16* right, u16 level = 0x4000) {
    mixer.begin_subframe();
    for (unsigned g = 0; g < 4; ++g) mixer.mix_group(g, active_map(g));
    mixer.end_subframe(left, right, level);
}

void put_be16(u32 address, s16 value) {
    aram_memory()[address] = u8(u16(value) >> 8);
    aram_memory()[address + 1] = u8(value);
}

// What JASDsp::TChannel's init, setWaveInfo and playStart leave in a block.
void start_wave(JASDsp::TChannel& c, u32 aram, u16 samples_per_block, u16 block_size, u32 sample_count, bool loop,
                u32 loop_start, u32 loop_end, s16 last = 0, s16 penult = 0, u32 skip = 0) {
    std::memset(&c, 0, sizeof c);
    c.mFir8FilterParam[0] = 0x7FFF;
    c.mIirFilterParam[0] = 0x7FFF;
    c.mDataOffset = aram;
    c.mSamplesPerBlock = samples_per_block;
    c.mBytesPerBlock = block_size;
    c.mSampleCount = sample_count;
    c.mLoopOffset = loop;
    if (loop) {
        c.mLoopStartOffset = loop_start;
        c.mNextSampleOffset = loop_end;
        c.mLast = last;
        c.mPenult = penult;
    } else {
        c.mNextSampleOffset = sample_count;
    }
    if (skip && c.mNextSampleOffset > skip) {
        c.mBlockCount = skip;
        if (samples_per_block == 16) {
            c.mDataOffset += skip * block_size >> 4;
            c.mLoopStartOffset -= skip;
            c.mNextSampleOffset -= skip;
        }
    }
    c.mPitch = 4096;
    c.mIsPlaying = 1;
    c.mIsActive = 1;
}

void connect(JASDsp::TChannel& c, unsigned row, u16 bus, s16 volume) {
    c.mMixer[row].mBusConnect = bus;
    c.mMixer[row].mMixVolume = volume;
    c.mMixer[row].mBaseVolume = volume;
    c.mMixer[row].mMixFlags = 0;
}

void wave_decoding() {
    const u8 pcm16[] = {0x12, 0x34, 0xFF, 0xFE};
    expect_eq<int>(audio::pcm16_sample(pcm16), 0x1234, "PCM16 is big-endian");
    expect_eq<int>(audio::pcm16_sample(pcm16 + 2), -2, "PCM16 is signed");
    const u8 pcm8[] = {0x80, 0x7F};
    expect_eq<int>(audio::pcm8_sample(pcm8), -32768, "PCM8 minimum");
    expect_eq<int>(audio::pcm8_sample(pcm8 + 1), 32512, "PCM8 maximum");

    // Predictor 0 has no prediction: samples are residual << scale.
    const u8 afc4[9] = {0x30, 0x17, 0x80, 0xF0, 0, 0, 0, 0, 0x01};
    audio::AfcHistory history;
    s16 samples[16];
    audio::decode_afc_frame(afc4, false, adpcm_table, history, samples);
    expect_eq<int>(samples[0], 1 << 3, "AFC4 first nibble is the high one");
    expect_eq<int>(samples[1], 7 << 3, "AFC4 positive residual");
    expect_eq<int>(samples[2], -64, "AFC4 negative residual");
    expect_eq<int>(samples[4], -8, "AFC4 residual -1");
    expect_eq<int>(samples[15], 1 << 3, "AFC4 last nibble");
    expect(history.newest == samples[15] && history.older == samples[14], "AFC4 history is the last two samples");

    // Predictor 1 integrates from the history.
    const u8 ramp[9] = {0x01, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11};
    history = {100, 99};
    audio::decode_afc_frame(ramp, false, adpcm_table, history, samples);
    expect_eq<int>(samples[0], 101, "AFC4 prediction from history");
    expect_eq<int>(samples[15], 116, "AFC4 prediction accumulates");

    // 2-bit residuals carry two more bits of scale.
    const u8 afc2[5] = {0x00, 0x1B, 0, 0, 0x40};
    history = {};
    audio::decode_afc_frame(afc2, true, adpcm_table, history, samples);
    expect_eq<int>(samples[0], 0, "AFC2 residual 0");
    expect_eq<int>(samples[1], 4, "AFC2 residual 1");
    expect_eq<int>(samples[2], -8, "AFC2 residual -2");
    expect_eq<int>(samples[3], -4, "AFC2 residual -1");
    expect_eq<int>(samples[12], 4, "AFC2 high bits first");
}

// A unit-pitch PCM16 voice mixed directly to both main buses at the default level.
void pcm_direct_mix() {
    reset_all();
    for (unsigned n = 0; n < 200; ++n) put_be16(0x20000 + n * 2, s16((int(n) - 100) * 300));
    auto& c = channels[0];
    start_wave(c, 0x20000, 1, 16, 200, false, 0, 0);
    connect(c, 0, 0x0D00, 0x7FFF);
    connect(c, 1, 0x0D60, 0x4000);
    s16 left[80], right[80];
    bool exact = true;
    for (unsigned frame = 0; frame < 3; ++frame) {
        subframe(left, right);
        for (unsigned i = 0; i < 80; ++i) {
            const unsigned n = frame * 80 + i;
            const long long s = n < 200 ? (int(n) - 100) * 300 : 0;
            exact &= left[i] == s16((s * 0x7FFF) >> 15) && right[i] == s16((s * 0x4000) >> 15);
        }
        if (frame == 0) {
            expect_eq<long long>(c.mCurrentSampleOffset + c.mSamplesPerBlock, 120, "remaining samples after one subframe");
            expect_eq<u32>(c.mSampleOffset, 0x20000 + 160, "next ARAM address after one subframe");
            expect_eq<int>(c.mIsPlaying, 0, "the DSP clears the start flag");
            expect_eq<int>(c.mIsFinished, 0, "a playing voice is not finished");
        }
    }
    expect(exact, "PCM16 samples and volumes reach the main buses");
    expect_eq<int>(c.mIsFinished, 1, "a finished wave sets the finish flag");

    // A finished voice waits for the CPU's acknowledgement and adds nothing.
    subframe(left, right);
    expect(std::all_of(left, left + 80, [](s16 v) { return v == 0; }), "a finished voice is silent");
}

// Resampling keeps its phase and history across subframes.
void resampling() {
    reset_all();
    std::vector<s16> source(400);
    for (unsigned n = 0; n < source.size(); ++n) {
        source[n] = s16((n * 977) % 20000 - 10000);
        put_be16(0x30000 + n * 2, source[n]);
    }
    auto& c = channels[5];
    start_wave(c, 0x30000, 1, 16, 400, false, 0, 0);
    c.mPitch = 0x1800;
    connect(c, 0, 0x0D00, 0x7FFF);
    std::vector<s16> got;
    for (unsigned f = 0; f < 2; ++f) {
        s16 left[80], right[80];
        subframe(left, right, 0x4000);
        got.insert(got.end(), left, left + 80);
    }
    long long h[4] = {};
    unsigned fraction = 0, position = 0;
    bool exact = true;
    for (unsigned i = 0; i < 160; ++i) {
        fraction += 0x1800;
        for (unsigned step = fraction >> 12; step; --step) {
            std::copy(h + 1, h + 4, h);
            h[3] = source[position++];
        }
        fraction &= 0xFFF;
        const u16* taps = resample_table + (fraction >> 6) * 4;
        long long sum = 0;
        for (unsigned k = 0; k < 4; ++k) sum += h[k] * s16(taps[k]);
        const s16 sample = saturate(sum >> 15);
        exact &= got[i] == s16((sample * 0x7FFFLL) >> 15);
    }
    expect(exact, "resampled output matches the reference across subframes");
    expect_eq<u32>(position, 240, "pitch 1.5 consumes 240 samples in two subframes");
    expect_eq<long long>(c.mCurrentSampleOffset + c.mSamplesPerBlock, 400 - 240, "remaining after resampling");
}

// AFC voices: decoding across frames, loops into a frame with saved history,
// and start offsets that setWaveInfo folded into the base address.
std::vector<int> afc_play(unsigned subframes, u32 loop_start, u32 skip) {
    reset_all();
    // Three frames: +1 steps, +1 steps, -1 steps.
    const u8 frames[3][9] = {{0x01, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11},
                             {0x01, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11},
                             {0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
    std::memcpy(aram_memory() + 0x40000, frames, sizeof frames);
    auto& c = channels[17];
    // The loop history is the decoder state before the frame holding the loop start.
    start_wave(c, 0x40000, 16, 9, 48, true, loop_start, 48, 16, 15, skip);
    connect(c, 0, 0x0D00, 0x7FFF);
    std::vector<int> out;
    for (unsigned f = 0; f < subframes; ++f) {
        s16 left[80], right[80];
        subframe(left, right, 0x4000);
        out.insert(out.end(), left, left + 80);
    }
    return out;
}

int scaled(int s) { return int((s * 0x7FFFLL) >> 15); }

void afc_voices() {
    std::vector<int> expected;
    for (int s = 1; s <= 32; ++s) expected.push_back(s);
    for (int s = 31; s >= 16; --s) expected.push_back(s);
    while (expected.size() < 160) {
        for (int s = 17; s <= 32; ++s) expected.push_back(s);
        for (int s = 31; s >= 16; --s) expected.push_back(s);
    }
    auto got = afc_play(2, 16, 0);
    bool exact = true;
    for (unsigned i = 0; i < 160; ++i) exact &= got[i] == scaled(expected[i]);
    expect(exact, "AFC voice decodes frames and loops with the saved history");

    // A loop start inside a frame decodes that frame and skips ahead.
    got = afc_play(1, 20, 0);
    expected.assign({});
    for (int s = 1; s <= 32; ++s) expected.push_back(s);
    for (int s = 31; s >= 16; --s) expected.push_back(s);
    for (int s = 21; s <= 32; ++s) expected.push_back(s);
    for (int s = 31; s >= 16; --s) expected.push_back(s);
    exact = true;
    for (unsigned i = 0; i < 76; ++i) exact &= got[i] == scaled(expected[i]);
    expect(exact, "AFC loop start inside a frame");

    // Starting at the loop point continues from the loop history.
    got = afc_play(1, 20, 20);
    exact = true;
    for (unsigned i = 0; i < 12; ++i) exact &= got[i] == scaled(21 + int(i));
    expect(exact, "AFC start at the loop point uses the loop history");

    // Starting elsewhere decodes from silence.
    got = afc_play(1, 16, 20);
    exact = true;
    for (unsigned i = 0; i < 12; ++i) exact &= got[i] == scaled(5 + int(i));
    for (unsigned i = 0; i < 16; ++i) exact &= got[12 + i] == scaled(15 - int(i));
    for (unsigned i = 0; i < 16; ++i) exact &= got[28 + i] == scaled(17 + int(i));
    expect(exact, "AFC start offset folded into the base address");
}

// JASAramStream moves the end of the current pass by editing the remaining count.
void stream_window() {
    reset_all();
    for (unsigned n = 0; n < 100; ++n) put_be16(0x50000 + n * 2, s16(n * 10 + 5));
    auto& c = channels[33];
    start_wave(c, 0x50000, 1, 16, 100, true, 0, 100);
    connect(c, 0, 0x0D00, 0x7FFF);
    s16 left[80], right[80];
    subframe(left, right);
    expect_eq<long long>(c.mCurrentSampleOffset + c.mSamplesPerBlock, 20, "stream remaining");
    c.mCurrentSampleOffset -= 10;  // This pass now ends at sample 90.
    subframe(left, right);
    bool exact = true;
    for (unsigned i = 0; i < 80; ++i) {
        const unsigned n = i < 10 ? 80 + i : i - 10;
        exact &= left[i] == scaled(int(n * 10 + 5));
    }
    expect(exact, "a shortened pass loops early");
    expect_eq<u32>(c.mSampleOffset, 0x50000 + 70 * 2, "read address after the loop");
}

void stop_and_pause() {
    reset_all();
    for (unsigned n = 0; n < 1000; ++n) put_be16(0x60000 + n * 2, 8000);
    auto& c = channels[48];
    start_wave(c, 0x60000, 1, 16, 1000, false, 0, 0);
    connect(c, 0, 0x0D00, 0x7FFF);
    s16 left[80], right[80];
    subframe(left, right);
    const u32 remaining = c.mCurrentSampleOffset;
    c.mPauseFlag = 1;
    subframe(left, right);
    expect(std::all_of(left, left + 80, [](s16 v) { return v == 0; }), "a paused voice is silent");
    expect_eq<u32>(c.mCurrentSampleOffset, remaining, "a paused voice keeps its position");
    c.mPauseFlag = 0;
    c.mForcedStop = 1;
    subframe(left, right);
    expect(left[0] > 7000 && left[79] == 0, "a forced stop fades to zero in one subframe");
    expect_eq<int>(c.mIsFinished, 1, "a forced stop finishes the voice");
    expect_eq<int>(c.mMixer[0].mBaseVolume, 0, "a forced stop leaves the volume at zero");
}

void gain_ramp() {
    reset_all();
    for (unsigned n = 0; n < 100; ++n) put_be16(0x70000 + n * 2, 16000);
    auto& c = channels[1];
    start_wave(c, 0x70000, 1, 16, 100, false, 0, 0);
    connect(c, 0, 0x0D00, 0);
    c.mMixer[0].mMixVolume = 0x4000;
    s16 left[80], right[80];
    subframe(left, right);
    bool exact = true;
    for (unsigned i = 0; i < 80; ++i) exact &= left[i] == s16((16000LL * (0x4000 * int(i + 1) / 80)) >> 15);
    expect(exact, "volume ramps linearly over the subframe");
    expect_eq<int>(c.mMixer[0].mBaseVolume, 0x4000, "the current volume reaches its target");
}

void automatic_mixer() {
    for (const unsigned pan : {0u, 127u}) {
        reset_all();
        for (unsigned n = 0; n < 100; ++n) put_be16(0x80000 + n * 2, 12000);
        auto& c = channels[2];
        start_wave(c, 0x80000, 1, 16, 100, false, 0, 0);
        c.mIsMixerInitialized = 1;
        c.mVolumeAndPan = u16(pan << 8);
        c.mCurrentMixerValue = 0x4000;
        c.mMixerLevel = 0x4000;
        s16 left[80], right[80];
        subframe(left, right);
        const s16 full = s16((12000LL * 0x4000) >> 15);
        if (pan == 0) expect(left[40] == full && right[40] == 0, "automatic pan 0 is left");
        else expect(left[40] == 0 && right[40] == full, "automatic pan 127 is right");
    }
}

void oscillators() {
    reset_all();
    auto& c = channels[3];
    c.mSamplesPerBlock = 16;
    c.mBytesPerBlock = 0;  // Square wave.
    c.mPitch = 4096;
    c.mIsPlaying = 1;
    c.mIsActive = 1;
    connect(c, 0, 0x0D00, 0x7FFF);
    s16 left[80], right[80];
    subframe(left, right);
    const s16 high = s16((0x4000LL * 0x7FFF) >> 15), low = s16((-0x4000LL * 0x7FFF) >> 15);
    bool exact = true;
    for (unsigned i = 0; i < 80; ++i) exact &= left[i] == ((i / 16) % 2 ? low : high);
    expect(exact, "square oscillator has a 32-sample period at unit pitch");
    expect_eq<int>(c.mIsFinished, 0, "oscillators play until stopped");

    auto& other = channels[4];
    other = c;
    other.mBytesPerBlock = 2;
    other.mIsPlaying = 1;
    subframe(left, right);
    expect_eq<int>(other.mIsFinished, 1, "an unimplemented oscillator stops its voice");
}

// Types 7 and 4 read the sine and triangle patterns after the resampler taps;
// type 11 reads pattern 2, which begin_frame rewrites. Two entries per sample at
// unit pitch, one at half pitch, nearest-lower.
void pattern_oscillators() {
    for (unsigned i = 0; i < 64; ++i) {
        resample_table[256 + i] = u16(s16(i * 300 - 9000));
        resample_table[320 + i] = u16(s16(9000 - i * 200));
        resample_table[384 + i] = 0;
    }
    resample_table[384 + 62] = 8191;
    resample_table[384 + 63] = 16383;
    reset_all();
    auto play = [](u16 type, u16 pitch) {
        auto& c = channels[5];
        std::memset(&c, 0, sizeof c);
        c.mBytesPerBlock = type;
        c.mPitch = pitch;
        c.mIsPlaying = 1;
        c.mIsActive = 1;
        connect(c, 0, 0x0D00, 0x7FFF);
    };
    auto gain = [](s16 sample) { return s16((sample * 0x7FFFLL) >> 15); };
    s16 left[80], right[80];

    play(7, 4096);
    subframe(left, right);
    bool exact = true;
    for (unsigned i = 0; i < 80; ++i) exact &= left[i] == gain(s16(resample_table[256 + (2 * i) % 64]));
    expect(exact, "type 7 plays the sine pattern, two entries per sample at unit pitch");
    expect_eq<int>(channels[5].mIsFinished, 0, "pattern oscillators play until stopped");

    play(4, 2048);
    subframe(left, right);
    exact = true;
    for (unsigned i = 0; i < 80; ++i) exact &= left[i] == gain(s16(resample_table[320 + i % 64]));
    expect(exact, "type 4 plays the triangle pattern, one entry per sample at half pitch");

    // Reference values of the frame recurrence from the table's seeds (8191, 16383).
    mixer.begin_frame();
    play(11, 2048);
    subframe(left, right);
    expect(left[0] == gain(2047) && left[1] == 0 && left[62] == gain(-8191) && left[63] == gain(32766),
           "the first frame rewrites pattern 2 from its seeds");
    mixer.begin_frame();
    play(11, 2048);
    subframe(left, right);
    expect(left[0] == gain(-6143) && left[1] == gain(2046) && left[62] == gain(8191) && left[63] == gain(-4),
           "pattern 2 keeps evolving every frame");

    for (unsigned i = 256; i < 512; ++i) resample_table[i] = 0;
    reset_all();
}

void filters() {
    reset_all();
    for (unsigned n = 0; n < 100; ++n) put_be16(0x90000 + n * 2, s16(n * 200));
    auto& c = channels[6];
    start_wave(c, 0x90000, 1, 16, 100, false, 0, 0);
    connect(c, 0, 0x0D00, 0x7FFF);
    for (auto& tap : c.mFir8FilterParam) tap = 0;
    c.mFir8FilterParam[7] = 0x4000;  // Newest input only, at half gain.
    c.mFilterMode = 8 | 0x20;        // The identity biquad passes samples through.
    s16 left[80], right[80];
    subframe(left, right);
    bool exact = true;
    for (unsigned i = 0; i < 80; ++i) exact &= left[i] == scaled(int(i * 200) / 2);
    expect(exact, "8-tap FIR and identity biquad");

    start_wave(c, 0x90000, 1, 16, 100, false, 0, 0);
    connect(c, 0, 0x0D00, 0x7FFF);
    c.mFilterMode = 0x20;
    c.mIirFilterParam[0] = 0x4000;  // y[n] = x[n-1] / 2.
    subframe(left, right);
    exact = left[0] == 0;
    for (unsigned i = 1; i < 80; ++i) exact &= left[i] == scaled(int((i - 1) * 200) / 2);
    expect(exact, "biquad delays by one sample");

    start_wave(c, 0x90000, 1, 16, 100, false, 0, 0);
    connect(c, 0, 0x0D00, 0x7FFF);
    c.mDistFilter = s16(-32768);  // 0x8000 unsigned: gain 256, clips at once.
    subframe(left, right);
    expect(left[0] == 0 && left[1] == scaled(32767) && left[79] == scaled(32767), "distortion gain saturates");
}

// An effect line returns what voices sent it `blocks` subframes later, eight
// samples into the window.
void effect_line() {
    reset_all();
    put_be16(0xA0000, 20000);
    for (unsigned n = 1; n < 400; ++n) put_be16(0xA0000 + n * 2, 0);
    auto& c = channels[7];
    start_wave(c, 0xA0000, 1, 16, 400, false, 0, 0);
    connect(c, 0, 0x0DC0, 0x7FFF);  // Effect line 0's input only.
    alignas(32) static s16 history[2 * 80];
    std::memset(history, 0, sizeof history);
    auto& fx = effects[0];
    fx.mBufferStatus = 2;  // Filter after the outputs; zero taps: no feedback.
    fx._02 = 2;
    fx.mAudioBuffer = history;
    fx._08 = 0x0D00;
    fx._0A = 0x7FFF;
    s16 left[80], right[80];
    bool silent = true;
    for (unsigned f = 0; f < 2; ++f) {
        subframe(left, right);
        silent &= std::all_of(left, left + 80, [](s16 v) { return v == 0; });
    }
    expect(silent, "effect line is silent until its delay passes");
    expect_eq<int>(history[0], scaled(20000), "the send is stored in the line's history");
    subframe(left, right);
    const s16 expected = s16((scaled(20000) * 0x7FFFLL) >> 15);
    expect(left[8] == expected && left[7] == 0 && left[9] == 0, "the return arrives two subframes and eight samples later");
}

// The DSP thread and its mailbox, as JASAudioThread drives them.
OSMessageQueue dsp_queue;
OSMessage dsp_messages[8];
std::atomic<int> setup_acknowledged{0};

void dsp_callback(void*) {
    while (DSPCheckMailFromDSP() == 0) {}
    const u32 mail = DSPReadMailFromDSP();
    if (mail >> 16 != 0xF355) return;
    if ((mail & 0xFF00) == 0xFF00) OSSendMessage(&dsp_queue, reinterpret_cast<OSMessage>(std::uintptr_t{1}), OS_MESSAGE_NOBLOCK);
    else DspFinishWork(u16(mail));
}

void acknowledge(u16) {
    ++setup_acknowledged;
    OSSendMessage(&dsp_queue, reinterpret_cast<OSMessage>(std::uintptr_t{2}), OS_MESSAGE_NOBLOCK);
}

void frame_protocol() {
    reset_all();
    OSInitMessageQueue(&dsp_queue, dsp_messages, 8);
    DspBoot(dsp_callback);
    dsp_setup(tables(), acknowledge);
    OSMessage message = nullptr;
    OSReceiveMessage(&dsp_queue, &message, OS_MESSAGE_BLOCK);
    expect(message == reinterpret_cast<OSMessage>(std::uintptr_t{2}) && setup_acknowledged == 1,
           "table setup is acknowledged through the work queue");

    for (unsigned n = 0; n < 200; ++n) put_be16(0xB0000 + n * 2, s16(n + 1));
    auto& c = channels[20];
    start_wave(c, 0xB0000, 1, 16, 200, false, 0, 0);
    connect(c, 0, 0x0D00, 0x7FFF);
    connect(c, 1, 0x0D60, 0x7FFF);
    alignas(32) static s16 buffer[2 * 160];
    std::memset(buffer, 0x55, sizeof buffer);
    DsetMixerLevel(4.0f);
    dsp_sync_frame(2, buffer, buffer + 160, 0x4000);
    for (unsigned sub = 0; sub < 2; ++sub) {
        // The second subframe goes through JAudio's own release call.
        for (unsigned g = 0; g < 4; ++g) {
            if (sub) DSPReleaseHalt2(g);
            else dsp_release(g, active_map(g));
        }
        message = nullptr;
        OSReceiveMessage(&dsp_queue, &message, OS_MESSAGE_BLOCK);
        expect(message == reinterpret_cast<OSMessage>(std::uintptr_t{1}), "each subframe ends with a frame mail");
    }
    bool exact = true;
    for (unsigned i = 0; i < 160; ++i)
        exact &= buffer[i] == scaled(int(i + 1)) && buffer[160 + i] == scaled(int(i + 1));
    expect(exact, "subframes fill the left and right planes in order");
    const auto stats = dsp_stats();
    expect(stats.frames == 1 && stats.subframes == 2 && stats.mails == 3, "frame, subframe and mail counts");
    expect(DSPCheckMailFromDSP() == 0, "every mail was read");
}

// JAudio's own DSP_CreateMap2 (JASDSPInterface.cpp) reads JASDsp::CH_BUF.
}

u16 DSP_CreateMap2(u32 group) { return active_map(group); }

namespace {

// AI DMA: blocks latch at the end of the previous one and raise the interrupt.
class ManualOutput final : public AudioOutput {
public:
    void open(unsigned rate, AudioPull p, void* c) override {
        sample_rate = rate;
        pull = p;
        context = c;
    }
    void close() noexcept override { pull = nullptr; }
    unsigned sample_rate = 0;
    AudioPull pull = nullptr;
    void* context = nullptr;
};
ManualOutput manual;

OSMessageQueue ai_queue;
OSMessage ai_messages[8];
std::atomic<int> ai_interrupts{0};

void dma_callback() {
    ++ai_interrupts;
    OSSendMessage(&ai_queue, reinterpret_cast<OSMessage>(std::uintptr_t{1}), OS_MESSAGE_NOBLOCK);
}

std::vector<s16> pull_frames(std::size_t frames) {
    std::vector<s16> out(frames * 2);
    std::thread([&] { manual.pull(manual.context, out.data(), frames); }).join();
    return out;
}

void ai_dma() {
    OSInitMessageQueue(&ai_queue, ai_messages, 8);
    AIInit(nullptr);
    expect_eq<unsigned>(manual.sample_rate, 32028, "AI opens the device at 32 kHz");
    expect_eq<u32>(AIGetDSPSampleRate(), 0, "AI starts at the 32 kHz selector");
    AIRegisterDMACallback(dma_callback);
    // Blocks of 560 frames, as JASDriver programs them; samples are right channel first.
    alignas(32) static s16 a[1120], b[1120];
    for (unsigned i = 0; i < 560; ++i) {
        a[i * 2] = s16(i);
        a[i * 2 + 1] = s16(-int(i));
        b[i * 2] = s16(1000 + i);
        b[i * 2 + 1] = s16(-1000 - int(i));
    }
    ai_init_dma(a, sizeof a);
    AIStartDMA();
    ai_init_dma(b, sizeof b);
    auto out = pull_frames(500);
    expect(out[0] == 0 && out[2] == -1 && out[3] == 1, "AI plays left then right");
    expect_eq<int>(ai_interrupts.load(), 0, "no interrupt inside a block");
    out = pull_frames(100);
    expect(out[120] == -1000 && out[121] == 1000, "the programmed block follows");
    OSMessage message;
    OSReceiveMessage(&ai_queue, &message, OS_MESSAGE_BLOCK);
    expect_eq<int>(ai_interrupts.load(), 1, "one interrupt per finished block");
    // Nothing programmed in time: the block repeats after a bounded wait.
    out = pull_frames(560);
    OSReceiveMessage(&ai_queue, &message, OS_MESSAGE_BLOCK);
    expect(out[1040] == -1000 && out[1041] == 1000, "an unprogrammed DMA replays its block");
    const auto stats = ai_stats();
    expect(stats.completions == 2 && stats.repeats == 1 && stats.frames == 1160, "AI completions, repeats and frames");
    AIStopDMA();
    out = pull_frames(10);
    expect(std::all_of(out.begin(), out.end(), [](s16 v) { return v == 0; }), "a stopped DMA plays silence");
}

int run_tests() {
    make_tables();
    wave_decoding();
    pcm_direct_mix();
    resampling();
    afc_voices();
    stream_window();
    stop_and_pause();
    gain_ramp();
    automatic_mixer();
    oscillators();
    pattern_oscillators();
    filters();
    effect_line();
    frame_protocol();
    ai_dma();
    return failures;
}

}

int main() {
    initialize_os(std::size_t{4} << 20);
    set_audio_output(&manual);
    const int result = run_main_thread(run_tests);
    std::printf("%s\n", result ? "audio: failures" : "audio: ok");
    std::fflush(stdout);
    std::_Exit(result ? 1 : 0);
}
