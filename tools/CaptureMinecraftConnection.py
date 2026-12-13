#!/usr/bin/env python3

"""Capture and summarize an unencrypted Minecraft Java connection with tcpdump."""

import argparse
import json
import math
import os
import signal
import struct
import subprocess
import sys
import time
import uuid
import zlib
from collections import deque
from datetime import datetime, timezone

import ExtractConfigurationSnapshot as minecraft


CHUNK_BATCH_RECEIVED = 0x0A  # Play, client -> server
CHUNK_BATCH_FINISHED = 0x0B  # Play, server -> client

STATUS_NAMES = {
    "client": {0x00: "Status Request", 0x01: "Ping"},
    "server": {0x00: "Status Response", 0x01: "Pong"},
}
LOGIN_NAMES = {
    "client": {0x00: "Login Start", 0x01: "Encryption Response", 0x03: "Login Acknowledged"},
    "server": {0x00: "Login Disconnect", 0x01: "Encryption Request", 0x02: "Login Success", 0x03: "Set Compression"},
}
CONFIGURATION_NAMES = {
    "client": {
        0x00: "Client Information",
        0x02: "Custom Payload",
        0x03: "Finish Configuration Acknowledged",
        0x07: "Select Known Packs",
    },
    "server": {
        0x03: "Finish Configuration",
        0x07: "Registry Data",
        0x0C: "Feature Flags",
        0x0D: "Update Tags",
        0x0E: "Select Known Packs",
    },
}
PLAY_NAMES = {
    "client": {
        0x00: "Teleport Confirm",
        CHUNK_BATCH_RECEIVED: "Chunk Batch Received",
        0x0C: "Client Tick End",
        0x1B: "Keep Alive",
        0x1E: "Set Player Position and Rotation",
        0x28: "Player Action",
        0x2B: "Player Loaded",
        0x34: "Set Held Item",
        0x37: "Set Creative Mode Slot",
    },
    "server": {
        CHUNK_BATCH_FINISHED: "Chunk Batch Finished",
        0x0C: "Chunk Batch Start",
        0x26: "Game Event",
        0x2B: "Keep Alive",
        0x2C: "Chunk Data and Light",
        0x30: "Login",
        0x46: "Synchronize Player Position",
        0x5C: "Set Center Chunk",
        0x5F: "Set Default Spawn Position",
    },
}
STATE_NAMES = {1: "Status", 2: "Login", 3: "Transfer"}
MAX_CAPTURE_PACKET_SIZE = 1024 * 1024


def compression_threshold(payload):
    _, offset = minecraft.decode_varint(payload, 0)
    threshold, offset = minecraft.decode_varint(payload, offset)
    if offset != len(payload):
        raise ValueError("trailing data in Set Compression")
    return threshold if threshold < 2**31 else threshold - 2**32


def decode_compressed_frames(packets, start, threshold):
    # The frame parser read Data Length in place of the packet ID. Recover the
    # actual ID without changing the timestamp of the last byte on the wire.
    for index in range(start, len(packets)):
        timestamp, record, _, body = packets[index]
        size, offset = minecraft.decode_varint(body, 0)
        payload = body[offset:]
        if size:
            if not threshold <= size <= MAX_CAPTURE_PACKET_SIZE:
                raise ValueError(f"invalid uncompressed packet length: {size}")
            stream = zlib.decompressobj()
            payload = stream.decompress(payload, size + 1)
            if not stream.eof or stream.unused_data or len(payload) != size:
                raise ValueError("invalid compressed packet")
        elif len(payload) > MAX_CAPTURE_PACKET_SIZE:
            raise ValueError("oversized uncompressed packet")
        packet_id, _ = minecraft.decode_varint(payload, 0)
        packets[index] = (timestamp, record, packet_id, payload)


def decode_boolean(payload, offset):
    if offset >= len(payload):
        raise ValueError("truncated boolean")
    value = payload[offset]
    if value not in (0, 1):
        raise ValueError("invalid boolean")
    return bool(value), offset + 1


