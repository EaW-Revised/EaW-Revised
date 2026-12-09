# EaW Revised for macOS (Apple Silicon, experimental)

This download is `EAW Revised.app`: the game, the bundled patched Godot engine and Revised Launcher, the mod
manager. It needs a Mac with Apple Silicon (M1 or newer) and macOS 14 or newer, and your own copy of Empire at War:
Forces of Corruption. Nothing from the game is included.

## Your copy of the game

The app reads the **Windows** release of the game. Steam sells Empire at War: Gold Pack for Windows only, so the Mac
Steam app does not install it. Either copy the game folder (the one holding `GameData` and `corruption`) from a Windows PC, or download the
Windows files of app 32470 (Empire at War Gold Pack) with a Steam depot tool, for example SteamRE's DepotDownloader with
`-app 32470 -os windows`. The first start asks for that folder and remembers it.

## Mods

There is no Steam Workshop for this game on a Mac: the Mac Steam app does not download mods for a Windows-only game.
Add mods by hand instead:

- **From ModDB or Nexus Mods.** Unzip the mod into the game's `corruption/Mods` folder, so that its `Data` folder ends
  up at `corruption/Mods/<mod name>/Data`.
- **From a Windows PC.** Copy the mod's numbered folder from `steamapps\workshop\content\32470\` on the PC to the
  same numbered folder on the Mac, as for a submod's parent below, so that mods built on it still find it.

Revised Launcher lists a new mod the next time it opens.

**Submods.** A submod names the mod it builds on by that mod's Steam Workshop number, so the parent mod must be kept
under that number: in `~/Library/Application Support/Steam/steamapps/workshop/content/32470/<number>/`, where
`<number>` is the `id=` at the end of the parent's Workshop page address. You do not need Steam installed; this creates
the folder the parent goes in:

```sh
mkdir -p ~/Library/"Application Support"/Steam/steamapps/workshop/content/32470
```

A copy of the parent in `corruption/Mods` is not found by its submods. A mod kept under its number that does not name
itself is listed as "Workshop item <number>".

Mods added by hand are not updated for you: when a mod updates, download or copy it again.

## First start: the app is not signed

The app is not signed with an Apple Developer ID, so macOS refuses to open it the first time and says Apple could not
verify it. Allow it once:

1. Move `EAW Revised.app` into your Applications folder.
2. Double-click it. When macOS says it was not opened, close the message with **Done** (**OK** on macOS 14), not
   **Move to Trash**.
3. Open **System Settings > Privacy & Security**, scroll to **Security**, and click **Open Anyway** beside the line
   about EAW Revised. Confirm with your password or Touch ID, then click **Open**.

After that it opens like any other app. If you prefer Terminal, this does the same, once, after the move:

```sh
xattr -dr com.apple.quarantine "/Applications/EAW Revised.app"
```

Only do either for a copy you downloaded from the project's own release page.

## Starting

Opening the app starts Revised Launcher, where you pick mods and press Play. To start the game straight away, without
the mod manager:

```sh
"/Applications/EAW Revised.app/Contents/MacOS/EAW Revised" --play
```

The app never writes inside itself: settings, saves and the fonts it reads from your copy of the game are kept in
`~/Library/Application Support/Godot/app_userdata`. A new release comes as a new download: replace the app and allow
the new copy the same way.

This is the first macOS release and was tested on one Apple Silicon Mac. Reports are welcome.
