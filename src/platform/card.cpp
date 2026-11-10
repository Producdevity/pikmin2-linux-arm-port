// The memory card slots (src/platform/card.md). Slot A is a folder of GCI
// files, the format of Dolphin's GCI folder mode: one host file per card file,
// holding the card's 64-byte big-endian directory entry followed by the file's
// 8 KiB blocks. The folder acts as a Memory Card 251. Slot B has no card.
//
// Transfers run in order on one service thread and complete as interrupts, as
// the EXI's do; the synchronous calls wait for them as the SDK's __CARDSync
// does. All card state belongs to the guest CPU: the service thread only reads
// and writes host files.
#include "platform/card.hpp"

#include "platform/guest_cpu.hpp"
#include "platform/host_allocation.hpp"
#include "platform/os_core.hpp"
#include "platform/thread_name.hpp"

#include "Dolphin/card.h"
#include "Dolphin/os.h"

#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace p2::platform {
namespace {

constexpr u32 sector_size = CARD_SYSTEM_BLOCK_SIZE;
constexpr s32 size_mbits = 16;  // Memory Card 251.
constexpr u16 block_count = size_mbits * 1024 * 1024 / 8 / sector_size;
constexpr u16 user_blocks = block_count - CARD_NUM_SYSTEM_BLOCK;
constexpr std::size_t entry_size = 0x40;
constexpr u32 no_address = 0xFFFFFFFF;
// GPVE01 runs on a USA console, whose font encoding is ANSI.
constexpr u16 console_encode = CARD_ENCODE_ANSI;
constexpr const char* state_name = "card_state.txt";

static_assert(sizeof(CARDDir) == entry_size, "CARDDir is the card's directory entry");

struct File {
    CARDDir entry{};          // Native byte order.
    std::vector<u16> blocks;  // Block numbers in file order; blocks[0] is entry.startBlock.
    std::vector<u8> data;     // entry.length blocks.
    std::string host_name;    // Name in the card folder.
};

// The card folder as a mount reads it.
struct Contents {
    s32 result = CARD_RESULT_READY;  // READY, ENCODING or IOERROR.
    u64 serial = 0;
    u16 encode = console_encode;
    std::vector<File> files;
};

// One slot's CARDControl: guest state, touched only by guest threads.
struct Slot {
    std::string folder;  // Empty: no card in the slot.
    bool attached = false;
    bool verified = false;  // Mounted and in the console's encoding.
    s32 result = CARD_RESULT_NOCARD;
    CARDMemoryCard* work_area = nullptr;
    CARDCallback detach_callback = nullptr;
    CARDCallback api_callback = nullptr;
    OSThreadQueue waiters{};
    u64 serial = 0;
    u16 encode = console_encode;
    std::array<std::unique_ptr<File>, CARD_MAX_FILE> files;  // By file number.
    std::bitset<block_count> used;
};

struct Cards {
    bool initialized = false;  // CARDInit has run.
    DVDDiskID disk{};
    Slot slots[2];
};

// Never destroyed: the service thread may still run at exit.
Cards& cards() {
    static Cards* state = [] {
        host_allocation_scope host;
        return new Cards;
    }();
    return *state;
}

__attribute__((format(printf, 1, 2))) void report(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::fputs("p2: card: ", stderr);
    std::vfprintf(stderr, format, args);
    std::fputc('\n', stderr);
    va_end(args);
}

// The EXI channel: requests run one at a time, in order.
class Controller {
public:
    void post(std::function<void()> work) {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(std::move(work));
        if (!started_) {
            started_ = true;
            std::thread([this] { run(); }).detach();
        }
        wake_.notify_one();
    }

private:
    void run() {
        name_thread("p2-card");
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return !queue_.empty(); });
            std::function<void()> work = std::move(queue_.front());
            queue_.pop_front();
            lock.unlock();
            work();
            work = nullptr;
            lock.lock();
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> queue_;
    bool started_ = false;
};

Controller& controller() {
    static Controller* channel = [] {
        host_allocation_scope host;
        return new Controller;
    }();
    return *channel;
}

// __CARDGetControlBlock: the slot is attached and not busy; it is busy now.
s32 acquire(s32 chan, Slot*& slot, const char* request) {
    if (chan < 0 || chan >= 2) return CARD_RESULT_FATAL_ERROR;
    Cards& state = cards();
    if (!state.initialized) {
        report("%s: called before CARDInit", request);
        return CARD_RESULT_FATAL_ERROR;
    }
    Slot& s = state.slots[chan];
    const BOOL enabled = OSDisableInterrupts();
    s32 result = CARD_RESULT_READY;
    if (!s.attached) {
        result = CARD_RESULT_NOCARD;
    } else if (s.result == CARD_RESULT_BUSY) {
        result = CARD_RESULT_BUSY;
    } else {
        s.result = CARD_RESULT_BUSY;
        s.api_callback = nullptr;
        slot = &s;
    }
    OSRestoreInterrupts(enabled);
    return result;
}

// __CARDPutControlBlock.
s32 release(Slot& slot, s32 result) {
    const BOOL enabled = OSDisableInterrupts();
    if (slot.attached || slot.result == CARD_RESULT_BUSY) slot.result = result;
    OSRestoreInterrupts(enabled);
    return result;
}

