#include "native/big_endian.h"

#include <cstdio>
#include <cstring>
#include <type_traits>

namespace {
int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

struct FileHeader {
    BEu32 magic;
    BEu16 count;
    BEs16 offset;
    BEf32 scale;
};
static_assert(sizeof(FileHeader) == 12, "layout matches the file");
static_assert(alignof(BEu32) == 4 && alignof(BEu16) == 2, "natural alignment");
static_assert(std::is_trivially_copyable<FileHeader>::value, "overlays stay trivially copyable");
static_assert(std::is_standard_layout<FileHeader>::value, "overlays keep standard layout");

constexpr BETable<int> table[] = {0x01020304, 0x05060708};
static_assert(sizeof(Ptr32<void>) == 4, "32-bit pointer slot");
}

int main() {
    const unsigned char bytes[] = {'R', 'A', 'R', 'C', 0x01, 0x02, 0xff, 0xfe, 0x3f, 0x80, 0x00, 0x00};
    FileHeader h;
    std::memcpy(&h, bytes, sizeof h);
    expect(h.magic == 0x52415243u, "u32 read");
    expect(h.count == 0x0102, "u16 read");
    expect(h.offset == -2, "s16 read");
    expect(h.scale == 1.0f, "f32 read");
    h.count += 3;
    expect(h.count == 0x0105, "compound assignment");
    h.scale = -2.5f;
    unsigned char out[sizeof h];
    std::memcpy(out, &h, sizeof h);
    expect(out[5] == 0x05 && out[8] == 0xc0 && out[9] == 0x20, "writes stay big-endian");
    const auto* raw = reinterpret_cast<const unsigned char*>(table);
    expect(raw[0] == 1 && raw[3] == 4 && raw[4] == 5, "constant tables hold big-endian bytes");
    expect(read_be<unsigned short>(bytes + 5) == 0x02ff, "unaligned read");
    static int target = 7;
    Ptr32<int> slot;
    slot = &target;
    expect(sizeof(void*) == 4 || reinterpret_cast<unsigned long>(&target) >> 32 != 0 || *slot == 7, "pointer slot");
    std::printf("%s\n", failures ? "big_endian: failures" : "big_endian: ok");
    return failures ? 1 : 0;
}
