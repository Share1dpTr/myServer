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
are ignored by Git. After Configuration, the server streams a flat Overworld
at a view distance of 8 chunks (17×17 around the player), starting at the
center and updating the view as the player moves.

## Build and run

The C++20 build requires the zlib development headers and library (1.2.9
or newer, e.g. `zlib1g-dev` on Debian/Ubuntu).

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

The optional fourth argument is the **compression threshold in bytes**.
The default is `256`, `0` compresses every packet after negotiation, and
`-1` disables negotiation and keeps the original frame format:

```sh
./build/myServer 25565 data/registry-774.snapshot data/world -1
```

The server sends Set Compression before Login Success. After that, both
directions use the compression frame format, including Configuration and Play.
The threshold counts the packet ID and payload, not the length prefixes.
Smaller outgoing packets carry a zero Data Length; packets at or above the
threshold use individual zlib streams. The server limits decoded packets to
1 MiB. Handshake and Status are unchanged. Existing configuration snapshots
and world saves need no conversion.

Each edited chunk stores its changed positions, including blocks replaced with
air. The server applies those edits over the flat terrain on first access. Use
one server process per world directory. Existing saves need no conversion.

### On-demand chunk loading

Opening the world acquires the directory lock without scanning or parsing
chunk files. The first request for a chunk generates its terrain and reads
only the corresponding `<x>_<z>.chunk` file. Concurrent requests for the same
chunk share one load. Generation, disk reads and edit replay run outside
the world lock. Only the finished chunk is published, with its revision
and simulation schedule.

Each world owns a bounded pool (four workers, 256 queued tasks by default).
Play sessions prefetch up to 16 chunks each, in view order. On a full queue
they retry after 10 ms rather than reading files on the connection thread.
Workers mark results ready before signaling each waiting connection's
`eventfd`. While waiting, the Play loop can process input, ordinary writes,
timers and disconnects. It does not block on a future or spin polling it.
Workers may finish out of order. As soon as the next chunk in send order
is ready, the session takes its snapshot, subscribes and encodes the frame
while workers load later chunks. A slow chunk cannot hold an already
prepared prefix indefinitely. Updates to visible chunks go out normally.
Changes to prepared chunks are coalesced by position and sent after the batch.

A view change discards an unsent batch, its subscriptions and its deferred
updates. Previously submitted loads can still populate the shared cache;
they hold only weak references to the wakeups. Once a batch starts writing,
it finishes without interleaving other packets.

For C++ callers, `World::RequestChunk` returns a shared completion future
(invalid on saturation). A ready future reports load errors through `get()`.
`TryGetChunkSnapshot` only accesses resident data and can return empty if
the chunk was evicted. Synchronous world APIs still wait for or perform
the same load on a miss. Built-in flat terrain generation runs in parallel.
Injected generators remain serialized unless they opt in via
`ChunkLoadOptions::ParallelGeneration`; the options also set worker count
and queue capacity. The separate save worker is unchanged.

Missing files use the generated terrain. An unreadable or malformed save
fails that request instead of generating a replacement. The affected client
session closes; the server logs the error and retries on the next request.
When a clean idle chunk is evicted, the file backend also drops its cached
edits or cached absence. Old snapshots remain readable. Active subscribers,
pending simulation work and unsaved edits still prevent eviction.

### Asynchronous chunk saves

The server now acknowledges block changes after accepting the edit batch
and applying it in memory, **not after the file is written**. One background
writer groups edits for 50 ms from the first change to a chunk. Repeated
edits to a position keep the latest value. The queue holds up to 1,024
chunks and 262,144 position records including in-flight batches. If full,
it rejects edits that need more space before changing the world. Failed
writes remain dirty, prevent eviction, and retry after one second.

Stop with Ctrl+C or SIGTERM. The server interrupts clients, finishes queued
commands, stops ticking and flushes pending chunk edits. A failed shutdown
flush is reported on stderr and returns a nonzero exit code. An abrupt kill,
crash or power loss can lose recent changes. The batching delay is not a
durability bound: a slow disk or repeated failures can extend it. File
replacement does not include fsync. Player state saves remain synchronous.

On disconnect, changed player state is saved by UUID in
`players/<uuid>.player` under the selected world directory. On reconnect,
the server restores position, facing direction, the selected hotbar slot,
and supported creative hotbar blocks. New players start at the world spawn.
The server preserves the counts of ordinary block stacks (1–64), but not custom components;
untracked items and the rest of the inventory are not saved.
This server is offline-mode, so the UUID is not authenticated.

