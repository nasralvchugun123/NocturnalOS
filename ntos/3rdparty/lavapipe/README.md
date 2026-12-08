Prebuilt Mesa lavapipe (software Vulkan 1.4) for NocturnalOS

vulkan_lvp.dll, lvp_icd.x86_64.json
  Mesa 26.3.0, mesa-dist-win release-mingw x64
  https://github.com/pal1000/mesa-dist-win/releases/tag/26.3.0
  archive mesa3d-26.3.0-release-mingw.7z
  sha256 7cad3ad4630ba3b2998e17045bfd826b0ac34bbce2a51628e599f2065761321f
  License: MIT (licenses/Mesa-MIT.txt), LLVM inside: Apache-2.0 with LLVM exceptions

libz-1.dll      MSYS2 mingw-w64-ucrt-x86_64-zlib-1.4-2, zlib license
libzstd.dll     MSYS2 mingw-w64-ucrt-x86_64-zstd-1.5.7-2, BSD-3-Clause
  https://repo.msys2.org/mingw/ucrt64/
  vulkan_lvp.dll imports both and the Mesa package does not ship them.

The binaries link the UCRT (api-ms-win-crt-* through ucrtbase). They land in
system32; the driver is registered under HKLM\SOFTWARE\Khronos\Vulkan\Drivers by
media/inf/syssetup.inf (installed system) and NTloader/bootdata/livecd.inf (LiveCD).
