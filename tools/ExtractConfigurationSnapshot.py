#!/usr/bin/env python3

"""从 pcap 文件中提取未压缩的 Minecraft 774 协议配置数据包。

生成的快照是二进制文件，格式如下（所有整数均为无符号大端序）：

    字节偏移
    0       4 字节   魔数签名："MCFG"
    4       2 字节   快照格式版本（当前为 1）
    6       4 字节   Minecraft 协议版本（当前为 774）
    10      4 字节   紧随其后的数据包记录数量
    14      重复记录 每条记录表示一个完整的未压缩数据包载荷：
            4 字节   数据包载荷长度 N
            N 字节   数据包载荷

数据包载荷包含 VarInt 编码的数据包 ID，不包含外层 TCP/Minecraft 帧长度前缀。
当载荷被完整重建后，服务器可以直接使用 Protocol::SendPacket 挂载这些字节，
而无须在发送时再次解析或重新编码。

数据包记录按 Configuration 阶段的服务器发送顺序保存：

    0                    Feature Flags：
                         [包ID == 0x0c ,数量 ,若干 "minecraft:vanilla" 字段...]。

    1                    Select Known Packs：
                         [包ID==0x0e, 数量, 若干 {namespace, name, version} 字段...]
                         若没有资源包，则载荷中的资源包数量为 0。

    2 ...                一个或多个 Registry Data：
                         包 ID 0x07，每包包含一个以 minecraft: 开头的注册表名称，
                         后面是该注册表中的条目；注册表名称不得重复。

    最后第二个包          Tags：
                         包 ID 0x0d，提供注册表标签内容。

    最后一个包            Finish Configuration：
                         包 ID 0x03，通知客户端服务器已完成 Configuration 阶段。

服务器使用快照前，C++ ConfigurationData::LoadFromFile 会校验：
文件签名、文件大小、快照格式版本、协议版本、数据包数量及长度、
包顺序、包 ID、注册表名称、已知资源包以及尾随数据。
只有全部校验通过，快照中的数据包才会提交到 ConfigurationData 的成员变量；
若任何步骤失败，加载函数会返回 false，并通过 a_Error 描述错误原因。
"""

import argparse
import ipaddress
import os
import socket
import struct
import subprocess
import sys
from collections import defaultdict


PROTOCOL_VERSION = 774
SNAPSHOT_MAGIC = b"MCFG"
SNAPSHOT_FORMAT_VERSION = 1
ETHERNET_LINK_TYPE = 1


def decode_varint(data, offset):
    value = 0
    for index in range(5):
        if offset >= len(data):
            raise ValueError("truncated VarInt")

        byte = data[offset]
        offset += 1
        if index == 4 and byte & 0xF0:
            raise ValueError("VarInt exceeds 32 bits")

        value |= (byte & 0x7F) << (index * 7)
        if not byte & 0x80:
            return value, offset

    raise ValueError("VarInt is too long")


def decode_string(data, offset, maximum_length=32767):
    length, offset = decode_varint(data, offset)
    if length > maximum_length or offset + length > len(data):
        raise ValueError("invalid or truncated protocol string")
    try:
        value = data[offset : offset + length].decode("utf-8")
    except UnicodeDecodeError as error:
        raise ValueError("protocol string is not valid UTF-8") from error
    return value, offset + length


