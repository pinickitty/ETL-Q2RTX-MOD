#!/usr/bin/env python3
"""selftest.py: a small, made-up data set to test the installers' mechanics without the real (GB-sized) sources.

  selftest.py make DIR PORT    writes DIR/srv/ (a plain file, a .tar.gz and a .zip, each holding a file and a folder)
                               and DIR/manifest.json, whose URLs point at http://127.0.0.1:PORT/
  selftest.py check INSTALL MANIFEST [OS]
                               every file and folder of MANIFEST is in INSTALL with the right sha256 -> exit 0

Serve DIR/srv with `python -m http.server PORT --bind 127.0.0.1`, build a setup or a tsv list from DIR/manifest.json,
install, then check. Used by .github/workflows/et-release.yml on the Windows runner (Windows' own curl.exe and tar.exe).
"""
import hashlib
import io
import json
import os
import sys
import tarfile
import zipfile


def sha(b):
    return hashlib.sha256(b).hexdigest()


def make(d, port):
    srv = os.path.join(d, 'srv')
    os.makedirs(srv, exist_ok=True)
    url = 'http://127.0.0.1:%s/' % port
    direct = os.urandom(3000000)
    open(os.path.join(srv, 'direct.pk3'), 'wb').write(direct)
    mem = os.urandom(400000)
    tree = {'check.dll': b'check ' * 100, 'd/f1.txt': b'one\n', 'd/f2.txt': b'two\n'}
    man = {'schema': 'etrtx-manifest/1', 'updated': 'selftest', 'archives': [], 'trees': [],
           'files': [{'path': 'etmain/direct.pk3', 'size': len(direct), 'sha256': sha(direct), 'os': ['linux', 'windows'],
                      'urls': [url + 'missing.pk3', url + 'direct.pk3']}]}
    for kind in ('tar.gz', 'zip'):
        name = 'arc.' + kind
        p = os.path.join(srv, name)
        items = {'top/sub/mem_%s.pkz' % kind[:3]: mem}
        items.update({'top/tree/' + k: v for k, v in tree.items()})
        if kind == 'zip':
            with zipfile.ZipFile(p, 'w', zipfile.ZIP_DEFLATED) as z:
                for k, v in items.items():
                    z.writestr(k, v)
        else:
            with tarfile.open(p, 'w:gz') as t:
                for k, v in items.items():
                    i = tarfile.TarInfo(k)
                    i.size = len(v)
                    t.addfile(i, io.BytesIO(v))
        b = open(p, 'rb').read()
        aid = 'arc-' + kind[:3]
        man['archives'].append({'id': aid, 'file': name, 'format': kind, 'size': len(b), 'sha256': sha(b),
                                'urls': [url + name], 'resume': kind == 'zip'})
        man['files'].append({'path': 'baseq2/mem_%s.pkz' % kind[:3], 'size': len(mem), 'sha256': sha(mem),
                             'os': ['linux', 'windows'], 'archive': aid, 'member': 'top/sub/mem_%s.pkz' % kind[:3]})
        man['trees'].append({'path': 'etlengine/tree_%s' % kind[:3], 'os': ['linux', 'windows'], 'archive': aid,
                             'member': 'top/tree', 'files': len(tree), 'bytes': sum(len(v) for v in tree.values()),
                             'check': {'check.dll': sha(tree['check.dll'])}})
    json.dump(man, open(os.path.join(d, 'manifest.json'), 'w'), indent=1)
    print('selftest data in', d)


def check(inst, manifest, os_=None):
    m = json.load(open(manifest, encoding='utf-8'))
    bad = 0
    for f in m['files']:
        if os_ and os_ not in f['os']:
            continue
        p = os.path.join(inst, f['path'])
        ok = os.path.isfile(p) and sha(open(p, 'rb').read()) == f['sha256']
        bad += not ok
        print('OK ' if ok else 'BAD', f['path'])
    for t in m['trees']:
        if os_ and os_ not in t['os']:
            continue
        (cf, cs), = t['check'].items()
        p = os.path.join(inst, t['path'])
        n = sum(len(fs) for _, _, fs in os.walk(p))
        ok = os.path.isfile(os.path.join(p, cf)) and sha(open(os.path.join(p, cf), 'rb').read()) == cs and n >= t['files']
        bad += not ok
        print('OK ' if ok else 'BAD', t['path'] + '/', n, 'files')
    print('%d problem(s)' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == 'make':
        make(a[1], a[2])
    elif len(a) in (3, 4) and a[0] == 'check':
        sys.exit(check(*a[1:]))
    else:
        sys.exit(__doc__)
