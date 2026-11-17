# sampDE

SA-MP 0.3.7-R5 client for GTA San Andreas – The Definitive Edition.

Status: early development.

## Build (Linux, net + tools)

```sh
cmake -S . -B build/linux -G Ninja
cmake --build build/linux
ctest --test-dir build/linux
```

## Test against a local server

```sh
tools/testserver/run.sh                     # needs open.mp server in .dev/server
build/linux/tools/bot/sampde_bot 127.0.0.1 7777 bot 15
```

## License

MPL-2.0. `third_party/raknet` is open.mp's RakNet 2.52 fork, under its own terms.
