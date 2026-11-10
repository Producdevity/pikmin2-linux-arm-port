// The GPU thread: decodes the game's GX command stream with Starlet and hands
// draws, copies and presentation to the OpenGL ES renderer, in command order.
#include "graphics/gx_bridge.hpp"
#include "platform/frame_trace.hpp"
#include "graphics/gx_internal.hpp"

#include "platform/host_allocation.hpp"
#include "platform/low_memory.hpp"
#include "platform/os_core.hpp"
#include "platform/thread_name.hpp"

#include "starlet/gx/decoder.hpp"
#include "starlet/gx/display_copy.hpp"
#include "starlet/gx/gles/renderer.hpp"
#include "starlet/gx/texture_copy.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>

namespace p2::graphics {
namespace {

using namespace starlet::gx;
using p2::platform::gx_visible;
using p2::platform::host_allocation_scope;

// Every GX address is a native address the game can hand to the GPU: the arena
// or the executable image. Memory holds canonical (big-endian) GX bytes.
// Arrays the game fills with native numbers for the GX (shadow geometry) are
// registered by their owners; everything else in game memory is file data or
// bytes, which the GX reads as stored. Used by the GPU thread only: registrations
// are posted to it in FIFO order.
class HostOrderArrays {
public:
    void add(std::uintptr_t begin, std::size_t bytes) { ranges_[begin] = begin + bytes; }
    void remove(std::uintptr_t begin) { ranges_.erase(begin); }
    // The registered range containing address, or {0, 0}.
    std::pair<std::uintptr_t, std::uintptr_t> find(std::uintptr_t address) const {
        if (ranges_.empty()) return {0, 0};
        auto it = ranges_.upper_bound(address);
        if (it == ranges_.begin()) return {0, 0};
        --it;
        return address < it->second ? std::make_pair(it->first, it->second) : std::make_pair(std::uintptr_t{0}, std::uintptr_t{0});
    }
    // Byte-swaps the 32-bit words of [address, address + size) that lie in registered ranges.
    void to_canonical(std::uintptr_t address, std::uint8_t* bytes, std::size_t size) const {
        if (ranges_.empty()) return;
        auto it = ranges_.upper_bound(address);
        if (it != ranges_.begin()) --it;
        for (; it != ranges_.end() && it->first < address + size; ++it) {
            const std::uintptr_t begin = std::max(it->first, address), end = std::min(it->second, address + size);
            for (std::uintptr_t word = it->first + ((begin - it->first) & ~std::uintptr_t{3}); word + 4 <= end; word += 4) {
                if (word < address) continue;
                std::uint8_t* w = bytes + (word - address);
                std::swap(w[0], w[3]);
                std::swap(w[1], w[2]);
            }
        }
    }

private:
    std::map<std::uintptr_t, std::uintptr_t> ranges_;
};

HostOrderArrays& host_order_arrays() {
    static HostOrderArrays* arrays = [] {
        host_allocation_scope host;
        return new HostOrderArrays;
    }();
    return *arrays;
}

// Write generations of the arena's 4 KiB pages. Console code must flush the data cache
// (DCFlushRange, DCStoreRange) before the GPU reads what the CPU wrote, and every DMA
// into memory (disc, ARAM, card, THP) reports its range, so a page's generation changes
// whenever bytes the GPU reads can have changed. Starlet then hashes a texture's source
// only when its pages changed (and every 16th frame regardless).
class PageGenerations {
public:
    static PageGenerations& get() {
        static PageGenerations pages;
        return pages;
    }
    void wrote(const void* data, std::size_t bytes) {
        std::size_t first, end;
        if (!range(data, bytes, first, end)) return;
        const auto generation = counter_.fetch_add(1, std::memory_order_relaxed) + 1;
        for (auto i = first; i < end; ++i) pages_[i].store(generation, std::memory_order_relaxed);
    }
    // The newest generation over the range; 0 when it lies outside the arena.
    std::uint64_t generation(const void* data, std::size_t bytes) const {
        std::size_t first, end;
        if (!range(data, bytes, first, end)) return 0;
        std::uint64_t newest = 0;
        for (auto i = first; i < end; ++i) newest = std::max(newest, pages_[i].load(std::memory_order_relaxed));
        return newest;
    }

private:
    static constexpr std::size_t page = 4096;
    PageGenerations() {
        const auto& arena = p2::platform::arena();
        count_ = (arena.size + page - 1) / page;
        pages_.reset(new std::atomic<std::uint64_t>[count_]);
        for (std::size_t i = 0; i < count_; ++i) pages_[i].store(1, std::memory_order_relaxed);
    }
    bool range(const void* data, std::size_t bytes, std::size_t& first, std::size_t& end) const {
        const auto& arena = p2::platform::arena();
        const auto* p = static_cast<const std::uint8_t*>(data);
        if (!arena.base || !bytes || p < arena.base || p + bytes > arena.base + arena.size) return false;
        first = std::size_t(p - arena.base) / page;
        end = (std::size_t(p - arena.base) + bytes + page - 1) / page;
        return end <= count_;
    }
    std::unique_ptr<std::atomic<std::uint64_t>[]> pages_;
    std::size_t count_ = 0;
    std::atomic<std::uint64_t> counter_{1};
};

void note_cpu_write(const void* data, std::size_t bytes) { PageGenerations::get().wrote(data, bytes); }

// Every GX address is a native address the game can hand to the GPU: the arena
// or the executable image. Memory holds canonical (big-endian) GX bytes, except
// registered host-order arrays.
class GuestMemory final : public MemoryReader {
public:
    GuestMemory() {
        PageGenerations::get();
        p2::platform::set_cpu_write_observer(note_cpu_write);
    }
    bool copy(std::uint32_t address, std::uint8_t* destination, std::size_t size) override {
        const void* source = pointer(address);
        if (!gx_visible(source, size)) return fail(address, size);
        std::memcpy(destination, source, size);
        host_order_arrays().to_canonical(reinterpret_cast<std::uintptr_t>(source), destination, size);
        return true;
    }
    // Matrix and light arrays (J3D's draw and normal matrices, texture matrices) hold
    // native floats the CPU computed this frame.
    bool copy_indexed_xf(std::uint8_t, std::uint32_t address, std::uint8_t* destination, std::size_t size) override {
        const void* source = pointer(address);
        if (!gx_visible(source, size)) return fail(address, size);
        // A few words per load, thousands of loads per frame: swapped inline, not through memcpy.
        const auto* from = static_cast<const std::uint8_t*>(source);
        std::size_t i = 0;
        for (; i + 4 <= size; i += 4) {
            std::uint32_t word;
            std::memcpy(&word, from + i, 4);
            word = __builtin_bswap32(word);
            std::memcpy(destination + i, &word, 4);
        }
        for (; i < size; ++i) destination[i] = from[i];
        return true;
    }
    ByteView view(std::uint32_t address, std::size_t size) override {
        const void* source = pointer(address);
        if (!gx_visible(source, size)) return {};
        const auto native = reinterpret_cast<std::uintptr_t>(source);
        const auto range = host_order_arrays().find(native);
        if (range.second && range.first < native + size) return {};  // Needs conversion: use copy().
        // Starlet asks for a texture source's generation by its pointer after viewing it.
        viewed_[source] = size;
        return {static_cast<const std::uint8_t*>(source), size};
    }
    std::uint64_t source_generation(const void* data) override {
        const auto found = viewed_.find(data);
        return found == viewed_.end() ? 0 : generation(data, found->second);
    }
    // Display-list payloads parsed in place: their pages' generation names their bytes.
    SourceIdentity source_identity(const void* bytes, std::size_t size) override { return {bytes, generation(bytes, size)}; }
    // Vertex array spans a resident geometry consumed.
    std::uint64_t range_generation(const MemoryArrayView&, std::uint32_t address, std::size_t size) override {
        return generation(pointer(address), size);
    }
    // Display lists are parsed in the game's memory instead of a copy, as the GPU reads them.
    ByteView begin_borrow(std::uint32_t address, std::size_t size) override {
        const void* source = pointer(address);
        if (!gx_visible(source, size)) return {};
        const auto native = reinterpret_cast<std::uintptr_t>(source);
        const auto range = host_order_arrays().find(native);
        if (range.second && range.first < native + size) return {};
        return {static_cast<const std::uint8_t*>(source), size};
    }
    void end_borrow() override {}
    MemoryArrayView array_view(std::uint32_t address) override {
        const auto* source = static_cast<const std::uint8_t*>(pointer(address));
        if (!gx_visible(source, 1)) return {};
        MemoryArrayView v;
        const auto range = host_order_arrays().find(reinterpret_cast<std::uintptr_t>(source));
        if (range.second) {
            v.bytes = {source, std::size_t(range.second - reinterpret_cast<std::uintptr_t>(source))};
            v.host_order = true;
            return v;
        }
        std::size_t size = 1;
        // The array runs to the end of its region (arena or image).
        const auto& arena = p2::platform::arena();
        if (source >= arena.base && source < arena.base + arena.size) {
            size = std::size_t(arena.base + arena.size - source);
        } else {
            std::uintptr_t begin = 0, end = 0;
            p2::platform::image_range(begin, end);
            size = std::size_t(end - reinterpret_cast<std::uintptr_t>(source));
        }
        v.bytes = {source, size};
        return v;
    }

private:
    static const void* pointer(std::uint32_t address) { return p2::platform::physical_to_native(address); }
    // Page generations; unknown (0) for host-order arrays, which native code writes without reporting.
    static std::uint64_t generation(const void* data, std::size_t size) {
        const auto native = reinterpret_cast<std::uintptr_t>(data);
        const auto range = host_order_arrays().find(native);
        if (range.second && range.first < native + size) return 0;
        return PageGenerations::get().generation(data, size);
    }
    bool fail(std::uint32_t address, std::size_t size) {
        if (reported_++ < 8) std::fprintf(stderr, "p2: gx: read of 0x%x bytes at 0x%08x outside game memory\n", unsigned(size), address);
        return false;
    }
    unsigned reported_ = 0;
    std::unordered_map<const void*, std::size_t> viewed_;
};

struct FrameBufferInfo {
    unsigned width = 0, height = 0;
    std::size_t stride = 0;
};

struct Job {
    std::vector<std::uint8_t> bytes;
    std::function<void()> call;
};

class Gpu final : public CommandSink {
public:
    explicit Gpu(GpuSetup setup) : setup_(std::move(setup)), renderer_(*setup_.renderer) {
        thread_ = std::thread([this] { run(); });
    }
    ~Gpu() {
        post({{}, [this] { stopping_ = true; }});
        thread_.join();
    }

