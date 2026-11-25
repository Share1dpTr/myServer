#!/usr/bin/env python3

"""Capture and summarize an unencrypted Minecraft Java connection with tcpdump."""

import argparse
import os
import signal
import subprocess
import sys
import time
import uuid
from datetime import datetime, timezone

import ExtractConfigurationSnapshot as minecraft


STATUS_NAMES = {
    "client": {0x00: "Status Request", 0x01: "Ping"},
    "server": {0x00: "Status Response", 0x01: "Pong"},
}
LOGIN_NAMES = {
    "client": {0x00: "Login Start", 0x01: "Encryption Response", 0x03: "Login Acknowledged"},
    "server": {0x00: "Login Disconnect", 0x01: "Encryption Request", 0x02: "Login Success"},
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
STATE_NAMES = {1: "Status", 2: "Login", 3: "Transfer"}
MAX_CAPTURE_PACKET_SIZE = 1024 * 1024


def decode_boolean(payload, offset):
    if offset >= len(payload):
        raise ValueError("truncated boolean")
    value = payload[offset]
    if value not in (0, 1):
        raise ValueError("invalid boolean")
    return bool(value), offset + 1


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
            return [f"status_json={status!r}"]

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


def describe_packets(packets, direction, next_state, handshake):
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
        elif state == "Status":
            name = STATUS_NAMES[direction].get(packet_id, "Unknown")
        elif state == "Configuration":
            name = CONFIGURATION_NAMES[direction].get(packet_id, "Unknown")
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
    return events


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
        except ValueError as error:
            lines.append(f"Could not decode {client[0]}:{client[1]} -> {server[0]}:{server[1]}: {error}")
            lines.append("The capture may be incomplete, encrypted, or compressed.")
            continue

        handshake_packets = [(packet_id, payload) for _, _, packet_id, payload in client_packets]
        handshake = minecraft.get_handshake_state(handshake_packets)
        connections.append((client, server, client_packets, server_packets, handshake))

    if not connections:
        details = "\n".join(lines)
        message = f"no decodable Minecraft handshake found on TCP port {port}"
        if details:
            message += f"\n{details}"
        raise ValueError(message)

    for number, (client, server, client_packets, server_packets, handshake) in enumerate(connections, 1):
        lines.append(f"\nConnection {number}: {client[0]}:{client[1]} -> {server[0]}:{server[1]}")
        if handshake is None:
            next_state = None
            lines.append("  No valid Minecraft handshake found.")
        else:
            protocol, next_state = handshake
            lines.append(f"  Protocol version: {protocol}")
        packet_events = describe_packets(client_packets, "client", next_state, handshake)
        packet_events.extend(describe_packets(server_packets, "server", next_state, handshake))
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
