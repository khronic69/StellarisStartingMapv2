# Starting Map

When a new single-player galaxy is created, the map editor opens inside the Stellaris window, on the same screen. The game waits there. **Play** uses your edits. Closing the editor leaves the generated galaxy as it was.

Steam Workshop and mod managers cannot load this. It is two extra files next to the game. After install, start the game with Steam's Play button.

## Install

1. Close Stellaris.
2. Unzip this folder.
3. Double-click `install.bat`.

If Windows asks for permission, allow it. That is so the files can be copied into the Stellaris folder.

The installer looks through your Steam libraries. For a copy it cannot see:

```
install.bat -GameDir "D:\Games\SteamLibrary\steamapps\common\Stellaris"
```

It adds these files and does not replace anything that shipped with the game:

- `version.dll` in the Stellaris folder
- `startingmap\startmap.dll`

`stellaris.exe` already imports `version.dll`. Windows loads the copy in the game folder first. That copy forwards the real calls to Windows and loads the map editor.

If the Stellaris folder already has a `version.dll` from something else, the installer stops and leaves that file alone.

## Play

Start a new single-player game. The map opens in the Stellaris window while homes are being placed.

- **Move empires.** Click an empire in the list, then click a star. Clicking another empire's star swaps the two homes.
- **Edit lanes.** Drag from one star to another to add a hyperlane. Right-click a hyperlane to remove it.
- **Edit stars.** Drag a star to move it. Click empty space to add one. Right-click a star to remove it.
- Drag empty space to pan. The wheel zooms the map, and scrolls the empire list when the pointer is over that list.
- **Play** applies the edits. Closing the editor discards them.

Homes, added stars, removed stars, and lanes are written back. A star you move stays where the galaxy put it.

The window is for a galaxy with a human player. A multiplayer game builds one galaxy for the whole session, so use this on single-player games.

## If the window does not appear

The game still runs. A Stellaris update can change the executable enough that the editor stays out. The reason is written to:

`startingmap\stellaris-win.log`

in the Stellaris folder. Steam updates leave the added files in place. Install again only when you have a newer zip of this editor.

## Uninstall

Close Stellaris and double-click `uninstall.bat`. It removes `version.dll` only when that file is this editor, and it removes `startingmap`. Steam's Play button is unchanged.

## Build

The Windows package is built with Visual Studio 2022:

```
win\build-windows.bat
```

The zip contents are written to `win\out\StellarisStartingMap\`. `win\build.sh` is the Mac cross-build and is separate from this package.
