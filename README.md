# Minimal Minecraft Status Server

A small, standalone TCP server that implements the Minecraft Java Edition
server-list status exchange and the initial offline-mode login handshake. It
reports Minecraft 1.21.11 (protocol 774), zero online players, and the included
server icon. Login does not authenticate players and echoes the UUID supplied
by the client. After Login Success and Login Acknowledged, Configuration and
gameplay are not implemented, so clients cannot enter a world yet.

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
