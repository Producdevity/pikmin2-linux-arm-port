# Second screen

On a handheld with two screens (Anbernic RG DS), the second one shows the pause menu's radar page during
play: the map with the captains, Onions, ship, Pikmin and caves, the Pikmin counts by color, the day and
the Pokos. It is black on the title, file select, world map and day-end screens.

Dragging pans the map. Tapping zooms in twice, then out to the whole map, then back to the start. After a
drag, a tap centers the map on the active captain. Touch sends no input to the game.

## Data flow

1. `src/game/second_screen_publish.cpp` runs on the game thread, called from
   `SingleGameSection::doUpdate` (patch 0060). It copies what the pause menu's radar reads into a static
   `Status` and allocates nothing.
2. `src/platform/second_screen_status.cpp` keeps the latest status and requests a redraw when it changes.
   The screen goes black one second after the last update.
3. `src/second_screen/` draws on the overlay's screen thread. `assets` reads the disc formats, `layout`
   draws J2D screens and `view` builds the page.

With one screen, `spo_screen_open` returns `SPO_UNSUPPORTED` and the game publishes nothing.

## Disc files

| File | Used for |
|--|--|
| `new_screen/eng/res_s_menu_map.szs` | `s_menu_map_l.blo`: frame, counters and title. `map_icon.blo`: icons and compass |
| `new_screen/cmn/res_map_image_*.szs` | Area maps |
| `user/Mukki/mapunits/arc/*/arc.szs` | `texture.bti`: the visited parts of a cave |
| `new_screen/eng/res_s_menu_pause.szs` | `coin_32.bti` and its gold material: the Poko coin |
| `message/mesRes_eng.szs`, `message/font_foreign.szs` | Text and font |

Positions, zoom, tint, icon scales and counters follow `og::newScreen::ObjSMenuMap` and
`og::Screen::CallBack_CounterRV` in the decompilation.