    void post(Job job) {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.push_back(std::move(job));
        ++posted_;
        wake_.notify_one();
    }
    void drain() {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::uint64_t target = posted_;
        done_.wait(lock, [&] { return completed_ >= target; });
    }
    bool idle() {
        std::lock_guard<std::mutex> lock(mutex_);
        return completed_ >= posted_;
    }

    bool draw(const State& state, const Draw& draw, MemoryReader& memory) override {
        try {
            draw_checked(state, draw, memory);
        } catch (const std::exception& error) {
            // A draw the renderer cannot take is reported and skipped: the console's GPU
            // would draw something, and the stream after it stays valid. Each kind of
            // failure is reported once, so a frequent one cannot hide the others.
            ++draw_failures_;
            if (reported_failures_.size() < 64 && reported_failures_.insert(error.what()).second) {
                auto f = [&](std::uint16_t a) { float v; const auto w = state.xf(a); std::memcpy(&v, &w, 4); return v; };
                std::fprintf(stderr, "p2: gx: draw skipped at retrace %u: %s (vat %u, %u vertices, cp a0=%08x a1=%08x a2=%08x b0=%08x vcd %08x/%08x, "
                             "xf viewport scale %g %g %g offset %g %g %g)\n",
                             retraces_, error.what(), draw.vat, draw.total_vertices(), state.cp(0xa0), state.cp(0xa1), state.cp(0xa2),
                             state.cp(0xb0), state.cp(0x50), state.cp(0x60), f(0x101a), f(0x101b), f(0x101c), f(0x101d), f(0x101e), f(0x101f));
            }
        }
        return true;
    }

