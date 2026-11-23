# Minimal Minecraft Status Server

A small, standalone TCP server that implements the Minecraft Java Edition
server-list status exchange and the initial offline-mode login handshake. It
reports Minecraft 1.21.11 (protocol 774), zero online players, and the included
server icon. Login does not authenticate players and echoes the UUID supplied
by the client. The Configuration exchange negotiates no known packs, enables
the vanilla feature flag, sends an empty tags list, and completes the finish
acknowledgment. Registry data and gameplay are not implemented, so clients
cannot enter a world yet.

## Build and run

```sh
cmake -S . -B build
cmake --build build
cd build
./myServer
```

The server listens on port `25565` by default. A different port can be passed
as the only argument, for example `./myServer 25566`. Keep `favicon.png` in the
working directory; CMake copies it into the build directory.

## Source layout

- `src/main.cpp` handles command-line arguments.
- `src/Server.cpp` owns the listening socket and status response.
- `src/Protocol.cpp` handles each client's packet framing and protocol states.
- `tests/ProtocolIntegrationTests.py` exercises the server over TCP.

## Run the protocol tests

Python 3 is required for the TCP integration test:

```sh
ctest --test-dir build --output-on-failure
```
