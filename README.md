# Minimal Minecraft Java Server

A small, standalone TCP server that implements the Minecraft Java Edition
server-list status exchange, offline-mode login, Configuration, and a minimal
protocol-774 Play session. It reports Minecraft 1.21.11, the current online player count,
and the included server icon. Login does not authenticate players and echoes
the UUID supplied by the client.

Configuration packets are loaded from a snapshot extracted from a local
vanilla 1.21.11 server capture. The snapshot contains Feature Flags, the
`minecraft:core` Known Pack, all Registry Data packets, Tags, and
Finish Configuration. The capture and extracted snapshot are local inputs and
are ignored by Git. After Configuration, the server sends a flat Overworld
with a 5x5 initial chunk area and a grass-and-dirt spawn platform in its center,
then keeps the connection alive and answers Keep Alive packets. Additional
chunks, movement simulation, and gameplay interactions are not implemented.

## Build and run

Generate the configuration snapshot from the vanilla server capture first:

```sh
python3 tools/ExtractConfigurationSnapshot.py \
  registry-1.21.11.pcap data/registry-774.snapshot --port 25565
```

Then build and run the server:

```sh
cmake -S . -B build
cmake --build build
./build/myServer 25565
```

The default port is `25565`; use a different port if the vanilla server is
still running. The configuration snapshot path defaults to
`data/registry-774.snapshot` relative to the working directory. To use another
path, pass it after the port:

```sh
./build/myServer 25565 /home/sharptr/myServer/data/registry-774.snapshot
```

Block edits are saved under `data/world` relative to the working directory.
Pass a third argument to choose another world directory:

```sh
./build/myServer 25565 data/registry-774.snapshot data/my-world
```

Each edited chunk stores its changed positions, including blocks replaced with
air. The server applies those edits over the flat terrain on restart. A block
change is saved before it is applied in memory. Use one server process per
world directory.

On disconnect, changed player state is saved by UUID in
`players/<uuid>.player` under the selected world directory. On reconnect,
the server restores position, facing direction, the selected hotbar slot,
and supported creative hotbar blocks. New players start at the world spawn.
The server preserves the counts of ordinary block stacks (1–64), but not custom components;
untracked items and the rest of the inventory are not saved.
This server is offline-mode, so the UUID is not authenticated.

For a live connection test, first start the server, then start the capture helper
before connecting a client:

```sh
sudo python3 tools/CaptureMinecraftConnection.py --interface lo --port 25565
```

Run this in a terminal where `sudo` can prompt for authentication. Use
`sudo -A` only if `SUDO_ASKPASS` points to an installed askpass helper; otherwise
sudo reports that no askpass program is specified.

It captures for 60 seconds by default, then prints decoded packets in capture
timestamp order within each connection; connections are reported separately.
Each packet includes a UTC timestamp for when the complete Minecraft frame was
captured. It also saves the same report beside the pcap
using the same filename with a `.txt` extension. The report extracts readable
fields from known packets, including the handshake address, status JSON and
Ping/Pong values, login name/UUID and profile-property names, all Client
Information settings, custom-payload channel/brand, feature flags, Known Packs,
registry names/counts, and common Play-state packet fields. Repeated empty
Client Tick End packets are summarized by count and time range; complex binary
data is represented by a short hex preview. Press `Ctrl+C` to stop early; use
`--duration 0` to keep capturing until interrupted.
The pcap is saved under `build/` by default. On Linux, capturing may require
tcpdump permissions. Use only on connections you are authorized to inspect.
This helper is intended for the server's unencrypted, uncompressed protocol-774
test traffic; it cannot decode post-login encryption or packet compression.

If the Minecraft client runs outside the server VM, do not capture on `lo`.
Inside the VM, list its network interfaces and IPv4 addresses:

```sh
ip -br addr
```

Choose the VM's network-facing interface (often `ens33` or `eth0`) and capture
on it, replacing the example interface with the actual name:

```sh
sudo python3 tools/CaptureMinecraftConnection.py \
  --interface ens33 --port 25565 --duration 0
```

While capture is running, connect the client to the VM's IPv4 address on port
`25565`. A client on the VMware host can usually connect to the guest's NAT
address. For a client on another LAN device, use bridged networking or configure
VMware NAT port forwarding; also allow TCP port `25565` through the guest
firewall if needed.

CMake copies the favicon and, when present during configuration, the local
snapshot into the build directory.

## Source layout

- `src/main.cpp` handles command-line arguments.
- `src/Session/ConfigurationData.cpp` loads and validates the configuration snapshot.
- `src/Server.cpp` owns the listening socket and loads the server icon.
- `src/Session/Connection.cpp` owns the client socket and handles Handshake, Status, Login,
  and Configuration. After Finish Configuration is acknowledged, it starts a Play session.
- `src/Session/PlaySession.cpp` runs the per-client Play loop, including chunk
  streaming, block interactions, and player visibility. The same directory holds
  the connection’s chunk view and batch scheduler. Both stages use
  `src/Protocol/` for packet framing, encoding, and decoding.
- `src/World/ChunkData.h` defines chunk coordinates and in-memory block data.
- `src/World/FlatWorld.cpp` generates the spawn platform and surrounding chunks.
- `src/World/BlockUpdateSubscription.cpp` tracks each connection's chunk subscriptions
  and pending block updates.
- `src/World/Storage/ChunkStorage.cpp` reads and writes saved chunk edits.
- `src/Protocol/ChunkDataSerializer.cpp` encodes a chunk as a protocol-774
  Chunk Data and Light payload using the shared writers in
  `src/Protocol/PacketEncoding.h`.
- `tools/ExtractConfigurationSnapshot.py` extracts Configuration packets from
  an uncompressed vanilla TCP capture using `tcpdump`.
- `tools/CaptureMinecraftConnection.py` captures a live local connection and
  summarizes Minecraft packet IDs using the existing capture parser.
- `tests/ProtocolIntegrationTests.py` exercises the server over TCP.

## Run the protocol tests

Python 3 is required for the TCP integration test:

```sh
ctest --test-dir build --output-on-failure
```

The automated integration test uses a small synthetic snapshot to verify
packet order, Known Packs selection, Registry Data forwarding, Tags, the
Finish Configuration acknowledgment, and the initial Play packets. It does not
replace a real-client test against the full local snapshot.
