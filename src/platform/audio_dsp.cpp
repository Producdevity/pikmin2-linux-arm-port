// The console's audio DSP: Starlet's model of the game's JASystem microcode (starlet::dsp) behind
// the SDK's DSP calls, with starlet::os interrupts, starlet::ar's ARAM and the game's memory.
// JAudio's own DSP driver (src/JSystem/JAudio/dsp) talks to it; the audio interface that plays
// the mixed frames is starlet::ai.
//
// Development: P2_DSP_RECORD=FILE records what the CPU hands the model, for Starlet's
// tools/dsp_replay; P2_AUDIO_DSP_STATS=1 logs the model's CPU time every 10 s.
#include "starlet/ai/ai.hpp"
#include "starlet/ar/ar.hpp"
#include "starlet/dsp/microcode.hpp"
#include "starlet/dsp/recording.hpp"
#include "starlet/os/game_memory.hpp"
#include "starlet/os/guest_cpu.hpp"
#include "starlet/os/host_allocation.hpp"

#include "Dolphin/dsp.h"
#include "JSystem/JAudio/JAS/JASDsp.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace {

using starlet::dsp::DmaData;

// Physical addresses are native ones (window base 0): game memory lies below 64 MiB.
constexpr std::uint32_t kMainSize = 0x04000000;
constexpr std::uint32_t kPhysicalMask = 0x3FFFFFFF;
constexpr std::uint32_t kResetLoad = 0x01000000;

// The DSP control register: the DSP, ARAM and AI interrupts (0x80, 0x20, 0x08) are acknowledged
// by writing 1; PIINT (0x2) interrupts the DSP.
constexpr u16 kControlAcknowledge = 0xA8;
constexpr u16 kControlCpuInterrupt = 0x2;

std::uint32_t physical(const void* pointer) {
    return std::uint32_t(reinterpret_cast<std::uintptr_t>(pointer)) & kPhysicalMask;
}

// The structures JAudio shares with the DSP are in host byte order. The DSP reads big-endian
// words: a 16-bit field is one host word, a 32-bit field two with the high one first.
// JASDsp::TChannel's 32-bit fields are at 0x068-0x077 and 0x10C-0x11F.
bool voice_wide_word(std::uint32_t word) { return (word >= 0x34 && word < 0x3C) || (word >= 0x86 && word < 0x90); }

void swap_voice_fields(std::uint16_t* words, std::uint32_t count) {
    for (std::uint32_t i = 0; i + 1 < count; i += 2)
        if (voice_wide_word(i)) std::swap(words[i], words[i + 1]);
}

// An effect line is 16 DSP words with the ring buffer's 32-bit address at word 2; JASDsp::Fxline
// holds a native pointer there.
constexpr std::uint32_t kEffectLineWords = 16;

void effect_words(const JASDsp::Fxline* lines, std::uint16_t* words, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i) {
        const JASDsp::Fxline& line = lines[i / kEffectLineWords];
        const std::uint32_t ring = line.mAudioBuffer ? starlet::os::native_to_physical(line.mAudioBuffer) : 0;
        switch (i % kEffectLineWords) {
        case 0: words[i] = line.mBufferStatus; break;
        case 1: words[i] = line._02; break;
        case 2: words[i] = std::uint16_t(ring >> 16); break;
        case 3: words[i] = std::uint16_t(ring); break;
        case 4: words[i] = line._08; break;
        case 5: words[i] = line._0A; break;
        case 6: words[i] = line._0C; break;
        case 7: words[i] = line._0E; break;
        default: words[i] = line._10[i % kEffectLineWords - 8]; break;
        }
    }
}

// What the DSP's DMA reads at `address`. The effect-line table is read from its start.
bool dsp_words(std::uint32_t address, std::uint16_t* words, std::uint32_t count, DmaData data) {
    if (data == DmaData::effects) {
        const std::uint32_t lines = (count + kEffectLineWords - 1) / kEffectLineWords;
        const auto* table = static_cast<const JASDsp::Fxline*>(
            starlet::os::hardware_to_native(address, lines * sizeof(JASDsp::Fxline)));
        if (!table) return false;
        effect_words(table, words, count);
        return true;
    }
    const void* host = starlet::os::hardware_to_native(address, count * 2);
    if (!host) return false;
    std::memcpy(words, host, count * 2);
    if (data == DmaData::voice) swap_voice_fields(words, count);
    return true;
}

bool store_dsp_words(std::uint32_t address, const std::uint16_t* words, std::uint32_t count, DmaData data) {
    if (data == DmaData::effects) return false;
    auto* host = static_cast<std::uint16_t*>(starlet::os::hardware_to_native(address, count * 2));
    if (!host) return false;
    std::memcpy(host, words, count * 2);
    if (data == DmaData::voice) swap_voice_fields(host, count);
    return true;
}

