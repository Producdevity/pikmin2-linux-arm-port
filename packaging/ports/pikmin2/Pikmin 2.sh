#!/bin/bash

XDG_DATA_HOME=${XDG_DATA_HOME:-$HOME/.local/share}

if [ -d "/opt/system/Tools/PortMaster/" ]; then
  controlfolder="/opt/system/Tools/PortMaster"
elif [ -d "/opt/tools/PortMaster/" ]; then
  controlfolder="/opt/tools/PortMaster"
elif [ -d "$XDG_DATA_HOME/PortMaster/" ]; then
  controlfolder="$XDG_DATA_HOME/PortMaster"
else
  controlfolder="/roms/ports/PortMaster"
fi

source $controlfolder/control.txt
[ -f "${controlfolder}/mod_${CFW_NAME}.txt" ] && source "${controlfolder}/mod_${CFW_NAME}.txt"
get_controls

GAMEDIR="/$directory/ports/pikmin2"
cd "$GAMEDIR"
> "$GAMEDIR/log.txt" && exec > >(tee "$GAMEDIR/log.txt") 2>&1
echo "Package $(cat VERSION), $DEVICE_NAME ($DEVICE_CPU, ${DEVICE_RAM} GB), $CFW_NAME $CFW_VERSION, kernel $(uname -r)"

if [ ! -f gamedata/.prepared ]; then
  export PATCHER_FILE="$GAMEDIR/pikmin2-prepare"
  export PATCHER_GAME="Pikmin 2"
  export PATCHER_TIME="2 to 5 minutes"
  $ESUDO chmod +x "$PATCHER_FILE"
  source "$controlfolder/utils/patcher.txt"
  # The patcher also returns after a failed setup.
  if [ ! -f gamedata/.prepared ]; then
    pm_message "Game setup did not finish. See pikmin2/setup.log."
    sleep 5
    pm_finish
    exit 1
  fi
fi

# AmberELEC maps Guide to R3 on the R36S. SDL keeps the last mapping.
if [ "$CFW_NAME" = AmberELEC ] && grep ',GO-Super Gamepad,' <<< "$sdl_controllerconfig" | grep -qv 'rightstick:'; then
  pm_pad=$(grep -m1 ',GO-Super Gamepad,' "$controlfolder/gamecontrollerdb.txt")
  [ -n "$pm_pad" ] && sdl_controllerconfig="$sdl_controllerconfig"$'\n'"$pm_pad"
fi
export SDL_GAMECONTROLLERCONFIG="$sdl_controllerconfig"

# KNULLI asks for sound up to 33 ms apart and two buffers hold 32 ms, so this sets three.
[ "$CFW_NAME" = knulli ] && export PIPEWIRE_ALSA='{ alsa.buffer-bytes = 6144 alsa.period-bytes = 2048 }'

$ESUDO chmod +x "$GAMEDIR/pikmin2.${DEVICE_ARCH}"
mkdir -p saves shadercache

export HOTKEY="${HOTKEY:-back}"
$GPTOKEYB "pikmin2.${DEVICE_ARCH}" &
pm_platform_helper "$GAMEDIR/pikmin2.${DEVICE_ARCH}"
"./pikmin2.${DEVICE_ARCH}" gamedata saves shadercache

pm_finish
