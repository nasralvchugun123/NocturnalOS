Khronos Vulkan loader for NocturnalOS (vulkan-1.dll)

Source:   https://github.com/KhronosGroup/Vulkan-Loader, tag vulkan-sdk-1.4.363.0
Headers:  https://github.com/KhronosGroup/Vulkan-Headers, tag vulkan-sdk-1.4.363.0 (C headers only)
License:  Apache-2.0 (LICENSE.txt, include/LICENSE.md)

Built only for amd64 with DLL_EXPORT_VERSION >= 0x601.

Local changes:
- Linux, Fuchsia and ARM files dropped, C++ headers dropped.
- amd64/gen_defines.asm is pregenerated: upstream builds and runs loader/asm_offset.c
  to produce it. Regenerate it with that tool when updating the loader.
