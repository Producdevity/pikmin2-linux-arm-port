# Console services

The game's SDK calls land here. Everything runs under one rule: game code runs
on guest threads, one at a time, as on the console's single CPU.

- `guest_cpu`: OS threads, messages, mutexes, conditions and interrupts. Guest
  threads are host threads that take turns by Dolphin OS priority; a switch
  happens inside an OS call (block, wake of a higher priority, yield) or at a
  checkpoint that finds an interrupt pending. Hardware interrupts come from host
  service threads through `raise_interrupt` and run on a dedicated interrupt
  thread that outranks every OS priority while the running thread has
  interrupts enabled.
- `os_core`: arena, time base (40.5 MHz ticks), calendar, alarms (timer thread
  raising interrupts), reports, cache maintenance (reported to the GX caches),
  console settings and reset.
- `low_memory`: the game arena and guest stacks below 512 MiB.
- `host_allocation`: global operator new/delete; guest threads allocate from the
  game's current JKRHeap, everything else from malloc.
- `dvd`: the disc's file system over `gamedata/`, with reads completing as
  interrupts from a drive thread.
- `video`: the 59.94 Hz retrace interrupt, frame buffer latching and callbacks.
- `pad`: controller state published by the application's input sampling.
- `aram`: 16 MiB ARAM and its DMA engine.
- `thp`: the SDK's THP movie decoder: baseline JPEG video frames into the GX I8
  Y/U/V tiles the player draws, and THP ADPCM audio.
