#!/usr/bin/env bash
# Maintainer-only offline dependency build of the vkd3d shader library. Run on the supervised Linux CPU host; the three
# archives are already fetched and must match the hashes in third_party/shader_runtime/lock.json.
# PATCH holds our changes to the library, third_party/shader_runtime/sources/vkd3d-2.1.patch.
# TOOLCHAIN is a directory that holds the unpacked compiler packages the lock names (nothing is installed on the host).
# Usage: build_vkd3d.sh VKD3D_ARCHIVE SPIRV_HEADERS_ARCHIVE VULKAN_HEADERS_ARCHIVE PATCH TOOLCHAIN OUTPUT_DIRECTORY SLOT_HELPER QUEUE_HELPER
set -euo pipefail
archive=$(realpath "$1")
spirv_headers=$(realpath "$2")
vulkan_headers=$(realpath "$3")
patch=$(realpath "$4")
tools=$(realpath "$5")
output=$(realpath -m "$6")
helper=$(realpath "$7")
queue_helper=$(realpath "$8")
sha256sum -c - <<EOF
7510146aff2adfb4ae07ab890701a607e5ff7c66e57100cfc9f630ec92eeda6a  $archive
1b9ff8a33e07814671dee61fe246c67ccbcfc9be6581f229e251784499700e24  $spirv_headers
f38a653bf93cab7a2a229a53d2d53b1cba9a2819e4c0a7de13c54085bde9bcf5  $vulkan_headers
30cda8d569962a91b18871635cac27741fb471cff1fe78392674f6f8e9e6dd15  $patch
EOF
[ ! -e "$output/vkd3d-2.1" ] || { echo "output directory already holds a build" >&2; exit 2; }
base="$HOME/eawr-offload"
lock_dir=${EAWR_BUILD_LOCK_DIR:-/var/lib/eawr-build}
[ -w "$lock_dir/build.lock" ] || lock_dir=$base
# shellcheck source=../offload/linux_build_slots.sh
source "$helper"
# shellcheck source=../offload/linux_mem_cap.sh
source "${EAWR_MEM_CAP_HELPER:-$(dirname "$helper")/linux_mem_cap.sh}"
job="shader-vkd3d-$$"
slot_acquire "$lock_dir" "$job" 14400 shader-vkd3d "$queue_helper" 3 new
slot_label "dependency $job since $(date -u +%Y-%m-%dT%H:%M:%SZ) (pid $$)"
trap ': > "$slot_owner_file" 2>/dev/null' EXIT
mkdir -p "$output/vkd3d-2.1" "$output/spirv-headers" "$output/vulkan-headers" "$output/build" "$output/bin"
tar -xf "$archive" -C "$output/vkd3d-2.1" --strip-components=1
patch -d "$output/vkd3d-2.1" -p1 --fuzz=0 --no-backup-if-mismatch < "$patch"
tar -xf "$spirv_headers" -C "$output/spirv-headers" --strip-components=1
tar -xf "$vulkan_headers" -C "$output/vulkan-headers" --strip-components=1
# The unpacked packages lack the plain names their installation would have linked.
for tool in gcc gcc-ar gcc-nm gcc-ranlib; do
    ln -s "$tools/usr/bin/x86_64-w64-mingw32-$tool-win32" "$output/bin/x86_64-w64-mingw32-$tool"
done
export PATH="$output/bin:$tools/usr/bin:$PATH"
export LD_LIBRARY_PATH="$tools/usr/lib/x86_64-linux-gnu"
export M4="$tools/usr/bin/m4" BISON_PKGDATADIR="$tools/usr/share/bison" PERL5LIB="$tools/usr/share/perl5"
export SOURCE_DATE_EPOCH=0 LC_ALL=C
{
    x86_64-w64-mingw32-gcc -v
    x86_64-w64-mingw32-ld --version
    bison --version
    flex --version
    sha256sum "$tools/usr/bin/x86_64-w64-mingw32-gcc-win32" "$tools/usr/bin/x86_64-w64-mingw32-ld" \
        "$tools/usr/lib/gcc/x86_64-w64-mingw32/9.3-win32/cc1"
} > "$output/toolchain.txt" 2>&1
# A capped command that failed: say so when the cap stopped it, then leave with its exit code.
shader_capped_end() {
    [ "$1" = 0 ] && return 0
    if eawr_mem_cap_report "$1" "$2"; then echo "EAWR-RESULT mem-cap-exceeded"; fi
    tail -n 20 "$2"
    exit "$1"
}
cd "$output/build"
eawr_mem_cap_wrap shader-vkd3d-configure
code=0
# DXGI_ERROR_ALREADY_EXISTS: a Windows error number that these compiler headers do not name yet; vkd3d's own header gives the same.
# The name stands in for a Vulkan library, which only the parts we do not build would load.
export SONAME_LIBVULKAN=vulkan-1.dll
"${eawr_mem_cap_cmd[@]}" nice -n 10 ../vkd3d-2.1/configure --host=x86_64-w64-mingw32 --disable-doxygen-doc \
    --without-spirv-tools --without-opengl --without-xcb --without-ncurses \
    CPPFLAGS="-I../vulkan-headers/include -I../spirv-headers/include -DDXGI_ERROR_ALREADY_EXISTS=0x887a0036" \
    CFLAGS="-g -O2 -ffile-prefix-map=$output=." > "$output/configure.log" 2>&1 || code=$?
shader_capped_end "$code" "$output/configure.log"
# The linker settings of our own programs; the compiler's support library is linked in, as in the SPIRV-Cross library.
# -Wc and -Wl reach the compiler driver through libtool, so configure's own link checks stay as they were.
link_flags="-Wc,-static-libgcc -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va -Wl,--image-base,0x180000000"
link_flags="$link_flags -Wl,--no-insert-timestamp"
eawr_mem_cap_wrap shader-vkd3d-build
code=0
# The version header is a separate first step: the library target does not name it as an input.
"${eawr_mem_cap_cmd[@]}" nice -n 10 sh -c \
    'make include/private/vkd3d_version.h && make -j2 libvkd3d-shader.la LDFLAGS="$1" V=1' sh "$link_flags" \
    > "$output/build.log" 2>&1 || code=$?
shader_capped_end "$code" "$output/build.log"
x86_64-w64-mingw32-objdump -p .libs/libvkd3d-shader-1.dll > "$output/imports.txt"
sha256sum .libs/libvkd3d-shader-1.dll