def parse_pcap(data, include_timestamps=False):
    byte_orders = {
        b"\xd4\xc3\xb2\xa1": ("<", 1000),
        b"\xa1\xb2\xc3\xd4": (">", 1000),
        b"\x4d\x3c\xb2\xa1": ("<", 1),
        b"\xa1\xb2\x3c\x4d": (">", 1),
    }
    capture_format = byte_orders.get(data[:4])
    if capture_format is None:
        raise ValueError("tcpdump did not return a classic pcap stream")
    if len(data) < 24:
        raise ValueError("truncated pcap header")

    byte_order, subsecond_multiplier = capture_format
    link_type = struct.unpack_from(byte_order + "I", data, 20)[0]
    if link_type != ETHERNET_LINK_TYPE:
        raise ValueError(f"expected Ethernet capture, got link type {link_type}")

    flows = defaultdict(list)
    offset = 24
    record_index = 0
    while offset + 16 <= len(data):
        seconds, fraction, captured_length, _ = struct.unpack_from(byte_order + "IIII", data, offset)
        offset += 16
        packet = data[offset : offset + captured_length]
        offset += captured_length
        if len(packet) != captured_length:
            raise ValueError("truncated pcap packet")

        tcp_packet = parse_ethernet_ipv4_tcp(packet)
        if tcp_packet is None:
            record_index += 1
            continue
        source, destination, sequence, payload = tcp_packet
        if payload:
            if include_timestamps:
                timestamp_ns = seconds * 1_000_000_000 + fraction * subsecond_multiplier
                flows[(source, destination)].append((sequence, payload, timestamp_ns, record_index))
            else:
                flows[(source, destination)].append((sequence, payload))
        record_index += 1

    if offset != len(data):
        raise ValueError("trailing partial pcap record")
    return flows


def parse_ethernet_ipv4_tcp(packet):
    if len(packet) < 14:
        return None

    ether_type = struct.unpack_from("!H", packet, 12)[0]
    offset = 14
    while ether_type in (0x8100, 0x88A8):
        if len(packet) < offset + 4:
            return None
        ether_type = struct.unpack_from("!H", packet, offset + 2)[0]
        offset += 4
    if ether_type != 0x0800 or len(packet) < offset + 20:
        return None

    ip = packet[offset:]
    header_length = (ip[0] & 0x0F) * 4
    if ip[0] >> 4 != 4 or header_length < 20 or len(ip) < header_length:
        return None
    if ip[9] != socket.IPPROTO_TCP:
        return None

    fragment_flags = struct.unpack_from("!H", ip, 6)[0]
    if fragment_flags & 0x3FFF:
        raise ValueError("fragmented IPv4 packet; capture without IP fragmentation")

    tcp = ip[header_length:]
    if len(tcp) < 20:
        return None
    source_port, destination_port, sequence = struct.unpack_from("!HHI", tcp)
    tcp_header_length = (tcp[12] >> 4) * 4
    if tcp_header_length < 20 or len(tcp) < tcp_header_length:
        return None

    ip_source = ipaddress.IPv4Address(ip[12:16])
    ip_destination = ipaddress.IPv4Address(ip[16:20])
    source = (str(ip_source), source_port)
    destination = (str(ip_destination), destination_port)
    payload = tcp[tcp_header_length:]
    return source, destination, sequence, payload


def reassemble_tcp(segments):
    if not segments:
        return b""

    initial_sequence = segments[0][0]
    ordered = sorted(
        ((sequence - initial_sequence) & 0xFFFFFFFF, payload)
        for sequence, payload in segments
    )
    result = bytearray()
    for packet_offset, payload in ordered:
        if packet_offset > len(result):
            raise ValueError("TCP stream has a gap; recapture the full connection")

        overlap = len(result) - packet_offset
        if overlap:
            existing = result[packet_offset : packet_offset + min(overlap, len(payload))]
            incoming = payload[: len(existing)]
            if existing != incoming:
                raise ValueError("conflicting overlapping TCP segments")
        if overlap < len(payload):
            result.extend(payload[overlap:])
    return bytes(result)


def parse_frames(stream):
    packets = []
    offset = 0
    while offset < len(stream):
        try:
            length, body_offset = decode_varint(stream, offset)
        except ValueError:
            break
        if length == 0:
            raise ValueError("empty Minecraft packet")
        if body_offset + length > len(stream):
            break

        payload = stream[body_offset : body_offset + length]
        packet_id, _ = decode_varint(payload, 0)
        packets.append((packet_id, payload))
        offset = body_offset + length
    return packets


