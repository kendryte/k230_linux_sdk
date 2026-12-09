#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Trim the ai_demo kmodel master tarball (dl/common/kmodel_v<ver>.tgz) down to
only the files the demos actually reference, repacked as kmodel_v<ver>_min.tgz.

Parses every ai_demo/<demo>/CMakeLists.txt for ${AIDEMO_(KMODEL|UTILS|IMAGES)_DIR}/
references (plus whole-directory assets: bytetrack_data, reply_wav), then packs
the union of needed members with the original kmodel/ai_poc/ layout, so
common/ai_demo_app.cmake's paths keep working unchanged.

Bump flow: drop the new kmodel_v<ver>.tgz into dl/common/, update COMMON_SOURCE
in buildroot-overlay/package/ai_demo/common/common.mk, re-run this script,
upload the new *_min.tgz to download.kendryte.com (path downloads/kmodel/), and
append its sha256 to common/common.hash. Old *_min files on the server are
never overwritten, so older SDK releases keep building.
"""
import argparse
import glob
import gzip
import hashlib
import os
import re
import sys
import tarfile

SDK_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEMO_DIR = os.path.join(SDK_ROOT, 'buildroot-overlay', 'package', 'ai_demo')

BASE = {
    'KMODEL': './kmodel/ai_poc/kmodel/',
    'UTILS': './kmodel/ai_poc/utils/',
    'IMAGES': './kmodel/ai_poc/images/',
}
# references that resolve to a directory inside the master tarball (kept whole)
DIR_ASSETS = {
    'bytetrack': ('IMAGES', 'bytetrack_data'),
    'kws': ('UTILS', 'reply_wav'),
    'tts_zh': ('UTILS', 'file'),   # install(DIRECTORY ${AIDEMO_UTILS_DIR}/file ...)
}
REF_RE = re.compile(r'AIDEMO_(KMODEL|UTILS|IMAGES)_DIR\}/(\S+)')


def master_tarball():
    def vkey(p):
        m = re.search(r'kmodel_v(\d[\d.]*)\.tgz$', os.path.basename(p))
        return tuple(int(x) for x in m.group(1).split('.'))
    # kmodel_v<ver>_min*.tgz are repacked outputs, never master candidates
    cands = [os.path.join(SDK_ROOT, 'dl', 'common', f)
             for f in os.listdir(os.path.join(SDK_ROOT, 'dl', 'common'))
             if re.match(r'kmodel_v\d[\d.]*\.tgz$', f)]
    if not cands:
        sys.exit('no kmodel_v<ver>.tgz under dl/common/')
    return max(cands, key=vkey)


def parse_refs():
    """set of exact tarball member paths + list of kept subtree prefixes"""
    files, prefixes = set(), []
    for demo in sorted(os.listdir(DEMO_DIR)):
        if demo == 'common':        # ai_demo_common static lib, not a demo
            continue
        # refs may live in subdirectory CMakeLists (e.g. tts_zh/tts_src/)
        cms = sorted(glob.glob(os.path.join(DEMO_DIR, demo, '**', 'CMakeLists.txt'),
                               recursive=True))
        if not cms:
            continue
        da = DIR_ASSETS.get(demo)
        if da:
            prefixes.append(BASE[da[0]] + da[1])
        for cm in cms:
            for line in open(cm, encoding='utf-8'):
                for m in REF_RE.finditer(line):
                    kind, name = m.group(1), m.group(2).strip()
                    name = re.sub(r'^\.\./utils/', '', name)   # kws uses ../utils/reply_wav
                    if da and name.rstrip('/') == da[1]:
                        continue            # handled as subtree
                    files.add(BASE[kind] + name)
    return files, prefixes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--master', help='master tarball (default: newest kmodel_v<ver>.tgz in dl/common/)')
    ap.add_argument('--suffix', default='',
                    help='output filename suffix, e.g. _2 -> kmodel_v<ver>_min_2.tgz; '
                         'use a new suffix whenever already-uploaded _min content '
                         'changes, so older SDK releases pinning its sha256 keep building')
    args = ap.parse_args()
    master = args.master or master_tarball()
    ver = re.search(r'kmodel_v(.+?)\.tgz$', os.path.basename(master)).group(1)

    files, prefixes = parse_refs()
    if not files:
        sys.exit('no AIDEMO_*_DIR references found in demo CMakeLists')

    tf = tarfile.open(master)
    members = tf.getmembers()
    wanted = [m for m in members
              if m.name in files or any(m.name.startswith(p) for p in prefixes)]
    missing = files - {m.name for m in wanted}
    if missing:
        sys.exit('master tarball lacks referenced files:\n  ' + '\n  '.join(sorted(missing)))
    wanted.sort(key=lambda m: m.name)

    out = os.path.join(SDK_ROOT, 'dl', 'common', f'kmodel_v{ver}_min{args.suffix}.tgz')
    # reproducible: normalized metadata + gzip without mtime/filename
    with open(out, 'wb') as fo:
        gz = gzip.GzipFile(filename='', mode='wb', fileobj=fo, mtime=0)
        with tarfile.open(fileobj=gz, mode='w') as out_tf:
            for m in wanted:
                m.uid = m.gid = 0
                m.uname = m.gname = ''
                m.mtime = 0
                fi = tf.extractfile(m)
                out_tf.addfile(m, fi)
        gz.close()

    total = sum(m.size for m in wanted)
    digest = hashlib.sha256(open(out, 'rb').read()).hexdigest()
    print(f'kmodel_v{ver}: kept {len(wanted)}/{len(members)} members, '
          f'content {total / 1048576:.1f} MB, packed '
          f'{os.path.getsize(out) / 1048576:.1f} MB')
    print(f'-> {out}')
    print(f'sha256  {digest}  kmodel_v{ver}_min{args.suffix}.tgz')


if __name__ == '__main__':
    main()
