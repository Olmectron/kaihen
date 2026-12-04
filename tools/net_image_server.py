#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""(nx2 fork, experimental) Serves a folder of this PC to a console on the local network,
for a title whose nx2.ini says "image = net:/..." (hen/source/net_client.hpp has the
protocol). The nx2-flow companion does the same from its own window; this is the same
server without one, and what the client's tests run against.

It listens on one address of this PC, the one the console reaches (all of them only when
0.0.0.0 is given), and only reads files under the folder it is given. A console that asks
the network who serves games ("NXN1?" to the same port, UDP) is answered "NXN1!" and the
port, so that nobody has to type this PC's address.

usage: net_image_server.py <folder> [address [port]]     (192.168.0.67, 28380)
"""
import os
import socket
import struct
import sys
import threading
import time

MAGIC = b'NXN1'
OPEN, READ, LIST = 1, 2, 3
BAD_REQUEST, NOT_FOUND, READ_ERROR = 1, 2, 3
MAX_READ = 1 << 20


def say(text):
    print(time.strftime('%H:%M:%S'), text, flush=True)


def part_names(folder):
    """The parts of an image kept as a folder: 00, 01, ... up to the first that is missing."""
    names = []
    while os.path.isfile(os.path.join(folder, '%02d' % len(names))):
        names.append('%02d' % len(names))
    return names


class Image:
    """A file, or a folder of parts read as one file."""

    def __init__(self, path):
        paths = [os.path.join(path, n) for n in part_names(path)] if os.path.isdir(path) else [path]
        if not paths:
            raise FileNotFoundError(path)
        self.files = [open(p, 'rb') for p in paths]
        self.sizes = [os.fstat(f.fileno()).st_size for f in self.files]
        self.size = sum(self.sizes)

    def read(self, offset, size):
        out = bytearray()
        for f, part in zip(self.files, self.sizes):
            if size and offset < part:
                f.seek(offset)
                piece = f.read(min(size, part - offset))
                out += piece
                size -= len(piece)
                offset = 0
            else:
                offset -= min(offset, part)
        return bytes(out)

    def close(self):
        for f in self.files:
            f.close()


def resolve(root, path):
    """The file or folder that a request's path names, or None when it is not under root."""
    try:
        text = path.decode('utf-8')
    except UnicodeDecodeError:
        return None
    if not text.startswith('/'):
        return None
    names = [n for n in text.split('/') if n]
    if any(n in ('.', '..') or '\\' in n or ':' in n or '\0' in n for n in names):
        return None
    full = os.path.realpath(os.path.join(root, *names))
    if full != root and not full.startswith(root + os.sep):
        return None
    return full


def listing(folder):
    lines = []
    for name in sorted(os.listdir(folder)):
        full = os.path.join(folder, name)
        if os.path.isdir(full):
            parts = part_names(full)
            if parts:   # an image in parts reads as a file
                lines.append('F %d %s' % (sum(os.path.getsize(os.path.join(full, p)) for p in parts), name))
            else:
                lines.append('D %s' % name)
        elif os.path.isfile(full):
            lines.append('F %d %s' % (os.path.getsize(full), name))
    return ('\n'.join(lines) + '\n').encode('utf-8') if lines else b''


def read_exact(conn, size):
    data = bytearray()
    while len(data) < size:
        piece = conn.recv(size - len(data))
        if not piece:
            return None
        data += piece
    return bytes(data)


def serve(conn, root, peer):
    image = None
    name = ''
    reads = sent = 0
    start = time.time()

    def reply(status, size=0, data=b''):
        conn.sendall(struct.pack('<4sIQ', MAGIC, status, size) + data)

    try:
        while True:
            head = read_exact(conn, 24)
            if head is None:
                break
            magic, operation, offset, size, _ = struct.unpack('<4sIQII', head)
            if magic != MAGIC:
                say('%s: not a request of this protocol; closing' % peer)
                break
            if operation in (OPEN, LIST):
                path = read_exact(conn, size) if size <= 0x300 else None
                if path is None:
                    break
                full = resolve(root, path)
                if full is None:
                    reply(BAD_REQUEST)
                elif operation == LIST:
                    if os.path.isdir(full):
                        text = listing(full)
                        reply(0, len(text), text)
                    else:
                        reply(NOT_FOUND)
                else:
                    if image:
                        image.close()
                        image = None
                    try:
                        image = Image(full)
                        name = path.decode('utf-8', 'replace')
                        say('%s: opened %s (%d bytes)' % (peer, name, image.size))
                        reply(0, image.size)
                    except OSError:
                        say('%s: no such file: %s' % (peer, path.decode('utf-8', 'replace')))
                        reply(NOT_FOUND)
            elif operation == READ:
                if image is None or size > MAX_READ or offset + size > image.size:
                    reply(BAD_REQUEST)
                    continue
                try:
                    data = image.read(offset, size)
                except OSError:
                    data = b''
                if len(data) != size:
                    reply(READ_ERROR)
                    continue
                reply(0, size, data)
                reads += 1
                sent += size
            else:
                reply(BAD_REQUEST)
    except OSError as error:
        say('%s: the connection broke: %s' % (peer, error))
    finally:
        if image:
            image.close()
        conn.close()
        took = time.time() - start
        if reads:
            say('%s: closed after %d reads of %s, %.1f MiB in %.1f s' % (peer, reads, name, sent / 1048576, took))


def answer_finders(address, port):
    """UDP: "NXN1?" asked of the network is answered "NXN1!" and the port (the asker has this PC's address by it)."""
    finder = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        finder.bind((address, port))
    except OSError as error:
        say("consoles can't find this PC by themselves (%s): its address is typed there" % error)
        return
    while True:
        try:
            data, peer = finder.recvfrom(64)
        except OSError:
            continue
        if data[:5] == b'NXN1?':
            finder.sendto(b'NXN1!' + struct.pack('<H', port), peer)
            say('%s asked who serves games' % peer[0])


def main():
    if len(sys.argv) < 2 or not os.path.isdir(sys.argv[1]):
        sys.exit(__doc__)
    root = os.path.realpath(sys.argv[1])
    address = sys.argv[2] if len(sys.argv) > 2 else '192.168.0.67'
    port = int(sys.argv[3]) if len(sys.argv) > 3 else 28380
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    if os.name != 'nt':   # (on Windows this option would let two servers share the port)
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind((address, port))
    listener.listen(8)
    say('serving %s on %s:%d' % (root, address, port))
    threading.Thread(target=answer_finders, args=(address, port), daemon=True).start()
    while True:
        conn, peer = listener.accept()
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        threading.Thread(target=serve, args=(conn, root, '%s:%d' % peer), daemon=True).start()


if __name__ == '__main__':
    main()
