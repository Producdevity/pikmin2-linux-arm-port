#pragma once

#include <cstddef>

struct OSBootInfo;

namespace p2::platform {

// Maps the game arena and sets up what the console's IPL and OSInit leave
// behind for main(): arena bounds, boot info and the calendar base.
void initialize_os(std::size_t arena_size);

// The boot information block the console keeps at physical address 0.
OSBootInfo* boot_info_block();

// DCStoreRange/DCFlushRange report the CPU writes the GX may read.
using CpuWriteObserver = void (*)(const void* data, std::size_t bytes);
void set_cpu_write_observer(CpuWriteObserver);
// DMA engines (disc, ARAM) report the memory they wrote the same way.
void report_cpu_write(const void* data, std::size_t bytes);

// OSResetSystem hands the request to the application, which exits or restarts.
using ResetObserver = void (*)(int reset, unsigned code, bool force_menu);
void set_reset_observer(ResetObserver);

}