    void draw_checked(const State& state, const Draw& draw, MemoryReader& memory) {
        if (trace_draws_ > 0 && retraces_ >= trace_from_) {
            --trace_draws_;
            auto f = [&](std::uint16_t a) { float v; const auto w = state.xf(a); std::memcpy(&v, &w, 4); return v; };
            std::printf("gx draw: prim 0x%02x vat %u verts %u viewport %g %g %g %g %g %g proj %g %g %g %g %g %g type %u "
                        "pos0 %g %g %g %g gen 0x%06x vtx %02x%02x%02x%02x mtxidx %u row %g %g %g %g | %g %g %g %g | %g %g %g %g "
                        "normal %u pnidx %u bprev %llu xfrev %llu xfmem %llu retrace %u bpstate %llu tevreg %06x %06x\n",
                        draw.primitive, draw.vat, draw.total_vertices(), f(0x101a), f(0x101b), f(0x101c), f(0x101d),
                        f(0x101e), f(0x101f), f(0x1020), f(0x1021), f(0x1022), f(0x1023), f(0x1024), f(0x1025),
                        state.xf(0x1026), f(0), f(1), f(2), f(3), state.bp(0), draw.vertices.data[0], draw.vertices.data[1],
                        draw.vertices.data[2], draw.vertices.data[3], state.matrix_index(0),
                        f(state.matrix_index(0) * 4u + 0), f(state.matrix_index(0) * 4u + 1), f(state.matrix_index(0) * 4u + 2),
                        f(state.matrix_index(0) * 4u + 3), f(state.matrix_index(0) * 4u + 4), f(state.matrix_index(0) * 4u + 5),
                        f(state.matrix_index(0) * 4u + 6), f(state.matrix_index(0) * 4u + 7), f(state.matrix_index(0) * 4u + 8),
                        f(state.matrix_index(0) * 4u + 9), f(state.matrix_index(0) * 4u + 10), f(state.matrix_index(0) * 4u + 11),
                        unsigned(draw.layout.normal.mode), unsigned(draw.layout.matrix_indices[0]),
                        (unsigned long long)state.bp_state_revision(), (unsigned long long)state.xf_register_revision(),
                        (unsigned long long)state.xf_memory_revision(), retraces_, (unsigned long long)state.bp_state_revision(),
                        state.bp(0xe2), state.bp(0xe3));
            // Which BP registers changed since the previous traced draw.
            static std::uint32_t previous_bp[256] = {};
            std::printf("gx bp changes:");
            for (unsigned a = 0; a < 256; ++a)
                if (state.bp(std::uint8_t(a)) != previous_bp[a]) { std::printf(" %02x=%06x", a, state.bp(std::uint8_t(a))); previous_bp[a] = state.bp(std::uint8_t(a)); }
            std::printf("\n");
        }
        renderer_.draw_direct(state, draw, memory, TextureCmprModel::gx_candidate_v1);
    }
    bool bp_write(const State& state, std::uint8_t address, std::uint32_t value) override {
        switch (address) {
        case 0x45:  // Draw done.
            renderer_.wait_until_idle();
            p2::platform::frame_event('D');
            if (events_.draw_done) events_.draw_done();
            break;
        case 0x47:
            token_.store(std::uint16_t(value), std::memory_order_release);
            break;
        case 0x48:
            token_.store(std::uint16_t(value), std::memory_order_release);
            renderer_.wait_until_idle();
            if (events_.token) events_.token(std::uint16_t(value));
            break;
        case 0x52:
            copy(state, value);
            break;
        default:
            break;
        }
        return true;
    }
    bool invalidate_vertices() override { return true; }