def parse_frames_with_timestamps(segments):
    if not segments:
        return []

    stream = reassemble_tcp([(sequence, payload) for sequence, payload, _, _ in segments])
    initial_sequence = segments[0][0]
    ordered_segments = sorted(
        (
            (
                timestamp_ns,
                record_index,
                (sequence - initial_sequence) & 0xFFFFFFFF,
                ((sequence - initial_sequence) & 0xFFFFFFFF) + len(payload),
            )
            for sequence, payload, timestamp_ns, record_index in segments
        ),
        key=lambda segment: (segment[0], segment[1]),
    )

    packets = []
    offset = 0
    while offset < len(stream):
        try:
            length, body_offset = decode_varint(stream, offset)
        except ValueError:
            break
        if length == 0:
            raise ValueError("empty Minecraft packet")
        frame_end = body_offset + length
        if frame_end > len(stream):
            break

        packet_payload = stream[body_offset:frame_end]
        packet_id, _ = decode_varint(packet_payload, 0)
        timestamp_ns, record_index = _frame_capture_time(ordered_segments, offset, frame_end)
        packets.append((timestamp_ns, record_index, packet_id, packet_payload))
        offset = frame_end
    return packets


def _frame_capture_time(segments, frame_start, frame_end):
    captured_ranges = []
    for timestamp_ns, record_index, segment_start, segment_end in segments:
        start = max(frame_start, segment_start)
        end = min(frame_end, segment_end)
        if start < end:
            captured_ranges.append((timestamp_ns, record_index, start, end))

    coverage = []
    for timestamp_ns, record_index, start, end in captured_ranges:
        coverage.append((start, end))
        coverage.sort()
        covered_until = frame_start
        for covered_start, covered_end in coverage:
            if covered_start > covered_until:
                break
            covered_until = max(covered_until, covered_end)
            if covered_until >= frame_end:
                return timestamp_ns, record_index

    raise ValueError("could not associate a Minecraft frame with its TCP capture timestamps")


def get_handshake_state(client_packets):
    if not client_packets:
        return None
    packet_id, payload = client_packets[0]
    if packet_id != 0:
        return None

    offset = 1
    protocol_version, offset = decode_varint(payload, offset)
    _, offset = decode_string(payload, offset, maximum_length=255)
    if offset + 2 > len(payload):
        return None
    offset += 2  # Server port.
    next_state, offset = decode_varint(payload, offset)
    if offset != len(payload):
        return None
    return protocol_version, next_state


def parse_feature_flags(packet):
    packet_id, offset = decode_varint(packet, 0)
    if packet_id != 0x0C:
        raise ValueError("expected the protocol-774 Feature Flags packet")

    count, offset = decode_varint(packet, offset)
    flags = []
    for _ in range(count):
        feature, offset = decode_string(packet, offset)
        flags.append(feature)
    if offset != len(packet) or "minecraft:vanilla" not in flags:
        raise ValueError("invalid Feature Flags packet")
    return flags


def parse_known_packs(packet):
    packet_id, offset = decode_varint(packet, 0)
    if packet_id != 0x0E:
        raise ValueError("expected the protocol-774 Select Known Packs packet")

    count, offset = decode_varint(packet, offset)
    packs = []
    for _ in range(count):
        namespace, offset = decode_string(packet, offset)
        name, offset = decode_string(packet, offset)
        version, offset = decode_string(packet, offset)
        packs.append((namespace, name, version))
    if offset != len(packet):
        raise ValueError("trailing data in Select Known Packs packet")
    return packs


def parse_registry_header(packet):
    packet_id, offset = decode_varint(packet, 0)
    if packet_id != 0x07:
        raise ValueError("expected a protocol-774 Registry Data packet")

    registry, offset = decode_string(packet, offset)
    entry_count, offset = decode_varint(packet, offset)
    if not registry.startswith("minecraft:") or entry_count == 0:
        raise ValueError("invalid Registry Data header")
    return registry, entry_count


