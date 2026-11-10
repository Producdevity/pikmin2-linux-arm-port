#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pikmin2::setup {

// The name a disc file gets under gamedata/files. FST names are bytes; the
// developers' leftover files use Shift-JIS. Every byte outside printable
// ASCII, each of "*:<>?\|% and a final '.' or ' ' becomes %XX (uppercase hex),
// so names are ASCII, valid on FAT/exFAT cards and APFS, and map back uniquely.
std::string host_name(const std::string& fst_name);

struct FstEntry {
    std::string name;  // as stored on the disc
    std::uint32_t parent = 0, next = 0, length = 0, offset = 0;
    bool directory = false;
};

// GameCube file system table: big-endian 12-byte records followed by the name
// table, with unshifted byte offsets. Throws SetupError on a malformed table,
// including sibling names that differ only in case, which a FAT card cannot hold.
class FileTable {
public:
    explicit FileTable(const std::vector<std::uint8_t>& fst);
    std::uint32_t size() const noexcept { return static_cast<std::uint32_t>(entries_.size()); }
    const FstEntry& entry(std::uint32_t index) const { return entries_.at(index); }
    // "/dir/name" of an entry from host_name() components; "/" for the root.
    std::string host_path(std::uint32_t index) const;

private:
    std::vector<FstEntry> entries_;
};

} // namespace pikmin2::setup