    std::uint32_t peek_depth(int x, int y) { return renderer_.peek_depth(x, y); }
    std::uint32_t peek_color(int x, int y) { return renderer_.peek_color(x, y); }
    std::uint16_t token() const { return token_.load(std::memory_order_acquire); }
    void set_events(GpuEvents events) { events_ = events; }

    void present(const void* frame_buffer, bool black) {
        p2::platform::frame_event('P', std::uint32_t(reinterpret_cast<std::uintptr_t>(frame_buffer)));
        int width = 0, height = 0;
        if (setup_.drawable_size) setup_.drawable_size(width, height);
        FramebufferView view;
        const auto found = frame_buffers_.find(reinterpret_cast<std::uintptr_t>(frame_buffer));
        if (!black && found != frame_buffers_.end()) {
            const auto& info = found->second;
            view.bytes = {static_cast<const std::uint8_t*>(frame_buffer), info.stride * info.height};
            view.width = info.width;
            view.height = info.height;
            view.stride = info.stride;
        }
        if (std::find(efb_dumps_.begin(), efb_dumps_.end(), retraces_ + 1) != efb_dumps_.end()) dump_efb(retraces_ + 1);
        const bool presented = renderer_.present_framebuffer(view, width, height, view.bytes.data == nullptr);
        ++retraces_;
        if (stats_ && retraces_ % 300 == 0) {
            const auto s = renderer_.stats();
            std::printf("gpu: %u retraces, presented=%d xfb=%p known=%d, draws %llu, display copies %llu, texture copies %llu, "
                        "presentations %llu, programs %llu, decoded %llu bytes; direct draws %llu zero-area %llu culled %llu unready %llu "
                        "submissions %llu batched %llu instanced %llu skipped %u; program waits %llu/%llu/%llu/%llu/%llu "
                        "(33/67/133/267 ms/longer) max %llu ms, GL-thread links %llu max %llu ms\n",
                        retraces_, presented, frame_buffer, found != frame_buffers_.end(), (unsigned long long)s.draws,
                        (unsigned long long)s.display_copies, (unsigned long long)s.texture_copies,
                        (unsigned long long)s.presentations, (unsigned long long)s.shader_compiles,
                        (unsigned long long)decoded_, (unsigned long long)s.direct.draws,
                        (unsigned long long)s.direct.zero_area, (unsigned long long)s.direct.culled_draws,
                        (unsigned long long)s.direct.unready_draws, (unsigned long long)s.direct.submissions,
                        (unsigned long long)s.direct.batched_draws, (unsigned long long)s.direct.instanced_draws, draw_failures_,
                        (unsigned long long)s.direct.program_waits[0], (unsigned long long)s.direct.program_waits[1],
                        (unsigned long long)s.direct.program_waits[2], (unsigned long long)s.direct.program_waits[3],
                        (unsigned long long)s.direct.program_waits[4], (unsigned long long)s.direct.program_wait_max_ms,
                        (unsigned long long)s.direct.fallback_links, (unsigned long long)s.direct.fallback_link_max_ms);
            const auto& c = decoder_->counts();
            unsigned long long draws = 0, indexed = 0;
            for (unsigned op = 0x80; op <= 0xb8; op += 8) draws += c.general[op];
            for (unsigned op : {0x20u, 0x28u, 0x30u, 0x38u}) indexed += c.general[op];
            std::printf("gpu decode: fast bp %llu cp %llu xf %llu nop %llu; general bp %llu cp %llu xf %llu indexed xf %llu "
                        "draws %llu calls %llu; lists %llu (%llu bytes)\n",
                        (unsigned long long)c.fast_bp, (unsigned long long)c.fast_cp, (unsigned long long)c.fast_xf,
                        (unsigned long long)c.nops, (unsigned long long)c.general[0x61], (unsigned long long)c.general[0x08],
                        (unsigned long long)c.general[0x10], indexed, draws, (unsigned long long)c.general[0x40],
                        (unsigned long long)c.lists, (unsigned long long)c.list_bytes);
        }
    }

