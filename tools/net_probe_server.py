#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""(nx2 fork, experimental) The PC side of HEN's network probe (hen/source/net_probe.cpp).

It listens on one address of this PC (the one on the cable to the console, never all of
them) and answers each request of 16 bytes, "NXP1", a size and an offset, with that many
bytes of a fixed pattern from that offset on. The probe checks the bytes and times them.

usage: net_probe_server.py [address [port]]      (192.168.0.67 and 28380 when left out)
"""
import socket
import struct
import sys
import time

PERIOD = 1 << 20
PATTERN = bytes(((i * 0x9E3779B1) >> 24) & 0xFF for i in range(PERIOD))
CHUNK = 1 << 20


def say(text):
    print(time.strftime('%H:%M:%S'), text, flush=True)


def read_exact(conn, size):
    data = b''
    while len(data) < size:
        piece = conn.recv(size - len(data))
        if not piece:
            return None
        data += piece
    return data


def serve(conn):
    """One connection: requests until the console closes it. Returns (requests, bytes)."""
    two = memoryview(PATTERN + PATTERN)
    requests = sent = 0
    while True:
        head = read_exact(conn, 16)
        if head is None:
            return requests, sent
        magic, size, offset = struct.unpack('<4sIQ', head)
        if magic != b'NXP1':
            say('a request that is not the probe\'s: %r; closing' % head)
            return requests, sent
        requests += 1
        left = size
        while left:
            at = offset % PERIOD
            n = min(left, CHUNK, PERIOD)
            conn.sendall(two[at:at + n])
            offset += n
            left -= n
            sent += n


def main():
    address = sys.argv[1] if len(sys.argv) > 1 else '192.168.0.67'
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 28380
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind((address, port))
    listener.listen(4)
    say('listening on %s:%d' % (address, port))
    while True:
        conn, peer = listener.accept()
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        say('connected: %s:%d' % peer)
        start = time.time()
        try:
            requests, sent = serve(conn)
            took = time.time() - start
            say('closed by the console: %d requests, %d bytes (%.1f MiB) in %.1f s'
                % (requests, sent, sent / 1048576, took))
        except OSError as error:
            say('the connection broke: %s' % error)
        finally:
            conn.close()


if __name__ == '__main__':
    main()
