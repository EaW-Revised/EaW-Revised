## Linux x64 player

This is the first Linux player. It needs 64-bit Linux with glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39 or newer),
OpenSSL 3 (`libssl.so.3` and `libcrypto.so.3`, present by default on Ubuntu 24.04), a Vulkan graphics driver (or the Mesa
software renderer, package `mesa-vulkan-drivers`) and your own copy of Empire at War:
Forces of Corruption (Steam is found automatically; otherwise pass `--game-root`).

You run it as the AppImage (`eaw-revised-<version>-linux-x64-player.AppImage`), the only Linux player download:

1. Make the file executable: `chmod +x eaw-revised-<version>-linux-x64-player.AppImage`.
2. Run it. It opens Revised Launcher, the mod manager, which finds the game and your Steam Workshop mods (native, Flatpak
   and Snap Steam). `--play` as the first argument starts the game without the manager, for example
   `./eaw-revised-<version>-linux-x64-player.AppImage --play --game-root /path/to/"Star Wars Empire at War"`.

The launcher updates the AppImage in place when a newer release is published. It was tested with software rendering on
Ubuntu 24.04, not yet on a range of graphics cards: reports from real hardware are welcome. The player never writes into
its own folder.