    // Development (with P2_INLINE_GL): the EFB as RGBA rows, written as a PPM.
    void dump_efb(unsigned retrace) {
        const auto pixels = renderer_.readback();
        const int w = 640, h = int(pixels.size() / 4 / 640);
        const char* dir = std::getenv("P2_CAPTURE_DIR");
        const std::string path = std::string(dir ? dir : "/tmp") + "/pikmin2-efb-" + std::to_string(retrace) + ".ppm";
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; --y)
                for (int x = 0; x < w; ++x) std::fwrite(&pixels[(std::size_t(y) * w + x) * 4], 1, 3, f);
            std::fclose(f);
            std::printf("gpu: EFB written to %s\n", path.c_str());
        }
    }

    std::string failure() {
        std::lock_guard<std::mutex> lock(mutex_);
        return failure_;
    }

private:
    static std::uint32_t word(std::uint8_t address, std::uint32_t value) { return std::uint32_t{address} << 24 | (value & 0xffffff); }

    void copy(const State& state, std::uint32_t value) {
        const std::uint32_t address = ((state.bp(0x4b) & 0xffffff) << 5) & std::uint32_t(p2::platform::gx_address_limit - 1);
        auto* destination = static_cast<std::uint8_t*>(p2::platform::physical_to_native(address));
        const bool clear = (value >> 11) & 1;
        if ((value >> 14) & 1) {
            const auto plan = plan_display_copy(
                state, {word(0x49, state.bp(0x49)), word(0x4a, state.bp(0x4a)), word(0x4d, state.bp(0x4d)),
                        // The copy template without its execute bits (clear, to-XFB).
                        value & 0xffffu & ~((1u << 11) | (1u << 14))},
                clear);
            const std::size_t bytes = display_copy_bytes(plan);
            if (!gx_visible(destination, bytes)) {
                std::fprintf(stderr, "p2: gx: display copy to 0x%08x outside game memory\n", address);
                return;
            }
            renderer_.copy_display(plan, destination, bytes);
            PageGenerations::get().wrote(destination, bytes);
            frame_buffers_[address] = {unsigned(plan.width), unsigned(plan.height), plan.stride};
        } else {
            const bool depth = (state.bp(0x43) & 7) == 3;
            const auto plan = plan_texture_copy(
                state, {word(0x49, state.bp(0x49)), word(0x4a, state.bp(0x4a)), word(0x4d, state.bp(0x4d)), word(0x52, value), depth},
                clear);
            const std::size_t bytes = texture_copy_bytes(plan);
            if (!gx_visible(destination, bytes)) {
                std::fprintf(stderr, "p2: gx: texture copy to 0x%08x outside game memory\n", address);
                return;
            }
            renderer_.copy_texture_resident(plan, destination, bytes, address);
            PageGenerations::get().wrote(destination, bytes);
        }
    }

