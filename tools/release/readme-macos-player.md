# EaW Revised for macOS (Apple Silicon, experimental)

This download is `EAW Revised.app`: the game, the bundled patched Godot engine and Revised Launcher, the mod
manager. It needs a Mac with Apple Silicon (M1 or newer) and macOS 14 or newer, and your own copy of Empire at War:
Forces of Corruption. Nothing from the game is included.

## Your copy of the game

The app reads the **Windows** release of the game. On a Mac, Steam installs only the game's Mac build, which does not
work here. Either copy the game folder (the one holding `GameData` and `corruption`) from a Windows PC, or download the
Windows files of app 32470 (Empire at War Gold Pack) with a Steam depot tool, for example SteamRE's DepotDownloader with
`-app 32470 -os windows`. The first start asks for that folder and remembers it.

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
