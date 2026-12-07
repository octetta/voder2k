#!/usr/bin/env python3
"""
vt_ws_bridge.py - Zero-dependency WebSocket <-> SRR bridge for Voder2k.

Forwards Voder2k binary frames from the browser (ws://localhost:4002/ws) to:
  - mode 0: Local C vt_emu over SRR UDP (127.0.0.1:8889)
  - mode 1: Real Parallax Propeller P1 over SRR Serial COBS (/dev/ttyUSB0 @ 115200)

Usage:
  python3 bridge/vt_ws_bridge.py [--serial /dev/ttyUSB0] [--baud 115200] [--udp-port 8889] [--ws-port 4002]
"""

import argparse
import asyncio
import base64
import hashlib
import os
import socket
import struct
import termios

WS_MAGIC = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
SRR_MAGIC = 0x53525231
SRR_VERSION = 1
SRR_MSG_PULSE = 5
SVC_VOCALTRACT = 0x0051
OP_VT_GO = 0x0001


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def cobs_encode(data: bytes) -> bytes:
    out = bytearray([0])
    code_idx = 0
    code = 1
    for b in data:
        if b == 0:
            out[code_idx] = code
            code_idx = len(out)
            out.append(0)
            code = 1
        else:
            out.append(b)
            code += 1
            if code == 0xFF:
                out[code_idx] = code
                code_idx = len(out)
                out.append(0)
                code = 1
    out[code_idx] = code
    out.append(0)
    return bytes(out)


def pack_srr_pulse(svc: int, op: int, tid: int, payload: bytes) -> bytes:
    hdr = struct.pack(
        "<IHHHHHHIQI",
        SRR_MAGIC,
        SRR_VERSION,
        SRR_MSG_PULSE,
        0,
        svc,
        op,
        0,
        0,
        tid,
        len(payload),
    )
    raw = hdr + payload
    crc = crc16_ccitt(raw)
    return raw + struct.pack("<H", crc)


def open_serial(port: str, baud: int):
    baud_map = {
        9600: termios.B9600,
        19200: termios.B19200,
        38400: termios.B38400,
        57600: termios.B57600,
        115200: termios.B115200,
    }
    if baud not in baud_map:
        raise ValueError(f"Unsupported baud rate: {baud}")
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0
    attrs[1] = 0
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0
    attrs[4] = baud_map[baud]
    attrs[5] = baud_map[baud]
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


class BridgeState:
    def __init__(self, udp_host: str, udp_port: int, serial_port: str | None, baud: int):
        self.udp_addr = (udp_host, udp_port)
        self.udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.serial_port = serial_port
        self.baud = baud
        self.serial_fd = None
        self.mode = 0  # 0 = C vt_emu (UDP), 1 = Propeller P1 (Serial)
        self.tid = 1

    def ensure_serial(self):
        if self.serial_fd is not None or not self.serial_port:
            return
        try:
            self.serial_fd = open_serial(self.serial_port, self.baud)
            print(f"[bridge] opened P1 serial {self.serial_port} @ {self.baud}")
        except OSError as e:
            print(f"[bridge] serial open failed ({self.serial_port}): {e}")
            self.serial_fd = None

    def set_mode(self, mode: int):
        self.mode = 1 if mode == 1 else 0
        label = "Propeller P1 (UART)" if self.mode == 1 else "C vt_emu (UDP)"
        print(f"[bridge] target -> {label}")
        if self.mode == 1:
            self.ensure_serial()

    def forward_vt_go(self, payload_15: bytes):
        pkt = pack_srr_pulse(SVC_VOCALTRACT, OP_VT_GO, self.tid, payload_15)
        self.tid += 1
        if self.mode == 1:
            if self.serial_fd is None:
                self.ensure_serial()
            if self.serial_fd is not None:
                try:
                    os.write(self.serial_fd, cobs_encode(pkt))
                except OSError as e:
                    print(f"[bridge] serial write error: {e}")
                    os.close(self.serial_fd)
                    self.serial_fd = None
        else:
            self.udp_sock.sendto(pkt, self.udp_addr)


async def read_ws_frame(reader: asyncio.StreamReader):
    hdr = await reader.readexactly(2)
    b1, b2 = hdr[0], hdr[1]
    opcode = b1 & 0x0F
    masked = (b2 & 0x80) != 0
    length = b2 & 0x7F
    if length == 126:
        length = struct.unpack("!H", await reader.readexactly(2))[0]
    elif length == 127:
        length = struct.unpack("!Q", await reader.readexactly(8))[0]
    mask = await reader.readexactly(4) if masked else b"\x00\x00\x00\x00"
    data = bytearray(await reader.readexactly(length))
    if masked:
        for i in range(length):
            data[i] ^= mask[i % 4]
    return opcode, bytes(data)


async def handle_ws_client(reader: asyncio.StreamReader, writer: asyncio.StreamWriter, state: BridgeState):
    peer = writer.get_extra_info("peername")
    try:
        req = await reader.readuntil(b"\r\n\r\n")
        headers = {}
        for line in req.decode("latin1").split("\r\n")[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        key = headers.get("sec-websocket-key")
        if not key:
            writer.write(b"HTTP/1.1 400 Bad Request\r\n\r\n")
            await writer.drain()
            return
        accept = base64.b64encode(hashlib.sha1((key + WS_MAGIC).encode("ascii")).digest()).decode("ascii")
        resp = (
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
        )
        writer.write(resp.encode("ascii"))
        await writer.drain()
        print(f"[bridge] browser connected from {peer}")

        while True:
            opcode, payload = await read_ws_frame(reader)
            if opcode == 0x8:  # close
                break
            elif opcode == 0x9:  # ping
                writer.write(bytes([0x8A, len(payload)]) + payload)
                await writer.drain()
            elif opcode == 0x2 and len(payload) >= 2:  # binary
                if payload[0] == 0x56 and len(payload) >= 16:  # 'V' VT_GO
                    state.forward_vt_go(payload[1:16])
                elif payload[0] == 0x54:  # 'T' target mode
                    state.set_mode(payload[1])
    except (asyncio.IncompleteReadError, ConnectionResetError):
        pass
    finally:
        print(f"[bridge] browser disconnected {peer}")
        writer.close()


async def main_async(args):
    state = BridgeState("127.0.0.1", args.udp_port, args.serial, args.baud)
    server = await asyncio.start_server(
        lambda r, w: handle_ws_client(r, w, state), "127.0.0.1", args.ws_port
    )
    print(f"[bridge] WebSocket listening on ws://127.0.0.1:{args.ws_port}/ws")
    print(f"[bridge] UDP target -> 127.0.0.1:{args.udp_port} (vt_emu)")
    if args.serial:
        print(f"[bridge] Serial P1 target -> {args.serial} @ {args.baud}")
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--ws-port", type=int, default=4002)
    ap.add_argument("--udp-port", type=int, default=8889)
    ap.add_argument("--serial", type=str, default=None, help="e.g. /dev/ttyUSB0")
    ap.add_argument("--baud", type=int, default=115200)
    args = ap.parse_args()
    try:
        asyncio.run(main_async(args))
    except KeyboardInterrupt:
        pass
