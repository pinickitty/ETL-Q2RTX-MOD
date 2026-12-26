#!/usr/bin/env python3
"""manifest_export.py MANIFEST {tsv|nsh} OS > out

Turns setup/etrtx/etrtx_manifest.json into what the installers read:
  tsv  for the Linux install.sh (tab-separated, one line per archive / file / folder)
  nsh  for the Windows NSIS setup (generated install steps, included by etrtx_setup.nsi)
OS is linux or windows. Only standard Python; no network.
"""
import json
import sys


def die(msg):
    sys.exit('manifest_export: ' + msg)


def load(path, os_):
    m = json.load(open(path, encoding='utf-8'))
    if m.get('schema') != 'etrtx-manifest/1':
        die('unknown schema')
    arcs = {a['id']: a for a in m['archives'] if os_ in a.get('os', [os_])}
    files = [f for f in m['files'] if os_ in f['os']]
    trees = [t for t in m['trees'] if os_ in t['os']]
    for e in files + trees:
        if 'archive' in e and e['archive'] not in arcs:
            die('%s: archive %s not for %s' % (e['path'], e['archive'], os_))
        if 'archive' not in e and not e.get('urls'):
            die('%s: no source' % e['path'])
    return m, arcs, files, trees


def tsv(m, arcs, files, trees):
    out = ['# etrtx files for install.sh, made from etrtx_manifest.json (%s) by manifest_export.py' % m['updated']]
    for a in arcs.values():
        out.append('\t'.join(['A', a['id'], a['file'], str(a['size']), a['sha256'], '1' if a.get('resume') else '0',
                              ' '.join(a['urls'])]))
    for f in files:
        out.append('\t'.join(['F', f['path'], str(f['size']), f['sha256'], '1' if f.get('et_install') else '0',
                              f.get('archive', '-'), f.get('member', '-'), ' '.join(f.get('urls', [])) or '-']))
    for t in trees:
        (cf, cs), = t['check'].items()
        out.append('\t'.join(['T', t['path'], t['archive'], t['member'], str(t['files']), cf, cs]))
    return '\n'.join(out) + '\n'


def q(s):
    """an NSIS string in double quotes"""
    for c in '"$`\r\n':
        if c in s:
            die('character %r in %r' % (c, s))
    return '"' + s + '"'


def win(p):
    return p.replace('/', '\\')


def nsh(m, arcs, files, trees):
    o = ['; generated from etrtx_manifest.json (%s) by setup/etrtx/tools/manifest_export.py: do not edit' % m['updated']]
    total_kb = (sum(f['size'] for f in files) + sum(t['bytes'] for t in trees)) // 1024
    o.append('!define ETRTX_DATA_KB %d' % total_kb)
    o.append('!macro EtrtxAllSteps')
    # 1. ET's own data, then the plain files (each from its URL(s))
    for f in files:
        if 'archive' in f:
            continue
        urls = f['urls'] + [''] * (2 - len(f['urls']))
        o.append('  !insertmacro EtrtxFile %s %d %s %s %s %s' % (
            q(win(f['path'])), f['size'], q(f['sha256']), '1' if f.get('et_install') else '0', q(urls[0]), q(urls[1])))
    # 2. each archive: needed only when one of its members is missing or wrong
    for a in arcs.values():
        mem = [f for f in files if f.get('archive') == a['id']]
        tre = [t for t in trees if t['archive'] == a['id']]
        o.append('  StrCpy $ArcNeed ""')
        for f in mem:
            o.append('  !insertmacro EtrtxNeedMember %s %d %s' % (q(win(f['path'])), f['size'], q(f['sha256'])))
        for t in tre:
            (cf, cs), = t['check'].items()
            o.append('  !insertmacro EtrtxNeedTree %s %s %s %d' % (q(win(t['path'])), q(win(cf)), q(cs), t['files']))
        o.append('  ${If} $ArcNeed != ""')
        o.append('    !insertmacro EtrtxArchive %s %d %s %s %s' % (
            q(a['file']), a['size'], q(a['sha256']), '1' if a.get('resume') else '0', q(a['urls'][0])))
        o.append('    ${If} $ArcFile != ""')
        for f in mem:
            o.append('      !insertmacro EtrtxMember %s %s %d %s' % (q(win(f['path'])), q(f['member']), f['size'], q(f['sha256'])))
        for t in tre:
            (cf, cs), = t['check'].items()
            o.append('      !insertmacro EtrtxTree %s %s %s %s %d' % (q(win(t['path'])), q(t['member']), q(win(cf)), q(cs), t['files']))
        o.append('      !insertmacro EtrtxArchiveDone')
        o.append('    ${Else}')
        for f in mem:
            o.append('      StrCpy $Missing "$Missing$\\r$\\n  %s"' % win(f['path']))
        for t in tre:
            o.append('      StrCpy $Missing "$Missing$\\r$\\n  %s\\"' % win(t['path']))
        o.append('    ${EndIf}')
        o.append('  ${EndIf}')
    o.append('!macroend')
    return '\n'.join(o) + '\n'


if __name__ == '__main__':
    if len(sys.argv) != 4 or sys.argv[2] not in ('tsv', 'nsh') or sys.argv[3] not in ('linux', 'windows'):
        die('usage: manifest_export.py MANIFEST {tsv|nsh} {linux|windows}')
    parts = load(sys.argv[1], sys.argv[3])
    sys.stdout.write(tsv(*parts) if sys.argv[2] == 'tsv' else nsh(*parts))