## Server metrics

Set `MYSERVER_METRICS=1` to print one `[ServerMetrics]` line to standard error
at the first completed tick after each 10-second window. Disabled by default.

```sh
MYSERVER_METRICS=1 ./build/myServer 25565
```

- `tps` is completed `ticks` divided by actual elapsed `window_s`, not the
  reciprocal of the time spent simulating.
- `avg_mspt`, `p99_mspt` (nearest rank) and `max_mspt` measure the wall time of
  World::Tick in milliseconds, including world lock wait, simulation and
  wakeups, but excluding commands handled between ticks and idle time.
- `max_start_delay_ms` measures how late a tick started relative to its
  scheduled time. `skipped_ticks` counts 50 ms deadlines skipped by the loop.
  A slow command can increase both without increasing MSPT.
- `completed_jobs` and `rejected_jobs` are window totals. `queued_jobs` is the
  current backlog; `queue_peak` includes jobs carried over from the last window.
- `loading_chunks` counts distinct chunks currently queued or being prepared,
  including synchronous loads. It does not count duplicate requests.
- `loaded_chunks`, `dirty_chunks`, `pending_simulations` (including delayed
  checks) and `online_players` are sampled at report time. Dirty chunks include
  queued and in-flight saves, or modified chunks in memory-only worlds.
- `pending_saves` counts dirty chunks in the async queue; `pending_edits`
  counts position records including in-flight writes. `saved_batches`,
  `save_failures` and `rejected_saves` are cumulative since startup.

## World stress benchmark

Run the standalone `WorldBenchmark` executable from a writable directory.
It links to WorldCore and needs neither a client nor a configuration snapshot.
Each scenario uses a fresh world. File-backed runs create unique temporary
directories under the working directory, verify the results after reopening
the files and remove the directories on exit. No existing save is opened.

```sh
# From the repository root; stdout is CSV, build configuration goes to stderr.
./build/WorldBenchmark > build/baseline.csv
# Smaller run, or change just one workload size:
./build/WorldBenchmark --writes 1000 --sand 100 --chunks 100
./build/WorldBenchmark --sand 10000 > build/large-sand.csv
```

| Scenario | Default size | Timed operation |
| --- | ---: | --- |
| write_memory / write_cow / write_disk / write_async | 10,000 | One SetBlock at a new position in the same preloaded chunk. Only the COW case holds a fresh snapshot during every write. |
| sand_memory / sand_disk / sand_async | 1,000 | One World::Tick until all queued checks finish. Each sand block falls eight blocks in its own column. |
| chunk_load | 1,000 | First snapshot of a new flat chunk, including generation. |
| chunk_eviction | 1,000 | One batch: tick 600 reclaiming all idle chunks. |

`size` is the workload, not necessarily the sample count. `total_ms` sums
timed operations only (no setup, snapshot acquisition for COW, verification
or reload). Latencies are in microseconds, with nearest-rank P99. For a
single eviction batch use total time, not the percentile. `ops_per_s` is
unpaced throughput, **not live TPS**. `over_50ms` counts individual
operations over 50 ms; only sand rows measure whole world ticks.
Compare synchronous (`_disk`) and asynchronous (`_async`) rows using `wall_ms`:
elapsed time from the first operation through the final flush, excluding
setup and verification. `pending_before_flush` counts outstanding chunks and
`flush_ms` measures the final wait. `save_calls` and `save_ms` measure successful
backend writes including serialization and file replacement. Background
work can overlap foreground work, so do not add `save_ms` to `wall_ms`.

Compare repeated runs using the same build configuration and filesystem.
Increasing `--writes` can be costly: the current backend rewrites the growing
edit list on each commit. The CTest smoke workload checks correctness only,
not timings. Invalid sizes, failed writes, stalled simulations and incorrect
final states return a nonzero exit status. See the [synchronous storage baseline](benchmarks/BASELINE.md)
for measured results and repeatable comparison commands.

## Diagnosing chunk streaming

Run with `MYSERVER_CHUNK_STATS=1` to log each acknowledged chunk batch to
standard error. This is off by default to avoid continuous logging while moving.

```sh
MYSERVER_CHUNK_STATS=1 ./build/myServer 25565
```

Each line identifies the player and batch size. The three durations measure
different stages:

- `prepare_ms`: from selecting the batch through snapshot lookup, encoding,
  compression and queueing. This includes time between preparation slices.