    void new_decoder() {
        Limits limits;
        limits.merge_primitives = true;
        EfbLayout efb;
        efb.height = setup_.efb_height;
        decoder_ = std::make_unique<Decoder>(memory_, *this, limits, efb);
    }

    void run() {
        p2::platform::name_thread("p2-gpu");
        p2::platform::set_guest_allocation(false);
        if (setup_.start) setup_.start();
        new_decoder();
        while (!stopping_) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [&] { return !jobs_.empty(); });
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            try {
                if (!job.bytes.empty()) feed(job.bytes);
                if (job.call) job.call();
            } catch (const std::exception& error) {
                const auto& st = decoder_->state();
                char detail[160];
                std::snprintf(detail, sizeof detail, " (bp 00=%06x 22=%06x 43=%06x 44=%06x 68=%06x)", st.bp(0x00), st.bp(0x22),
                              st.bp(0x43), st.bp(0x44), st.bp(0x68));
                report(std::string("GX command failed: ") + error.what() + detail);
                new_decoder();
            }
            std::lock_guard<std::mutex> lock(mutex_);
            ++completed_;
            done_.notify_all();
        }
        if (setup_.stop) setup_.stop();
    }

    void feed(const std::vector<std::uint8_t>& bytes) {
        decoded_ += bytes.size();
        const auto status = decoder_->feed({bytes.data(), bytes.size()});
        if (!status) {
            report("GX command stream failed: " + status.message);
            new_decoder();
        }
    }

    void report(const std::string& message) {
        std::fprintf(stderr, "p2: %s\n", message.c_str());
        std::lock_guard<std::mutex> lock(mutex_);
        if (failure_.empty()) failure_ = message;
    }

    GpuSetup setup_;
    GlesRenderer& renderer_;
    GuestMemory memory_;
    std::unique_ptr<Decoder> decoder_;
    std::unordered_map<std::uintptr_t, FrameBufferInfo> frame_buffers_;
    GpuEvents events_;
    std::atomic<std::uint16_t> token_{0};
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<Job> jobs_;
    std::uint64_t posted_ = 0, completed_ = 0;
    bool stopping_ = false;
    std::string failure_;
    // Development: P2_GPU_STATS prints renderer counters every 300 retraces.
    const bool stats_ = std::getenv("P2_GPU_STATS") != nullptr;
    unsigned retraces_ = 0;
    unsigned draw_failures_ = 0;
    std::set<std::string> reported_failures_;
    // Development: P2_EFB_DUMP=R1,R2,... dumps the EFB at those retraces (needs P2_INLINE_GL).
    const std::vector<unsigned> efb_dumps_ = [] {
        std::vector<unsigned> list;
        for (const char* p = std::getenv("P2_EFB_DUMP"); p && *p;) {
            char* end = nullptr;
            const unsigned long value = std::strtoul(p, &end, 10);
            if (end == p) break;
            list.push_back(unsigned(value));
            p = *end == ',' ? end + 1 : end;
        }
        return list;
    }();
    // Development: P2_GX_TRACE=N prints the state of the first N draws.
    int trace_draws_ = std::getenv("P2_GX_TRACE") ? std::atoi(std::getenv("P2_GX_TRACE")) : 0;
    // ... starting at retrace P2_GX_TRACE_FROM.
    unsigned trace_from_ = std::getenv("P2_GX_TRACE_FROM") ? unsigned(std::atoi(std::getenv("P2_GX_TRACE_FROM"))) : 0;
    std::uint64_t decoded_ = 0;
};

