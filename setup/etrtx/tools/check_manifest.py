#!/usr/bin/env python3
"""check_manifest.py MANIFEST [--local DIR] [--no-net]

Checks setup/etrtx/etrtx_manifest.json without downloading the data:
  - every URL answers a HEAD request with the manifest's size (redirects followed);
  - where the server allows ranges, one ranged read of 64 KiB from the middle of the file comes back (206);
  - with --local DIR: every file found in DIR (by its install path or its name) has the manifest's size and sha256.
Exit status 0 = all good. Only standard Python.
"""
import hashlib
import json
import os
import sys
import urllib.request

UA = {'User-Agent': 'etrtx-check'}


def head(url):
    r = urllib.request.Request(url, method='HEAD', headers=UA)
    with urllib.request.urlopen(r, timeout=60) as f:
        return f.status, f.headers.get('Content-Length'), f.headers.get('Accept-Ranges'), f.url


def ranged(url, size):
    a = max(0, size // 2 - 32768)
    r = urllib.request.Request(url, headers=dict(UA, Range='bytes=%d-%d' % (a, a + 65535)))
    with urllib.request.urlopen(r, timeout=60) as f:
        return f.status, len(f.read(65537))


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def main():
    a = sys.argv[1:]
    if not a:
        sys.exit(__doc__)
    m = json.load(open(a[0], encoding='utf-8'))
    local = a[a.index('--local') + 1] if '--local' in a else None
    bad = 0
    checks = [(x['file'], x['size'], x['urls'], x.get('resume', True)) for x in m['archives']]
    checks += [(f['path'], f['size'], f.get('urls', []), True) for f in m['files']]
    if '--no-net' not in a:
        seen = set()
        for name, size, urls, res in checks:
            for u in urls:
                if u in seen:
                    continue
                seen.add(u)
                try:
                    st, cl, ar, final = head(u)
                    ok = st == 200 and cl is not None and int(cl) == size
                    msg = 'HEAD %s %s bytes' % (st, cl)
                    if ok and res:
                        rs, n = ranged(u, size)
                        ok = rs == 206 and n == min(65536, size)
                        msg += ', range %s %d bytes' % (rs, n)
                except Exception as e:  # noqa: BLE001 - report every failure the same way
                    ok, msg = False, 'error %s' % e
                bad += not ok
                print('%-4s %-34s %s  (%s)' % ('OK' if ok else 'BAD', name, msg, u))
    if local:
        for f in m['files']:
            for p in (os.path.join(local, f['path']), os.path.join(local, os.path.basename(f['path']))):
                if os.path.isfile(p):
                    ok = os.path.getsize(p) == f['size'] and sha(p) == f['sha256']
                    bad += not ok
                    print('%-4s %-34s local %s' % ('OK' if ok else 'BAD', f['path'], p))
                    break
    print('%d problem(s)' % bad)
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
