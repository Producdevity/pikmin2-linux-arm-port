# Second screen

On a device with two panels (Anbernic RG DS), the second panel shows the pause menu's radar page
while an area or a cave is in play: the map with the captains, Onions, ship, Pikmin and caves, the
Pikmin counts by colour, the day and the Pokos. It stays black on the title, file select, world
map and day-end screens. Single-screen devices are unchanged: `spo_screen_open` returns
`SPO_UNSUPPORTED` and the game publishes nothing.

## Data flow

- `src/game/second_screen_publish.cpp` runs on the game thread from `SingleGameSection::doUpdate`
  (patch 0060). It reads the same structures as the pause menu's radar into one static
  `Status` (`src/platform/second_screen_status.hpp`) and allocates nothing.
- `second_screen_status.cpp` keeps the latest status and asks the screen to redraw when it
  changes. A status nobody republished for one second goes away and blanks the screen.
- `src/second_screen/` draws on the overlay's screen thread: `assets` reads the disc formats,
  `layout` draws J2D screens (pictures, windows, text boxes and their TEV stages), `view` builds
  the page.

## What it draws

- `new_screen/eng/res_s_menu_map.szs`: `s_menu_map_l.blo` for the frame, counters and title,
  `map_icon.blo` for the icons and compass.
- `new_screen/cmn/res_map_image_*.szs` for the area maps; `user/Mukki/mapunits/arc/*/arc.szs`
  `texture.bti` for the visited cave units.
- `message/mesRes_eng.szs` and `message/font_foreign.szs` for text.
- The stick hints' strip shows the day and the Pokos, with the Poko coin `coin_32.bti` from
  `res_s_menu_pause.szs` and its gold material.

Positions, zoom, tint, icon scales and counter layout follow `og::newScreen::ObjSMenuMap` and
`og::Screen::CallBack_CounterRV` in the decompilation.

## Touch

Touch only moves the map; it sends no input to the game.

- Drag: pan the map.
- Tap: zoom in, in again, out to the whole map, back to the start; after a pan, a tap recentres
  on the active captain.

