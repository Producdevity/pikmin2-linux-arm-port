// DVD file services over the prepared disc tree (gamedata/sys/fst.bin and
// gamedata/files). Entry numbers, offsets and lengths are the disc's own, so
// FST-based code in the game sees the same file system. Reads run in order on
// one service thread and complete as interrupts, like the drive's.
#include "platform/dvd.hpp"

#include "platform/guest_cpu.hpp"
#include "platform/host_allocation.hpp"
#include "platform/os_core.hpp"
#include "platform/thread_name.hpp"

#include "starlet/disc/fst.hpp"

#include "Dolphin/dvd.h"
#include "Dolphin/os.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace p2::platform {
namespace {

OSThreadQueue sync_waiters;
void sync_done(s32, DVDFileInfo*) {}

struct Entry {
    bool directory = false;
    std::string name;
    u32 offset = 0;  // File: disc offset. Directory: parent entry.
    u32 length = 0;  // File: size. Directory: index after its last child.
    u32 parent = 0;
    std::string host_path;
    int fd = -1;
};

std::string files_root;
std::vector<Entry> entries;
std::unordered_map<u32, s32> entry_at;  // Disc offset of a file -> its entry.
u32 current_dir = 0;
DVDDiskID disk_id;

u32 be32(const std::uint8_t* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }

bool same_name(const std::string& a, const char* b, std::size_t n) {
    if (a.size() != n) return false;
    for (std::size_t i = 0; i < n; ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

// The SDK's rules (DVDConvertPathToEntrynum): every '/' restarts at the root, so
// "a//b" names "/b"; "." and ".." act only at the start of a component; a
// component followed by '/' matches directories only; names compare without case.
s32 lookup(const char* path) {
    u32 dir = current_dir;
    for (;;) {
        if (!*path) return static_cast<s32>(dir);
        if (*path == '/') {
            dir = 0;
            ++path;
            continue;
        }
        if (path[0] == '.') {
            if (path[1] == '.' && path[2] == '/') {
                dir = entries[dir].parent;
                path += 3;
                continue;
            }
            if (path[1] == '.' && !path[2]) return static_cast<s32>(entries[dir].parent);
            if (path[1] == '/') {
                path += 2;
                continue;
            }
            if (!path[1]) return static_cast<s32>(dir);
        }
        const char* end = path;
        while (*end && *end != '/') ++end;
        const bool want_dir = *end == '/';
        const std::size_t n = std::size_t(end - path);
        u32 found = 0;
        for (u32 i = dir + 1; i < entries[dir].length; i = entries[i].directory ? entries[i].length : i + 1) {
            if (want_dir && !entries[i].directory) continue;
            if (same_name(entries[i].name, path, n)) {
                found = i;
                break;
            }
        }
        if (!found) return -1;
        if (!want_dir) return static_cast<s32>(found);
        dir = found;
        path = end + 1;
    }
}

struct Request {
    DVDCommandBlock* block;
    DVDFileInfo* file;  // Null for absolute reads.
    s32 entry;
    void* address;
    s32 length;
    s32 offset;
};

class Drive {
public:
    void submit(const Request& request) {
        host_allocation_scope host;
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(request);
        if (!started_) {
            started_ = true;
            std::thread([this] { run(); }).detach();
        }
        wake_.notify_one();
    }
    bool cancel(DVDCommandBlock* block) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = std::find_if(queue_.begin(), queue_.end(), [&](const Request& r) { return r.block == block; });
        if (found == queue_.end()) return false;
        queue_.erase(found);
        return true;
    }
    bool busy() {
        std::lock_guard<std::mutex> lock(mutex_);
        return !queue_.empty() || active_;
    }

private:
    void run() {
        name_thread("p2-dvd");
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return !queue_.empty(); });
            Request r = queue_.front();
            queue_.pop_front();
            active_ = true;
            lock.unlock();
            const s32 result = read(r);
            lock.lock();
            active_ = false;
            raise_interrupt([r, result] { complete(r, result); });
        }
    }
    static s32 read(const Request& r) {
        Entry& e = entries[r.entry];
        if (e.fd < 0) {
            e.fd = open(e.host_path.c_str(), O_RDONLY | O_CLOEXEC);
            if (e.fd < 0) {
                std::fprintf(stderr, "p2: dvd: cannot open %s\n", e.host_path.c_str());
                return DVD_RESULT_FATAL_ERROR;
            }
        }
        // Reads past the end of a file return the bytes that exist; the drive
        // would read whatever follows on the disc, which no correct caller uses.
        auto* out = static_cast<std::uint8_t*>(r.address);
        s32 done = 0;
        while (done < r.length) {
            const ssize_t n = pread(e.fd, out + done, std::size_t(r.length - done), off_t(r.offset) + done);
            if (n <= 0) break;
            done += static_cast<s32>(n);
        }
        if (done < r.length) std::memset(out + done, 0, std::size_t(r.length - done));
        return r.length;
    }
    static void complete(const Request& r, s32 result) {
        if (result > 0) report_cpu_write(r.address, std::size_t(result));
        r.block->transferredSize = result < 0 ? 0 : u32(result);
        r.block->state = result < 0 ? DVD_STATE_FATAL_ERROR : DVD_STATE_END;
        if (r.file && r.file->callback) r.file->callback(result, r.file);
        else if (!r.file && r.block->callback) r.block->callback(result, r.block);
        OSWakeupThread(&sync_waiters);
    }
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Request> queue_;
    bool started_ = false;
    bool active_ = false;
};

