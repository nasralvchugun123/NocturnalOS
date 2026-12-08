
# Sources shared by the whole xaudio2 / x3daudio / xapofx family, from Wine 11.0
# (dlls/xaudio2_7). The other modules point their XAUDIO2_VER at these files.

include(xaudio.cmake)
add_xaudio_module(xaudio2_7 xaudio 7)
