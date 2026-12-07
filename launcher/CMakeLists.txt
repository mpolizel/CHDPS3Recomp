# CHDLauncher: the menu that installs and starts the game. It holds no game
# code, so it is built once by the maintainer and shipped in the release.
#   build_launcher.bat   (uses the portable llvm-mingw in cache/toolchain)
cmake_minimum_required(VERSION 3.20)
project(CHDLauncher C CXX RC)

# The RPCN client is the game's own (ps3recomp's libs/network/rpcn): the
# launcher uses it to create accounts and check logins.
add_executable(CHDLauncher WIN32 launcher.cpp launcher.rc
               ../ext/ps3recomp/libs/network/rpcn/rpcn.c)

# The menu music (Game > Play, as the PS3 plays a game's SND0) is the game's
# own ATRAC3 title track, read from the player's installed copy and decoded
# with ps3recomp's vendored FFmpeg ATRAC3 decoder (LGPL-2.1; its source and
# licence ship with the release in ext/ps3recomp/third_party/at3_standalone).
set(AT3 ${CMAKE_CURRENT_SOURCE_DIR}/../ext/ps3recomp/third_party/at3_standalone)
set(AT3_SOURCES ${AT3}/atrac3.cpp ${AT3}/atrac.cpp ${AT3}/fft.cpp ${AT3}/get_bits.cpp ${AT3}/mem.cpp ${AT3}/compat.cpp)
set_source_files_properties(${AT3_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
target_sources(CHDLauncher PRIVATE ${AT3_SOURCES})
target_include_directories(CHDLauncher PRIVATE ${AT3})
target_compile_features(CHDLauncher PRIVATE cxx_std_17)
target_compile_definitions(CHDLauncher PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(CHDLauncher PRIVATE d2d1 dwrite dwmapi ole32 shell32 uuid user32 winhttp windowscodecs ws2_32 secur32 crypt32 winmm)
if(MINGW)
    target_link_options(CHDLauncher PRIVATE -municode -static)
endif()