std::unique_ptr<Gpu> gpu;
std::string last_failure;

}

void start_gpu(GpuSetup setup) {
    host_allocation_scope host;
    gpu = std::make_unique<Gpu>(std::move(setup));
}

void stop_gpu() {
    host_allocation_scope host;
    gpu.reset();
}

void gpu_submit(std::vector<std::uint8_t>&& bytes) {
    host_allocation_scope host;
    gpu->post({std::move(bytes), {}});
}

void gpu_drain() {
    host_allocation_scope host;
    gpu->drain();
}

bool gpu_idle() {
    host_allocation_scope host;
    return gpu->idle();
}

void gpu_post(std::function<void()> call) {
    host_allocation_scope host;
    gpu->post({{}, std::move(call)});
}

void gpu_call(const std::function<void()>& call) {
    host_allocation_scope host;
    gpu->post({{}, call});
    gpu->drain();
}

std::uint32_t gpu_peek_depth(int x, int y) { return gpu->peek_depth(x, y); }
std::uint32_t gpu_peek_color(int x, int y) { return gpu->peek_color(x, y); }

void set_gpu_events(GpuEvents events) {
    gpu_call([events] { gpu->set_events(events); });
}

std::uint16_t gpu_token() { return gpu->token(); }

void gpu_present(const void* frame_buffer, bool black) {
    gpu_post([frame_buffer, black] { gpu->present(frame_buffer, black); });
}

void gpu_host_order_array(std::uintptr_t base, std::size_t bytes) { host_order_arrays().add(base, bytes); }
void gpu_release_array(std::uintptr_t base) { host_order_arrays().remove(base); }

const char* gpu_failure() {
    host_allocation_scope host;
    last_failure = gpu ? gpu->failure() : std::string();
    return last_failure.c_str();
}

}
