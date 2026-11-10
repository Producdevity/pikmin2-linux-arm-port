// Routes the game's operator new and delete to JKRHeap, as the console build
// does (JKRHeap.cpp defines them there; the port's global operators dispatch).
#include "game/game_heap.hpp"

#include "platform/host_allocation.hpp"

#include "JSystem/JKernel/JKRHeap.h"

namespace p2::game {

void install_game_heap() {
    p2::platform::GameHeap heap;
    heap.ready = [] { return JKRHeap::sCurrentHeap != nullptr; };
    heap.allocate = [](std::size_t size) -> void* { return JKRHeap::sCurrentHeap->do_alloc(static_cast<u32>(size), 4); };
    heap.release = [](void* pointer) { JKRHeap::free(pointer, nullptr); };
    p2::platform::set_game_heap(heap);
}

}
