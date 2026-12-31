# EaW Revised: player guide

EaW Revised plays Empire at War: Forces of Corruption with a new engine. You need your
own copy of **Empire at War with the Forces of Corruption expansion**; nothing from the game is
included in this download.

## Start

1. Extract the whole zip into a folder you can write to, for example `Documents\EAWR` (do not run it from
   inside the zip). It does not need an installer, administrator rights or Python, and it does not need to
   sit beside your game.
2. Double-click **`EAWR.exe`**. No console window opens.
3. EAWR looks for Forces of Corruption on its own. If it finds one install it starts; if it finds
   several it asks which one; if it finds none it asks you to browse for the folder that contains
   `GameData` and `corruption`. It remembers your choice.
4. The first start takes a few seconds longer: EAWR reads the four EmpireAtWar interface fonts out of
   your own `corruption\StarWarsG.exe` and keeps them for later starts. They are never copied into
   this folder or shared.
5. Before the main menu, the startup movies your game (or the mod you play) lists play once, with their sound. Escape or
   Space skips the current movie, unless the game marks that movie as not skippable; other keys and clicks do not skip.
   A missing or unreadable movie is skipped and never blocks the menu. The movie sound follows none of the volume
   sliders, as in the original game.
6. Pick a map and factions in the skirmish setup, then play.

**Minimum graphics:** the graphics card and its driver must support Vulkan or Direct3D 12 (any card from the last several
years; update its driver if EAWR reports it cannot start the renderer). Older hardware that has neither, such as early Intel
HD integrated graphics, is not supported.

## Linux x64

The Linux player is one file, the AppImage (`eaw-revised-<version>-linux-x64-player.AppImage`); it is new and was tested with software
rendering on Ubuntu 24.04, not yet on a range of graphics cards. Reports from real hardware are welcome.

- **System:** 64-bit x86 Linux with glibc 2.38 or newer: Ubuntu 24.04, Debian 13, Fedora 39 or newer. Older systems (Ubuntu 22.04,
  Debian 12) cannot run it; the AppImage says so.
- **Libraries:** OpenSSL 3 (`libssl.so.3`, `libcrypto.so.3`; installed by default on Ubuntu 24.04 and the other systems above).
- **Graphics:** a Vulkan driver (Mesa for AMD and Intel, the NVIDIA driver, or `mesa-vulkan-drivers` for software rendering).
- **Start:** make the AppImage executable (`chmod +x eaw-revised-<version>-linux-x64-player.AppImage`) and run it. It opens Revised Launcher
  (the mod manager), which finds a Steam copy of Forces of Corruption and your Workshop mods by itself; otherwise pick the
  folder holding `GameData` and `corruption` when it asks. Start the game without the manager with `--play` as the first
  argument (for example `./eaw-revised-<version>-linux-x64-player.AppImage --play --game-root /path/to/"Star Wars Empire at War"`).
- **Data:** the folder stays read-only-safe; settings, saves and the extracted fonts live under `~/.local/share/godot/app_userdata/`
  and the last run report under `~/.local/state/eaw-revised/`.
- The launcher inside the AppImage updates the AppImage in place when a newer release is published.
- **Wayland (GNOME and others):** the launcher starts the game with `MESA_VK_WSI_DEBUG=nowlts`. This setting stops a freeze of the
  game's picture seen with Intel graphics (Mesa driver) on GNOME 50. If you set `MESA_VK_WSI_DEBUG` yourself, your value is used instead.

## Disc and GOG editions

EAWR runs the same game on the data of every edition. A Steam update changed some game files after the disc and GOG releases. EAWR
applies most of its gameplay corrections itself, so units, upgrades and planets work alike. An install without that update has older
files, and these parts stay as they were:

- a space battle over Felucia, Fondor, Honoghr, Kuat or Muunilinst has a place for only one orbital structure, so a second one is missing;
- the battlefield over Fondor is larger, and battles over Honoghr start from other positions;
- these multiplayer maps are older versions: Dathomir and Yavin in space, Dathomir and Utapau on land. The ground of Byss and Fresia
  differs too;
- Rancors do not eat infantry;
- some icons, menu pictures and map previews are the older ones.

Saves, replays and multiplayer games do not work between two editions.

## What EAWR writes, and where

EAWR is built not to write into this folder or into your game. Everything it creates lives in your Windows
user data, so both folders can be read-only (a Program Files copy, a network share; the last checklist
items below test exactly that):

