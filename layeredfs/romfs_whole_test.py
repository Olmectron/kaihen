"""(nx2 fork) Host check of whole-RomFS views (README.md, "Whole RomFS").

    python romfs_whole_test.py <romfs-whole-test program>

Builds RomFS images, runs the program (romfs_whole_test.cpp) on them, and lists every file of each view it writes: a view
must hold exactly the whole image's files with the second image's laid over them and the loose files over both, byte for
byte. Builds go in a temporary folder that is removed afterwards.
"""
import os
import random
import struct
import subprocess
import sys
import tempfile

NONE = 0xFFFFFFFF


def name_hash(parent, name):
    h = parent ^ 123456789
    for c in name:
        h = ((h >> 5) | (h << 27)) & 0xFFFFFFFF
        h ^= c
    return h


def buckets(n):
    if n < 3:
        return 3
    if n < 19:
        return n | 1
    while any(n % p == 0 for p in (2, 3, 5, 7, 11, 13, 17)):
        n += 1
    return n


def build(files):
    """A RomFS image of {path ("a/b.bin"): bytes}: header, the files' bytes (each on 16), then the four tables."""
    tree = {}
    for path, data in files.items():
        d = tree
        parts = path.split('/')
        for p in parts[:-1]:
            d = d.setdefault(p, {})
        d[parts[-1]] = data
    folders = [[b'', 0, [], []]]
    todo = [(tree, 0)]
    while todo:
        d, mine = todo.pop(0)
        for name in sorted(d):
            if isinstance(d[name], dict):
                folders.append([name.encode(), mine, [], []])
                folders[mine][2].append(len(folders) - 1)
                todo.append((d[name], len(folders) - 1))
            else:
                folders[mine][3].append((name.encode(), d[name]))
    pad4 = lambda n: (n + 3) & ~3  # noqa: E731
    folder_at, at = [], 0
    for f in folders:
        folder_at.append(at)
        at += 0x18 + pad4(len(f[0]))
    order, file_at, at, data_end = [], {}, 0, 0
    for k, f in enumerate(folders):
        for name, data in f[3]:
            data_end = (data_end + 15) & ~15
            file_at[(k, name)] = (at, data_end, len(data))
            order.append((data, data_end))
            at, data_end = at + 0x20 + pad4(len(name)), data_end + len(data)
    folder_hash, file_hash = [NONE] * buckets(len(folders)), [NONE] * buckets(len(order))
    folder_table, file_table = bytearray(folder_at[-1] + 0x18 + pad4(len(folders[-1][0]))), bytearray(at)
    for k, (name, parent, subs, entries) in enumerate(folders):
        sibling = NONE
        if k:
            sibs = folders[parent][2]
            nxt = sibs.index(k) + 1
            sibling = folder_at[sibs[nxt]] if nxt < len(sibs) else NONE
        h = name_hash(folder_at[parent], name) % len(folder_hash)
        struct.pack_into('<6I', folder_table, folder_at[k], folder_at[parent], sibling, folder_at[subs[0]] if subs else NONE,
                         file_at[(k, entries[0][0])][0] if entries else NONE, folder_hash[h], len(name))
        folder_table[folder_at[k] + 0x18:folder_at[k] + 0x18 + len(name)] = name
        folder_hash[h] = folder_at[k]
        for j, (fname, _) in enumerate(entries):
            fat, off, size = file_at[(k, fname)]
            h = name_hash(folder_at[k], fname) % len(file_hash)
            struct.pack_into('<IIQQII', file_table, fat, folder_at[k],
                             file_at[(k, entries[j + 1][0])][0] if j + 1 < len(entries) else NONE, off, size, file_hash[h], len(fname))
            file_table[fat + 0x20:fat + 0x20 + len(fname)] = fname
            file_hash[h] = fat
    body = bytearray(data_end)
    for data, off in order:
        body[off:off + len(data)] = data
    tables_at = (0x200 + data_end + 15) & ~15
    parts = [struct.pack(f'<{len(folder_hash)}I', *folder_hash), bytes(folder_table),
             struct.pack(f'<{len(file_hash)}I', *file_hash), bytes(file_table)]
    head, at = [0x50], tables_at
    for p in parts:
        head += [at, len(p)]
        at += len(p)
    image = struct.pack('<10Q', *head, 0x200).ljust(0x200, b'\0') + bytes(body)
    return image.ljust(tables_at, b'\0') + b''.join(parts)


