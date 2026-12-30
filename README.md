# PSP engine for Potoo

[PPSSPP](https://github.com/hrydgard/ppsspp) as a library, so that [Potoo](https://github.com/potoo-app/potoo) can play PSP games. PPSSPP is a submodule at its newest release, and none of its files are changed.

`potoo/potoo_engine.h` is everything Potoo sees of the library. On a Mac a game runs in an app of its own, `potoo/mac/`, which is a window, sound and controls around the same library.

- **What a file is.** `potoo_engine_read` says it without starting a game, and `potoo-reader` is the same for a build host. It also unpacks updates, add-ons and whole games sold as a `.pkg`.
- **One game at a time.** `potoo_engine_end` stops every thread before it returns, and the next game can start in the same loaded copy or in a fresh one. `potoo/rounds.cpp` checks both by starting and quitting games over and over.
- **No network of its own.** `potoo/sockets.cpp` replaces the system's socket and name lookup calls inside the library. Ad hoc play goes through the room Potoo gives it, and `potoo/lan.cpp` carries PPSSPP's relay transport over that room. The Mac app reaches it over a local socket.
- **The picture for others.** `potoo_engine_share` hands over what the game shows while a friend watches.

## Releases

Every six hours a workflow looks for a new PPSSPP release. It builds and tests the engine with it, moves the submodule and publishes `<PPSSPP's version>-potoo.<number>`. If the build or a test fails, it opens an issue and publishes nothing. A change on `main` publishes the next number.

- `potoo-ppsspp.tar.gz` is what a Potoo build host downloads.
- `PPSSPP.xcframework.zip` is for a Potoo that carries the engine.

## Building

```
git submodule update --init --recursive --depth 1
cmake -S ppsspp -B build-mac -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PROJECT_PPSSPP_INCLUDE="$PWD/potoo.cmake"
ninja -C build-mac potoo-mac
```

`potoo.cmake` adds `potoo/targets.cmake` to PPSSPP's own build. For an iPhone or iPad, add `-DCMAKE_TOOLCHAIN_FILE="$PWD"/ppsspp/cmake/Toolchains/ios.cmake -DIOS_PLATFORM=OS -DIOS_APP_STORE=ON` and build `potoo-ppsspp`. On Linux, add `-DCMAKE_POSITION_INDEPENDENT_CODE=ON`.

The engine is GPL-2.0-or-later, like PPSSPP.
