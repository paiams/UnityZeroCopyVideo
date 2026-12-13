"""Verify the archives, SDK and PE imports in a trusted local Pack-Windows build."""
import io
import json
import re
import subprocess
import sys
import tarfile
import zipfile
from hashlib import sha256
from pathlib import Path, PurePosixPath

if not __debug__:
    raise SystemExit('Run with Python assertions enabled')
if len(sys.argv) not in (2, 3):
    raise SystemExit('Usage: python check_archives.py BUILD_DIR [DUMPBIN_EXE]')

build = Path(sys.argv[1]).resolve()
dumpbin = sys.argv[2] if len(sys.argv) == 3 else 'dumpbin.exe'
package = 'com.paiams.zerocopy-video'
archive = package + '-win-x64.tgz'
kit = 'UnityZeroCopyVideo-Windows-test.zip'
docs = 'Documentation~/'
plugins = 'Runtime/Plugins/x86_64/'
plugin = 'UnityZeroCopyVideo.dll'
dlls = {plugin, 'avcodec-62.dll', 'avformat-62.dll', 'avutil-60.dll', 'swscale-9.dll'}
local_path = re.compile(rb'(?i)[A-Z]:[/\\]Users[/\\]|/mnt/[a-z]/Users/|/home/[^/ ]+/uzcv-|/tmp/uzcv-')


def digest(data):
    return sha256(data).hexdigest()


def check_names(names):
    assert len(names) == len({n.casefold() for n in names}), 'Duplicate paths'
    for n in names:
        assert n and not n.startswith('/') and '..' not in n.split('/') and not re.search(r'[:\\]', n), n
        assert n == str(PurePosixPath(n)), n


def manifest(data):
    result = {}
    for line in data.decode().splitlines():
        h, name = line.split('  ', 1)
        assert name not in result and re.fullmatch(r'[0-9a-f]{64}', h), line
        result[name] = h
    check_names(result)
    return result


def read_zip(data):
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        check_names(z.namelist())
        return {n: z.read(n) for n in z.namelist()}


hashes = manifest((build / 'SHA256SUMS').read_bytes())
assert set(hashes) == {archive, kit}
for name, h in hashes.items():
    assert digest((build / name).read_bytes()) == h, name
    print(name, h)

with tarfile.open(build / archive, 'r:gz') as tar:
    check_names(tar.getnames())
    assert all(m.isfile() and m.name.startswith('package/') and m.mtime == 0 for m in tar)
    files = {m.name.removeprefix('package/'): tar.extractfile(m).read() for m in tar}

inventory = docs + 'SHA256SUMS'
assert manifest(files[inventory]) == {n: digest(b) for n, b in files.items() if n != inventory}
assert {n for n in files if n.lower().endswith('.dll')} == {plugins + f for f in dlls}
assert not any(n.lower().endswith(('.exe', '.pdb', '.exp', '.ilk', '.obj', '.a', '.so', '.dylib')) for n in files)
assert [n for n in files if n.lower().endswith('.lib')] == [docs + 'native/UnityZeroCopyVideo.lib']
for n, data in files.items():
    assert data and not local_path.search(data), n
    if n.endswith('.meta') or n.startswith(('Samples~/', docs)):
        continue
    assert n + '.meta' in files, n
    for parent in PurePosixPath(n).parents:
        if str(parent) != '.':
            assert str(parent) + '.meta' in files, parent
guids = [re.search(rb'(?m)^guid: ([0-9a-f]{32})\s*$', b)[1] for n, b in files.items() if n.endswith('.meta')]
assert len(guids) == len(set(guids))
meta = json.loads(files['package.json'])
assert meta['name'] == package and meta['unity'] == '6000.0' and meta['license'] == 'SEE LICENSE IN LICENSE.md'
assert len(meta['samples']) == 1 and meta['samples'][0]['path'] + '/CustomSdkAdapterExample.cs' in files
print(len(files), 'UPM entries and', len(guids), 'unique GUIDs verified')

src = read_zip(files[docs + 'source/UnityZeroCopyVideo.zip'])
source_list = (build / 'source/scripts/Windows-Source.txt').read_text(encoding='utf8').splitlines()
check_names(source_list)
assert set(src) == set(source_list)
prefix = 'packages/' + package + '/'
for n, data in src.items():
    assert data and not local_path.search(data) and (build / 'source' / n).read_bytes() == data, n
    if n.startswith(prefix) and n != prefix + 'package.json':
        assert files[n.removeprefix(prefix)] == data, n
assert json.loads(src[prefix + 'package.json'])['version'] == meta['version']
assert files[docs + 'native/uzcv_api.h'] == src['native/include/uzcv_api.h']
assert files[docs + 'source/Build-FFmpeg.sh'] == src['scripts/Build-FFmpeg.sh']
for n, h in manifest(src['scripts/Notices-Windows.sha256']).items():
    assert digest(src[n]) == h, n
    if n.startswith('ThirdPartyLicenses/'):
        assert files[docs + n] == src[n], n