def decode_chunk_batch_rate(payload, offset):
    if len(payload) - offset != 4:
        raise ValueError("invalid Chunk Batch Received payload length")
    rate, = struct.unpack_from(">f", payload, offset)
    if not math.isfinite(rate) or rate <= 0:
        raise ValueError(f"invalid desired chunks per tick: {rate}")
    return rate


def decode_chunk_batch_size(payload, offset):
    size, offset = minecraft.decode_varint(payload, offset)
    if offset != len(payload):
        raise ValueError("trailing data in Chunk Batch Finished")
    return size


def decode_packet_fields(payload, packet_id, direction, state):
    try:
        _, offset = minecraft.decode_varint(payload, 0)

        if state == "Handshake" and direction == "client" and packet_id == 0:
            protocol, offset = minecraft.decode_varint(payload, offset)
            address, offset = minecraft.decode_string(payload, offset, maximum_length=255)
            if offset + 2 > len(payload):
                raise ValueError("truncated handshake port")
            port = int.from_bytes(payload[offset : offset + 2], "big")
            offset += 2
            next_state, offset = minecraft.decode_varint(payload, offset)
            if offset != len(payload):
                raise ValueError("trailing data in handshake")
            state_name = STATE_NAMES.get(next_state, str(next_state))
            return [
                f"protocol={protocol}",
                f"server_address={address!r}",
                f"server_port={port}",
                f"next_state={state_name}",
            ]

        if state == "Status" and direction == "server" and packet_id == 0:
            status, offset = minecraft.decode_string(payload, offset, maximum_length=MAX_CAPTURE_PACKET_SIZE)
            if offset != len(payload):
                raise ValueError("trailing data in status response")
            status_data = json.loads(status)
            favicon = status_data.pop("favicon", None)
            return [
                f"status_json={json.dumps(status_data, ensure_ascii=False, separators=(',', ':'))!r}",
                f"favicon_present={favicon is not None}",
            ]

        if state == "Status" and packet_id == 1:
            if len(payload) - offset != 8:
                raise ValueError("invalid Ping/Pong payload length")
            value = int.from_bytes(payload[offset:], "big", signed=True)
            return [f"payload={value}"]

        if state == "Login" and direction == "server" and packet_id == 0:
            disconnect, offset = minecraft.decode_string(payload, offset, maximum_length=MAX_CAPTURE_PACKET_SIZE)
            if offset != len(payload):
                raise ValueError("trailing data in Login Disconnect")
            return [f"disconnect_json={disconnect!r}"]

        if state == "Login" and direction == "client" and packet_id == 0:
            username, offset = minecraft.decode_string(payload, offset, maximum_length=16)
            if len(payload) - offset != 16:
                raise ValueError("Login Start must contain a 16-byte UUID")
            player_uuid = uuid.UUID(bytes=payload[offset:])
            return [f"username={username!r}", f"uuid={str(player_uuid)!r}"]

        if state == "Login" and direction == "server" and packet_id == 3:
            return [f"threshold={compression_threshold(payload)}"]

        if state == "Login" and direction == "server" and packet_id == 2:
            if len(payload) - offset < 16:
                raise ValueError("truncated Login Success UUID")
            player_uuid = uuid.UUID(bytes=payload[offset : offset + 16])
            offset += 16
            username, offset = minecraft.decode_string(payload, offset, maximum_length=16)
            property_count, offset = minecraft.decode_varint(payload, offset)
            property_names = []
            for _ in range(property_count):
                property_name, offset = minecraft.decode_string(payload, offset)
                _, offset = minecraft.decode_string(payload, offset, maximum_length=MAX_CAPTURE_PACKET_SIZE)
                has_signature, offset = decode_boolean(payload, offset)
                if has_signature:
                    _, offset = minecraft.decode_string(payload, offset, maximum_length=MAX_CAPTURE_PACKET_SIZE)
                property_names.append(property_name)
            if offset != len(payload):
                raise ValueError("trailing data in Login Success")
            return [
                f"uuid={str(player_uuid)!r}",
                f"username={username!r}",
                f"profile_properties={property_count}",
                f"profile_property_names={property_names!r}",
            ]

        if state == "Configuration" and direction == "client" and packet_id == 0:
            locale, offset = minecraft.decode_string(payload, offset, maximum_length=16)
            if offset >= len(payload):
                raise ValueError("truncated Client Information view distance")
            view_distance = int.from_bytes(payload[offset : offset + 1], "big", signed=True)
            offset += 1

            chat_mode, offset = minecraft.decode_varint(payload, offset)
            if chat_mode not in (0, 1, 2):
                raise ValueError("invalid Client Information chat mode")
            chat_colors, offset = decode_boolean(payload, offset)
            if offset >= len(payload):
                raise ValueError("truncated Client Information skin parts")
            displayed_skin_parts = payload[offset]
            offset += 1

            main_hand, offset = minecraft.decode_varint(payload, offset)
            if main_hand not in (0, 1):
                raise ValueError("invalid Client Information main hand")
            text_filtering, offset = decode_boolean(payload, offset)
            allow_server_listings, offset = decode_boolean(payload, offset)
            particle_status, offset = minecraft.decode_varint(payload, offset)
            if particle_status not in (0, 1, 2):
                raise ValueError("invalid Client Information particle status")
            if offset != len(payload):
                raise ValueError("trailing data in Client Information")

            chat_modes = {0: "enabled", 1: "commands_only", 2: "hidden"}
            main_hands = {0: "left", 1: "right"}
            particle_statuses = {0: "all", 1: "decreased", 2: "minimal"}
            return [
                f"locale={locale!r}",
                f"view_distance={view_distance}",
                f"chat_mode={chat_modes[chat_mode]!r}",
                f"chat_colors={chat_colors}",
                f"displayed_skin_parts=0x{displayed_skin_parts:02x}",
                f"main_hand={main_hands[main_hand]!r}",
                f"text_filtering={text_filtering}",
                f"allow_server_listings={allow_server_listings}",
                f"particle_status={particle_statuses[particle_status]!r}",
            ]

        if state == "Configuration" and direction == "client" and packet_id == 2:
            channel, offset = minecraft.decode_string(payload, offset)
            fields = [f"channel={channel!r}"]
            if channel == "minecraft:brand":
                brand, offset = minecraft.decode_string(payload, offset, maximum_length=256)
                if offset != len(payload):
                    raise ValueError("trailing data in brand payload")
                fields.append(f"brand={brand!r}")
            else:
                fields.append(f"payload_bytes={len(payload) - offset}")
            return fields

        if state == "Configuration" and direction == "server" and packet_id == 0x0C:
            count, offset = minecraft.decode_varint(payload, offset)
            if count > 256:
                raise ValueError("too many feature flags")
            features = []
            for _ in range(count):
                feature, offset = minecraft.decode_string(payload, offset)
                features.append(feature)
            if offset != len(payload):
                raise ValueError("trailing data in Feature Flags")
            return [f"feature_count={count}", f"features={features!r}"]

        known_packs_packet = (direction == "server" and packet_id == 0x0E) or (
            direction == "client" and packet_id == 0x07
        )
        if state == "Configuration" and known_packs_packet:
            count, offset = minecraft.decode_varint(payload, offset)
            if count > 256:
                raise ValueError("too many known packs")
            packs = []
            for _ in range(count):
                namespace, offset = minecraft.decode_string(payload, offset)
                name, offset = minecraft.decode_string(payload, offset)
                version, offset = minecraft.decode_string(payload, offset)
                packs.append((namespace, name, version))
            if offset != len(payload):
                raise ValueError("trailing data in Select Known Packs")
            return [f"known_packs_count={count}", f"known_packs={packs!r}"]

        if state == "Configuration" and direction == "server" and packet_id == 0x07:
            registry, offset = minecraft.decode_string(payload, offset)
            entry_count, _ = minecraft.decode_varint(payload, offset)
            return [f"registry={registry!r}", f"entry_count={entry_count}"]

        if state == "Play":
            if direction == "client" and packet_id == 0x28:
                action, offset = minecraft.decode_varint(payload, offset)
                # Packed block position (8 bytes) and block face precede the sequence.
                sequence, offset = minecraft.decode_varint(payload, offset + 9)
                if offset != len(payload):
                    raise ValueError("trailing data in Player Action")
                name = {3: "drop_stack", 4: "drop_one"}.get(action, str(action))
                return [f"action={name}", f"sequence={sequence}"]

            if direction == "client" and packet_id in (0x34, 0x37):
                if len(payload) - offset < 2:
                    raise ValueError("truncated slot")
                slot, = struct.unpack_from(">h", payload, offset)
                offset += 2
                fields = [f"slot={slot}"]
                if packet_id == 0x34:
                    if offset != len(payload):
                        raise ValueError("trailing data in Set Held Item")
                    return fields
                count, offset = minecraft.decode_varint(payload, offset)
                fields.append(f"count={count}")
                if count:
                    item, offset = minecraft.decode_varint(payload, offset)
                    fields.append(f"item_id={item}")
                return fields

            if direction == "client" and packet_id == 0x00:
                teleport_id, offset = minecraft.decode_varint(payload, offset)
                if offset != len(payload):
                    raise ValueError("trailing data in Teleport Confirm")
                return [f"teleport_id={teleport_id}"]

            if direction == "client" and packet_id == CHUNK_BATCH_RECEIVED:
                rate = decode_chunk_batch_rate(payload, offset)
                return [f"desired_chunks_per_tick={rate}"]

            if direction == "client" and packet_id == 0x0C:
                if offset != len(payload):
                    raise ValueError("trailing data in Client Tick End")
                return []

            if direction == "client" and packet_id == 0x1B:
                if len(payload) - offset != 8:
                    raise ValueError("invalid serverbound Keep Alive payload length")
                keep_alive_id = struct.unpack_from(">q", payload, offset)[0]
                return [f"keep_alive_id={keep_alive_id}"]

            if direction == "client" and packet_id == 0x1E:
                if len(payload) - offset != 33:
                    raise ValueError("invalid player position and rotation payload length")
                x, y, z, yaw, pitch = struct.unpack_from(">dddff", payload, offset)
                on_ground, offset = decode_boolean(payload, offset + 32)
                return [
                    f"x={x}",
                    f"y={y}",
                    f"z={z}",
                    f"yaw={yaw}",
                    f"pitch={pitch}",
                    f"on_ground={on_ground}",
                ]

            if direction == "client" and packet_id == 0x2B:
                if offset != len(payload):
                    raise ValueError("trailing data in Player Loaded")
                return []

            if direction == "server" and packet_id == CHUNK_BATCH_FINISHED:
                return [f"batch_size={decode_chunk_batch_size(payload, offset)}"]

            if direction == "server" and packet_id == 0x0C:
                if offset != len(payload):
                    raise ValueError("trailing data in Chunk Batch Start")
                return []

            if direction == "server" and packet_id == 0x26:
                if len(payload) - offset != 5:
                    raise ValueError("invalid Game Event payload length")
                event_id, value = struct.unpack_from(">Bf", payload, offset)
                fields = [f"event_id={event_id}", f"value={value}"]
                if event_id == 13:
                    fields.append("event='Start Waiting for Level Chunks'")
                return fields

            if direction == "server" and packet_id == 0x2B:
                if len(payload) - offset != 8:
                    raise ValueError("invalid clientbound Keep Alive payload length")
                keep_alive_id = struct.unpack_from(">q", payload, offset)[0]
                return [f"keep_alive_id={keep_alive_id}"]

            if direction == "server" and packet_id == 0x2C:
                if len(payload) - offset < 8:
                    raise ValueError("truncated Chunk Data coordinates")
                chunk_x, chunk_z = struct.unpack_from(">ii", payload, offset)
                return [f"chunk_x={chunk_x}", f"chunk_z={chunk_z}"]

            if direction == "server" and packet_id == 0x30:
                if len(payload) - offset < 4:
                    raise ValueError("truncated Play Login entity ID")
                entity_id = struct.unpack_from(">i", payload, offset)[0]
                return [f"entity_id={entity_id}"]

            if direction == "server" and packet_id == 0x46:
                teleport_id, offset = minecraft.decode_varint(payload, offset)
                if len(payload) - offset != 60:
                    raise ValueError("invalid Synchronize Player Position payload length")
                x, y, z, velocity_x, velocity_y, velocity_z, yaw, pitch, flags = struct.unpack_from(
                    ">6d2fI", payload, offset
                )
                return [
                    f"teleport_id={teleport_id}",
                    f"x={x}",
                    f"y={y}",
                    f"z={z}",
                    f"velocity=({velocity_x}, {velocity_y}, {velocity_z})",
                    f"yaw={yaw}",
                    f"pitch={pitch}",
                    f"relative_flags=0x{flags:08x}",
                ]

            if direction == "server" and packet_id == 0x5C:
                chunk_x, offset = minecraft.decode_varint(payload, offset)
                chunk_z, offset = minecraft.decode_varint(payload, offset)
                if offset != len(payload):
                    raise ValueError("trailing data in Set Center Chunk")
                return [f"chunk_x={chunk_x}", f"chunk_z={chunk_z}"]

            if direction == "server" and packet_id == 0x5F:
                dimension, offset = minecraft.decode_string(payload, offset)
                if len(payload) - offset != 16:
                    raise ValueError("invalid Set Default Spawn Position payload length")
                packed_position = struct.unpack_from(">q", payload, offset)[0]
                yaw, pitch = struct.unpack_from(">ff", payload, offset + 8)

                x = (packed_position >> 38) & 0x3FFFFFF
                z = (packed_position >> 12) & 0x3FFFFFF
                y = packed_position & 0xFFF
                if x & (1 << 25):
                    x -= 1 << 26
                if z & (1 << 25):
                    z -= 1 << 26
                if y & (1 << 11):
                    y -= 1 << 12
                return [
                    f"dimension={dimension!r}",
                    f"block_position=({x}, {y}, {z})",
                    f"yaw={yaw}",
                    f"pitch={pitch}",
                ]

    except (ValueError, UnicodeDecodeError) as error:
        return [f"field_decode_error={str(error)!r}"]

    return []


