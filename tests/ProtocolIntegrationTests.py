#!/usr/bin/env python3

import base64
import json
import socket
import struct
import subprocess
import sys
import time
import unittest


PROTOCOL_VERSION = 774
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


def frame(payload):
    return encode_varint(len(payload)) + payload


def read_exact(connection, size):
    result = bytearray()
    while len(result) < size:
        chunk = connection.recv(size - len(result))
        if not chunk:
            raise AssertionError("Unexpected EOF while reading a packet")
        result.extend(chunk)
    return bytes(result)


def read_packet(connection):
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
    return frame(payload)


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


class ProtocolIntegrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.executable = SERVER_EXECUTABLE
        cls.working_directory = SERVER_WORKING_DIRECTORY
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            cls.port = reservation.getsockname()[1]

        cls.server = subprocess.Popen(
            [cls.executable, str(cls.port)],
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

    @classmethod
    def tearDownClass(cls):
        cls.server.terminate()
        try:
            cls.server.communicate(timeout=3)
        except subprocess.TimeoutExpired:
            cls.server.kill()
            cls.server.communicate()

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
        response = read_packet(connection)
        packet_id, offset = decode_varint(response)
        self.assertEqual(packet_id, 0)
        json_length, offset = decode_varint(response, offset)
        self.assertEqual(offset + json_length, len(response))
        return json.loads(response[offset:].decode("utf-8"))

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

    def test_ping_payload_is_echoed(self):
        timestamp = 0x123456789ABCDEF0
        with self._connect() as connection:
            connection.sendall(make_handshake(self.port, next_state=1))
            connection.sendall(b"\x01\x00")
            self._read_status(connection)

            connection.sendall(b"\x09\x01" + struct.pack(">Q", timestamp))
            self.assertEqual(read_packet(connection), b"\x01" + struct.pack(">Q", timestamp))

    def test_login_and_configuration_complete(self):
        username = b"Alex_123"
        player_uuid = bytes(range(16))
        login_start = b"\x00" + encode_varint(len(username)) + username + player_uuid

        with self._connect() as connection:
            connection.sendall(make_handshake(self.port, next_state=2))
            connection.sendall(frame(login_start))
            response = read_packet(connection)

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

            connection.sendall(b"\x01\x03")
            known_packs = read_packet(connection)
            packet_id, offset = decode_varint(known_packs)
            self.assertEqual(packet_id, 0x0E)
            pack_count, offset = decode_varint(known_packs, offset)
            self.assertEqual(pack_count, 0)
            self.assertEqual(offset, len(known_packs))

            connection.sendall(make_configuration_settings())
            connection.sendall(b"\x02\x07\x00")  # Select Known Packs response with no packs.

            feature_flags = read_packet(connection)
            packet_id, offset = decode_varint(feature_flags)
            self.assertEqual(packet_id, 0x0C)
            flag_count, offset = decode_varint(feature_flags, offset)
            self.assertEqual(flag_count, 1)
            flag_length, offset = decode_varint(feature_flags, offset)
            self.assertEqual(feature_flags[offset : offset + flag_length], b"minecraft:vanilla")
            self.assertEqual(offset + flag_length, len(feature_flags))

            tags = read_packet(connection)
            self.assertEqual(tags, b"\x0D\x00")

            finish_configuration = read_packet(connection)
            self.assertEqual(finish_configuration, b"\x03")
            connection.sendall(b"\x01\x03")  # Finish Configuration acknowledgment.
            self.assertEqual(connection.recv(1), b"")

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
            connection.sendall(make_handshake(self.port, next_state=2))
            connection.sendall(frame(login_start))
            read_packet(connection)  # Login Success.
            connection.sendall(b"\x01\x03")  # Login Acknowledged.
            self.assertEqual(read_packet(connection), b"\x0E\x00")
            connection.sendall(frame(unknown_pack))

            try:
                self.assertEqual(connection.recv(1), b"")
            except ConnectionResetError:
                pass

    def test_configuration_rejects_malformed_settings(self):
        username = b"Alex"
        login_start = b"\x00" + encode_varint(len(username)) + username + bytes(16)

        with self._connect() as connection:
            connection.sendall(make_handshake(self.port, next_state=2))
            connection.sendall(frame(login_start))
            read_packet(connection)  # Login Success.
            connection.sendall(b"\x01\x03")  # Login Acknowledged.
            self.assertEqual(read_packet(connection), b"\x0E\x00")
            connection.sendall(b"\x01\x00")  # Settings packet is missing all fields.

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
            connection.sendall(frame(login_start))
            self.assertEqual(connection.recv(1), b"")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Expected the server executable and working directory arguments")
    SERVER_EXECUTABLE, SERVER_WORKING_DIRECTORY = sys.argv[1:]
    sys.argv = [sys.argv[0]]
    unittest.main()