// __CARDSync.
s32 wait(s32 chan) {
    Slot& slot = cards().slots[chan];
    const BOOL enabled = OSDisableInterrupts();
    while (slot.result == CARD_RESULT_BUSY) OSSleepThread(&slot.waiters);
    OSRestoreInterrupts(enabled);
    return slot.result;
}

void detach(Slot& slot, s32 result) {
    slot.attached = false;
    slot.verified = false;
    slot.result = result;
    for (auto& file : slot.files) file.reset();
    slot.used.reset();
}

// Ends the request as the EXI interrupt does: result, callback, sync waiters.
void complete(s32 chan, s32 result) {
    Slot& slot = cards().slots[chan];
    const CARDCallback callback = slot.api_callback;
    slot.api_callback = nullptr;
    release(slot, result);
    if (callback) callback(chan, result);
    OSWakeupThread(&slot.waiters);
}

// Runs io (host files only) on the service thread, then finish (card state)
// and the completion as an interrupt. The caller holds a host_allocation_scope.
void transfer(s32 chan, std::function<s32()> io, std::function<s32(s32)> finish) {
    controller().post([chan, io = std::move(io), finish = std::move(finish)] {
        const s32 result = io ? io() : CARD_RESULT_READY;
        raise_interrupt([chan, result, finish] {
            s32 final_result = result;
            if (finish) {
                host_allocation_scope host;
                final_result = finish(result);
            }
            complete(chan, final_result);
        });
    });
}

u16 get16(const u8* p) { return u16(p[0] << 8 | p[1]); }
u32 get32(const u8* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }
void put16(u8* p, u16 v) {
    p[0] = u8(v >> 8);
    p[1] = u8(v);
}
void put32(u8* p, u32 v) {
    p[0] = u8(v >> 24);
    p[1] = u8(v >> 16);
    p[2] = u8(v >> 8);
    p[3] = u8(v);
}

// The directory entry as the card stores it, big-endian.
CARDDir decode_entry(const u8* in) {
    CARDDir e{};
    std::memcpy(e.gameName, in + 0x00, 4);
    std::memcpy(e.company, in + 0x04, 2);
    e.reserved_06 = in[0x06];
    e.bannerFormat = in[0x07];
    std::memcpy(e.fileName, in + 0x08, CARD_FILENAME_MAX);
    e.time = get32(in + 0x28);
    e.iconAddr = get32(in + 0x2C);
    e.iconFormat = get16(in + 0x30);
    e.iconSpeed = get16(in + 0x32);
    e.permission = in[0x34];
    e.copyTimes = in[0x35];
    e.startBlock = get16(in + 0x36);
    e.length = get16(in + 0x38);
    e.reserved_3A = get16(in + 0x3A);
    e.commentAddr = get32(in + 0x3C);
    return e;
}

void encode_entry(const CARDDir& e, u8* out) {
    std::memcpy(out + 0x00, e.gameName, 4);
    std::memcpy(out + 0x04, e.company, 2);
    out[0x06] = e.reserved_06;
    out[0x07] = e.bannerFormat;
    std::memcpy(out + 0x08, e.fileName, CARD_FILENAME_MAX);
    put32(out + 0x28, e.time);
    put32(out + 0x2C, e.iconAddr);
    put16(out + 0x30, e.iconFormat);
    put16(out + 0x32, e.iconSpeed);
    out[0x34] = e.permission;
    out[0x35] = e.copyTimes;
    put16(out + 0x36, e.startBlock);
    put16(out + 0x38, e.length);
    put16(out + 0x3A, e.reserved_3A);
    put32(out + 0x3C, e.commentAddr);
}

std::vector<u8> gci_image(const CARDDir& entry, const std::vector<u8>& data) {
    std::vector<u8> image(entry_size + data.size());
    encode_entry(entry, image.data());
    if (!data.empty()) std::memcpy(image.data() + entry_size, data.data(), data.size());
    return image;
}

// __CARDCompareFileName: names match up to the first NUL or 32 bytes.
bool same_name(const u8* stored, const char* name) {
    for (int i = 0; i < CARD_FILENAME_MAX; ++i) {
        if (stored[i] != static_cast<u8>(name[i])) return false;
        if (!name[i]) return true;
    }
    return name[CARD_FILENAME_MAX] == '\0';
}

bool same_name(const CARDDir& a, const CARDDir& b) {
    char name[CARD_FILENAME_MAX + 1] = {};
    std::memcpy(name, b.fileName, CARD_FILENAME_MAX);
    return same_name(a.fileName, name);
}

bool same_owner(const CARDDir& e, const DVDDiskID& disk) {
    return std::memcmp(e.gameName, disk.gameName, 4) == 0 && std::memcmp(e.company, disk.company, 2) == 0;
}

// __CARDAccess and __CARDIsWritable: only the boot disc's own files. The
// SDK's permission mask (0x1C) leaves CARD_ATTR_GLOBAL and CARD_ATTR_COMPANY
// without effect.
s32 writable(const File* file) {
    if (!file) return CARD_RESULT_NOFILE;
    return same_owner(file->entry, cards().disk) ? CARD_RESULT_READY : CARD_RESULT_NOPERM;
}

// __CARDIsReadable: public files of other games too.
s32 readable(const File* file) {
    const s32 result = writable(file);
    if (result == CARD_RESULT_NOPERM && (file->entry.permission & CARD_ATTR_PUBLIC)) return CARD_RESULT_READY;
    return result;
}

bool valid_block(u16 block) { return block >= CARD_NUM_SYSTEM_BLOCK && block < block_count; }

