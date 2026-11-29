# Starting Map
MOD originally by https://github.com/UsaRandom/StellarisStartingMap only edited for self use and publish so author can incorporate if they wish

When a new single-player galaxy is created, the map editor opens inside the Stellaris window, on the same screen. The game waits there. **Play** uses your edits. Closing the editor leaves the generated galaxy as it was.

Steam Workshop and mod managers cannot load this. After install, start the game with Steam's Play button.

## Install on Windows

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

## Install on Mac

1. Close Stellaris.
2. Quit Steam. The first install writes the Play button's launch option, and Steam throws that change away if it is still open.
3. Double-click `install.command`.

The Stellaris folder is not changed. The map is installed in `~/Library/Application Support/StellarisStartingMap/`. Play runs `launch.sh` there, and that script loads the map. The Paradox launcher does not.

If Play was already set to this editor, Steam can stay open. The installer updates the launcher Play already uses.

If Stellaris already has a different launch option, the installer stops and leaves that option alone.

Start Stellaris from Steam once before the first install, so Steam has a Stellaris entry to edit. Then quit Stellaris and Steam and run `install.command`.

The installer searches Steam's libraries. For a copy it cannot see, run this in Terminal from this folder:

```
./install.command --game "/path/to/Stellaris/stellaris.app/Contents/MacOS/stellaris"
```

After you change this editor, close Stellaris and run `install.command` again. `./build.sh` only rebuilds the library. The next launch of Stellaris loads it. An open game keeps the copy it already loaded.

## Play

Start a new single-player game. The map opens in the Stellaris window while homes are being placed.

- **Move empires.** Click an empire in the list, then click a star. Clicking another empire's star swaps the two homes.
- **Edit lanes.** Drag from one star to another to add a hyperlane. Right-click a hyperlane to remove it.
- **Edit stars.** Drag a star to move it. Click empty space to add one. Right-click a star to remove it.
- Drag empty space to pan. The wheel zooms the map, and scrolls the empire list when the pointer is over that list.
- **Play** applies the edits. Closing the editor discards them.

Homes, added stars, removed stars, and lanes are written back. On Mac, dragging a star moves it. On Windows, a dragged star stays where the galaxy put it.

The window is for a galaxy with a human player. A multiplayer game builds one galaxy for the whole session, so use this on single-player games.

## If the window does not appear

The game still runs. A Stellaris update can change the executable enough that the editor stays out. On Windows the reason is written to `startingmap\stellaris-win.log` in the Stellaris folder. On Mac it is written to `/tmp/stellaris-cheat-menu.log`. `start map ready` means the map loaded. `start map stayed out` means this game did not match, and Stellaris is running without the map.

Steam updates leave a Windows install in place. Install again only when you have a newer copy of this editor. On Mac, run `install.command` again after you update this editor.

## Uninstall

On Windows, close Stellaris and double-click `uninstall.bat`. It removes `version.dll` only when that file is this editor, and it removes `startingmap`. Steam's Play button is unchanged.

On Mac, close Stellaris, quit Steam, and double-click `uninstall.command`. It clears the launch option only when that option is this editor, and it removes `~/Library/Application Support/StellarisStartingMap/`.

## Build

On Mac, `./build.sh` builds the library. `install.command` is what sets up Play.

The Windows package is built with Visual Studio 2022:

```
win\build-windows.bat
```

The zip contents are written to `win\out\StellarisStartingMap\`. `win\build.sh` is the Mac cross-build and is separate from this package.