Drive& drive() {
    static Drive* d = [] {
        host_allocation_scope host;
        return new Drive;
    }();
    return *d;
}

}

void initialize_dvd(const std::string& gamedata) {
    host_allocation_scope host;
    files_root = gamedata + "/files";
    std::ifstream in(gamedata + "/sys/fst.bin", std::ios::binary);
    std::vector<std::uint8_t> fst((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (fst.size() < 12) throw std::runtime_error("cannot read " + gamedata + "/sys/fst.bin");
    // The table setup uses: the same records and the same escaped host names it extracted.
    const starlet::disc::FileTable table(fst, 0);
    entries.assign(table.size(), {});
    for (u32 i = 0; i < table.size(); ++i) {
        const auto& source = table.entry(i);
        Entry& e = entries[i];
        e.directory = source.directory;
        e.name = source.name;
        e.parent = source.parent;
        e.offset = source.directory ? source.parent : u32(source.offset);
        e.length = source.directory ? source.next : source.length;
        e.host_path = files_root + table.host_path(i);
        if (!e.directory && e.length && !entry_at.count(e.offset)) entry_at[e.offset] = s32(i);
    }
    std::memcpy(disk_id.gameName, "GPVE", 4);
    std::memcpy(disk_id.company, "01", 2);
}

}

using namespace p2::platform;

extern "C" {

void DVDInit() {}

BOOL DVDFastOpen(s32 entryNum, DVDFileInfo* fileInfo) {
    if (entryNum < 0 || u32(entryNum) >= entries.size() || entries[entryNum].directory) return FALSE;
    std::memset(fileInfo, 0, sizeof *fileInfo);
    fileInfo->startAddr = entries[entryNum].offset;
    fileInfo->length = entries[entryNum].length;
    fileInfo->cBlock.state = DVD_STATE_END;
    if (entries[entryNum].length) entry_at[entries[entryNum].offset] = entryNum;
    return TRUE;
}

s32 DVDConvertPathToEntrynum(char* path) { return lookup(path); }

BOOL DVDOpen(char* filename, DVDFileInfo* fileInfo) {
    const s32 entry = lookup(filename);
    if (entry < 0) {
        OSReport("Warning: DVDOpen(): file '%s' was not found under %s.\n", filename, "/");
        return FALSE;
    }
    return DVDFastOpen(entry, fileInfo);
}

BOOL DVDClose(DVDFileInfo* fileInfo) {
    DVDCancel(&fileInfo->cBlock);
    return TRUE;
}

static s32 entry_of(DVDFileInfo* fileInfo) {
    const auto found = entry_at.find(fileInfo->startAddr);
    if (found == entry_at.end()) OSPanic(__FILE__, __LINE__, "DVD read of an unopened file at 0x%x", fileInfo->startAddr);
    return found->second;
}

BOOL DVDReadAsyncPrio(DVDFileInfo* fileInfo, void* addr, s32 length, s32 offset, DVDCallback callback, s32) {
    if (offset < 0 || u32(offset) > fileInfo->length) OSPanic(__FILE__, __LINE__, "DVDReadAsync(): offset is out of the file");
    fileInfo->callback = callback;
    fileInfo->cBlock.state = DVD_STATE_BUSY;
    fileInfo->cBlock.addr = addr;
    fileInfo->cBlock.length = u32(length);
    fileInfo->cBlock.offset = fileInfo->startAddr + u32(offset);
    fileInfo->cBlock.transferredSize = 0;
    drive().submit({&fileInfo->cBlock, fileInfo, entry_of(fileInfo), addr, length, offset});
    return TRUE;
}

s32 DVDReadPrio(DVDFileInfo* fileInfo, void* addr, s32 length, s32 offset, s32 prio) {
    DVDReadAsyncPrio(fileInfo, addr, length, offset, sync_done, prio);
    const BOOL enabled = OSDisableInterrupts();
    while (fileInfo->cBlock.state == DVD_STATE_BUSY) OSSleepThread(&sync_waiters);
    OSRestoreInterrupts(enabled);
    return fileInfo->cBlock.state == DVD_STATE_END ? s32(fileInfo->cBlock.transferredSize) : -1;
}

s32 DVDGetCommandBlockStatus(const DVDCommandBlock* block) { return block->state; }
s32 DVDGetFileInfoStatus(DVDFileInfo* fileInfo) { return fileInfo->cBlock.state; }
s32 DVDGetTransferredSize(DVDFileInfo* fileInfo) { return s32(fileInfo->cBlock.transferredSize); }

s32 DVDGetDriveStatus() {
    checkpoint();
    return drive().busy() ? DVD_STATE_BUSY : DVD_STATE_END;
}

BOOL DVDCancelAsync(DVDCommandBlock* block, DVDCBCallback callback) {
    if (drive().cancel(block)) block->state = DVD_STATE_CANCELED;
    if (callback) raise_interrupt([block, callback] { callback(0, block); });
    return TRUE;
}

s32 DVDCancel(DVDCommandBlock* block) {
    if (drive().cancel(block)) block->state = DVD_STATE_CANCELED;
    // A transfer already on the drive completes; wait for it as the SDK does.
    const BOOL enabled = OSDisableInterrupts();
    while (block->state == DVD_STATE_BUSY) OSSleepThread(&sync_waiters);
    OSRestoreInterrupts(enabled);
    return 0;
}

BOOL DVDCheckDisk() { return TRUE; }
BOOL DVDSetAutoInvalidation(BOOL) { return TRUE; }
DVDDiskID* DVDGetCurrentDiskID() { return &disk_id; }
void DVDResume() {}
void DVDPause() {}

BOOL DVDFastOpenDir(s32 entryNum, DVDDir* dir) {
    if (entryNum < 0 || u32(entryNum) >= entries.size() || !entries[entryNum].directory) return FALSE;
    dir->entryNum = u32(entryNum);
    dir->location = u32(entryNum) + 1;
    dir->next = entries[entryNum].length;
    return TRUE;
}

BOOL DVDOpenDir(char* dirName, DVDDir* dir) {
    const s32 entry = lookup(dirName);
    if (entry < 0) return FALSE;
    return DVDFastOpenDir(entry, dir);
}

BOOL DVDReadDir(DVDDir* dir, DVDDirEntry* dirEntry) {
    const u32 i = dir->location;
    if (i <= dir->entryNum || i >= dir->next) return FALSE;
    dirEntry->entryNum = i;
    dirEntry->isDir = entries[i].directory;
    dirEntry->name = const_cast<char*>(entries[i].name.c_str());
    dir->location = entries[i].directory ? entries[i].length : i + 1;
    return TRUE;
}

BOOL DVDCloseDir(DVDDir*) { return TRUE; }

BOOL DVDChangeDir(char* dirName) {
    const s32 entry = lookup(dirName);
    if (entry < 0 || !entries[entry].directory) return FALSE;
    current_dir = u32(entry);
    return TRUE;
}

BOOL DVDGetCurrentDir(char* path, u32 maxLength) {
    std::string out;
    for (u32 d = current_dir; d; d = entries[d].parent) out = "/" + entries[d].name + out;
    if (out.empty()) out = "/";
    if (out.size() + 1 > maxLength) return FALSE;
    std::memcpy(path, out.c_str(), out.size() + 1);
    return TRUE;
}

}