u16 free_blocks(const Slot& slot) { return u16(user_blocks - slot.used.count()); }

// First fit; a card file's blocks need not be contiguous.
bool allocate(const std::bitset<block_count>& used, u16 length, std::vector<u16>& blocks) {
    blocks.clear();
    for (u16 b = CARD_NUM_SYSTEM_BLOCK; b < block_count && blocks.size() < length; ++b)
        if (!used[b]) blocks.push_back(b);
    return blocks.size() == length;
}

// Seconds since 2000-01-01 in local time, the console clock's epoch.
u32 card_time() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    return static_cast<u32>(static_cast<std::int64_t>(now) + local.tm_gmtoff - 946684800);
}

// Dolphin's GCI folder names: <maker>-<game>-<file name>.gci, with bytes that
// file systems reject written as __xx__.
std::string gci_name(const CARDDir& e) {
    std::string raw(reinterpret_cast<const char*>(e.company), 2);
    raw += '-';
    raw.append(reinterpret_cast<const char*>(e.gameName), 4);
    raw += '-';
    for (int i = 0; i < CARD_FILENAME_MAX && e.fileName[i]; ++i) raw += static_cast<char>(e.fileName[i]);
    std::string name;
    for (const char c : raw) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte >= 0x7F || std::strchr("\"*/:<>?\\|", c)) {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "__%02x__", byte);
            name += escaped;
        } else {
            name += c;
        }
    }
    return name + ".gci";
}

bool read_file(const std::string& path, std::vector<u8>& out, int& error) {
    error = 0;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        error = errno;
        return false;
    }
    struct stat info {};
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        error = errno ? errno : EINVAL;
        close(fd);
        return false;
    }
    out.resize(static_cast<std::size_t>(info.st_size));
    std::size_t done = 0;
    while (done < out.size()) {
        const ssize_t n = pread(fd, out.data() + done, out.size() - done, static_cast<off_t>(done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            error = n < 0 ? errno : EIO;
            break;
        }
        done += static_cast<std::size_t>(n);
    }
    close(fd);
    return error == 0;
}

// Replaces folder/name: the bytes go to a temporary file, which is synced and
// renamed over the old file, and the folder is synced. A power cut leaves
// either the old file or the new one.
bool replace_file(const std::string& folder, const std::string& name, const std::vector<u8>& bytes, const char* request) {
    const std::string path = folder + "/" + name;
    const std::string temporary = path + ".tmp";
    const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        report("%s: cannot create %s: %s", request, temporary.c_str(), std::strerror(errno));
        return false;
    }
    int error = 0;
    std::size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            error = n < 0 ? errno : EIO;
            break;
        }
        done += static_cast<std::size_t>(n);
    }
    if (!error && fsync(fd) != 0) error = errno;
    if (close(fd) != 0 && !error) error = errno;
    if (!error && std::rename(temporary.c_str(), path.c_str()) != 0) error = errno;
    if (error) {
        unlink(temporary.c_str());
        report("%s: cannot write %s: %s", request, path.c_str(), std::strerror(error));
        return false;
    }
    // The new file is in place; syncing the folder makes the rename durable.
    const int dir = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0 || (fsync(dir) != 0 && errno != EINVAL))
        report("%s: cannot sync %s: %s", request, folder.c_str(), std::strerror(errno));
    if (dir >= 0) close(dir);
    return true;
}

bool list_gci(const std::string& folder, std::vector<std::string>& names) {
    DIR* dir = opendir(folder.c_str());
    if (!dir) return false;
    while (const dirent* item = readdir(dir)) {
        const std::size_t n = std::strlen(item->d_name);
        if (n > 4 && strcasecmp(item->d_name + n - 4, ".gci") == 0) names.emplace_back(item->d_name);
    }
    closedir(dir);
    std::sort(names.begin(), names.end());
    return true;
}

// The card ID block: serial number and font encoding.
struct State {
    u64 serial = 0;
    u16 encode = console_encode;
};

std::vector<u8> format_state(const State& state) {
    char text[64];
    const int n = std::snprintf(text, sizeof text, "serial %016llx\nencoding %u\n",
                                static_cast<unsigned long long>(state.serial), unsigned(state.encode));
    return std::vector<u8>(text, text + n);
}

bool parse_state(const std::vector<u8>& bytes, State& state) {
    const std::string text(bytes.begin(), bytes.end());
    unsigned long long serial = 0;
    unsigned encode = 0;
    int end = -1;
    if (std::sscanf(text.c_str(), "serial %16llx encoding %u %n", &serial, &encode, &end) != 2) return false;
    if (end != static_cast<int>(text.size()) || (encode != CARD_ENCODE_ANSI && encode != CARD_ENCODE_SJIS)) return false;
    state.serial = serial;
    state.encode = static_cast<u16>(encode);
    return true;
}

// CARDFormat derives the serial number from the time and the card's flash ID.
u64 new_serial() {
    std::random_device device;
    const u64 random = u64(device()) << 32 | device();
    return random ^ static_cast<u64>(std::chrono::system_clock::now().time_since_epoch().count());
}

