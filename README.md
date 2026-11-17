# sampDE

SA-MP 0.3.7-R5 client for GTA San Andreas – The Definitive Edition.

Status: early development.

## Build (Linux, net + tools)

```sh
cmake -S . -B build/linux -G Ninja
cmake --build build/linux
ctest --test-dir build/linux
```

## Build (Win64, cross from Linux)

Needs an xwin splat in `.dev/xwin` (`xwin --accept-license splat --output .dev/xwin`).

```sh
cmake -S . -B build/win64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/win64-clang-cl.cmake
cmake --build build/win64
```

## Test against a local server

```sh
tools/testserver/run.sh                     # needs open.mp server in .dev/server
build/linux/tools/bot/sampde_bot 127.0.0.1 7777 bot 15
```

## License

MPL-2.0. `third_party/raknet` is open.mp's RakNet 2.52 fork, under its own terms.
