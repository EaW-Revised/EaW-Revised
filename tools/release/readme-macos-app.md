# EaW Revised for macOS (Apple Silicon, experimental)

`EAWR.app` holds the game and the patched Godot engine; some builds also carry Revised Launcher, the mod manager. It
needs a Mac with Apple Silicon (M1 or newer), macOS 14 or newer, and your own copy of Empire at War: Forces of
Corruption. Nothing from the game is included.

**This build has not been tested on a real Mac.** It is not signed by an Apple developer account and it does not update
itself. Online games meet only players of the same build: the Mac app is built separately, so other Macs with this
download, not Windows or Linux players. Intel Macs and macOS 13 or older cannot run it.

## Your copy of the game

The app reads the **Windows** release of the game: Steam sells it for Windows only, so the Mac Steam app does not install
it by itself. Copy the game folder (the one that holds `GameData` and `corruption`) from a Windows PC, or download the
Windows files of app 32470 (Empire at War Gold Pack) with a Steam depot tool. The app looks in your Steam libraries and
asks for the folder when it finds none; it remembers the answer.

## First start: macOS does not know the app

The app has only a free signature that names no developer: no Apple Developer ID, and Apple has not checked it
(notarised). So macOS does not open it the first time.

1. Move `EAWR.app` into your Applications folder.
2. Double-click it. When macOS says it was not opened, close the message with **Done** (**OK** on macOS 14), not
   **Move to Trash**.
3. Open **System Settings > Privacy & Security**, scroll to **Security** and click **Open Anyway** beside the line about
   EAWR. Confirm, then click **Open**.

In Terminal, this does the same, once, after the move:

```sh
xattr -dr com.apple.quarantine "/Applications/EAWR.app"
```

Do either only for a copy you downloaded from the project's own pages.

## Files and updates

An app with Revised Launcher opens that first. Settings, saves and logs are in
`~/Library/Application Support/Godot/app_userdata/EAWR Viewer`; `launcher/launcher.log` there says what the launcher did.
The app has no in-app updater: to update, replace it with the new download and allow that copy the same way.
Do not change files inside `EAWR.app`: that breaks its signature, and macOS may then refuse to open it.

## LAN games

The first time you host or join a LAN game, macOS asks whether EAWR may find and connect to devices on your local
network. Click **Allow**: without it the other players cannot be found or reached. You can change the answer later in
**System Settings > Privacy & Security > Local Network**.