class Recording {
public:
    // Opened before the game runs, so the record holds every ARAM transfer.
    Recording() {
        const char* path = std::getenv("P2_DSP_RECORD");
        if (!path) return;
        if (!recorder_.open(path)) {
            std::fprintf(stderr, "p2: P2_DSP_RECORD: cannot write %s\n", path);
            return;
        }
        shadow_.assign(kMainSize, 0);
        starlet::ar::observe_writes([](std::uint32_t address, const std::uint8_t* data, std::uint32_t size) {
            starlet::os::host_allocation_scope host;
            instance().recorder_.aram_write(address, data, size);
        });
        std::atexit([] { instance().recorder_.close(); });
    }
    static Recording& instance();

    bool active() const { return recorder_.active(); }
    starlet::dsp::Recorder& recorder() { return recorder_; }

    // The console's boot ROM handshake and task upload, as the SDK's __DSP_boot_task performs it.
    void boot(const DSPTaskInfo& task, const std::vector<std::uint16_t>& code, std::uint32_t hash, u16 control) {
        // Leaving reset, the DSP loads 4 KiB from 0x01000000 into its instruction memory.
        recorder_.main_access(kResetLoad, shadow_.data() + kResetLoad, 0x1000);
        for (u16 value : {0x0004, 0x08AC, 0x0805, 0x0844, 0x0864, 0x0854, 0x0954, 0x0954}) recorder_.control(value);
        recorder_.control(control);
        recorder_.mail_out(0x8071FEED, false);
        const std::uint32_t iram = physical(task.iram_mmem_addr);
        const std::uint32_t dram = physical(task.dram_mmem_addr);
        for (std::uint32_t mail : {0x80F3A001u, iram, 0x80F3A002u, std::uint32_t(task.iram_length), 0x80F3C002u,
                                   std::uint32_t(task.iram_addr), 0x80F3B002u, dram, 0x80F3D001u,
                                   std::uint32_t(task.dsp_init_vector)})
            recorder_.mail_in(mail);
        read(iram, code.data(), std::uint32_t(code.size()));
        recorder_.microcode(hash, iram, task.iram_length, u16(task.dsp_init_vector));
    }

    void read(std::uint32_t address, const std::uint16_t* words, std::uint32_t count) {
        if (address + std::uint64_t(count) * 2 > kMainSize) return;
        store(address, words, count);
        recorder_.main_access(address, shadow_.data() + address, count * 2);
    }
    void write(std::uint32_t address, const std::uint16_t* words, std::uint32_t count, DmaData data) {
        if (address + std::uint64_t(count) * 2 > kMainSize) return;
        std::vector<std::uint16_t> before(count);
        if (dsp_words(address, before.data(), count, data)) store(address, before.data(), count);
        recorder_.main_access(address, shadow_.data() + address, count * 2);
        store(address, words, count);
    }

private:
    void store(std::uint32_t address, const std::uint16_t* words, std::uint32_t count) {
        for (std::uint32_t i = 0; i < count; ++i) {
            shadow_[address + 2 * i] = std::uint8_t(words[i] >> 8);
            shadow_[address + 2 * i + 1] = std::uint8_t(words[i]);
        }
    }

    starlet::dsp::Recorder recorder_{kMainSize};
    std::vector<std::uint8_t> shadow_;
};

Recording& Recording::instance() {
    static Recording* recording = new Recording();
    return *recording;
}
[[maybe_unused]] Recording& recording_at_startup = Recording::instance();

