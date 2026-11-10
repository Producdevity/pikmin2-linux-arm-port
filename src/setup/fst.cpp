#include "setup/fst.hpp"
#include "setup/disc.hpp"

#include <cstring>
#include <set>
#include <utility>

namespace pikmin2::setup {
namespace {
constexpr std::size_t max_entries = 65536, max_depth = 64, max_name = 255;

std::uint32_t be32(const std::vector<std::uint8_t>& b, std::size_t at) {
    return std::uint32_t{b[at]} << 24 | std::uint32_t{b[at + 1]} << 16 | std::uint32_t{b[at + 2]} << 8 | b[at + 3];
}
}

std::string host_name(const std::string& fst_name) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string result;
    for (std::size_t i = 0; i < fst_name.size(); ++i) {
        const auto c = static_cast<unsigned char>(fst_name[i]);
        const bool last = i + 1 == fst_name.size();
        if (c < 0x20 || c > 0x7e || std::strchr("\"*:<>?\\|%", c) || (last && (c == '.' || c == ' '))) {
            result += '%';
            result += digits[c >> 4];
            result += digits[c & 15];
        } else {
            result += static_cast<char>(c);
        }
    }
    return result;
}

FileTable::FileTable(const std::vector<std::uint8_t>& fst) {
    if (fst.size() < 12 || be32(fst, 0) != 0x01000000 || be32(fst, 4) != 0) throw SetupError("damaged game file table");
    const auto count = be32(fst, 8);
    if (!count || count > max_entries || std::size_t{count} * 12 > fst.size()) throw SetupError("damaged game file table");
    const std::size_t strings = std::size_t{count} * 12;
    entries_.reserve(count);
    entries_.push_back({"", 0, count, 0, 0, true});
    std::vector<std::uint32_t> parents{0};
    std::set<std::pair<std::uint32_t, std::string>> names;
    for (std::uint32_t i = 1; i < count; ++i) {
        while (!parents.empty() && entries_[parents.back()].next == i) parents.pop_back();
        if (parents.empty()) throw SetupError("damaged game file table");
        const std::size_t at = std::size_t{i} * 12;
        const auto word = be32(fst, at);
        if (word >> 24 > 1) throw SetupError("damaged game file table");
        FstEntry entry;
        entry.directory = word >> 24 == 1;
        entry.parent = parents.back();
        auto name = strings + (word & 0x00ffffff);
        for (; name < fst.size() && fst[name] && entry.name.size() <= max_name; ++name) entry.name += static_cast<char>(fst[name]);
        if (name >= fst.size() || fst[name] || entry.name.empty() || entry.name == "." || entry.name == ".." ||
            entry.name.find('/') != std::string::npos)
            throw SetupError("unsafe name in the game file table");
        auto key = host_name(entry.name);
        for (auto& c : key) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!names.emplace(entry.parent, key).second)
            throw SetupError("game file table repeats the name " + host_name(entry.name));
        if (entry.directory) {
            entry.next = be32(fst, at + 8);
            if (be32(fst, at + 4) != entry.parent || entry.next <= i || entry.next > entries_[entry.parent].next)
                throw SetupError("damaged game file table");
        } else {
            entry.next = i + 1;
            entry.offset = be32(fst, at + 4);
            entry.length = be32(fst, at + 8);
        }
        entries_.push_back(std::move(entry));
        if (entries_.back().directory) {
            if (parents.size() == max_depth) throw SetupError("damaged game file table");
            parents.push_back(i);
        }
    }
}

std::string FileTable::host_path(std::uint32_t index) const {
    std::string result;
    while (index) {
        const auto& e = entry(index);
        result = '/' + host_name(e.name) + result;
        index = e.parent;
    }
    return result.empty() ? "/" : result;
}

} // namespace pikmin2::setup