def find_configuration_packets(flows, server_port):
    candidates = []
    for (source, destination), segments in flows.items():
        if destination[1] != server_port or source[1] == server_port:
            continue

        client_stream = reassemble_tcp(segments)
        client_packets = parse_frames(client_stream)
        handshake = get_handshake_state(client_packets)
        if handshake != (PROTOCOL_VERSION, 2):
            continue

        server_segments = flows.get((destination, source), [])
        server_packets = parse_frames(reassemble_tcp(server_segments))
        candidates.append((client_packets, server_packets))

    if len(candidates) != 1:
        raise ValueError(f"expected one protocol-{PROTOCOL_VERSION} login connection, found {len(candidates)}")

    _, server_packets = candidates[0]
    configuration_start = next(
        (
            index
            for index, (packet_id, payload) in enumerate(server_packets)
            if packet_id == 0x0C
            and index + 1 < len(server_packets)
            and server_packets[index + 1][0] == 0x0E
        ),
        None,
    )
    if configuration_start is None:
        raise ValueError("could not find Feature Flags followed by Select Known Packs")

    configuration_packets = []
    for packet_id, payload in server_packets[configuration_start:]:
        configuration_packets.append(payload)
        if packet_id == 0x03:
            break

    if len(configuration_packets) < 5 or configuration_packets[-1] != b"\x03":
        raise ValueError("configuration capture is incomplete; recapture through Finish Configuration")

    parse_feature_flags(configuration_packets[0])
    parse_known_packs(configuration_packets[1])

    index = 2
    registries = []
    while index < len(configuration_packets) and configuration_packets[index][0] == 0x07:
        registries.append(parse_registry_header(configuration_packets[index]))
        index += 1

    if not registries or len({registry for registry, _ in registries}) != len(registries):
        raise ValueError("Registry Data packets are missing or contain duplicate registry identifiers")
    if index != len(configuration_packets) - 2 or configuration_packets[index][0] != 0x0D:
        raise ValueError("expected Tags after Registry Data and before Finish Configuration")
    if configuration_packets[index + 1] != b"\x03":
        raise ValueError("invalid Finish Configuration packet")

    return configuration_packets, registries


def make_snapshot(configuration_packets):
    output = bytearray(SNAPSHOT_MAGIC)
    output.extend(struct.pack(">HI", SNAPSHOT_FORMAT_VERSION, PROTOCOL_VERSION))
    output.extend(struct.pack(">I", len(configuration_packets)))
    for packet in configuration_packets:
        output.extend(struct.pack(">I", len(packet)))
        output.extend(packet)
    return bytes(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", help="pcap/pcapng captured from the local vanilla server")
    parser.add_argument("output", help="output snapshot path")
    parser.add_argument("--port", type=int, default=25565, help="vanilla server TCP port (default: 25565)")
    args = parser.parse_args()

    try:
        result = subprocess.run(
            ["tcpdump", "-n", "-r", args.capture, "-w", "-", f"tcp port {args.port}"],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        flows = parse_pcap(result.stdout)
        packets, registries = find_configuration_packets(flows, args.port)
        snapshot = make_snapshot(packets)
        output_directory = os.path.dirname(os.path.abspath(args.output))
        os.makedirs(output_directory, exist_ok=True)
        with open(args.output, "wb") as snapshot_file:
            snapshot_file.write(snapshot)
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        print(f"Could not extract configuration snapshot: {error}", file=sys.stderr)
        return 1

    print(f"Extracted {len(registries)} registries and {len(packets)} configuration packets.")
    for registry, entry_count in registries:
        print(f"  {registry}: {entry_count} entries")
    print(f"Snapshot: {args.output} ({len(snapshot)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
