#!/usr/bin/env python3

import base64
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import uuid
import zlib


PROTOCOL_VERSION = 774
DEFAULT_THRESHOLD = 256
PLAY_INITIALIZATION_PACKET_IDS = [0x30, 0x3E, 0x46, 0x5F, 0x26, 0x5C]
SERVER_EXECUTABLE = None
SERVER_WORKING_DIRECTORY = None


def encode_varint(value):
    encoded = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        encoded.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(encoded)


def encode_string(value):
    encoded = value.encode("utf-8")
    return encode_varint(len(encoded)) + encoded


def decode_varint(data, offset=0):
    value = 0
    for index in range(5):
        if offset >= len(data):
            raise AssertionError("Truncated VarInt")

        byte = data[offset]
        offset += 1
        if index == 4 and byte & 0xF0:
            raise AssertionError("VarInt exceeds 32 bits")

        value |= (byte & 0x7F) << (index * 7)
        if not byte & 0x80:
            return value, offset

    raise AssertionError("VarInt is too long")


def raw_frame(payload):
    return encode_varint(len(payload)) + payload


def frame(payload, threshold=DEFAULT_THRESHOLD):
    if threshold < 0:
        return raw_frame(payload)
    if len(payload) < threshold:
        return raw_frame(b"\x00" + payload)
    return raw_frame(encode_varint(len(payload)) + zlib.compress(payload))


def pack_block_position(x, y, z):
    return struct.pack(">Q", ((x & 0x3FFFFFF) << 38) | ((z & 0x3FFFFFF) << 12) | (y & 0xFFF))


def play_view_distance(login_packet):
    world_count, offset = decode_varint(login_packet, 1 + 4 + 1)
    for _ in range(world_count):
        length, offset = decode_varint(login_packet, offset)
        offset += length
    _, offset = decode_varint(login_packet, offset)  # Max players.
    distance, _ = decode_varint(login_packet, offset)
    return distance


def visible_chunks(center, distance):
    x, z = center
    return {
        (cx, cz)
        for cx in range(x - distance, x + distance + 1)
        for cz in range(z - distance, z + distance + 1)
    }


def read_exact(connection, size):
    result = bytearray()
    while len(result) < size:
        chunk = connection.recv(size - len(result))
        if not chunk:
            raise AssertionError("Unexpected EOF while reading a packet")
        result.extend(chunk)
    return bytes(result)


def read_raw_packet(connection):
    length = 0
    shift = 0
    for index in range(5):
        byte = read_exact(connection, 1)[0]
        if index == 4 and byte & 0xF0:
            raise AssertionError("Packet length VarInt exceeds 32 bits")

        length |= (byte & 0x7F) << shift
        if not byte & 0x80:
            if length == 0:
                raise AssertionError("Received an empty packet")
            return read_exact(connection, length)
        shift += 7

    raise AssertionError("Packet length VarInt is too long")


def read_packet(connection, threshold=DEFAULT_THRESHOLD):
    return decode_packet(read_raw_packet(connection), threshold)


def decode_packet(body, threshold):
    if threshold < 0:
        return body
    size, offset = decode_varint(body)
    data = body[offset:]
    if not size:
        if not data or len(data) >= threshold:
            raise AssertionError("Invalid uncompressed packet size")
        return data
    if not threshold <= size <= 1024 * 1024:
        raise AssertionError(f"Invalid declared packet size: {size}")
    stream = zlib.decompressobj()
    packet = stream.decompress(data, size + 1)
    if not stream.eof or stream.unused_data or len(packet) != size:
        raise AssertionError("Expected exactly one complete zlib stream of the declared size")
    return packet


def extract_chunk_data(chunk_packet):
    offset = 9
    heightmap_count, offset = decode_varint(chunk_packet, offset)
    for _ in range(heightmap_count):
        _, offset = decode_varint(chunk_packet, offset)
        long_count, offset = decode_varint(chunk_packet, offset)
        offset += long_count * 8
    chunk_data_length, offset = decode_varint(chunk_packet, offset)
    chunk_data = chunk_packet[offset : offset + chunk_data_length]
    if len(chunk_data) != chunk_data_length:
        raise AssertionError("Truncated chunk data")
    return chunk_data


def make_handshake(port, next_state, protocol=PROTOCOL_VERSION):
    address = b"localhost"
    payload = (
        b"\x00"
        + encode_varint(protocol)
        + encode_varint(len(address))
        + address
        + struct.pack(">H", port)
        + encode_varint(next_state)
    )
    return raw_frame(payload)


def make_configuration_settings():
    locale = b"en_us"
    payload = (
        b"\x00"
        + encode_varint(len(locale))
        + locale
        + b"\x0c"  # View distance.
        + b"\x00"  # Chat mode.
        + b"\x01"  # Chat colors enabled.
        + b"\x7f"  # All skin parts enabled.
        + b"\x01"  # Main hand: right.
        + b"\x00"  # Text filtering disabled.
        + b"\x01"  # Server listing enabled.
        + b"\x00"  # Particle status: all.
    )
    return frame(payload)


def make_configuration_brand_payload(brand="vanilla"):
    return frame(
        b"\x02"
        + encode_string("minecraft:brand")
        + encode_string(brand)
    )


def make_known_pack_packet(packet_id, packs):
    payload = bytearray(encode_varint(packet_id))
    payload.extend(encode_varint(len(packs)))
    for namespace, name, version in packs:
        payload.extend(encode_string(namespace))
        payload.extend(encode_string(name))
        payload.extend(encode_string(version))
    return bytes(payload)


def create_test_snapshot(path):
    feature_flags = b"\x0c\x01" + encode_string("minecraft:vanilla")
    known_packs = make_known_pack_packet(
        0x0E,
        [("minecraft", "core", "1.21.11")],
    )
    registry_data_packets = [
        b"\x07"
        + encode_string(f"minecraft:test_registry_{index:02d}")
        + encode_varint(1)
        + encode_string(f"minecraft:test_entry_{index:02d}")
        + b"\x00"
        for index in range(23)
    ]
    packets = [feature_flags, known_packs, *registry_data_packets, b"\x0d\x00", b"\x03"]

    snapshot = bytearray(b"MCFG")
    snapshot.extend(struct.pack(">HI", 1, PROTOCOL_VERSION))
    snapshot.extend(struct.pack(">I", len(packets)))
    for packet in packets:
        snapshot.extend(struct.pack(">I", len(packet)))
        snapshot.extend(packet)

    with open(path, "wb") as snapshot_file:
        snapshot_file.write(snapshot)
    return packets


class ProtocolIntegrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.executable = SERVER_EXECUTABLE
        cls.working_directory = SERVER_WORKING_DIRECTORY
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            cls.port = reservation.getsockname()[1]

        cls.snapshot_directory = tempfile.TemporaryDirectory()
        cls.snapshot_path = f"{cls.snapshot_directory.name}/configuration.snapshot"
        cls.configuration_packets = create_test_snapshot(cls.snapshot_path)
        cls._start_server()

    @classmethod
    def _start_server(cls, threshold=None, world=None):
        args = [cls.executable, str(cls.port), cls.snapshot_path, world or f"{cls.snapshot_directory.name}/world"]
        if threshold is not None:
            args.append(str(threshold))
        cls.server = subprocess.Popen(
            args,
            cwd=cls.working_directory,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            cls._wait_until_ready()
        except AssertionError:
            cls.server.terminate()
            cls.server.communicate()
            raise

    def test_corrupt_chunk_isolated_to_requesting_session(self):
        cls = type(self)
        with tempfile.TemporaryDirectory() as world:
            broken = Path(world) / "0_0.chunk"
            broken.write_bytes(b"invalid")
            cls.server.terminate()
            cls.server.communicate(timeout=3)
            try:
                cls._start_server(world=world)
                with self._connect() as player:
                    self._enter_play(player, "FirstReader")
                    while player.recv(4096):
                        pass  # The server closes this session while preparing its first chunk batch.
                self.assertIsNone(cls.server.poll())
                self.assertEqual(broken.read_bytes(), b"invalid")
                broken.write_bytes(b"myServer-chunk-edits-v1 0 0 0\n")
                with self._connect() as player:
                    self._enter_play(player, "AfterRepair")
                    for _ in PLAY_INITIALIZATION_PACKET_IDS:
                        read_packet(player)
                    self._read_chunk_batch(player)
            finally:
                cls.server.terminate()
                cls.server.communicate(timeout=3)
                cls._start_server()

    def test_drop_one_and_stack_are_visible_to_later_players(self):
        def enter(connection, name, identity=None):
            self._enter_play(connection, name, identity)
            init = [read_packet(connection) for _ in PLAY_INITIALIZATION_PACKET_IDS]
            self._read_chunk_batch(connection)
            connection.sendall(frame(b"\x00\x01") + frame(b"\x2b"))
            return struct.unpack_from(">i", init[0], 1)[0]

        def read_drop(connection, spawn=None):
            if spawn is None:
                spawn = read_packet(connection)
            self.assertEqual(spawn[0], 0x01)
            entity_id, offset = decode_varint(spawn, 1)
            entity_type, offset = decode_varint(spawn, offset + 16)
            self.assertEqual(entity_type, 71)
            x, y, z = struct.unpack_from(">ddd", spawn, offset)
            self.assertEqual((x, y), (0.5, 64.0))
            self.assertGreater(z, 0.5)
            metadata = read_packet(connection)
            prefix = b"\x61" + encode_varint(entity_id) + b"\x08\x07"
            self.assertTrue(metadata.startswith(prefix))
            self.assertEqual(metadata[len(prefix) + 1:], b"\x1c\x00\x00\xff")
            return entity_id, metadata[len(prefix)]

        identity = uuid.uuid4().bytes
        with self._connect() as player, self._connect() as observer:
            player_id = enter(player, "Dropper", identity)
            player.sendall(frame(b"\x37\x00\x24\x20\x1c\x00\x00"))
            dropped = {}
            for action, remaining, count in ((4, b"\x1f\x1c\x00\x00", 1), (3, b"\x00", 31)):
                player.sendall(frame(b"\x28" + bytes([action]) + bytes(10)))
                slot_update = b"\x6a\x00" + remaining
                first = read_packet(player)
                if first == slot_update:
                    entity_id, actual = read_drop(player)
                else:
                    entity_id, actual = read_drop(player, first)
                    self.assertEqual(read_packet(player), slot_update)
                self.assertEqual(actual, count)
                dropped[entity_id] = count
            self.assertEqual(len(dropped), 2)
            self.assertNotIn(player_id, dropped)
            enter(observer, "Observer")
            for packet_id in (0x44, 0x01, 0x64):
                self.assertEqual(read_packet(observer)[0], packet_id)
            self.assertEqual(dict(read_drop(observer) for _ in dropped), dropped)
            player.shutdown(socket.SHUT_WR)
            self.assertEqual(read_packet(observer), b"\x4b\x01" + encode_varint(player_id))
            self.assertEqual(read_packet(observer), b"\x43\x01" + identity)
            observer.settimeout(0.2)
            with self.assertRaises(socket.timeout):
                observer.recv(1, socket.MSG_PEEK)

        with self._connect() as reconnected:
            enter(reconnected, "Dropper", identity)
            self.assertEqual(dict(read_drop(reconnected) for _ in dropped), dropped)

            # No movement is needed after the pickup delay. Both drops must disappear
            # and the authoritative slot must finish at exactly 32, not 31 or 33.
            removed = set()
            count = 0
            reconnected.settimeout(5)
            while removed != set(dropped) or count != 32:
                packet = read_packet(reconnected)
                if packet[0] == 0x4b:
                    self.assertEqual(packet[1], 1)
                    entity_id, _ = decode_varint(packet, 2)
                    self.assertIn(entity_id, dropped)
                    self.assertNotIn(entity_id, removed)
                    removed.add(entity_id)
                else:
                    self.assertEqual(packet[:2], b"\x6a\x00")
                    self.assertEqual(packet[3:], b"\x1c\x00\x00")
                    self.assertGreater(packet[2], count)
                    count = packet[2]
            reconnected.shutdown(socket.SHUT_WR)
            self.assertEqual(reconnected.recv(1), b"")

        with self._connect() as saved:
            self._enter_play(saved, "Dropper", identity)
            for _ in PLAY_INITIALIZATION_PACKET_IDS:
                read_packet(saved)
            self.assertEqual(read_packet(saved), b"\x6a\x00\x20\x1c\x00\x00")

        # This test's dropped entities are intentionally not persisted.
        cls = type(self)
        cls.server.terminate()
        cls.server.communicate(timeout=3)
        cls._start_server()

    def test_chunk_edits_survive_server_restart(self):
        def enter_test_area(connection):
            self._enter_play(connection)
            for _ in PLAY_INITIALIZATION_PACKET_IDS:
                read_packet(connection)
            initial = self._read_chunk_batch(connection)
            pose = struct.pack(">dddB", -0.5, 64.0, -1601.5, 1)
            connection.sendall(frame(b"\x00\x01") + frame(b"\x1d" + pose))
            self.assertEqual(read_packet(connection), b"\x5c" + encode_varint(0xffffffff) + encode_varint(-101 & 0xffffffff))
            for _ in initial:
                self.assertEqual(read_packet(connection)[0], 0x25)
            self._acknowledge_chunk_batch(connection, 9.0)
            self._read_chunk_batch(connection, 9)

        def check_state(connection, pos, state):
            self.assertEqual(read_packet(connection), b"\x08" + pack_block_position(*pos) + encode_varint(state))

        def block_action(connection, action, pos, sequence, state):
            connection.sendall(frame(b"\x28" + bytes([action]) + pack_block_position(*pos) + b"\x01" + encode_varint(sequence)))
            check_state(connection, pos, state)
            self.assertEqual(read_packet(connection), b"\x04" + encode_varint(sequence))

        hole = (-1, 63, -1602)
        with self._connect() as player:
            enter_test_area(player)
            block_action(player, 0, hole, 1, 0)
            for sequence, (x, item, state) in enumerate(((-1, 36, 15), (0, 628, 14842)), 2):
                clicked = (x, 63, -1603)
                player.sendall(frame(b"\x37\x00\x24\x01" + encode_varint(item) + b"\x00\x00"))
                use = b"\x3f\x00" + pack_block_position(*clicked) + b"\x01" + struct.pack(">fffBB", 0.5, 0.5, 0.5, 0, 0)
                player.sendall(frame(use + encode_varint(sequence)))
                check_state(player, clicked, 9)
                check_state(player, (x, 64, -1603), state)
                self.assertEqual(read_packet(player), b"\x04" + encode_varint(sequence))

        cls = type(self)
        # An unfinished handshake must not prevent shutdown from flushing accepted edits.
        with self._connect():
            cls.server.terminate()
            _, errors = cls.server.communicate(timeout=3)
            self.assertEqual(cls.server.returncode, 0, errors)
        cls._start_server()
        with self._connect() as player:
            enter_test_area(player)
            block_action(player, 2, hole, 1, 0)
            block_action(player, 2, (-1, 64, -1603), 2, 15)
            block_action(player, 2, (0, 64, -1603), 3, 14842)
            block_action(player, 2, (0, 63, -1603), 4, 9)

    def test_player_position_and_initial_view_survive_reconnect_and_restart(self):
        player_uuid = uuid.uuid4().bytes
        spawn = (0.5, 64.0, 0.5)
        destination = (-0.5, 71.125, -1601.5)
        destination_chunk = (-1, -101)

        def view_packet(center):
            return b"\x5c" + b"".join(encode_varint(value & 0xFFFFFFFF) for value in center)

        def enter_at(connection, username, identity, position, center):
            self._enter_play(connection, username, identity)
            packets = [read_packet(connection) for _ in PLAY_INITIALIZATION_PACKET_IDS]
            self.assertEqual([packet[0] for packet in packets], PLAY_INITIALIZATION_PACKET_IDS)
            teleport_id, offset = decode_varint(packets[2], 1)
            self.assertEqual(struct.unpack_from(">ddd", packets[2], offset), position)
            self.assertEqual(packets[-1], view_packet(center))
            chunks = [struct.unpack_from(">ii", packet, 1) for packet in self._read_chunk_batch(connection)]
            self.assertEqual(chunks[0], center)
            self.assertLessEqual(set(chunks), visible_chunks(center, play_view_distance(packets[0])))
            return teleport_id, len(chunks)

        with self._connect() as player:
            teleport_id, chunk_count = enter_at(player, "PositionPlayer", player_uuid, spawn, (0, 0))
            player.sendall(frame(b"\x00" + encode_varint(teleport_id)) + frame(b"\x1d" + struct.pack(">dddB", *destination, 0)))
            self.assertEqual(read_packet(player), view_packet(destination_chunk))
            for _ in range(chunk_count):
                self.assertEqual(read_packet(player)[0], 0x25)
            player.shutdown(socket.SHUT_WR)
            self.assertEqual(player.recv(1), b"")

        # Leave is queued before the first socket closes, so the next Join sees its save.
        with self._connect() as player:
            enter_at(player, "PositionPlayer", player_uuid, destination, destination_chunk)

        cls = type(self)
        cls.server.terminate()
        cls.server.communicate(timeout=3)
        cls._start_server()
        with self._connect() as player, self._connect() as newcomer:
            enter_at(player, "RenamedPlayer", player_uuid, destination, destination_chunk)
            enter_at(newcomer, "PositionPlayer", uuid.uuid4().bytes, spawn, (0, 0))

    def test_player_saves_facing_and_hotbar_without_moving(self):
        identity = uuid.uuid4().bytes
        dirt = b"\x20\x1c\x00\x00"  # 32 dirt in the ninth slot.
        grass = b"\x01\x1b\x00\x00"
        support = pack_block_position(3, 63, 3)
        target = pack_block_position(3, 64, 3)
        facing = (90.25, -30.5)

        def enter(connection, angles, hotbar_packets=()):
            self._enter_play(connection, "SavedHotbar", identity)
            packets = [read_packet(connection) for _ in PLAY_INITIALIZATION_PACKET_IDS]
            self.assertEqual([packet[0] for packet in packets], PLAY_INITIALIZATION_PACKET_IDS)
            teleport_id, offset = decode_varint(packets[2], 1)
            self.assertEqual(struct.unpack_from(">ddd", packets[2], offset), (0.5, 64.0, 0.5))
            self.assertEqual(struct.unpack_from(">ff", packets[2], offset + 48), angles)
            for expected in hotbar_packets:
                self.assertEqual(read_packet(connection), expected)
            self._read_chunk_batch(connection)
            connection.sendall(frame(b"\x00" + encode_varint(teleport_id)))

        def leave_after_commands(connection):
            # The block acknowledgment confirms the earlier commands were processed.
            connection.sendall(frame(b"\x28\x02" + support + b"\x01\x01"))
            self.assertEqual(read_packet(connection), b"\x08" + support + b"\x09")
            self.assertEqual(read_packet(connection), b"\x04\x01")
            connection.shutdown(socket.SHUT_WR)
            self.assertEqual(connection.recv(1), b"")

        with self._connect() as player:
            enter(player, (0.0, 0.0))
            player.sendall(frame(b"\x1f" + struct.pack(">ffB", *facing, 1)))
            leave_after_commands(player)

        with self._connect() as player:
            enter(player, facing)
            player.sendall(
                frame(b"\x37\x00\x24" + grass)
                + frame(b"\x37\x00\x25\x01\x01\x01\x00\x01\x01\x40")  # Untracked item with a component.
                + frame(b"\x37\x00\x2c" + dirt)
                + frame(b"\x34\x00\x08")
            )
            leave_after_commands(player)

        hotbar_packets = (b"\x6a\x00" + grass, b"\x6a\x08" + dirt, b"\x67\x08")
        # Joining again waits behind the queued save before the server is stopped.
        with self._connect() as player:
            enter(player, facing, hotbar_packets)

        with open(f"{self.snapshot_directory.name}/world/players/{identity.hex()}.player", encoding="ascii") as save:
            self.assertEqual(save.read().splitlines()[2:], ["1*minecraft:grass_block"] + ["0*minecraft:air"] * 7 + ["32*minecraft:dirt"])

        cls = type(self)
        cls.server.terminate()
        cls.server.communicate(timeout=3)
        cls._start_server()
        with self._connect() as player:
            enter(player, facing, hotbar_packets)
            # The restored selected slot also drives placement on the server.
            player.sendall(frame(b"\x3f\x00" + support + b"\x01" + struct.pack(">fffBB", 0.5, 0.5, 0.5, 0, 0) + b"\x02"))
            self.assertEqual(read_packet(player), b"\x08" + support + b"\x09")
            self.assertEqual(read_packet(player), b"\x08" + target + b"\x0a")
            self.assertEqual(read_packet(player), b"\x04\x02")
            player.sendall(frame(b"\x23" + target + b"\x00"))
            self.assertEqual(read_packet(player), b"\x67\x08")  # Pick the existing stack without replacing it.
            player.sendall(frame(b"\x28\x00" + target + b"\x01\x03"))
            self.assertEqual(read_packet(player), b"\x08" + target + b"\x00")
            self.assertEqual(read_packet(player), b"\x04\x03")
            leave_after_commands(player)

        with self._connect() as player:
            enter(player, facing, hotbar_packets)  # Creative placement did not consume any dirt.
            player.sendall(frame(b"\x37\x00\x2c\x10\x1c\x00\x00"))
            leave_after_commands(player)

        with self._connect() as player:
            enter(player, facing, (b"\x6a\x00" + grass, b"\x6a\x08\x10\x1c\x00\x00", b"\x67\x08"))
            player.sendall(frame(b"\x37\x00\x2c\x00"))
            leave_after_commands(player)

        with self._connect() as player:
            enter(player, facing, (b"\x6a\x00" + grass, b"\x67\x08"))

    @classmethod
    def tearDownClass(cls):
        cls.server.terminate()
        try:
            cls.server.communicate(timeout=3)
        except subprocess.TimeoutExpired:
            cls.server.kill()
            cls.server.communicate()
        cls.snapshot_directory.cleanup()

    @classmethod
    def _wait_until_ready(cls):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if cls.server.poll() is not None:
                error = cls.server.stderr.read()
                raise AssertionError(f"Server exited during startup: {error}")
            try:
                with socket.create_connection(("127.0.0.1", cls.port), timeout=0.2):
                    return
            except OSError:
                time.sleep(0.05)
        raise AssertionError("Server did not start listening within five seconds")

    def _connect(self):
        connection = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        connection.settimeout(3)
        return connection

    def _read_status(self, connection):
        response = read_raw_packet(connection)
        packet_id, offset = decode_varint(response)
        self.assertEqual(packet_id, 0)
        json_length, offset = decode_varint(response, offset)
        self.assertEqual(offset + json_length, len(response))
        return json.loads(response[offset:].decode("utf-8"))

    def _read_configuration_start(self, connection, threshold=DEFAULT_THRESHOLD):
        self.assertEqual(read_packet(connection, threshold), self.configuration_packets[0])
        self.assertEqual(read_packet(connection, threshold), self.configuration_packets[1])

    def _login(self, connection, login_start, threshold=DEFAULT_THRESHOLD):
        connection.sendall(make_handshake(self.port, next_state=2) + raw_frame(login_start))
        if threshold >= 0:
            self.assertEqual(read_raw_packet(connection), b"\x03" + encode_varint(threshold))
        success = read_packet(connection, threshold)
        self.assertEqual(success[0], 0x02)
        return success

    def _enter_play(self, connection, username="Alex", player_uuid=None, threshold=DEFAULT_THRESHOLD):
        if player_uuid is None:
            player_uuid = uuid.uuid4().bytes
        self._login(connection, b"\x00" + encode_string(username) + player_uuid, threshold)
        connection.sendall(frame(b"\x03", threshold))
        self._read_configuration_start(connection, threshold)
        connection.sendall(frame(make_known_pack_packet(0x07, []), threshold))
        for expected_packet in self.configuration_packets[2:]:
            self.assertEqual(read_packet(connection, threshold), expected_packet)
        connection.sendall(frame(b"\x03", threshold))

    def _read_chunk_batch(self, connection, count=None, threshold=DEFAULT_THRESHOLD):
        self.assertEqual(read_packet(connection, threshold), b"\x0c")
        packets = []
        while True:
            packet = read_packet(connection, threshold)
            if packet[0] == 0x0B:
                self.assertEqual(packet, b"\x0b" + encode_varint(len(packets)))
                break
            self.assertEqual(packet[0], 0x2C)
            packets.append(packet)
        self.assertTrue(packets)
        if count is not None:
            self.assertEqual(len(packets), count)
        return packets

    def _acknowledge_chunk_batch(self, connection, chunks_per_tick):
        connection.sendall(frame(b"\x0a" + struct.pack(">f", chunks_per_tick)))

    def _read_chunk_view_change(self, connection, old_center, new_center, view_distance, expected_chunk_data):
        old_chunks = visible_chunks(old_center, view_distance)
        new_chunks = visible_chunks(new_center, view_distance)
        expected_unloaded = old_chunks - new_chunks
        expected_loaded = new_chunks - old_chunks

        packet = read_packet(connection)
        self.assertEqual(packet[0], 0x5C)
        x, offset = decode_varint(packet, 1)
        z, offset = decode_varint(packet, offset)
        self.assertEqual((x, z), tuple(value & 0xFFFFFFFF for value in new_center))
        self.assertEqual(offset, len(packet))

        unloaded = set()
        for _ in expected_unloaded:
            packet = read_packet(connection)
            self.assertEqual(packet[0], 0x25)
            z, x = struct.unpack(">ii", packet[1:])
            unloaded.add((x, z))
        self.assertEqual(unloaded, expected_unloaded)

        loaded = []
        for start in range(0, len(expected_loaded), 9):
            for packet in self._read_chunk_batch(connection, min(9, len(expected_loaded) - start)):
                coordinates = struct.unpack_from(">ii", packet, 1)
                loaded.append(coordinates)
                self.assertEqual(extract_chunk_data(packet), expected_chunk_data, f"Terrain at {coordinates}")
            self._acknowledge_chunk_batch(connection, 9.0)
        x, z = new_center
        expected_order = sorted(
            expected_loaded, key=lambda chunk: (max(abs(chunk[0] - x), abs(chunk[1] - z)), chunk[1], chunk[0])
        )
        self.assertEqual(loaded, expected_order)

    def test_compression_thresholds(self):
        cls = type(self)

        def restart(threshold):
            cls.server.terminate()
            cls.server.communicate(timeout=3)
            cls._start_server(threshold)

        try:
            # At threshold 2 the two-byte Known Packs reply and Teleport Confirm must
            # be compressed, while the one-byte Login Acknowledged stays uncompressed.
            for threshold in (-1, 0, 2):
                with self.subTest(threshold=threshold):
                    restart(threshold)
                    with self._connect() as connection:
                        self._enter_play(connection, threshold=threshold)
                        init = [read_packet(connection, threshold) for _ in PLAY_INITIALIZATION_PACKET_IDS]
                        self.assertEqual([packet[0] for packet in init], PLAY_INITIALIZATION_PACKET_IDS)
                        chunks = self._read_chunk_batch(connection, threshold=threshold)
                        self.assertEqual(struct.unpack_from(">ii", chunks[0], 1), (0, 0))
                        if threshold == -1:
                            # A full raw view exceeds the outbox. An early batch boundary must
                            # leave its unsent suffix in the scheduler, without gaps or repeats.
                            expected = visible_chunks((0, 0), play_view_distance(init[0]))
                            self.assertLess(len(chunks), len(expected))
                            while len(chunks) < len(expected):
                                connection.sendall(frame(b"\x0a" + struct.pack(">f", 289.0), threshold))
                                chunks.extend(self._read_chunk_batch(connection, threshold=threshold))
                            self.assertEqual(len(chunks), len(expected))
                            self.assertEqual({struct.unpack_from(">ii", chunk, 1) for chunk in chunks}, expected)
                        move = frame(b"\x1d" + struct.pack(">dddB", 16.0, 64.0, 0.5, 1), threshold)
                        connection.sendall(frame(b"\x00\x01", threshold) + move[:-1])
                        connection.sendall(move[-1:])
                        self.assertEqual(read_packet(connection, threshold), b"\x5c\x01\x00")
        finally:
            restart(None)

    def test_rejects_invalid_compression(self):
        # Use a valid Login Acknowledged as the decoded payload so that a framing
        # error cannot be hidden by a later rejection of an unknown packet ID.
        login = b"\x00" + encode_string("BadFrame") + uuid.uuid4().bytes
        for body in (b"\x80", b"\x00", b"\x01" + zlib.compress(b"\x03"),
                     encode_varint(1024 * 1024 + 1) + zlib.compress(b"\x03")):
            with self.subTest(body=body), self._connect() as connection:
                self._login(connection, login)
                connection.sendall(raw_frame(body))
                self.assertEqual(connection.recv(1), b"")

    def test_flat_chunk_bandwidth(self):
        with self._connect() as connection:
            self._enter_play(connection)
            for _ in PLAY_INITIALIZATION_PACKET_IDS:
                read_packet(connection)
            self.assertEqual(read_packet(connection), b"\x0c")
            count = wire_bytes = plain_bytes = 0
            while True:
                body = read_raw_packet(connection)
                packet = decode_packet(body, DEFAULT_THRESHOLD)
                if packet[0] == 0x0B:
                    self.assertEqual(packet, b"\x0b" + encode_varint(count))
                    break
                self.assertEqual(packet[0], 0x2C)
                count += 1
                wire_bytes += len(raw_frame(body))
                plain_bytes += len(raw_frame(packet))
            # Count chunk frames only, not the batch delimiters or TCP/IP headers.
            self.assertGreater(count, 0)
            self.assertLess(wire_bytes, plain_bytes // 10)
            print(f"Flat world: {count} chunk frames, {plain_bytes} B plain, {wire_bytes} B compressed")

    def test_status_response_includes_protocol_players_and_icon(self):
        with self._connect() as connection:
            handshake = make_handshake(self.port, next_state=1)
            for byte in handshake:
                connection.sendall(bytes((byte,)))
                time.sleep(0.001)
            connection.sendall(b"\x01\x00")
            status = self._read_status(connection)

        self.assertEqual(
            status["version"],
            {"name": "Minecraft 1.21.11", "protocol": PROTOCOL_VERSION},
        )
        self.assertEqual(status["players"], {"max": 20, "online": 0})

        favicon = status["favicon"]
        self.assertTrue(favicon.startswith("data:image/png;base64,"))
        with open(f"{self.working_directory}/favicon.png", "rb") as icon_file:
            self.assertEqual(
                base64.b64decode(favicon.split(",", 1)[1]),
                icon_file.read(),
            )

    def test_status_reports_ready_players_across_disconnect_and_reconnect(self):
        def count_online():
            with self._connect() as status:
                status.sendall(make_handshake(self.port, next_state=1) + raw_frame(b"\x00"))
                return self._read_status(status)["players"]["online"]

        def expect_online(expected):
            deadline = time.monotonic() + 3
            actual = count_online()
            while actual != expected and time.monotonic() < deadline:
                time.sleep(0.02)
                actual = count_online()
            self.assertEqual(actual, expected)

        def start_play(connection):
            self._enter_play(connection, "StatusPlayer", player_uuid)
            for _ in PLAY_INITIALIZATION_PACKET_IDS:
                read_packet(connection)
            self._read_chunk_batch(connection)

        player_uuid = uuid.uuid4().bytes
        expect_online(0)
        for _ in range(2):
            with self._connect() as player:
                start_play(player)
                self.assertEqual(count_online(), 0)
                player.sendall(frame(b"\x00\x01") + frame(b"\x2b"))
                expect_online(1)
                for duplicate_uuid in (player_uuid, uuid.uuid4().bytes):
                    with self._connect() as duplicate:
                        self._enter_play(duplicate, "StatusPlayer", duplicate_uuid)
                        reason = b"A player with this identity is already logged in."
                        self.assertEqual(read_packet(duplicate), b"\x20\x08" + struct.pack(">H", len(reason)) + reason)
                self.assertEqual(count_online(), 1)
                player.shutdown(socket.SHUT_WR)
                self.assertEqual(player.recv(1), b"")
            expect_online(0)

    def test_ping_payload_is_echoed(self):
        timestamp = 0x123456789ABCDEF0
        with self._connect() as connection:
            connection.sendall(make_handshake(self.port, next_state=1))
            connection.sendall(b"\x01\x00")
            self._read_status(connection)

            connection.sendall(b"\x09\x01" + struct.pack(">Q", timestamp))
            self.assertEqual(read_raw_packet(connection), b"\x01" + struct.pack(">Q", timestamp))

    def test_login_and_configuration_complete(self):
        username = b"Alex_123"
        player_uuid = bytes(range(16))
        login_start = b"\x00" + encode_varint(len(username)) + username + player_uuid

        with self._connect() as connection:
            response = self._login(connection, login_start)

            packet_id, offset = decode_varint(response)
            self.assertEqual(packet_id, 0x02)
            self.assertEqual(response[offset : offset + 16], player_uuid)
            offset += 16

            username_length, offset = decode_varint(response, offset)
            self.assertEqual(response[offset : offset + username_length], username)
            offset += username_length
            properties_count, offset = decode_varint(response, offset)
            self.assertEqual(properties_count, 0)
            self.assertEqual(offset, len(response))

            connection.sendall(frame(b"\x03"))
            self._read_configuration_start(connection)
            known_pack_response = make_known_pack_packet(
                0x07,
                [("minecraft", "core", "1.21.11")],
            )
            connection.sendall(make_configuration_brand_payload())
            connection.sendall(make_configuration_settings())
            connection.sendall(frame(known_pack_response))

            for expected_packet in self.configuration_packets[2:-2]:
                self.assertEqual(read_packet(connection), expected_packet)
            self.assertEqual(read_packet(connection), self.configuration_packets[-2])
            self.assertEqual(read_packet(connection), self.configuration_packets[-1])
            connection.sendall(frame(b"\x03"))  # Finish Configuration acknowledgment.

            play_started = time.monotonic()
            play_packets = [read_packet(connection) for _ in PLAY_INITIALIZATION_PACKET_IDS]
            play_packet_ids = [decode_varint(packet)[0] for packet in play_packets]
            self.assertEqual(play_packet_ids, PLAY_INITIALIZATION_PACKET_IDS)
            self.assertEqual(play_packets[1], b"\x3e\x0d" + struct.pack(">ff", 0.05, 0.1))
            # Start Waiting for Level Chunks before the first chunk batch.
            self.assertEqual(play_packets[4], b"\x26\x0d\x00\x00\x00\x00")
            self.assertGreater(struct.unpack_from(">i", play_packets[0], 1)[0], 0)

            offset = 1 + 4 + 1
            world_count, offset = decode_varint(play_packets[0], offset)
            world_names = []
            for _ in range(world_count):
                world_length, offset = decode_varint(play_packets[0], offset)
                world_names.append(play_packets[0][offset : offset + world_length].decode("utf-8"))
                offset += world_length
            self.assertEqual(
                world_names,
                ["minecraft:overworld", "minecraft:the_end", "minecraft:the_nether"],
            )
            for _ in range(3):  # Max players, view distance, simulation distance.
                _, offset = decode_varint(play_packets[0], offset)
            offset += 3  # Three boolean flags preceding the dimension info.
            _, offset = decode_varint(play_packets[0], offset)  # Dimension type.
            dimension_length, offset = decode_varint(play_packets[0], offset)
            offset += dimension_length + 8  # Dimension name and hashed seed.
            self.assertEqual(play_packets[0][offset], 1)  # Creative mode.

            view_distance = play_view_distance(play_packets[0])
            expected_coordinates = visible_chunks((0, 0), view_distance)
            chunk_count = len(expected_coordinates)
            chunk_packets = self._read_chunk_batch(connection)
            connection.settimeout(0.2)
            with self.assertRaises(socket.timeout):
                connection.recv(1, socket.MSG_PEEK)
            connection.settimeout(3)

            if len(chunk_packets) < chunk_count:
                self._acknowledge_chunk_batch(connection, 4.0)
                chunk_packets.extend(self._read_chunk_batch(connection, min(4, chunk_count - len(chunk_packets))))
            while len(chunk_packets) < chunk_count:
                self._acknowledge_chunk_batch(connection, 9.0)
                chunk_packets.extend(self._read_chunk_batch(connection, min(9, chunk_count - len(chunk_packets))))
            self._acknowledge_chunk_batch(connection, 9.0)

            chunk_coordinates = [struct.unpack_from(">ii", packet, 1) for packet in chunk_packets]
            expected_order = sorted(
                expected_coordinates, key=lambda chunk: (max(abs(chunk[0]), abs(chunk[1])), chunk[1], chunk[0])
            )
            self.assertEqual(chunk_coordinates, expected_order)

            chunk_packet = next(
                packet for packet, coordinates in zip(chunk_packets, chunk_coordinates) if coordinates == (0, 0)
            )
            offset = 9
            heightmap_count, offset = decode_varint(chunk_packet, offset)
            self.assertEqual(heightmap_count, 3)
            for expected_type in (4, 5, 1):
                heightmap_type, offset = decode_varint(chunk_packet, offset)
                self.assertEqual(heightmap_type, expected_type)
                long_count, offset = decode_varint(chunk_packet, offset)
                self.assertEqual(long_count, 37)
                offset += long_count * 8

            chunk_data_length, offset = decode_varint(chunk_packet, offset)
            chunk_data = chunk_packet[offset : offset + chunk_data_length]
            self.assertEqual(len(chunk_data), chunk_data_length)
            offset += chunk_data_length

            section_offset = 0
            for section_index in range(24):
                block_count = struct.unpack_from(">h", chunk_data, section_offset)[0]
                section_offset += 2
                block_bits = chunk_data[section_offset]
                section_offset += 1
                block_palette = []
                packed_blocks = []
                if block_bits == 0:
                    palette_value, section_offset = decode_varint(chunk_data, section_offset)
                    block_palette.append(palette_value)
                else:
                    palette_length, section_offset = decode_varint(chunk_data, section_offset)
                    for _ in range(palette_length):
                        palette_value, section_offset = decode_varint(chunk_data, section_offset)
                        block_palette.append(palette_value)
                    if block_bits == 4:
                        packed_blocks = struct.unpack_from(">256Q", chunk_data, section_offset)
                        section_offset += 256 * 8
                    else:
                        self.fail(f"Unexpected block palette width: {block_bits}")

                biome_bits = chunk_data[section_offset]
                section_offset += 1
                biome_value, section_offset = decode_varint(chunk_data, section_offset)
                self.assertEqual((biome_bits, biome_value), (0, 40))

                if section_index == 7:
                    self.assertEqual(block_count, 768)
                    self.assertEqual(block_palette, [0, 9, 10])
                    self.assertEqual(packed_blocks[:-48], (0,) * 208)
                    self.assertEqual(packed_blocks[-48:-16], (0x2222222222222222,) * 32)
                    self.assertEqual(packed_blocks[-16:], (0x1111111111111111,) * 16)
                else:
                    self.assertEqual((block_count, block_palette), (0, [0]))
            self.assertEqual(section_offset, len(chunk_data))

            for packet, coordinates in zip(chunk_packets, chunk_coordinates):
                self.assertEqual(extract_chunk_data(packet), chunk_data, f"Terrain at {coordinates}")

            block_entity_count, offset = decode_varint(chunk_packet, offset)
            self.assertEqual(block_entity_count, 0)
            sky_mask_count, offset = decode_varint(chunk_packet, offset)
            self.assertEqual(sky_mask_count, 1)
            sky_mask = struct.unpack_from(">Q", chunk_packet, offset)[0]
            self.assertEqual(sky_mask, (1 << 26) - 1)
            offset += 8
            for expected_mask_count in (0, 0, 1):
                mask_count, offset = decode_varint(chunk_packet, offset)
                self.assertEqual(mask_count, expected_mask_count)
                if mask_count:
                    mask = struct.unpack_from(">Q", chunk_packet, offset)[0]
                    self.assertEqual(mask, (1 << 26) - 1)
                    offset += 8
            sky_light_count, offset = decode_varint(chunk_packet, offset)
            self.assertEqual(sky_light_count, 26)
            for _ in range(sky_light_count):
                light_length, offset = decode_varint(chunk_packet, offset)
                self.assertEqual(light_length, 2048)
                offset += light_length
            block_light_count, offset = decode_varint(chunk_packet, offset)
            self.assertEqual(block_light_count, 0)
            self.assertEqual(offset, len(chunk_packet))

            # Moves received before the initial teleport is confirmed must not change the view.
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", 16.0, 64.0, 0.5, 1)))
            connection.settimeout(0.2)
            with self.assertRaises(socket.timeout):
                connection.recv(1, socket.MSG_PEEK)

            connection.sendall(frame(b"\x00\x01"))  # Teleport Confirm.
            connection.sendall(frame(b"\x2b"))  # Player Loaded.
            connection.sendall(frame(b"\x1f" + struct.pack(">ffB", 90.0, 15.0, 1)))
            connection.sendall(frame(b"\x20\x03"))
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", 15.9, 64.0, 0.5, 1)))
            connection.settimeout(0.2)
            with self.assertRaises(socket.timeout):
                connection.recv(1, socket.MSG_PEEK)

            connection.settimeout(3)
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", 16.0, 64.0, 0.5, 1)))
            self._read_chunk_view_change(connection, (0, 0), (1, 0), view_distance, chunk_data)
            connection.sendall(frame(b"\x1e" + struct.pack(">dddffB", 15.9, 64.0, 0.5, 45.0, 5.0, 1)))
            self._read_chunk_view_change(connection, (1, 0), (0, 0), view_distance, chunk_data)
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", 0.5, 64.0, -0.1, 1)))
            self._read_chunk_view_change(connection, (0, 0), (0, -1), view_distance, chunk_data)

            # Leave a Chunk Batch Received packet incomplete across the first heartbeat.
            chunk_ack = frame(b"\x0a" + struct.pack(">f", 4.0))
            time.sleep(max(0, play_started + 13 - time.monotonic()))
            connection.sendall(chunk_ack[:2])
            connection.settimeout(4)
            keep_alive_packet = read_packet(connection)
            packet_id, offset = decode_varint(keep_alive_packet)
            self.assertEqual(packet_id, 0x2B)
            self.assertEqual(len(keep_alive_packet) - offset, 8)
            connection.sendall(chunk_ack[2:])
            connection.sendall(frame(encode_varint(0x1B) + keep_alive_packet[offset:]))

            # A matching reply schedules another heartbeat; invalid replies do not acknowledge it.
            connection.settimeout(18)
            next_keep_alive = read_packet(connection)
            packet_id, offset = decode_varint(next_keep_alive)
            self.assertEqual(packet_id, 0x2B)
            self.assertEqual(len(next_keep_alive) - offset, 8)
            self.assertNotEqual(next_keep_alive, keep_alive_packet)
            connection.sendall(frame(b"\x1b" + keep_alive_packet[1:]))
            # A matching ID with trailing bytes must not acknowledge the heartbeat.
            connection.sendall(frame(b"\x1b" + next_keep_alive[1:] + b"\x00"))

            # Keep sending ordinary Play traffic but never acknowledge the next two heartbeats.
            # The session survives past the former 30-second heartbeat response deadline.
            connection.sendall(frame(b"\x2b"))
            previous = next_keep_alive
            for _ in range(2):
                probe = read_packet(connection)
                self.assertEqual(probe[0], 0x2B)
                self.assertNotEqual(probe, previous)
                previous = probe
                connection.sendall(frame(b"\x2b"))

            # An unfinished packet still has its own 5-second read deadline.
            connection.sendall(b"\x80")
            connection.settimeout(7)
            self.assertEqual(connection.recv(1), b"")

    def test_play_rejects_invalid_teleport_confirmation(self):
        # Each early Play exit must release this UUID before the next login.
        player_uuid = uuid.uuid4().bytes
        for packets in (
            (b"\x00\x02",),  # Wrong teleport ID.
            (b"\x00\x01\x00",),  # Trailing payload byte.
            (b"\x00\x01", b"\x00\x01"),  # Repeated confirmation.
        ):
            with self.subTest(packets=packets), self._connect() as connection:
                self._enter_play(connection, player_uuid=player_uuid)
                for _ in PLAY_INITIALIZATION_PACKET_IDS:
                    read_packet(connection)
                self._read_chunk_batch(connection)
                connection.sendall(b"".join(frame(packet) for packet in packets))
                self.assertEqual(connection.recv(1), b"")

    def test_play_rejects_nonfinite_movement(self):
        with self._connect() as connection:
            self._enter_play(connection)
            for _ in PLAY_INITIALIZATION_PACKET_IDS:
                read_packet(connection)
            self._read_chunk_batch(connection)
            connection.sendall(frame(b"\x00\x01"))
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", float("nan"), 64.0, 0.5, 1)))
            self.assertEqual(connection.recv(1), b"")

    def test_chunk_batches_drop_pending_chunks_outside_new_view(self):
        with self._connect() as connection:
            self._enter_play(connection)
            view_distance = play_view_distance(read_packet(connection))
            for _ in PLAY_INITIALIZATION_PACKET_IDS[1:]:
                read_packet(connection)
            first_batch = self._read_chunk_batch(connection)
            sent = {struct.unpack_from(">ii", packet, 1) for packet in first_batch}

            center_x = 2 * view_distance + 1
            connection.sendall(frame(b"\x00\x01"))
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", center_x * 16.0, 64.0, 0.5, 1)))
            self.assertEqual(read_packet(connection), b"\x5c" + encode_varint(center_x) + b"\x00")
            unloaded = set()
            for _ in sent:
                packet = read_packet(connection)
                self.assertEqual(packet[0], 0x25)
                z, x = struct.unpack(">ii", packet[1:])
                unloaded.add((x, z))
            self.assertEqual(unloaded, sent)

            # Replace an entirely unsent view while the original batch is still awaiting acknowledgment.
            center_x = -center_x
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", center_x * 16.0, 64.0, 0.5, 1)))
            self.assertEqual(read_packet(connection), b"\x5c" + encode_varint(center_x & 0xFFFFFFFF) + b"\x00")

            # The new center is in view, but it is still waiting to be sent.
            packed = pack_block_position(center_x * 16, 63, 0)
            connection.sendall(frame(b"\x28\x00" + packed + b"\x01\x01"))
            self.assertEqual(read_packet(connection), b"\x04\x01")

            connection.settimeout(0.1)
            with self.assertRaises(socket.timeout):
                connection.recv(1, socket.MSG_PEEK)
            connection.settimeout(3)

            # A fractional rate still sends a batch while the next length prefix is incomplete.
            ignored_packet = frame(b"\x7f" + bytes(127))
            connection.sendall(frame(b"\x0a" + struct.pack(">f", 0.05)) + ignored_packet[:1])
            first_new_chunk, = self._read_chunk_batch(connection, 1)
            connection.sendall(ignored_packet[1:])
            center = (center_x, 0)
            self.assertEqual(struct.unpack_from(">ii", first_new_chunk, 1), center)
            received = {center}
            expected = visible_chunks(center, view_distance)
            for start in range(1, len(expected), 9):
                self._acknowledge_chunk_batch(connection, 9.0)
                packets = self._read_chunk_batch(connection, min(9, len(expected) - start))
                received.update(struct.unpack_from(">ii", packet, 1) for packet in packets)
            self.assertEqual(received, expected)

    def test_creative_break_updates_shared_world_and_acknowledges_client(self):
        def load_test_chunk(connection, username, before_teleport=None):
            self._enter_play(connection, username)
            login = read_packet(connection)
            self.assertEqual(login[0], PLAY_INITIALIZATION_PACKET_IDS[0])
            for expected_id in PLAY_INITIALIZATION_PACKET_IDS[1:]:
                self.assertEqual(read_packet(connection)[0], expected_id)
            center = -(2 * play_view_distance(login) + 1)
            block = center * 16 + 15
            first_batch = self._read_chunk_batch(connection)
            if before_teleport:
                before_teleport()
            connection.sendall(frame(b"\x00\x01"))  # Teleport Confirm.
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", block + 0.5, 64.0, block + 0.5, 1)))
            self.assertEqual(read_packet(connection), b"\x5c" + encode_varint(center & 0xFFFFFFFF) * 2)
            for _ in first_batch:
                self.assertEqual(read_packet(connection)[0], 0x25)
            self._acknowledge_chunk_batch(connection, 9.0)
            chunk = self._read_chunk_batch(connection, 9)[0]
            self.assertEqual(struct.unpack_from(">ii", chunk, 1), (center, center))
            return extract_chunk_data(chunk), block

        def check_action(connection, position, status, sequence, expected_state):
            packed = pack_block_position(*position)
            connection.sendall(frame(b"\x28" + encode_varint(status) + packed + b"\x01" + encode_varint(sequence)))
            if expected_state is not None:
                self.assertEqual(read_packet(connection), b"\x08" + packed + encode_varint(expected_state))
            self.assertEqual(read_packet(connection), b"\x04" + encode_varint(sequence))

        def surface_blocks(chunk_data):
            # The first seven sections each encode a single air value and a single biome.
            section = 7 * 6
            count, bits = struct.unpack_from(">HB", chunk_data, section)
            self.assertEqual(bits, 4)
            palette_length, offset = decode_varint(chunk_data, section + 3)
            palette = []
            for _ in range(palette_length):
                state, offset = decode_varint(chunk_data, offset)
                palette.append(state)
            # The final word contains the surface blocks at local Z = 15. X = 15 is the highest nibble.
            word, = struct.unpack_from(">Q", chunk_data, offset + 255 * 8)
            return count, palette[(word >> 60) & 0xF], palette[(word >> 56) & 0xF]

        def expect_no_update(connection):
            connection.settimeout(0.15)
            try:
                with self.assertRaises(socket.timeout):
                    connection.recv(1, socket.MSG_PEEK)
            finally:
                connection.settimeout(3)

        with self._connect() as player, self._connect() as observer, self._connect() as late_observer:
            original, block = load_test_chunk(player, "Builder", lambda: check_action(player, (0, 63, 0), 0, 1, 9))
            self.assertEqual(surface_blocks(original), (768, 9, 9))
            observer_original, _ = load_test_chunk(observer, "Observer")
            self.assertEqual(surface_blocks(observer_original), (768, 9, 9))

            target = (block, 63, block)
            check_action(player, (block - 15, 63, block), 0, 2, 9)  # In view but out of reach.
            check_action(player, (block, 320, block), 0, 3, None)  # Outside world height.
            check_action(player, (0, 63, 0), 0, 4, None)  # Unloaded chunk.
            check_action(player, target, 2, 5, 9)  # Only starting a break removes the block.
            expect_no_update(observer)

            check_action(player, target, 0, 130, 0)
            self.assertEqual(read_packet(observer), b"\x08" + pack_block_position(*target) + b"\x00")
            expect_no_update(observer)  # The observer receives no action acknowledgment.

            check_action(player, target, 0, 131, 0)  # An already empty block does not trigger a broadcast.
            expect_no_update(observer)

            updated, _ = load_test_chunk(late_observer, "LateObserver")
            self.assertEqual(surface_blocks(updated), (767, 0, 9))

            observer.sendall(frame(b"\x1d" + struct.pack(">dddB", 0.5, 64.0, 0.5, 1)))
            self.assertEqual(read_packet(observer), b"\x5c\x00\x00")
            for _ in range(9):
                self.assertEqual(read_packet(observer)[0], 0x25)

            neighbor = (block - 1, 63, block)
            check_action(player, neighbor, 0, 132, 0)
            self.assertEqual(read_packet(late_observer), b"\x08" + pack_block_position(*neighbor) + b"\x00")
            expect_no_update(observer)  # The observer unloaded this chunk before the mutation.

    def test_creative_place_uses_selected_hotbar_slot_and_updates_shared_world(self):
        def load_test_chunks(connection, username):
            self._enter_play(connection, username)
            for _ in PLAY_INITIALIZATION_PACKET_IDS:
                read_packet(connection)
            first_batch = self._read_chunk_batch(connection)
            connection.sendall(frame(b"\x00\x01"))  # Teleport Confirm.
            connection.sendall(frame(b"\x1d" + struct.pack(">dddB", 3279.5, 64.0, 5.5, 1)))
            self.assertEqual(read_packet(connection), b"\x5c" + encode_varint(204) + b"\x00")
            for _ in first_batch:
                self.assertEqual(read_packet(connection)[0], 0x25)
            self._acknowledge_chunk_batch(connection, 9.0)
            chunks = {struct.unpack_from(">ii", packet, 1): packet for packet in self._read_chunk_batch(connection, 9)}
            self.assertIn((204, 0), chunks)
            self.assertIn((205, 0), chunks)
            return chunks[(204, 0)]

        def block_update(position, state):
            return b"\x08" + pack_block_position(*position) + encode_varint(state)

        def use_item(connection, clicked, face, target, state, sequence, hand=0, clicked_state=9):
            payload = (
                b"\x3f" + encode_varint(hand) + pack_block_position(*clicked) + encode_varint(face)
                + struct.pack(">fffBB", 0.5, 0.5, 0.5, 0, 0) + encode_varint(sequence)
            )
            connection.sendall(frame(payload))
            self.assertEqual(read_packet(connection), block_update(clicked, clicked_state))
            self.assertEqual(read_packet(connection), block_update(target, state))
            self.assertEqual(read_packet(connection), b"\x04" + encode_varint(sequence))

        with self._connect() as player, self._connect() as observer:
            load_test_chunks(player, "Builder")
            load_test_chunks(observer, "Observer")

            clicked, target = (3279, 63, 7), (3279, 64, 7)
            dirt = b"\x01\x1c\x00\x00"  # One dirt item is enough for repeated creative placement.
            player.sendall(frame(b"\x37" + struct.pack(">h", 38) + dirt))  # Hotbar index 2.
            use_item(player, clicked, 1, target, 0, 1)
            player.sendall(frame(b"\x34\x00\x02"))
            use_item(player, clicked, 1, target, 0, 2, hand=1)
            use_item(player, (3279, 63, 5), 1, (3279, 64, 5), 0, 3)  # Player collision.
            use_item(player, (3279, 63, 15), 1, (3279, 64, 15), 0, 4)  # Out of reach.
            use_item(player, clicked, 1, target, 10, 5)
            self.assertEqual(read_packet(observer), block_update(target, 10))

            use_item(player, clicked, 5, (3280, 63, 7), 9, 6)  # Adjacent grass cannot be replaced.
            cross_chunk = (3280, 64, 7)
            use_item(player, target, 5, cross_chunk, 10, 7, clicked_state=10)
            self.assertEqual(read_packet(observer), block_update(cross_chunk, 10))

            next_clicked, next_target = (3279, 63, 8), (3279, 64, 8)
            # Another item with a length-prefixed component replaces the tracked dirt.
            player.sendall(frame(b"\x37" + struct.pack(">h", 38) + b"\x01\x01\x01\x00\x01\x01\x40"))
            use_item(player, next_clicked, 1, next_target, 0, 8)
            player.sendall(frame(b"\x37" + struct.pack(">h", 38) + dirt))
            player.sendall(frame(b"\x37" + struct.pack(">h", 38) + b"\x00"))
            use_item(player, next_clicked, 1, next_target, 0, 9)
            use_item(observer, next_clicked, 1, next_target, 0, 1)  # Independent hotbar state.

            grass_block = b"\x01\x1b\x00\x00"  # Item ID 27, block state ID 9.
            player.sendall(frame(b"\x37" + struct.pack(">h", 39) + grass_block))  # Hotbar index 3.
            player.sendall(frame(b"\x34\x00\x03"))
            use_item(player, next_clicked, 1, next_target, 9, 10)
            self.assertEqual(read_packet(observer), block_update(next_target, 9))
            player.sendall(frame(b"\x34\x00\x02"))  # Switch back to the empty slot.
            use_item(player, next_target, 1, (3279, 65, 8), 0, 11)

            # Populate a section with >16 distinct states, including multibyte item and state IDs.
            materials = [(1, 1), (2, 2), (3, 3), (4, 4), (5, 5), (6, 6), (7, 7),
                         (29, 11), (35, 14), (36, 15), (38, 17), (213, 2093), (93, 5108),
                         (541, 6908), (11, 24485), (381, 28957), (59, 118), (628, 14842)]
            placed = {}
            for i, (item_id, state) in enumerate(materials):
                x, z = 3276 + i // 6, 3 + i % 6
                pos = (x, 64, z)
                stack = b"\x01" + encode_varint(item_id) + b"\x00\x00"
                player.sendall(frame(b"\x37\x00\x26" + stack))
                use_item(player, (x, 63, z), 1, pos, state, 12 + i)
                self.assertEqual(read_packet(observer), block_update(pos, state))
                placed[pos] = state

            with self._connect() as late_observer:
                data = extract_chunk_data(load_test_chunks(late_observer, "LateObserver"))
                # Seven uniform air sections, then terrain (3 single-byte palette IDs, 4 bits per block).
                section = 7 * 6 + (2 + 1 + 1 + 3 + 256 * 8 + 2)
                count, bits = struct.unpack_from(">HB", data, section)
                self.assertEqual((count, bits), (len(placed) + 2, 5))
                size, offset = decode_varint(data, section + 3)
                palette = []
                for _ in range(size):
                    state, offset = decode_varint(data, offset)
                    palette.append(state)
                for (x, y, z), expected in placed.items():
                    index = (y % 16) * 256 + z % 16 * 16 + x % 16
                    word, = struct.unpack_from(">Q", data, offset + (index // 12) * 8)
                    self.assertEqual(palette[(word >> (index % 12 * bits)) & 31], expected)

            # Pick red concrete into a free slot; preserve the untracked stack in slot zero.
            red = (3278, 64, 8)
            observer.sendall(frame(b"\x37\x00\x24\x01\x08\x00\x00"))
            pick = frame(b"\x23" + pack_block_position(*red) + b"\x00")
            observer.sendall(pick)
            self.assertEqual(read_packet(observer), b"\x6a\x01\x01" + encode_varint(628) + b"\x00\x00")
            self.assertEqual(read_packet(observer), b"\x67\x01")
            observer.sendall(frame(b"\x34\x00\x00") + pick)
            self.assertEqual(read_packet(observer), b"\x67\x01")  # Reuse the existing stack.
            top = (3278, 65, 8)
            use_item(observer, red, 1, top, 14842, 2, clicked_state=14842)
            self.assertEqual(read_packet(player), block_update(top, 14842))
            observer.sendall(frame(b"\x28\x00" + pack_block_position(*top) + b"\x01\x03"))
            self.assertEqual(read_packet(observer), block_update(top, 0))
            self.assertEqual(read_packet(observer), b"\x04\x03")
            self.assertEqual(read_packet(player), block_update(top, 0))

            observer.settimeout(0.15)
            with self.assertRaises(socket.timeout):
                observer.recv(1, socket.MSG_PEEK)

            # Submit more commands than the deferred queue holds, without waiting for individual ACKs.
            # Each placement succeeds because the preceding break has already cleared the same block.
            burst = bytearray()
            clicked, target = red, top
            place = (
                b"\x3f\x00" + pack_block_position(*clicked) + b"\x01"
                + struct.pack(">fffBB", 0.5, 0.5, 0.5, 0, 0)
            )
            destroy = b"\x28\x00" + pack_block_position(*target) + b"\x01"
            for sequence in range(100, 420, 2):
                burst += frame(place + encode_varint(sequence))
                burst += frame(destroy + encode_varint(sequence + 1))
            observer.settimeout(5)
            observer.sendall(burst)
            for sequence in range(100, 420, 2):
                self.assertEqual(read_packet(observer), block_update(clicked, 14842))
                self.assertEqual(read_packet(observer), block_update(target, 14842))
                self.assertEqual(read_packet(observer), b"\x04" + encode_varint(sequence))
                self.assertEqual(read_packet(observer), block_update(target, 0))
                self.assertEqual(read_packet(observer), b"\x04" + encode_varint(sequence + 1))

    def test_players_spawn_move_and_despawn_in_each_others_view(self):
        def enter_world(connection, name, player_uuid, hotbar_packets=()):
            self._enter_play(connection, name, player_uuid)
            init = [read_packet(connection) for _ in PLAY_INITIALIZATION_PACKET_IDS]
            self.assertEqual([packet[0] for packet in init], PLAY_INITIALIZATION_PACKET_IDS)
            entity_id, = struct.unpack_from(">i", init[0], 1)
            distance = play_view_distance(init[0])
            for expected in hotbar_packets:
                self.assertEqual(read_packet(connection), expected)
            chunks = {struct.unpack_from(">ii", packet, 1) for packet in self._read_chunk_batch(connection)}
            return entity_id, distance, chunks

        def check_main_hand(connection, entity_id, stack):
            self.assertEqual(read_packet(connection), b"\x64" + encode_varint(entity_id) + b"\x00" + stack)

        empty = b"\x00"
        dirt = b"\x01\x1c\x00\x00"
        grass = b"\x01\x1b\x00\x00"

        def check_spawn(connection, entity_id, name, player_uuid, x=0.5, angles=bytes(3), stack=empty):
            self.assertEqual(read_packet(connection), b"\x44\x01\x01" + player_uuid + encode_string(name) + b"\x00")
            self.assertEqual(
                read_packet(connection),
                b"\x01" + encode_varint(entity_id) + player_uuid + encode_varint(155)
                + struct.pack(">ddd", x, 64.0, 0.5) + b"\x00" + angles + b"\x00",
            )
            check_main_hand(connection, entity_id, stack)

        def check_despawn(connection, entity_id, player_uuid):
            self.assertEqual(read_packet(connection), b"\x4b\x01" + encode_varint(entity_id))
            self.assertEqual(read_packet(connection), b"\x43\x01" + player_uuid)

        def expect_no_packet(connection):
            connection.settimeout(0.15)
            try:
                with self.assertRaises(socket.timeout):
                    connection.recv(1, socket.MSG_PEEK)
            finally:
                connection.settimeout(3)

        alex_uuid, steve_uuid = uuid.uuid4().bytes, uuid.uuid4().bytes
        with self._connect() as alex, self._connect() as steve:
            alex_id, distance, _ = enter_world(alex, "Alex", alex_uuid)
            alex.sendall(frame(b"\x00\x01") + frame(b"\x2b"))
            steve_id, _, steve_chunks = enter_world(steve, "Steve", steve_uuid)
            self.assertNotEqual(alex_id, steve_id)

            steve.sendall(frame(b"\x37\x00\x24" + dirt) + frame(b"\x2b"))
            expect_no_packet(alex)  # Player Loaded alone cannot publish before Teleport Confirm.
            expect_no_packet(steve)
            steve.sendall(frame(b"\x00\x01"))
            check_spawn(alex, steve_id, "Steve", steve_uuid, stack=dirt)
            check_spawn(steve, alex_id, "Alex", alex_uuid)

            steve.sendall(frame(b"\x37\x00\x25" + grass))  # Inactive hotbar slot 1.
            expect_no_packet(alex)
            steve.sendall(frame(b"\x34\x00\x01"))
            check_main_hand(alex, steve_id, grass)
            steve.sendall(frame(b"\x37\x00\x25" + dirt))  # Replace item in the selected slot.
            check_main_hand(alex, steve_id, dirt)
            steve.sendall(frame(b"\x34\x00\x00"))  # Slot 0 also contains dirt.
            expect_no_packet(alex)
            steve.sendall(frame(b"\x34\x00\x02"))
            check_main_hand(alex, steve_id, empty)
            expect_no_packet(steve)

            steve.sendall(frame(b"\x1e" + struct.pack(">dddffB", 2.5, 64.0, 0.5, 90.0, 45.0, 1)))
            self.assertEqual(
                read_packet(alex),
                b"\x23" + encode_varint(steve_id) + struct.pack(">ddddddffB", 2.5, 64.0, 0.5, 0, 0, 0, 90.0, 45.0, 1),
            )
            self.assertEqual(read_packet(alex), b"\x51" + encode_varint(steve_id) + b"\x40")
            expect_no_packet(steve)

            far_chunk = distance * 2 + 1
            steve.sendall(frame(b"\x1d" + struct.pack(">dddB", far_chunk * 16 + 0.5, 64.0, 0.5, 1)))
            self.assertEqual(read_packet(steve), b"\x5c" + encode_varint(far_chunk) + b"\x00")
            for _ in steve_chunks:
                self.assertEqual(read_packet(steve)[0], 0x25)
            check_despawn(steve, alex_id, alex_uuid)
            check_despawn(alex, steve_id, steve_uuid)

            steve.sendall(frame(b"\x37\x00\x26" + grass))
            expect_no_packet(alex)
            steve.sendall(frame(b"\x1d" + struct.pack(">dddB", 2.5, 64.0, 0.5, 1)))
            self.assertEqual(read_packet(steve), b"\x5c\x00\x00")
            check_spawn(alex, steve_id, "Steve", steve_uuid, x=2.5, angles=b"\x20\x40\x40", stack=grass)
            expect_no_packet(steve)  # Alex's chunk has not been sent again.
            self._acknowledge_chunk_batch(steve, 9.0)
            chunks = self._read_chunk_batch(steve, 9)
            self.assertEqual(struct.unpack_from(">ii", chunks[0], 1), (0, 0))
            check_spawn(steve, alex_id, "Alex", alex_uuid)

            steve.shutdown(socket.SHUT_WR)
            check_despawn(alex, steve_id, steve_uuid)
            with self._connect() as reconnected:
                hotbar_packets = (b"\x6a\x00" + dirt, b"\x6a\x01" + dirt, b"\x6a\x02" + grass, b"\x67\x02")
                new_id, _, _ = enter_world(reconnected, "Steve", steve_uuid, hotbar_packets)
                self.assertNotEqual(new_id, steve_id)
                reconnected.sendall(frame(b"\x00\x01") + frame(b"\x2b"))
                check_spawn(alex, new_id, "Steve", steve_uuid, x=2.5, angles=b"\x20\x40\x40", stack=grass)
                check_spawn(reconnected, alex_id, "Alex", alex_uuid)

    def test_idle_play_session_releases_uuid_without_waiting_for_heartbeat_timeout(self):
        player_uuid = uuid.uuid4().bytes
        with self._connect() as idle:
            self._enter_play(idle, "IdlePlayer", player_uuid)
            initial_packets = [read_packet(idle) for _ in PLAY_INITIALIZATION_PACKET_IDS]
            distance = play_view_distance(initial_packets[0])
            remaining = (2 * distance + 1) ** 2
            while remaining:
                remaining -= len(self._read_chunk_batch(idle))
                self._acknowledge_chunk_batch(idle, 64.0)

            last_input = time.monotonic()
            idle.settimeout(20)
            self.assertEqual(read_packet(idle)[0], 0x2B)
            while True:
                idle.settimeout(max(0.1, last_input + 34 - time.monotonic()))
                if not idle.recv(1, socket.MSG_PEEK):
                    break
                self.assertEqual(read_packet(idle)[0], 0x2B)
            self.assertGreaterEqual(time.monotonic() - last_input, 28)

            with self._connect() as reconnected:
                self._enter_play(reconnected, "IdlePlayer", player_uuid)
                self.assertEqual(read_packet(reconnected)[0], PLAY_INITIALIZATION_PACKET_IDS[0])

    def test_missing_chunk_batch_acknowledgment_times_out_despite_keep_alive_reply(self):
        with self._connect() as connection:
            self._enter_play(connection)
            for _ in PLAY_INITIALIZATION_PACKET_IDS:
                read_packet(connection)
            self._read_chunk_batch(connection)
            batch_received_at = time.monotonic()

            connection.settimeout(18)
            keep_alive = read_packet(connection)
            self.assertEqual(keep_alive[0], 0x2B)
            self.assertEqual(len(keep_alive), 9)

            # A delayed but valid reply puts the next heartbeat after the chunk deadline.
            time.sleep(4)
            connection.sendall(frame(b"\x1b" + keep_alive[1:]))

            connection.settimeout(max(0.1, batch_received_at + 32 - time.monotonic()))
            self.assertEqual(connection.recv(1), b"")
            self.assertGreaterEqual(time.monotonic() - batch_received_at, 28)

    def test_configuration_rejects_unoffered_known_pack(self):
        username = b"Alex"
        login_start = b"\x00" + encode_varint(len(username)) + username + bytes(16)
        unknown_pack = (
            b"\x07\x01"
            + encode_varint(len(b"minecraft"))
            + b"minecraft"
            + encode_varint(len(b"not_offered"))
            + b"not_offered"
            + encode_varint(len(b"1"))
            + b"1"
        )

        with self._connect() as connection:
            self._login(connection, login_start)
            connection.sendall(frame(b"\x03"))  # Login Acknowledged.
            self._read_configuration_start(connection)
            connection.sendall(frame(unknown_pack))

            try:
                self.assertEqual(connection.recv(1), b"")
            except ConnectionResetError:
                pass

    def test_configuration_rejects_malformed_settings(self):
        username = b"Alex"
        login_start = b"\x00" + encode_varint(len(username)) + username + bytes(16)

        with self._connect() as connection:
            self._login(connection, login_start)
            connection.sendall(frame(b"\x03"))  # Login Acknowledged.
            self._read_configuration_start(connection)
            connection.sendall(frame(b"\x00"))  # Settings packet is missing all fields.

            try:
                self.assertEqual(connection.recv(1), b"")
            except ConnectionResetError:
                pass

    def test_login_rejects_unsupported_protocol(self):
        with self._connect() as connection:
            connection.sendall(make_handshake(self.port, next_state=2, protocol=773))
            self.assertEqual(connection.recv(1), b"")

    def test_login_rejects_invalid_username(self):
        username = b"Not A Username"
        login_start = b"\x00" + encode_varint(len(username)) + username + bytes(16)

        with self._connect() as connection:
            connection.sendall(make_handshake(self.port, next_state=2))
            connection.sendall(raw_frame(login_start))
            self.assertEqual(connection.recv(1), b"")

    def test_server_rejects_malformed_configuration_snapshot(self):
        invalid_snapshot = f"{self.snapshot_directory.name}/invalid.snapshot"
        with open(invalid_snapshot, "wb") as snapshot_file:
            snapshot_file.write(b"not a configuration snapshot")

        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        result = subprocess.run(
            [self.executable, str(port), invalid_snapshot],
            cwd=self.working_directory,
            capture_output=True,
            text=True,
            timeout=3,
        )

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Configuration snapshot", result.stderr)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Expected the server executable and working directory arguments")
    SERVER_EXECUTABLE, SERVER_WORKING_DIRECTORY = sys.argv[1:]
    sys.argv = [sys.argv[0]]
    unittest.main()