def listing(image):
    """{path: bytes} of every file of a RomFS image, walked from its tables."""
    head = struct.unpack_from('<10Q', image, 0)
    dirs, ftab, data = head[3], head[7], head[9]
    out, stack = {}, [(0, '')]
    while stack:
        at, path = stack.pop()
        parent, sibling, child, first, link, n = struct.unpack_from('<6I', image, dirs + at)
        name = image[dirs + at + 24:dirs + at + 24 + n].decode()
        here = f'{path}/{name}' if name else path
        if sibling != NONE:
            stack.append((sibling, path))
        if child != NONE:
            stack.append((child, here))
        f = first
        while f != NONE:
            parent, sibling, off, size, link, n = struct.unpack_from('<IIQQII', image, ftab + f)
            fname = image[ftab + f + 32:ftab + f + 32 + n].decode()
            key = f'{here}/{fname}'.lstrip('/')
            assert key not in out, f'{key} twice in the view'
            out[key] = image[data + off:data + off + size]
            f = sibling
    return out


def blob(rng, n):
    return bytes(rng.getrandbits(8) for _ in range(n))


def run(program, work, label, base, layer=None, loose=None, installed=0):
    """One view: base, then layer, then loose ({path: bytes}); checked against what they make together."""
    loose = loose or {}
    whole = os.path.join(work, 'whole.bin')
    open(whole, 'wb').write(build(base))
    layer_path = '-'
    if layer is not None:
        layer_path = os.path.join(work, 'layer.bin')
        open(layer_path, 'wb').write(build(layer))
    args = [program, whole, layer_path, str(installed), os.path.join(work, 'view.bin')]
    for k, (path, data) in enumerate(loose.items()):
        host = os.path.join(work, f'loose{k}.bin')
        open(host, 'wb').write(data)
        args.append(f'/{path}={host}')
    got = subprocess.run(args, capture_output=True, text=True)
    if got.returncode:
        print(f'FAIL {label}: {got.stderr.strip() or got.stdout.strip()}')
        return False
    view = open(os.path.join(work, 'view.bin'), 'rb').read()
    want = dict(base)
    want.update(layer or {})
    want.update(loose)
    have = listing(view)
    if have != want:
        missing = sorted(set(want) - set(have))[:5]
        extra = sorted(set(have) - set(want))[:5]
        wrong = sorted(p for p in set(want) & set(have) if want[p] != have[p])[:5]
        print(f'FAIL {label}: missing {missing}, extra {extra}, wrong {wrong}')
        return False
    if len(view) < installed:
        print(f'FAIL {label}: the view is smaller than the installed RomFS')
        return False
    if layer is None and not loose and view[:len(build(base))] != build(base):
        print(f'FAIL {label}: a view of the image alone is not the image')
        return False
    print(f'ok   {label}: {len(have)} files; {got.stdout.strip()}')
    return True


def main():
    program = sys.argv[1]
    rng = random.Random(20261129)
    base = {f'Data/{d}/file{k}.bin': blob(rng, rng.randrange(0, 300)) for d in range(6) for k in range(25)}
    base['Top.txt'] = b'top of the base'
    base['Model/Link.bfres'] = blob(rng, 1000)
    base['Model/Deep/A/B/C.bin'] = blob(rng, 77)
    layer = {
        'Data/0/file1.bin': blob(rng, len(base['Data/0/file1.bin'])),          # replaced, same size
        'Data/1/file2.bin': blob(rng, len(base['Data/1/file2.bin']) + 500),    # replaced, larger
        'Model/Link.bfres': blob(rng, 10),                                     # replaced, smaller
        'Data/2/new.bin': blob(rng, 123),                                      # new, in a folder that exists
        'Fresh/Folder/new.bin': blob(rng, 45),                                 # new, in new folders
        'Model/Deep/A/B/D.bin': blob(rng, 9),                                  # new, deep
        'Empty.bin': b'',                                                      # an empty file
    }
    loose = {
        'Data/1/file2.bin': b'loose over the layer',   # shadows the layer's
        'Top.txt': b'loose over the base',             # replaces a base file
        'Loose/Only.bin': blob(rng, 33),               # new
    }
    big = {f'Many/{k % 97}/f{k}.dat': blob(rng, rng.randrange(1, 40)) for k in range(20000)}
    cases = [
        ('the image alone', dict(base=base)),
        ('the image alone, installed RomFS larger', dict(base=base, installed=len(build(base)) * 3 + 5)),
        ('a layer', dict(base=base, layer=layer)),
        ('loose files', dict(base=base, loose=loose)),
        ('a layer and loose files', dict(base=base, layer=layer, loose=loose)),
        ('a layer and loose files, installed RomFS larger', dict(base=base, layer=layer, loose=loose, installed=10 ** 6)),
        ('a layer of the whole base again', dict(base=base, layer={p: blob(rng, len(d) + 3) for p, d in base.items()})),
        ('20,000 files with 3 changed', dict(base=big, layer={'Many/1/f1.dat': b'x' * 99, 'Many/5/new.dat': b'n'},
                                             loose={'Many/2/f2.dat': b'loose'})),
    ]
    ok = True
    with tempfile.TemporaryDirectory() as work:
        for label, case in cases:
            ok &= run(program, work, label, **case)
    print('all passed' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