// Reads the card folder: the ID block and every GCI file that fits the card.
Contents read_card(const std::string& folder) {
    Contents contents;
    State state;
    std::vector<u8> bytes;
    int error = 0;
    if (!read_file(folder + "/" + state_name, bytes, error) || !parse_state(bytes, state)) {
        if (error != ENOENT) report("mount: %s/%s is unreadable or damaged; the card gets a new serial number", folder.c_str(), state_name);
        state = {new_serial(), console_encode};
        if (!replace_file(folder, state_name, format_state(state), "mount")) {
            contents.result = CARD_RESULT_IOERROR;
            return contents;
        }
    }
    contents.serial = state.serial;
    contents.encode = state.encode;

    std::vector<std::string> names;
    if (!list_gci(folder, names)) {
        report("mount: cannot read %s: %s", folder.c_str(), std::strerror(errno));
        contents.result = CARD_RESULT_IOERROR;
        return contents;
    }
    std::bitset<block_count> used;
    for (const std::string& name : names) {
        const std::string path = folder + "/" + name;
        if (!read_file(path, bytes, error)) {
            report("mount: skipping %s: %s", path.c_str(), std::strerror(error));
            continue;
        }
        if (bytes.size() < entry_size) {
            report("mount: skipping %s: shorter than a directory entry", path.c_str());
            continue;
        }
        File file;
        file.entry = decode_entry(bytes.data());
        const std::size_t length = file.entry.length;
        if (file.entry.gameName[0] == 0xFF || length == 0 || bytes.size() != entry_size + length * sector_size) {
            report("mount: skipping %s: not a GCI file (directory entry and %zu blocks)", path.c_str(), length);
            continue;
        }
        const auto duplicate = std::find_if(contents.files.begin(), contents.files.end(), [&](const File& other) {
            return std::memcmp(other.entry.gameName, file.entry.gameName, 4) == 0 &&
                   std::memcmp(other.entry.company, file.entry.company, 2) == 0 && same_name(other.entry, file.entry);
        });
        if (duplicate != contents.files.end()) {
            report("mount: skipping %s: the card already holds this file as %s", path.c_str(), duplicate->host_name.c_str());
            continue;
        }
        if (contents.files.size() == CARD_MAX_FILE || !allocate(used, u16(length), file.blocks)) {
            report("mount: skipping %s: the card is full", path.c_str());
            continue;
        }
        for (const u16 b : file.blocks) used.set(b);
        file.entry.startBlock = file.blocks[0];
        file.data.assign(bytes.begin() + entry_size, bytes.end());
        file.host_name = name;
        contents.files.push_back(std::move(file));
    }
    contents.result = state.encode == console_encode ? CARD_RESULT_READY : CARD_RESULT_ENCODING;
    return contents;
}

// Formatting empties the card: its GCI files move to formatted-<time>/ in
// the folder, out of the card, and the card gets a new ID.
s32 format_card(const std::string& folder) {
    std::vector<std::string> names;
    if (!list_gci(folder, names)) {
        report("CARDFormat: cannot read %s: %s", folder.c_str(), std::strerror(errno));
        return CARD_RESULT_IOERROR;
    }
    if (!names.empty()) {
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);
        char stamp[32];
        std::strftime(stamp, sizeof stamp, "formatted-%Y%m%d-%H%M%S", &local);
        std::string backup = folder + "/" + stamp;
        for (int n = 2; mkdir(backup.c_str(), 0755) != 0; ++n) {
            if (errno != EEXIST || n > 99) {
                report("CARDFormat: cannot create %s: %s", backup.c_str(), std::strerror(errno));
                return CARD_RESULT_IOERROR;
            }
            backup = folder + "/" + stamp + "-" + std::to_string(n);
        }
        for (const std::string& name : names) {
            const std::string from = folder + "/" + name;
            if (std::rename(from.c_str(), (backup + "/" + name).c_str()) != 0) {
                report("CARDFormat: cannot move %s to %s: %s", from.c_str(), backup.c_str(), std::strerror(errno));
                return CARD_RESULT_IOERROR;
            }
        }
    }
    if (!replace_file(folder, state_name, format_state({new_serial(), console_encode}), "CARDFormat"))
        return CARD_RESULT_IOERROR;
    return CARD_RESULT_READY;
}

void install(Slot& slot, Contents& contents) {
    slot.serial = contents.serial;
    slot.encode = contents.encode;
    slot.verified = contents.result == CARD_RESULT_READY;
    for (auto& file : slot.files) file.reset();
    slot.used.reset();
    for (std::size_t i = 0; i < contents.files.size(); ++i) {
        for (const u16 b : contents.files[i].blocks) slot.used.set(b);
        slot.files[i] = std::make_unique<File>(std::move(contents.files[i]));
    }
}

// Writes file fileNo's GCI (directory entry and data) and takes the entry and
// data into the card once the file is on disk.
void save(s32 chan, s32 fileNo, const CARDDir& entry, std::shared_ptr<std::vector<u8>> image, const char* request) {
    const Slot& slot = cards().slots[chan];
    const std::string folder = slot.folder;
    const std::string name = slot.files[fileNo]->host_name;
    transfer(
        chan,
        [folder, name, image, request] {
            return replace_file(folder, name, *image, request) ? CARD_RESULT_READY : CARD_RESULT_IOERROR;
        },
        [chan, fileNo, entry, image](s32 result) {
            if (result == CARD_RESULT_READY) {
                File& file = *cards().slots[chan].files[fileNo];
                file.entry = entry;
                file.data.assign(image->begin() + entry_size, image->end());
            }
            return result;
        });
}

