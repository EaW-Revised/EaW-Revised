# Empire at War Revised

[![CI](https://github.com/EaW-Revised/EaW-Revised/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/EaW-Revised/EaW-Revised/actions/workflows/ci.yml?query=branch%3Amain)
[![License: GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=cplusplus)](docs/build.md)
[![Godot 4.7.2](https://img.shields.io/badge/Godot-4.7.2-478CBF.svg?logo=godotengine&logoColor=white)](apps/viewer/README.md)
[![Release](https://img.shields.io/github/v/release/EaW-Revised/EaW-Revised?label=release)](https://github.com/EaW-Revised/EaW-Revised/releases)
[![Discord](https://img.shields.io/badge/Discord-join%20the%20community-5865F2.svg?logo=discord&logoColor=white)](https://discord.gg/ZRPvCzazB)
[![Ideas board](https://img.shields.io/badge/ideas-suggest%20%26%20vote-8250DF.svg?logo=github)](https://github.com/EaW-Revised/EaW-Revised/discussions/categories/ideas)
[![Support on Ko-fi](https://img.shields.io/badge/Ko--fi-support%20the%20project-FF5E5B.svg?logo=ko-fi&logoColor=white)](https://ko-fi.com/mister_fordo)

A modern, standalone engine reimplementation for **Empire at War** and **Forces of Corruption**. The project targets Forces of Corruption only.

The project is in early development: releases are a playable preview, not yet a replacement for the original game. The latest release is on the [Releases](https://github.com/EaW-Revised/EaW-Revised/releases) page.

You need your own copy of Forces of Corruption and any mods you want to use. Game and mod assets are not distributed with this project.

[![Empire at War Revised - Trailer](https://img.youtube.com/vi/e-eGS4Bjkzc/maxresdefault.jpg)](https://youtu.be/e-eGS4Bjkzc)

Watch the [Empire at War Revised trailer](https://youtu.be/e-eGS4Bjkzc) on YouTube.

## Install and play

Download the player from [Releases](https://github.com/EaW-Revised/EaW-Revised/releases). On Windows, extract the package and run `Revised Launcher.exe` (or `EAWR.exe` to play without mods); on Linux, run the AppImage, which includes the mod launcher. The Windows programs are code-signed. See the [player guide](docs/player-guide.md) for details.

[Wiki](https://github.com/EaW-Revised/EaW-Revised/wiki) · [Releases](https://github.com/EaW-Revised/EaW-Revised/releases) · [Build instructions](docs/build.md) · [Discord](https://discord.gg/ZRPvCzazB) · [Ko-fi](https://ko-fi.com/mister_fordo)

## Author's notes

**Isn't EaW Browser Edition already doing this?**

In part, yes. We started independently and only found out about each other later. I kept going because this project takes a different approach and has a different focus and direction. It's written in C++, which has more room for performance gains than a web-based JavaScript approach, and performance is the main goal here, especially for multiplayer skirmish and galactic conquest.

**Is AI used for this work? I don't like AI slop, I'm worried about quality, or I have moral reservations about its use.**

Yes, this entire project was AI-driven, and it has been the most fun I've had on a side project in years.

Here's where I stand: the challenge in IT is, and will remain, solving complex problems with complex solutions. AI doesn't remove that, it only changes where the difficulty sits. Making this work took a clean-room process, a lot of testing infrastructure and constant supervision, and none of that came for free. You're welcome to disagree, but judge it by what it does, not by how it was made.

I hope you'll join me in building a new engine for the game, so we can go for another 20 years of Empire at War modding.

## Licence

The project's own code is released under the [GNU General Public License v3.0 or later](LICENSE). Third-party material keeps its own licence; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