`%APPDATA%\Godot\app_userdata\EAWR Viewer\` holds your settings and profile, saved games and replays,
the fonts it extracted, reports and logs (`logs\godot.log`).

To reset EAWR, close it and delete that folder. Your game is untouched.

## The GOG and disc editions

EAWR plays the GOG edition and the 2007 Gold Pack disc as well as Steam. Steam has changed some values and maps since, so a
battle can go differently. **Game files** in the Revised Launcher's profile, or `--game-data` when you start EAWR yourself, says which to use:

- `installed`: the files of your installation.
- `shared`: the files every edition has. Choose this on both sides to play with someone who has another edition.
- `steam-patch`: for a GOG or disc game when you also own the game on Steam. EAWR finds that installation and only reads its
  patch files. If it does not find it, start EAWR once with `--steam-patches <folder of your Steam game>`.

Saved games belong to the game files they were made with, so choose before you start a campaign.

## Options

Reinforcement areas only while placing is enabled by default in **Options > Tweaks**.
The red no-drop grid appears during placement and disappears when placement ends, even with the panel open.
Turn it off to follow the retail/mod panel-or-drag rule. Accept saves the choice; Cancel discards edits; Defaults enables it.
This changes presentation only and takes effect without restarting.

**Retreat button on the battle prompt** (**Options > Tweaks**) adds a Retreat button next to Fight and Auto-Resolve in a solo campaign, for a side that could retreat from that battle. The original game's prompt has no such button; EAWR adds it and switches it on by default (a deliberate deviation), and you can switch it off here. This setting is for solo games. In multiplayer the host chooses "Allow retreat at the battle prompt" in the room options; every player sees it before Ready, and a new room opens with it on. While it is on, a Fight vote waits for the other side to choose (or for the vote timeout), so that side can still Retreat.

The space battle camera uses the zoom and tilt limits the game (or your mod) sets: the closest zoom and the lowest tilt
are the original game's, not the wider limits earlier EAWR versions allowed.

**Unit icons in battle** (**Options > Tweaks**) sets how the icons above your units in battle show whose unit it is. **Retail (icon tinted)**, the default, colours the icon with the owner's player colour, as in the original game. **Frame colour only** keeps the icon's own colours and shows the player colour only on the frame around it (useful when a mod's frame art is clearly coloured).

**Battle sound channels** (**Options > Audio**) sets how many sounds can play at once in a battle. The original games had 32; in a big battle that cuts many sounds short. The default is 128; you can pick 32 (the original), 64, 128 or 256. The choice applies when the next battle starts.

### Render thread update

Separate rendering is the only mode. The Safe render thread and its Options entry are removed (owner decision 11-28).
`EAWR.exe` ignores `--render-thread` and `--safe-render-thread` from an old shortcut and writes one note to its log.
An older launcher (0.1.37) can still ask the game for it: the engine then draws on the main thread for that run
(slower). Update the launcher to get separate rendering back.

## When something goes wrong

| What you see | What it means | What to do |
|---|---|---|
| "Could not find Forces of Corruption" | No Steam, GOG or disc install was found | Browse to your game folder: the one with `GameData` and `corruption` (Steam) or `GameData` and `EAWX` (GOG), or the disc version's Forces of Corruption folder. If the disc version's base game is elsewhere, EAWR asks for that folder next. Base Empire at War alone is not enough. |
| "This Forces of Corruption build is not one EAWR has verified" | Your game program is not the Steam one (`corruption\StarWarsG.exe`) and does not hold the same fonts, as the programs of GOG and the 2007 Gold Pack disc (`swfoc.exe`) do | Use one of these editions, without a changed game program. If you want to try another one, start `EAWR.exe` with `--eawr-allow-unknown-build`; fonts are still validated, and if they cannot be extracted EAWR shows a message and stops. |
| "Cannot read ..." | The account cannot read a game file | Check the folder's permissions and repair or verify the game files in Steam. |
| Windows says "Windows protected your PC" | Windows has not seen enough downloads of this file yet. If the release notes say the release is code-signed, the warning names the publisher; if they do not, the download is unsigned and the warning says "Unknown publisher" | If you downloaded it from the official release page, choose **More info**, then **Run anyway**. Check that the publisher (when shown) is the one named in the release notes, and compare the zip with the `SHA256SUMS.txt` on the release page (`Get-FileHash .\<zip>`). |
| Windows or your organisation blocks EAWR with no "Run anyway" | Smart App Control, WDAC / AppLocker or a managed-PC policy refuses unsigned programs (a signed release is much more likely to pass, but a managed PC can still refuse it) | EAWR cannot get around that; ask whoever manages the PC, or use another PC. Never turn off security software, Smart App Control or add exclusions for EAWR. |
| Window opens and closes at once | The graphics driver failed | Update the graphics driver; the log named above says why. |
| On an AMD graphics card the picture freezes and the graphics driver resets | A driver problem in the shadow drawing. EAWR works around it by default on AMD cards (Windows) | Update the graphics driver and tell us your GPU and driver in the bug report. Starting `EAWR.exe` with `--no-amd-prepass-barrier` turns the workaround off, for comparison only. |
| A window "Revised Launcher is busy" with a Force close button | The mod manager window stopped answering, most often after a graphics driver reset. A running game is not affected | Choose **Force close**: EAWR closes the mod manager and starts it again. If you do nothing, EAWR does the same after about a minute. |
| Flicker, a frozen picture, a crash on start, or errors about the graphics device, and your drivers are up to date | EAWR draws on a separate render thread by default (measured faster on the tested NVIDIA GPUs); some driver and GPU combinations dislike it | Close EAWR and tell us your GPU and driver in the bug report. |

## Firewall and multiplayer

Offline skirmish needs no network access. LAN and online play open network ports; Windows may then ask
whether to allow `EAWR Engine.exe` (shown as "Godot Engine") on private networks. That is the game's engine; it lies in
`%LOCALAPPDATA%\EaW Revised\engine` for every version you install, so your answer lasts across updates.
EAWR itself never adds firewall rules or asks for administrator rights. It changes router
settings only if the host selects **Map router TCP port for Internet play**. All players
of a match must run the same EAWR version.

## Checking a download

The release page lists a SHA-256 for every zip in `SHA256SUMS.txt`: `Get-FileHash .\<zip>` must print the same value.

When the release notes say the release is code-signed, the programs in the folder (`EAWR.exe`, `Revised Launcher.exe`, the
mods service and the viewer library) carry a Microsoft-issued signature for the project's legal name. To look: right-click
`EAWR.exe`, Properties, **Digital Signatures**, Details (it should say the signature is OK and show a timestamp), or run
`Get-AuthenticodeSignature .\EAWR.exe | Format-List` in PowerShell (`Status : Valid`). The bundled game engine in the
`godot` folder is not signed: its hash is pinned in `runtime.json` and checked at every start instead.

## Updating

Close EAWR, delete the old folder, extract the new zip, and run `EAWR.exe`. Your settings, saves, replays and fonts
stay in user data, so nothing is lost.

## Report a problem

When the game stops right after starting, the message has a **Save a report zip** button: it puts one file on your desktop
with both logs, the crash files and the versions. Attach that zip to your report. Your home folder's path is replaced by `<home>`
and your user name by `<user>` in the texts; a crash dump (`.dmp`) in the zip is unchanged and can hold your user name and
parts of the game's memory. On Linux there is no dump: `crash-report.txt` beside the game's log names the signal and the
code addresses.

Otherwise open an issue on the project's GitHub page and attach `logs\godot.log` from the user data folder above.
This log is not cleaned: file paths in it can contain your Windows account name, and issues are public. Open a copy in a
text editor and replace your account name (for example with `<user>`) before you attach it.

---

## Acceptance checklist for a downloadable candidate

Run this on a clean Windows machine (no Python, no Godot, nothing from EAWR installed; a freshly installed
PC or VM, with a retail Steam copy of Forces of Corruption) and then again as a normal, non-administrator user. Record pass or fail per line.

- [ ] Extract the zip to a writable folder whose path contains a space and a non-ASCII character.
- [ ] `EAWR.exe` starts by double-click with no console window and no UAC prompt.
- [ ] The game is found without typing a path (Steam install); with the game moved aside, the folder picker appears and a wrong folder gets a readable message.
- [ ] The skirmish setup opens with the EmpireAtWar fonts (not a plain fallback font).
- [ ] A skirmish against the AI starts, runs for a few minutes, a unit can be bought, and the window closes cleanly.
- [ ] After the run, this folder and the game folder are byte-for-byte unchanged (compare a directory listing taken before the first start); `%APPDATA%\Godot\app_userdata\EAWR Viewer\` holds fonts, settings and `logs`.
- [ ] Mark the extracted folder and the game folder read-only (deny write for the user) and repeat the start: it still works.
- [ ] Start a second time: no font extraction pause, same settings.
- [ ] An unverified `StarWarsG.exe` (use a renamed copy of another build) gives the readable "not one EAWR has verified" message and does not crash.
- [ ] No firewall rule was added by EAWR (`Get-NetFirewallRule -DisplayName *EAWR*` and `*Godot*` show nothing new until a LAN or online host is started).
- [ ] Extract a newer zip over a fresh folder: settings, saves and fonts carry over.
- [ ] Windows reputation or policy refusals, if any, are recorded as such (SmartScreen warning, Smart App Control or policy block), not as an EAWR failure.

After updating, recreate any player-made Steam shortcut that points to the old `EAWR Mods.exe`.