// __CARDSeek, without a FAT to follow.
s32 seek(CARDFileInfo* info, s32 length, s32 offset, Slot*& slot, File*& file, const char* request) {
    const s32 result = acquire(info->chan, slot, request);
    if (result < 0) return result;
    if (info->fileNo < 0 || info->fileNo >= CARD_MAX_FILE || !valid_block(info->iBlock)) {
        report("%s: the CARDFileInfo was not opened", request);
        return release(*slot, CARD_RESULT_FATAL_ERROR);
    }
    if (offset < 0 || length < 0) {
        report("%s: negative offset %d or length %d", request, int(offset), int(length));
        return release(*slot, CARD_RESULT_FATAL_ERROR);
    }
    if (!slot->verified) return release(*slot, CARD_RESULT_BROKEN);
    file = slot->files[info->fileNo].get();
    if (!file) return release(*slot, CARD_RESULT_NOFILE);
    const std::int64_t size = std::int64_t(file->entry.length) * sector_size;
    if (size <= offset || size < std::int64_t(offset) + length) return release(*slot, CARD_RESULT_LIMIT);
    info->length = length;
    return CARD_RESULT_READY;
}

// The SDK's transfer loop leaves the position on the last sector it touched.
void advance(CARDFileInfo* info, const File& file, s32 offset, s32 length) {
    s32 last = offset;
    if (length > 0) last = std::max(offset, s32(u32(offset + length - 1) & ~(sector_size - 1)));
    info->offset = last;
    info->iBlock = file.blocks[std::size_t(last) / sector_size];
}

// UpdateIconOffsets: the banner, then the icons, then their shared palette
// follow iconAddr in the file; the data follows them.
void update_offsets(const CARDDir& entry, CARDStat* stat) {
    u32 offset = entry.iconAddr;
    if (offset == no_address) {
        stat->bannerFormat = 0;
        stat->iconFormat = 0;
        stat->iconSpeed = 0;
        offset = 0;
    }
    switch (CARDGetBannerFormat(&entry)) {
    case CARD_STAT_BANNER_C8:
        stat->offsetBanner = offset;
        offset += CARD_BANNER_WIDTH * CARD_BANNER_HEIGHT;
        stat->offsetBannerTlut = offset;
        offset += 2 * 256;
        break;
    case CARD_STAT_BANNER_RGB5A3:
        stat->offsetBanner = offset;
        offset += 2 * CARD_BANNER_WIDTH * CARD_BANNER_HEIGHT;
        stat->offsetBannerTlut = no_address;
        break;
    default:
        stat->offsetBanner = no_address;
        stat->offsetBannerTlut = no_address;
        break;
    }
    bool palette = false;
    for (int i = 0; i < CARD_ICON_MAX; ++i) {
        switch (CARDGetIconFormat(&entry, i)) {
        case CARD_STAT_ICON_C8:
            stat->offsetIcon[i] = offset;
            offset += CARD_ICON_WIDTH * CARD_ICON_HEIGHT;
            palette = true;
            break;
        case CARD_STAT_ICON_RGB5A3:
            stat->offsetIcon[i] = offset;
            offset += 2 * CARD_ICON_WIDTH * CARD_ICON_HEIGHT;
            break;
        default:
            stat->offsetIcon[i] = no_address;
            break;
        }
    }
    if (palette) {
        stat->offsetIconTlut = offset;
        offset += 2 * 256;
    } else {
        stat->offsetIconTlut = no_address;
    }
    stat->offsetData = offset;
}

bool make_folder(const std::string& path) {
    if (mkdir(path.c_str(), 0755) == 0) return true;
    if (errno != EEXIST) return false;
    struct stat info {};
    if (stat(path.c_str(), &info) != 0) return false;
    if (S_ISDIR(info.st_mode)) return true;
    errno = ENOTDIR;
    return false;
}

}

void initialize_card(const std::string& saves_dir) {
    host_allocation_scope host;
    Slot& slot = cards().slots[0];
    detach(slot, CARD_RESULT_NOCARD);
    slot.folder.clear();
    const std::string folder = saves_dir + "/card_a";
    for (const std::string* path : {&saves_dir, &folder}) {
        if (!make_folder(*path)) {
            report("no card in slot A: cannot create %s: %s", path->c_str(), std::strerror(errno));
            return;
        }
    }
    if (access(folder.c_str(), R_OK | W_OK | X_OK) != 0) {
        report("no card in slot A: cannot read and write %s: %s", folder.c_str(), std::strerror(errno));
        return;
    }
    slot.folder = folder;
}

}

using namespace p2::platform;

