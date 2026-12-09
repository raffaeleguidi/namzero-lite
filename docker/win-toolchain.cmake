# Toolchain CMake per cross-compilare namzero-lite (x86_64-w64-mingw32).
#
# Non e' il percorso di distribuzione: il binario Windows vero si fa con MSVC
# (vedi .github/workflows/windows.yml). Questo serve al ciclo veloce in Docker:
# compila e, con wine64, esegue i test che non aprono un device audio.
#
#   cmake -S . -B build-win \
#       -DCMAKE_TOOLCHAIN_FILE=docker/win-toolchain.cmake -G Ninja
#
# CMAKE_CROSSCOMPILING_EMULATOR fa si' che ctest lanci ogni test .exe dentro
# Wine: senza, ctest proverebbe a eseguirlo come binario Linux (Exec format
# error). Per una build senza wine: -DCMAKE_CROSSCOMPILING_EMULATOR= .

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)
set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)

# Link statico: senza, ogni .exe pretende libstdc++-6.dll, libgcc_s_seh-1.dll e
# libwinpthread-1.dll accanto a se' e sotto Wine non parte ("exit 53", nessun
# output). Un eseguibile autonomo e' anche cio' che serve a un pacchetto
# portabile; il binario di distribuzione resta quello MSVC, dove il runtime e'
# un'altra questione.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")

# Debian mette sysroot e librerie qui; il compilatore li trova anche da solo,
# ma dichiararlo rende esplicito perche' find_package non deve cercare in /usr.
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# wine64 e' il launcher per i binari 64 bit; "wine" su Debian senza wine32
# stampa un avviso e prova comunque. Se wine non c'e', passare
# -DCMAKE_CROSSCOMPILING_EMULATOR= e i test vanno eseguiti a mano.
find_program(NAMZERO_WINE_EXECUTABLE wine64)
if(NOT NAMZERO_WINE_EXECUTABLE)
  find_program(NAMZERO_WINE_EXECUTABLE wine)
endif()
set(CMAKE_CROSSCOMPILING_EMULATOR "${NAMZERO_WINE_EXECUTABLE}" CACHE STRING
    "Emulatore per i test (wine64)")