def format_payload_hex(payload):
    preview = payload[:32].hex(" ")
    if len(payload) > 32:
        preview += " ..."
    return [f"    payload_hex: {preview}"]


def format_timestamp(timestamp_ns):
    seconds, nanoseconds = divmod(timestamp_ns, 1_000_000_000)
    timestamp = datetime.fromtimestamp(seconds, tz=timezone.utc)
    return f"{timestamp:%Y-%m-%dT%H:%M:%S}.{nanoseconds:09d}Z"


def describe_packets(packets, direction, next_state, handshake, play_start_order=None):
    if next_state == 1:
        state = "Status"
    elif next_state == 2:
        state = "Login"
    else:
        state = "Unknown"

    login_started = False
    login_acknowledged = False
    events = []

    for index, (timestamp_ns, record_index, packet_id, payload) in enumerate(packets):
        packet_lines = []
        if direction == "client" and index == 0 and packet_id == 0:
            timestamp = format_timestamp(timestamp_ns)
            if handshake is None:
                packet_lines.append(f"  [{timestamp}] C->S Handshake: malformed, bytes={len(payload)}")
            else:
                protocol, handshake_state = handshake
                state_name = STATE_NAMES.get(handshake_state, str(handshake_state))
                packet_lines.append(
                    f"  [{timestamp}] C->S Handshake: protocol={protocol}, "
                    f"next_state={state_name}, bytes={len(payload)}"
                )
            fields = decode_packet_fields(payload, packet_id, direction, "Handshake")
            if fields:
                packet_lines.append(f"    fields: {', '.join(fields)}")
            packet_lines.extend(format_payload_hex(payload))
            events.append((timestamp_ns, record_index, packet_lines))
            continue

        if (
            direction == "client"
            and state == "Configuration"
            and play_start_order is not None
            and (timestamp_ns, record_index) > play_start_order
        ):
            state = "Play"

        packet_state = state
        if state == "Login" and direction == "client":
            if packet_id == 0 and not login_started:
                name = "Login Start"
                login_started = True
            elif packet_id == 0x03 and login_started and not login_acknowledged:
                name = "Login Acknowledged"
                login_acknowledged = True
                state = "Configuration"
            elif login_acknowledged:
                state = "Configuration"
                name = CONFIGURATION_NAMES[direction].get(packet_id, "Unknown")
            else:
                name = LOGIN_NAMES[direction].get(packet_id, "Unknown")
        elif state == "Login" and direction == "server":
            if packet_id == 0x0C:
                state = "Configuration"
                packet_state = "Configuration"
                name = CONFIGURATION_NAMES[direction][packet_id]
            else:
                name = LOGIN_NAMES[direction].get(packet_id, "Unknown")
        elif state == "Configuration" and direction == "server" and packet_id == 0x30:
            packet_state = "Play"
            state = "Play"
            name = PLAY_NAMES[direction][packet_id]
        elif state == "Status":
            name = STATUS_NAMES[direction].get(packet_id, "Unknown")
        elif state == "Configuration":
            name = CONFIGURATION_NAMES[direction].get(packet_id, "Unknown")
        elif state == "Play":
            name = PLAY_NAMES[direction].get(packet_id, "Unknown")
        else:
            name = "Unknown"

        packet_lines.append(
            f"  [{format_timestamp(timestamp_ns)}] "
            f"{('C->S' if direction == 'client' else 'S->C')} {packet_state}: "
            f"{name} (id=0x{packet_id:02x}, bytes={len(payload)})"
        )
        fields = decode_packet_fields(payload, packet_id, direction, packet_state)
        if fields:
            packet_lines.append(f"    fields: {', '.join(fields)}")
        packet_lines.extend(format_payload_hex(payload))
        events.append((timestamp_ns, record_index, packet_lines))

    compacted_events = []
    tick_end_events = []

    def flush_tick_end_events():
        if not tick_end_events:
            return
        if len(tick_end_events) == 1:
            compacted_events.append(tick_end_events[0])
        else:
            first_timestamp, _, _ = tick_end_events[0]
            last_timestamp, record_index, _ = tick_end_events[-1]
            compacted_events.append(
                (
                    last_timestamp,
                    record_index,
                    [
                        f"  [{format_timestamp(last_timestamp)}] C->S Play: Client Tick End "
                        f"(id=0x0c, count={len(tick_end_events)}, "
                        f"first_seen={format_timestamp(first_timestamp)}, "
                        f"last_seen={format_timestamp(last_timestamp)})"
                    ],
                )
            )
        tick_end_events.clear()

    for event in sorted(events, key=lambda item: (item[0], item[1])):
        is_client_tick_end = (
            direction == "client"
            and len(event[2]) > 0
            and "C->S Play: Client Tick End (id=0x0c" in event[2][0]
        )
        if is_client_tick_end:
            tick_end_events.append(event)
            continue
        flush_tick_end_events()
        compacted_events.append(event)
    flush_tick_end_events()
    return compacted_events