extern "C" {

void CARDInit() {
    Cards& state = cards();
    if (state.initialized) return;
    state.disk = boot_info_block()->DVDDiskID;
    for (Slot& slot : state.slots) {
        slot.result = CARD_RESULT_NOCARD;
        OSInitThreadQueue(&slot.waiters);
    }
    state.initialized = true;
}

BOOL CARDProbe(s32 channel) { return channel >= 0 && channel < 2 && !cards().slots[channel].folder.empty(); }

s32 CARDProbeEx(s32 channel, s32* memSize, s32* sectorSize) {
    if (channel < 0 || channel >= 2) return CARD_RESULT_FATAL_ERROR;
    if (cards().slots[channel].folder.empty()) return CARD_RESULT_NOCARD;
    if (memSize) *memSize = size_mbits;
    if (sectorSize) *sectorSize = static_cast<s32>(sector_size);
    return CARD_RESULT_READY;
}

s32 CARDMountAsync(s32 channel, CARDMemoryCard* workArea, CARDCallback detachCallback, CARDCallback attachCallback) {
    if (channel < 0 || channel >= 2) return CARD_RESULT_FATAL_ERROR;
    Cards& state = cards();
    if (!state.initialized) {
        report("CARDMount: called before CARDInit");
        return CARD_RESULT_FATAL_ERROR;
    }
    Slot& slot = state.slots[channel];
    const BOOL enabled = OSDisableInterrupts();
    if (slot.result == CARD_RESULT_BUSY) {
        OSRestoreInterrupts(enabled);
        return CARD_RESULT_BUSY;
    }
    if (!slot.attached && slot.folder.empty()) {
        slot.result = CARD_RESULT_NOCARD;
        OSRestoreInterrupts(enabled);
        return CARD_RESULT_NOCARD;
    }
    slot.result = CARD_RESULT_BUSY;
    slot.work_area = workArea;
    slot.detach_callback = detachCallback;
    slot.api_callback = attachCallback;
    slot.attached = true;
    slot.verified = false;
    OSRestoreInterrupts(enabled);

    host_allocation_scope host;
    auto contents = std::make_shared<Contents>();
    const std::string folder = slot.folder;
    transfer(
        channel,
        [folder, contents] {
            *contents = read_card(folder);
            return contents->result;
        },
        [channel, contents](s32 result) {
            Slot& mounted = cards().slots[channel];
            if (result == CARD_RESULT_IOERROR) {
                detach(mounted, result);
                return result;
            }
            install(mounted, *contents);
            return result;
        });
    return CARD_RESULT_READY;
}

s32 CARDMount(s32 channel, CARDMemoryCard* workArea, CARDCallback detachCallback) {
    const s32 result = CARDMountAsync(channel, workArea, detachCallback, nullptr);
    if (result < 0) return result;
    return wait(channel);
}

s32 CARDUnmount(s32 channel) {
    Slot* slot = nullptr;
    const s32 result = acquire(channel, slot, "CARDUnmount");
    if (result < 0) return result;
    detach(*slot, CARD_RESULT_NOCARD);
    return CARD_RESULT_READY;
}

// Every mounted card is consistent: the mount built its directory and FAT.
s32 CARDCheckExAsync(s32 channel, s32* xferBytes, CARDCallback callback) {
    if (xferBytes) *xferBytes = 0;
    Slot* slot = nullptr;
    const s32 result = acquire(channel, slot, "CARDCheck");
    if (result < 0) return result;
    slot->api_callback = callback;
    const s32 verdict = slot->encode == console_encode ? CARD_RESULT_READY : CARD_RESULT_ENCODING;
    host_allocation_scope host;
    transfer(channel, nullptr, [verdict](s32) { return verdict; });
    return CARD_RESULT_READY;
}

s32 CARDCheck(s32 channel) {
    s32 xferBytes = 0;
    const s32 result = CARDCheckExAsync(channel, &xferBytes, nullptr);
    if (result < 0) return result;
    return wait(channel);
}

s32 CARDFormat(s32 channel) {
    Slot* slot = nullptr;
    const s32 result = acquire(channel, slot, "CARDFormat");
    if (result < 0) return result;
    {
        host_allocation_scope host;
        auto contents = std::make_shared<Contents>();
        const std::string folder = slot->folder;
        transfer(
            channel,
            [folder, contents] {
                const s32 formatted = format_card(folder);
                *contents = read_card(folder);
                return formatted;
            },
            [channel, contents](s32 formatted) {
                Slot& card = cards().slots[channel];
                if (contents->result == CARD_RESULT_IOERROR) {
                    detach(card, CARD_RESULT_IOERROR);
                    return CARD_RESULT_IOERROR;
                }
                install(card, *contents);
                return formatted;
            });
    }
    return wait(channel);
}

s32 CARDFreeBlocks(s32 channel, s32* byteNotUsed, s32* filesNotUsed) {
    Slot* slot = nullptr;
    const s32 result = acquire(channel, slot, "CARDFreeBlocks");
    if (result < 0) return result;
    if (!slot->verified) return release(*slot, CARD_RESULT_BROKEN);
    if (byteNotUsed) *byteNotUsed = static_cast<s32>(sector_size * free_blocks(*slot));
    if (filesNotUsed)
        *filesNotUsed = static_cast<s32>(std::count(slot->files.begin(), slot->files.end(), nullptr));
    return release(*slot, CARD_RESULT_READY);
}

s32 CARDGetSerialNo(s32 channel, u64* serialNo) {
    Slot* slot = nullptr;
    const s32 result = acquire(channel, slot, "CARDGetSerialNo");
    if (result < 0) return result;
    *serialNo = slot->serial;
    return release(*slot, CARD_RESULT_READY);
}

s32 CARDOpen(s32 channel, char* fileName, CARDFileInfo* fileInfo) {
    fileInfo->chan = -1;
    Slot* slot = nullptr;
    const s32 result = acquire(channel, slot, "CARDOpen");
    if (result < 0) return result;
    if (!slot->verified) return release(*slot, CARD_RESULT_BROKEN);
    for (s32 fileNo = 0; fileNo < CARD_MAX_FILE; ++fileNo) {
        const File* file = slot->files[fileNo].get();
        if (writable(file) < 0 || !same_name(file->entry.fileName, fileName)) continue;
        fileInfo->chan = channel;
        fileInfo->fileNo = fileNo;
        fileInfo->offset = 0;
        fileInfo->iBlock = file->entry.startBlock;
        return release(*slot, CARD_RESULT_READY);
    }
    return release(*slot, CARD_RESULT_NOFILE);
}

s32 CARDClose(CARDFileInfo* fileInfo) {
    Slot* slot = nullptr;
    const s32 result = acquire(fileInfo->chan, slot, "CARDClose");
    if (result < 0) return result;
    fileInfo->chan = -1;
    return release(*slot, CARD_RESULT_READY);
}

s32 CARDCreateAsync(s32 channel, char* fileName, u32 size, CARDFileInfo* fileInfo, CARDCallback callback) {
    if (std::strlen(fileName) > CARD_FILENAME_MAX) return CARD_RESULT_NAMETOOLONG;
    Slot* slot = nullptr;
    const s32 result = acquire(channel, slot, "CARDCreate");
    if (result < 0) return result;
    if (size == 0 || size % sector_size != 0) {
        report("CARDCreate: size 0x%x is not a whole number of 8 KiB blocks", unsigned(size));
        return release(*slot, CARD_RESULT_FATAL_ERROR);
    }
    if (!slot->verified) return release(*slot, CARD_RESULT_BROKEN);
    const DVDDiskID& disk = cards().disk;
    s32 freeNo = -1;
    for (s32 fileNo = 0; fileNo < CARD_MAX_FILE; ++fileNo) {
        const File* file = slot->files[fileNo].get();
        if (!file) {
            if (freeNo < 0) freeNo = fileNo;
        } else if (same_owner(file->entry, disk) && same_name(file->entry.fileName, fileName)) {
            return release(*slot, CARD_RESULT_EXIST);
        }
    }
    if (freeNo < 0) return release(*slot, CARD_RESULT_NOENT);
    if (sector_size * free_blocks(*slot) < size) return release(*slot, CARD_RESULT_INSSPACE);

    host_allocation_scope host;
    auto file = std::make_shared<File>();
    allocate(slot->used, u16(size / sector_size), file->blocks);
    CARDDir& e = file->entry;
    std::memset(&e, 0xFF, sizeof e);  // Free directory entries on a formatted card.
    std::memcpy(e.gameName, disk.gameName, 4);
    std::memcpy(e.company, disk.company, 2);
    std::strncpy(reinterpret_cast<char*>(e.fileName), fileName, CARD_FILENAME_MAX);
    e.time = card_time();
    e.bannerFormat = CARD_STAT_BANNER_NONE;
    e.iconAddr = no_address;
    e.iconFormat = CARD_STAT_ICON_NONE;
    e.iconSpeed = CARD_STAT_SPEED_END;
    CARDSetIconSpeed(&e, 0, CARD_STAT_SPEED_FAST);
    e.permission = CARD_ATTR_PUBLIC;
    e.copyTimes = 0;
    e.startBlock = file->blocks[0];
    e.length = u16(size / sector_size);
    e.commentAddr = no_address;
    // A new file holds whatever its blocks held; here they read as zero.
    file->data.assign(size, 0);

    fileInfo->chan = channel;
    fileInfo->fileNo = freeNo;
    slot->api_callback = callback;
    const std::string folder = slot->folder;
    transfer(
        channel,
        [folder, file] {
            // Leave files that are on disk but not on the card alone.
            const std::string base = gci_name(file->entry);
            std::string name = base;
            for (int n = 2; access((folder + "/" + name).c_str(), F_OK) == 0; ++n)
                name = base.substr(0, base.size() - 4) + "-" + std::to_string(n) + ".gci";
            if (!replace_file(folder, name, gci_image(file->entry, file->data), "CARDCreate")) return CARD_RESULT_IOERROR;
            file->host_name = name;
            return CARD_RESULT_READY;
        },
        [channel, freeNo, file, fileInfo](s32 created) {
            if (created != CARD_RESULT_READY) return created;
            Slot& card = cards().slots[channel];
            for (const u16 b : file->blocks) card.used.set(b);
            fileInfo->offset = 0;
            fileInfo->iBlock = file->entry.startBlock;
            card.files[freeNo] = std::make_unique<File>(std::move(*file));
            return created;
        });
    return CARD_RESULT_READY;
}

s32 CARDCreate(s32 channel, char* fileName, u32 size, CARDFileInfo* fileInfo) {
    const s32 result = CARDCreateAsync(channel, fileName, size, fileInfo, nullptr);
    if (result < 0) return result;
    return wait(channel);
}

s32 CARDReadAsync(CARDFileInfo* fileInfo, void* addr, s32 length, s32 offset, CARDCallback callback) {
    if (offset % s32(CARD_SEG_SIZE) != 0 || length % s32(CARD_SEG_SIZE) != 0) {
        report("CARDRead: offset 0x%x or length 0x%x is not a multiple of 512", unsigned(offset), unsigned(length));
        return CARD_RESULT_FATAL_ERROR;
    }
    Slot* slot = nullptr;
    File* file = nullptr;
    s32 result = seek(fileInfo, length, offset, slot, file, "CARDRead");
    if (result < 0) return result;
    result = readable(file);
    if (result < 0) return release(*slot, result);
    advance(fileInfo, *file, offset, length);
    slot->api_callback = callback;
    const s32 channel = fileInfo->chan;
    const s32 fileNo = fileInfo->fileNo;
    host_allocation_scope host;
    transfer(channel, nullptr, [channel, fileNo, addr, length, offset](s32 read) {
        if (length > 0) {
            std::memcpy(addr, cards().slots[channel].files[fileNo]->data.data() + offset, std::size_t(length));
            report_cpu_write(addr, std::size_t(length));
        }
        return read;
    });
    return CARD_RESULT_READY;
}

s32 CARDRead(CARDFileInfo* fileInfo, void* addr, s32 length, s32 offset) {
    const s32 result = CARDReadAsync(fileInfo, addr, length, offset, nullptr);
    if (result < 0) return result;
    return wait(fileInfo->chan);
}

s32 CARDWriteAsync(CARDFileInfo* fileInfo, void* addr, s32 length, s32 offset, CARDCallback callback) {
    Slot* slot = nullptr;
    File* file = nullptr;
    s32 result = seek(fileInfo, length, offset, slot, file, "CARDWrite");
    if (result < 0) return result;
    if (offset % s32(sector_size) != 0 || length % s32(sector_size) != 0) {
        report("CARDWrite: offset 0x%x or length 0x%x is not a multiple of 8 KiB", unsigned(offset), unsigned(length));
        return release(*slot, CARD_RESULT_FATAL_ERROR);
    }
    result = writable(file);
    if (result < 0) return release(*slot, result);
    advance(fileInfo, *file, offset, length);
    slot->api_callback = callback;
    CARDDir entry = file->entry;
    entry.time = card_time();
    host_allocation_scope host;
    auto image = std::make_shared<std::vector<u8>>(gci_image(entry, file->data));
    if (length > 0) std::memcpy(image->data() + entry_size + offset, addr, std::size_t(length));
    save(fileInfo->chan, fileInfo->fileNo, entry, image, "CARDWrite");
    return CARD_RESULT_READY;
}

s32 CARDWrite(CARDFileInfo* fileInfo, void* addr, s32 length, s32 offset) {
    const s32 result = CARDWriteAsync(fileInfo, addr, length, offset, nullptr);
    if (result < 0) return result;
    return wait(fileInfo->chan);
}

s32 CARDGetStatus(s32 channel, s32 fileNo, CARDStat* state) {
    if (fileNo < 0 || fileNo >= CARD_MAX_FILE) {
        report("CARDGetStatus: file number %d is out of range", int(fileNo));
        return CARD_RESULT_FATAL_ERROR;
    }
    Slot* slot = nullptr;
    s32 result = acquire(channel, slot, "CARDGetStatus");
    if (result < 0) return result;
    if (!slot->verified) return release(*slot, CARD_RESULT_BROKEN);
    const File* file = slot->files[fileNo].get();
    result = readable(file);
    if (result < 0) return release(*slot, result);
    const CARDDir& e = file->entry;
    std::memcpy(state->gameName, e.gameName, 4);
    std::memcpy(state->company, e.company, 2);
    state->length = u32(e.length) * sector_size;
    std::memcpy(state->fileName, e.fileName, CARD_FILENAME_MAX);
    state->time = e.time;
    state->bannerFormat = e.bannerFormat;
    state->iconAddr = e.iconAddr;
    state->iconFormat = e.iconFormat;
    state->iconSpeed = e.iconSpeed;
    state->commentAddr = e.commentAddr;
    update_offsets(e, state);
    return release(*slot, CARD_RESULT_READY);
}

s32 CARDSetStatusAsync(s32 channel, s32 fileNo, CARDStat* state, CARDCallback callback) {
    if (fileNo < 0 || fileNo >= CARD_MAX_FILE || (state->iconAddr != no_address && state->iconAddr >= CARD_READ_SIZE) ||
        (state->commentAddr != no_address && state->commentAddr % sector_size > sector_size - CARD_COMMENT_SIZE)) {
        report("CARDSetStatus: file %d, icon at 0x%x or comment at 0x%x is out of range", int(fileNo),
               unsigned(state->iconAddr), unsigned(state->commentAddr));
        return CARD_RESULT_FATAL_ERROR;
    }
    Slot* slot = nullptr;
    s32 result = acquire(channel, slot, "CARDSetStatus");
    if (result < 0) return result;
    if (!slot->verified) return release(*slot, CARD_RESULT_BROKEN);
    const File* file = slot->files[fileNo].get();
    result = writable(file);
    if (result < 0) return release(*slot, result);
    CARDDir entry = file->entry;
    entry.bannerFormat = state->bannerFormat;
    entry.iconAddr = state->iconAddr;
    entry.iconFormat = state->iconFormat;
    entry.iconSpeed = state->iconSpeed;
    entry.commentAddr = state->commentAddr;
    update_offsets(entry, state);
    if (entry.iconAddr == no_address) CARDSetIconSpeed(&entry, 0, CARD_STAT_SPEED_FAST);
    entry.time = card_time();
    slot->api_callback = callback;
    host_allocation_scope host;
    save(channel, fileNo, entry, std::make_shared<std::vector<u8>>(gci_image(entry, file->data)), "CARDSetStatus");
    return CARD_RESULT_READY;
}

s32 CARDSetStatus(s32 channel, s32 fileNo, CARDStat* state) {
    const s32 result = CARDSetStatusAsync(channel, fileNo, state, nullptr);
    if (result < 0) return result;
    return wait(channel);
}

}