- `write_ms`: from queueing the batch until the socket accepts the complete
  Batch Finished frame, including any wait for socket space.
- `ack_ms`: from that write until the server processes the client's Chunk
  Batch Received packet. This includes client processing, not just network RTT.

`desired_chunks_per_tick` is the client's feedback; `applied_chunks_per_tick`
is the rate the scheduler uses for subsequent batches after clamping. Neither
is a measurement of the number of chunks actually rendered per tick.

Connections use TCP_NODELAY. The server encodes up to eight chunks per
event-loop iteration. It sends the prepared prefix when the batch is
complete, reaches 1 MiB, or has spent **75 ms** in preparation. The clock
starts at batch selection and includes time waiting for background loads.
The deadline wakes the connection even if the next load has not finished.
No empty batch is sent: if the first frame is late, it goes out as soon as
it is ready. This is a soft preparation limit, not a socket write deadline.
Only the queued prefix consumes the send budget. Remaining chunks are
scheduled against the current view after acknowledgment.

Set `MYSERVER_CHUNK_BATCH_MS` to a positive integer to tune the time budget,
or `0` to disable only the time limit. Smaller values can lower first-chunk
latency but require more acknowledgments and may slow full-view delivery.
See the [loopback comparison](benchmarks/BASELINE.md#区块分批发送复测2026-12-19).

## Capturing a connection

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
This helper handles the server's unencrypted protocol-774 traffic with or
without compression. Capture from the handshake so it can detect Set Compression.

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
- `src/Concurrency/ThreadPool.h` provides nonblocking submission, futures
  and shutdown draining for a bounded FIFO of tasks.
- `src/Session/ConfigurationData.cpp` loads and validates the configuration snapshot.
- `src/Server.cpp` owns the listening socket and loads the server icon.
- `src/Session/Connection.cpp` owns the client socket and handles Handshake, Status, Login,
  and Configuration. After Finish Configuration is acknowledged, it starts a Play session.
- `src/Protocol/PacketFraming.h` defines the framing settings used by the packet reader,
  writer and Play queues. `src/Session/SessionPackets.cpp` caches compressed chunk
  frames by world snapshot revision, up to 1,024 entries of at most 4 KiB each.
- `src/Session/PlaySession.cpp` runs the per-client Play loop, including chunk
  streaming, block interactions, and player visibility. The same directory holds
  the connection’s chunk view and batch scheduler. Both stages use
  `src/Protocol/` for packet framing, encoding, and decoding.
- `src/World/ChunkData.h` stores 24 sections per chunk. A uniform section stores
  one block type (not necessarily air). A mixed section holds 4,096 blocks and
  per-type counts used by the packet encoder. A section automatically returns
  to uniform storage when all its blocks match. Writes also maintain the
  surface height for each column.
- `src/World/World.cpp` coordinates the `WorldCore` library. Snapshot publication
  and subscription registration share one lock. A committed edit schedules
  simulation work and queues updates under that lock, then wakes connections
  after unlocking. The server and tests use the same library.
- `src/World/ChunkManager.cpp` owns loaded chunks, revisions, copy-on-write
  snapshots and idle eviction. It prepares changed sections before enqueueing,
  installs them only on acceptance, and keeps chunks with unsaved edits, active
  subscribers or pending simulation work. Published snapshots survive eviction.
- `src/World/FlatWorld.cpp` is the default terrain generator. The generator
  runs before `IChunkStorage::Apply` replays edits. `ChunkStorage` is the
  synchronous file backend. Directory-based worlds use `ChunkSaveQueue`
  by default. Injected backends default to `SaveMode::Synchronous`. Both
  modes must allow concurrent Apply, SaveBlocks and Forget on different
  chunks. Forget is a memory-only eviction hook. World::Flush waits for the revisions already submitted
  without holding the world lock.
- `src/World/Simulator/SimulatorManager.cpp` registers and dispatches block
  simulators. `SandSimulator` owns its timers, deduplication and retry policy.
  Simulators run under the world lock: read and commit through
  `ISimulationContext`, never by re-entering the public World methods.
- `src/World/BlockUpdateDispatcher.cpp` indexes subscriptions by chunk.
  `BlockUpdateSubscription` owns each connection's inbox and coalesces edits
  by position. Removing the last subscriber restarts the idle timer.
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
compression negotiation, chunk transfer sizes, packet order, Known Packs
selection, Registry Data forwarding, Tags, the
Finish Configuration acknowledgment, and the initial Play packets. It does not
replace a real-client test against the full local snapshot.