def describe_chunk_batch_feedback(client_packets, server_packets, play_start_order):
    events = [packet for packet in server_packets if packet[2] == CHUNK_BATCH_FINISHED]
    events.extend(packet for packet in client_packets if packet[2] == CHUNK_BATCH_RECEIVED)

    pending = deque()
    lines = []
    for timestamp_ns, record_index, packet_id, payload in sorted(events, key=lambda packet: packet[:2]):
        if (timestamp_ns, record_index) <= play_start_order:
            continue
        _, offset = minecraft.decode_varint(payload, 0)
        if packet_id == CHUNK_BATCH_FINISHED:
            try:
                size = decode_chunk_batch_size(payload, offset)
            except ValueError:
                size = None  # Preserve the batch's place in the queue.
            pending.append((timestamp_ns, size))
            continue

        # The acknowledgment carries a rate but no batch ID. Match in send order.
        finished = pending.popleft() if pending else None
        try:
            rate = decode_chunk_batch_rate(payload, offset)
        except ValueError:
            continue  # The packet timeline reports the decoding error.

        line = f"    [{format_timestamp(timestamp_ns)}] desired_chunks_per_tick={rate}"
        if finished is None:
            line += " batch_size=unknown finish_to_ack_ms=unknown"
        else:
            finished_ns, size = finished
            delay_ms = (timestamp_ns - finished_ns) / 1_000_000
            line += f" batch_size={size if size is not None else 'unknown'} finish_to_ack_ms={delay_ms:.3f}"
        lines.append(line)

    return lines


