#!/bin/sh
# The entry of EAW Revised.app (copied to Contents/MacOS/EAW Revised by tools/release/macos_app.py). Like the Linux
# AppImage's AppRun it opens Revised Launcher, the mod manager; `--play` as the first argument starts the game instead.
# Every other argument goes to the native launcher unchanged.
# Resolved, so a link to this script from elsewhere (for example ~/bin) still finds eawr beside the real file.
here=$(dirname "$(readlink -f "$0")")
if [ "${1:-}" = "--play" ]; then
    shift
    exec "$here/eawr" "$@"
fi
exec "$here/eawr" --mods "$@"