class Dsp final : public starlet::dsp::Host {
public:
    void boot(DSPTaskInfo* task) {
        starlet::os::host_allocation_scope host;
        // dsptask.c's jdsp holds the microcode as host-order words; the hash is over its bytes.
        std::vector<std::uint16_t> code(task->iram_length / 2);
        if (!dsp_words(physical(task->iram_mmem_addr), code.data(), std::uint32_t(code.size()), DmaData::table))
            code.clear();
        std::vector<std::uint8_t> bytes(code.size() * 2);
        for (std::size_t i = 0; i < code.size(); ++i) {
            bytes[2 * i] = std::uint8_t(code[i] >> 8);
            bytes[2 * i + 1] = std::uint8_t(code[i]);
        }
        const std::uint32_t hash = starlet::dsp::microcode_hash(bytes.data(), std::uint32_t(bytes.size()));
        starlet::dsp::Options options;
        // Inline on the thread that sends the mails: a render thread cost more in waits and wakes
        // than the mixing it moved (Sunshine on the H700).
        options.render_inline = true;
        if (const char* stats = std::getenv("P2_AUDIO_DSP_STATS")) options.verbosity = std::atoi(stats);
        // JAudio's audio thread queues one message per AI interrupt in a 16-entry queue; queued
        // interrupts after a long stall would fill it and drop the DSP's frame message.
        starlet::ai::latch_interrupts(true);
        if (Recording::instance().active()) Recording::instance().boot(*task, code, hash, control_);
        model_ = starlet::dsp::create_microcode(hash, *this, options);
        if (!model_) {
            std::fprintf(stderr, "p2: no DSP model for microcode %08x\n", hash);
            std::abort();
        }
        model_->start();
    }
    // The model and the recorder allocate on the calling guest thread: from malloc, not a game heap.
    void mail_to_dsp(std::uint32_t mail) {
        starlet::os::host_allocation_scope host;
        if (Recording::instance().active()) Recording::instance().recorder().mail_in(mail);
        if (model_) model_->mail(mail);
    }
    u16 control() const { return control_; }
    void write_control(u16 value) {
        starlet::os::host_allocation_scope host;
        if (Recording::instance().active()) Recording::instance().recorder().control(value);
        control_ = u16(value & ~(kControlAcknowledge | kControlCpuInterrupt));
        if ((value & kControlCpuInterrupt) && model_) model_->cpu_interrupt();
    }
    bool mail_waiting() {
        std::lock_guard<std::mutex> lock(mutex_);
        return !from_dsp_.empty();
    }
    // A mail with the interrupt raises it when it reaches the mailbox, after the CPU has read the
    // ones before it.
    std::uint32_t read_mail() {
        bool raise = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (from_dsp_.empty()) return last_read_;
            last_read_ = from_dsp_.front().mail;
            from_dsp_.pop_front();
            raise = !from_dsp_.empty() && from_dsp_.front().interrupt;
        }
        if (raise) raise_cpu_interrupt();
        return last_read_;
    }

    void send_mail(std::uint32_t mail, bool interrupt) override {
        if (Recording::instance().active()) Recording::instance().recorder().mail_out(mail, interrupt);
        bool raise = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            raise = interrupt && from_dsp_.empty();
            from_dsp_.push_back({mail, interrupt});
        }
        if (raise) raise_cpu_interrupt();
    }
    void raise_interrupt() override {
        if (Recording::instance().active()) Recording::instance().recorder().interrupt();
        raise_cpu_interrupt();
    }
    void post_interrupt() override { raise_interrupt(); }
    // Every DMA goes through read_main and write_main.
    std::uint8_t* main_memory(std::uint32_t, std::uint32_t) override { return nullptr; }
    bool read_main(std::uint32_t address, std::uint16_t* words, std::uint32_t count, DmaData data) override {
        address &= kPhysicalMask;
        if (!dsp_words(address, words, count, data)) return false;
        if (Recording::instance().active()) Recording::instance().read(address, words, count);
        return true;
    }
    bool write_main(std::uint32_t address, const std::uint16_t* words, std::uint32_t count, DmaData data) override {
        address &= kPhysicalMask;
        if (Recording::instance().active()) Recording::instance().write(address, words, count, data);
        return store_dsp_words(address, words, count, data);
    }
    const std::uint8_t* aram() override { return starlet::ar::memory(); }
    void log(const char* line) override { std::fprintf(stderr, "p2: audio: %s\n", line); }

private:
    struct Mail {
        std::uint32_t mail;
        bool interrupt;
    };
    static void raise_cpu_interrupt() {
        starlet::os::raise_interrupt([] { __DSPHandler(0, nullptr); });
    }

    std::unique_ptr<starlet::dsp::Microcode> model_;
    std::mutex mutex_;
    std::deque<Mail> from_dsp_;
    std::uint32_t last_read_ = 0;
    // As the boot ROM leaves it: DSP, ARAM and AI interrupts unmasked.
    u16 control_ = 0x0950;
};

// Never destroyed: guest threads may still use it while the process exits.
Dsp& dsp = *new Dsp();

}

// The SDK's DSP calls (dsp.c, dsp_task.c). The game runs only the audio task, so there is no task
// switching. osdsp_task.c's __DSPHandler acknowledges its interrupt through __DSPRegs, which the
// model does not need.
extern "C" {

DSPTaskInfo* __DSP_tmp_task;
DSPTaskInfo* __DSP_curr_task;
DSPTaskInfo* __DSP_first_task;
DSPTaskInfo* __DSP_last_task;

void DSPInit() {}
u32 DSPCheckMailToDSP() { return 0; }
u32 DSPCheckMailFromDSP() { return dsp.mail_waiting() ? 1 : 0; }
u32 DSPReadMailFromDSP() { return dsp.read_mail(); }
void DSPSendMailToDSP(u32 mail) { dsp.mail_to_dsp(mail); }
void DSPAssertInt() { dsp.write_control(u16((dsp.control() & ~kControlAcknowledge) | kControlCpuInterrupt)); }
void __DSP_boot_task(DSPTaskInfo* task) {
    __DSP_curr_task = task;
    dsp.boot(task);
}
void __DSP_insert_task(DSPTaskInfo*) {}
void __DSP_exec_task(DSPTaskInfo*, DSPTaskInfo*) {}
void __DSP_remove_task(DSPTaskInfo*) {}

}