def analyze_capture(capture_path, port):
    with open(capture_path, "rb") as capture_file:
        flows = minecraft.parse_pcap(capture_file.read(), include_timestamps=True)

    if not flows:
        raise ValueError(
            f"no TCP payload captured on port {port}; confirm the client connected "
            "while capturing and that the interface and port are correct"
        )

    connections = []
    lines = []
    for (client, server), client_segments in flows.items():
        if server[1] != port or client[1] == port:
            continue
        server_segments = flows.get((server, client), [])
        try:
            client_packets = minecraft.parse_frames_with_timestamps(client_segments)
            server_packets = minecraft.parse_frames_with_timestamps(server_segments)
            handshake = minecraft.get_handshake_state([(pid, data) for _, _, pid, data in client_packets[:1]])
            # This server's offline login has only Handshake + Login Start on
            # the client side before the server sends Set Compression.
            if handshake == (774, 2) and server_packets and server_packets[0][2] == 0x03:
                threshold = compression_threshold(server_packets[0][3])
                if threshold >= 0:
                    decode_compressed_frames(server_packets, 1, threshold)
                    decode_compressed_frames(client_packets, 2, threshold)
        except (ValueError, zlib.error) as error:
            lines.append(f"Could not decode {client[0]}:{client[1]} -> {server[0]}:{server[1]}: {error}")
            lines.append("The capture may be incomplete, encrypted, or malformed.")
            continue

        play_start_order = next(
            (
                (timestamp_ns, record_index)
                for timestamp_ns, record_index, packet_id, _ in server_packets
                if packet_id == 0x30
            ),
            None,
        )
        connections.append((client, server, client_packets, server_packets, handshake, play_start_order))

    if not connections:
        details = "\n".join(lines)
        message = f"no decodable Minecraft handshake found on TCP port {port}"
        if details:
            message += f"\n{details}"
        raise ValueError(message)

    for number, (client, server, client_packets, server_packets, handshake, play_start_order) in enumerate(
        connections, 1
    ):
        lines.append(f"\nConnection {number}: {client[0]}:{client[1]} -> {server[0]}:{server[1]}")
        if handshake is None:
            next_state = None
            lines.append("  No valid Minecraft handshake found.")
        else:
            protocol, next_state = handshake
            lines.append(f"  Protocol version: {protocol}")
        if handshake == (774, 2) and play_start_order is not None:
            lines.append("  Chunk batch feedback (chunks per tick):")
            feedback = describe_chunk_batch_feedback(client_packets, server_packets, play_start_order)
            lines.extend(feedback or ["    No valid Chunk Batch Received packets captured."])
        packet_events = describe_packets(client_packets, "client", next_state, handshake, play_start_order)
        packet_events.extend(describe_packets(server_packets, "server", next_state, handshake, play_start_order))
        for _, _, packet_lines in sorted(packet_events, key=lambda event: (event[0], event[1])):
            lines.extend(packet_lines)
    return "\n".join(lines) + "\n"