assert src['LICENSE'] == files[docs + 'LICENSE.txt']
assert src['THIRD_PARTY_NOTICES.md'] == files[docs + 'THIRD_PARTY_NOTICES.md']
for n in ['Third Party Notices.md', docs + 'THIRD_PARTY_NOTICES.md', 'LICENSE.md']:
    for link in re.findall(r'\]\(([^)]+)\)', files[n].decode()):
        if not link.startswith(('https://', 'http://')):
            assert str(PurePosixPath(n).parent / link.replace('%20', ' ')) in files, link

sdk = manifest(src['scripts/FFmpeg-Windows.sha256'])
assert files[docs + 'FFmpeg-Windows.sha256'] == src['scripts/FFmpeg-Windows.sha256']
for n, h in sdk.items():
    assert digest((build / 'sdk' / n).read_bytes()) == h, n
    if not n.startswith('lib/'):
        packed = plugins + n[4:] if n.startswith('bin/') else docs + n
        assert digest(files[packed]) == h, n
headers = manifest(files[docs + 'headers.sha256'])
assert len(sdk) == 17 and len(headers) == 134
assert all(digest((build / 'sdk' / n).read_bytes()) == h for n, h in headers.items())
cfg = files[docs + 'configuration.txt']
for codec in ('H264', 'HEVC'):
    for acc in ('D3D11VA', 'D3D11VA2', 'D3D12VA', 'NVDEC'):
        assert f'#define CONFIG_{codec}_{acc}_HWACCEL 1'.encode() in cfg
assert not re.search(rb'#define CONFIG_\w+_ENCODER 1|--enable-(nonfree|gpl)', cfg)
for flag in (b'GPL 0', b'NONFREE 0', b'LGPLV3 1', b'SHARED 1', b'STATIC 0'):
    assert b'#define CONFIG_' + flag in cfg.splitlines(), flag
print(len(src), 'build inputs, FFmpeg configuration, pinned SDK and notices verified')

bom = json.loads(files[docs + 'bom.cdx.json'])
assert bom['bomFormat'] == 'CycloneDX' and bom['specVersion'] == '1.6'
assert bom['metadata']['component']['version'] == meta['version']
assert len(bom['components']) == len(dlls) and {c['name'] for c in bom['components']} == dlls
deps = {x['ref']: x['dependsOn'] for x in bom['dependencies']}
assert len(deps) == len(bom['dependencies']) and set(deps) == dlls | {package} and deps[package] == [plugin]
for comp in bom['components']:
    name = comp['name']
    data = files[plugins + name]
    offset = int.from_bytes(data[60:64], 'little')
    assert data[:2] == b'MZ' and data[offset:offset + 6] == b'PE\0\0\x64\x86', name
    assert b'Any:\n      enabled: 0' in files[plugins + name + '.meta']
    assert name == comp['bom-ref'] and comp['hashes'] == [{'alg': 'SHA-256', 'content': digest(data)}]
    path = build / 'verified' / plugins / name
    assert data == path.read_bytes(), name
    output = subprocess.check_output([dumpbin, '/nologo', '/dependents', str(path)])
    imports = re.findall(r'(?mi)^\s+(\S+\.dll)\s*$', output.decode('ascii', errors='ignore'))
    assert set(imports) & dlls == set(deps[name]), name
    assert comp['properties'][0]['value'].split(', ') == imports, name
    refs = {r['type']: r for r in comp['externalReferences']}
    assert set(refs) == {'source-distribution', 'license', 'build-meta'}
    source = 'UnityZeroCopyVideo.zip' if name == plugin else 'ffmpeg-8.1.4.tar.xz'
    assert refs['source-distribution']['url'] == 'source/' + source
    assert refs['license']['url'] == 'THIRD_PARTY_NOTICES.md' and refs['build-meta']['url'] == 'Build.txt'
    assert refs['source-distribution']['hashes'][0]['content'] == digest(files[docs + 'source/' + source])
    if name == plugin:
        assert comp['version'] == meta['version']
    else:
        assert comp['licenses'][0]['license']['id'] == 'LGPL-3.0-or-later'
        assert (name + ' ' + comp['version'] + ' | LGPL version 3 or later').encode() in files[docs + 'Build.txt']
print('CycloneDX, DLL hashes, source references and PE imports verified')

demo = read_zip((build / kit).read_bytes())
assert digest(demo[archive]) == hashes[archive]
assert demo['THIRD_PARTY_NOTICES.md'] == files[docs + 'THIRD_PARTY_NOTICES.md']
assert demo['LICENSE.txt'] == files[docs + 'LICENSE.txt']
for n, data in src.items():
    if n.startswith(('ThirdPartyLicenses/', 'UnitySample/Assets/')):
        assert demo[n] == data, n
assert not any(re.search(r'(?i)(^|/)(library|temp|logs|\.git)/|\.(dll|exe|pdb|csproj|sln)$', n) for n in demo)
assert not any('Probe' in n for n in demo)
modules = json.loads(demo['UnitySample/Packages/manifest.json'])['dependencies']
assert modules.pop(package) == 'file:../../' + archive
assert set(modules) == {'com.unity.modules.' + n for n in ('imgui', 'physics', 'imageconversion')}
assert b'm_APIs: 1200000002000000' in demo['UnitySample/ProjectSettings/ProjectSettings.asset']
print(len(demo), 'demo entries, exact nested TGZ, sample clips and built-in modules verified')
print('PASS')
