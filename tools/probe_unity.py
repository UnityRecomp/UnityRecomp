"""Identify a Unity Android install tree: Unity version, metadata version, sizes."""
import os, re, struct, sys

def unity_version_from_lib(path):
    try:
        data = open(path, 'rb').read()
    except OSError:
        return None
    m = re.findall(rb'(20\d\d\.\d+\.\d+[abfp]\d+)', data)
    if not m:
        m = re.findall(rb'\b([56]\.\d+\.\d+[abfp]\d+)', data)
    from collections import Counter
    return Counter(m).most_common(1)[0][0].decode() if m else None

def find(root, name):
    for d, _, fs in os.walk(root):
        if name in fs:
            yield os.path.join(d, name)

for root in sys.argv[1:]:
    print('==', root)
    for meta in find(root, 'global-metadata.dat'):
        with open(meta, 'rb') as f:
            magic, ver = struct.unpack('<II', f.read(8))
        print('  metadata', hex(magic), 'v%d' % ver, os.path.getsize(meta) // 1024, 'KB', meta)
    for abi in ('arm64-v8a', 'armeabi-v7a'):
        for lib in ('libunity.so', 'libil2cpp.so', 'libmain.so'):
            for p in find(root, lib):
                if abi in p:
                    v = unity_version_from_lib(p) if lib == 'libunity.so' else ''
                    print('  %-12s %-12s %6.1f MB %s' % (abi, lib, os.path.getsize(p) / 1e6, v or ''))
                    break
    libs = set()
    for d, _, fs in os.walk(root):
        if os.sep + 'arm64-v8a' in d or '/arm64-v8a' in d:
            libs.update(f for f in fs if f.endswith('.so'))
    print('  arm64 libs:', ' '.join(sorted(libs)))