def stop_capture(process):
    if process.poll() is None:
        process.send_signal(signal.SIGINT)
    try:
        _, error_output = process.communicate(timeout=10)
    except subprocess.TimeoutExpired:
        process.terminate()
        _, error_output = process.communicate()
        raise RuntimeError("tcpdump did not stop cleanly; sent terminate signal")
    if process.returncode not in (0, 130, -signal.SIGINT):
        raise RuntimeError(error_output.strip() or f"tcpdump exited with status {process.returncode}")


def capture(interface, port, output_path, duration):
    command = [
        "tcpdump",
        "-i",
        interface,
        "-nn",
        "-s",
        "0",
        "-U",
        "-w",
        output_path,
        f"tcp port {port}",
    ]
    try:
        process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    except OSError as error:
        raise RuntimeError(f"could not start tcpdump: {error}") from error

    try:
        time.sleep(0.3)
        if process.poll() is not None:
            raise RuntimeError("tcpdump stopped before capture began")

        print(f"Capturing TCP port {port} on {interface}. Connect the Minecraft client now.")
        print("Press Ctrl+C to stop early.")
        if duration > 0:
            deadline = time.monotonic() + duration
            while time.monotonic() < deadline and process.poll() is None:
                time.sleep(min(0.2, deadline - time.monotonic()))
        else:
            while process.poll() is None:
                time.sleep(0.2)
    except KeyboardInterrupt:
        print("\nStopping capture...")
    finally:
        stop_capture(process)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--interface", default="lo", help="network interface to capture (default: lo)")
    parser.add_argument("--port", type=int, default=25565, help="Minecraft server TCP port (default: 25565)")
    parser.add_argument(
        "--duration",
        type=int,
        default=60,
        help="capture duration in seconds; use 0 to capture until Ctrl+C (default: 60)",
    )
    parser.add_argument("--output", help="pcap output path (default: build/minecraft-capture-TIMESTAMP.pcap)")
    args = parser.parse_args()

    if not 1 <= args.port <= 65535:
        parser.error("--port must be between 1 and 65535")
    if args.duration < 0:
        parser.error("--duration cannot be negative")

    timestamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    output_path = args.output or os.path.join("build", f"minecraft-capture-{timestamp}.pcap")
    report_path = os.path.splitext(output_path)[0] + ".txt"
    if report_path == output_path:
        parser.error("capture output must use a non-.txt extension so the report can be saved beside it")
    if os.path.exists(output_path) or os.path.exists(report_path):
        parser.error(f"capture or report file already exists: {output_path} or {report_path}")
    os.makedirs(os.path.dirname(os.path.abspath(output_path)), exist_ok=True)

    try:
        capture(args.interface, args.port, output_path, args.duration)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        message = str(error)
        print(f"Capture failed: {message}", file=sys.stderr)
        if ("permission" in message.lower()) or ("cap_net_raw" in message.lower()):
            print(
                "On Linux, capture may require elevated tcpdump permissions. "
                "Use interactive sudo, or configure SUDO_ASKPASS before using sudo -A.",
                file=sys.stderr,
            )
        return 1

    print(f"\nCapture saved to: {output_path}")
    try:
        report = analyze_capture(output_path, args.port)
        result = 0
    except (OSError, ValueError) as error:
        report = f"Analysis failed: {error}\n"
        result = 1

    report_header = (
        f"Capture: {output_path}\nInterface: {args.interface}\nPort: {args.port}\n"
        "Packet timestamps: UTC, when the complete Minecraft frame was captured.\n\n"
    )
    report = report_header + report
    try:
        with open(report_path, "x", encoding="utf-8") as report_file:
            report_file.write(report)
    except OSError as error:
        print(f"Could not save report to {report_path}: {error}", file=sys.stderr)
        return 1

    print(report, end="")
    print(f"Report saved to: {report_path}")
    return result


if __name__ == "__main__":
    raise SystemExit(main())
