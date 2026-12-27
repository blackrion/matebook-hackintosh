# SPDX-License-Identifier: MIT
"""Check the linked x86_64 image against release KDK providers."""
from collections import Counter
import hashlib
import plistlib
import re
import struct
import subprocess
import sys
from pathlib import Path


def run(*args):
    return subprocess.check_output(args, text=True)


def require(condition, message):
    if not condition:
        sys.exit(message)


def exports(path):
    return set(run('nm', '-arch', 'x86_64', '-gjU', path).split())


def table(path, name):
    # Both thin kexts map __DATA at the corresponding file offset.
    data = path.read_bytes()
    require(struct.unpack_from('<4I', data)[:2] == (0xfeedfacf, 0x1000007)
            and struct.unpack_from('<I', data, 12)[0] == 11, 'expected x86_64 MH_KEXT_BUNDLE')
    symbols = {s: int(a, 16) for a, s in re.findall(
        r'^([0-9a-f]{16}) . (\S+)$', run('nm', '-n', path), re.M)}
    begin = symbols['__ZTV' + name]
    end = symbols['__ZTVN' + name + '9MetaClassE']
    reloc = {int(a, 16): s for a, s in re.findall(
        r'^([0-9a-f]+) .*?True\s+UNSIGND\s+False\s+(\S+)$', run('otool', '-rv', path), re.M)}
    slots = []
    for addr in range(begin + 16, end, 8):
        pointer = struct.unpack_from('<Q', data, addr)[0]
        if addr in reloc:
            slots.append({reloc[addr]})
        else:
            slots.append({s for s, value in symbols.items() if pointer and value == pointer})
    require(data[end-8:end] == bytes(8) and end-8 not in reloc, "vtable padding")
    return slots[:-1]


root, binary = map(Path, sys.argv[1:3])
start = int(sys.argv[3])
require(start in (0, 1), 'invalid start gate')
ext = root / 'Extensions'
providers = {'kernel': root / 'Kernels/kernel'}
providers['IOHIDFamily'] = ext / 'IOHIDFamily.kext/Contents/MacOS/IOHIDFamily'
providers['IOPCIFamily'] = ext / 'IOPCIFamily.kext/Contents/MacOS/IOPCIFamily'
undefined = set(run('nm', '-ju', binary).split())
require(undefined and 'cxa_pure_virtual' not in run('nm', binary), 'empty imports or pure virtual')
owner = {'__ZN11IOPCIDevice9metaClassE', '__ZN10IOWorkLoop8workLoopEv',
         '__ZN18IOTimerEventSource16timerEventSourceEP8OSObjectPFvS1_PS_E',
         '__ZN22IOInterruptEventSource20interruptEventSourceEP8OSObjectPFvS1_PS_iEP9IOServicei'}
require((undefined & owner) == (owner if start else set()), 'wrong START owner imports')
print(f'START={start} PCI/workloop/IRQ/timer import gate checked')
missing = undefined.copy()
for name, path in providers.items():
    provided = exports(path)
    print(name, len(provided & undefined), 'imports')
    missing -= provided
require(not missing, 'missing KDK exports: ' + str(sorted(missing)))
print(f'MH_KEXT_BUNDLE {len(undefined)}/{len(undefined)} resolved, pure virtual=0')

# Check the actual bundle, including the signed staging copy. KPI interface
# Mach-Os list their kernel-facing symbols as undefined, not as definitions.
info = plistlib.loads((binary.parent.parent / 'Info.plist').read_bytes())
libraries = {}
allowed = set()
for name in ('IOHIDFamily', 'IOPCIFamily', 'BSDKernel', 'IOKit', 'Libkern', 'Mach'):
    if name in providers:
        allowed.update(exports(providers[name]))
        directory = providers[name].parent.parent
    else:
        directory = ext / 'System.kext/PlugIns' / (name + '.kext')
        allowed.update(run('nm', '-arch', 'x86_64', '-ju', directory / name).split())
    provider = plistlib.loads((directory / 'Info.plist').read_bytes())
    libraries[provider['CFBundleIdentifier']] = provider['CFBundleVersion']
require(info['OSBundleLibraries'] == libraries, f'25G342 requires {libraries}')
require(undefined <= allowed, f'outside declared interfaces: {sorted(undefined - allowed)}')
print('25G342 OSBundleLibraries and declared interfaces checked', libraries)

hid = Path('build/IOHIDFamily.x86_64')
run('lipo', providers['IOHIDFamily'], '-thin', 'x86_64', '-output', hid)
base = table(hid, '11IOHIDDevice')
derived = table(binary, '12FLMHTouchpad')
require(len(base) == len(derived) == 328, 'vtable size drift')
for i, (old, new) in enumerate(zip(base, derived)):
    if old & new:
        continue
    if '___cxa_pure_virtual' in old:
        require('__ZNK12FLMHTouchpad19newReportDescriptorEPP18IOMemoryDescriptor' in new,
                'newReportDescriptor ABI')
        print('newReportDescriptor slot', i)
        continue
    # Compare mangled method names/signatures after stripping the class.
    def methods(names):
        return {re.sub(r'^__ZN(K?)(?:11IOHIDDevice|12FLMHTouchpad|9IOService|8OSObject)', r'\1', n)
                for n in names}
    require(methods(old) & methods(new), f'slot {i}: {old} -> {new}')
print(len(base), 'IOHIDDevice slots checked')

plugins = ext / 'AppleTopCase.kext/Contents/PlugIns'
for directory, name, symbol in (
        (ext, 'AppleMultitouchDriver', '__ZTV21AppleMultitouchDevice'),
        (plugins, 'AppleTopCaseHIDEventDriver', '__ZTV37AppleMultitouchTrackpadHIDEventDriver')):
    path = directory / (name + '.kext') / 'Contents/MacOS' / name
    require(symbol in run('nm', '-arch', 'x86_64', path).split(), symbol)
info = plugins / 'AppleTopCaseDriverV2.kext/Contents/Info.plist'
match = plistlib.loads(info.read_bytes())['IOKitPersonalities']['Mac SPI MT - TopCase - 641']
for key, expected in dict(IOClass='AppleMultitouchTrackpadHIDEventDriver', IOProviderClass='IOHIDInterface',
                          VendorID=1452, ProductIDArray=[641],
                          DeviceUsagePairs=[dict(DeviceUsagePage=1, DeviceUsage=2)]).items():
    require(match[key] == expected, key)
fixture = bytes.fromhex(''.join(re.findall('0x(..)', Path(__file__).with_name('descriptor.inc').read_text())))
require(hashlib.sha256(fixture).hexdigest() ==
        '07be1dcd9d46a952916802a28acf721c2fe4c904b094db090b5a94811fd4e3b6', 'descriptor drift')
matches = Counter()
for path in ext.rglob('*.kext/Contents/Info.plist'):
    personalities = plistlib.loads(path.read_bytes()).get('IOKitPersonalities', {})
    for entry in personalities.values():
        if isinstance(entry, dict) and entry.get('IOClass') == match['IOClass']:
            matches[entry.get('VendorID'), entry.get('Transport')] += 1
require(matches == {(None, 'FIFO'): 32, (1452, None): 18, (76, None): 2},
        f'check new trackpad personalities: {matches}')
print('52 Apple trackpad personalities and GXTP7863 descriptor checked')

required = {
    '__ZN10IOHIDEvent14digitizerEventEyjjbjiiiiiij',
    '__ZN10IOHIDEvent11appendChildEPS_',
    '__ZN10IOHIDEvent15setIntegerValueEjij',
    '__ZN17IOHIDEventService13dispatchEventEP10IOHIDEventj',
}
require(required <= undefined, 'digitizer adapter missing from linked bundle')
for name, uuid in (
        ('IOHIDFamily', 'A8EF2954-3C44-31F2-AE2C-DAD460B7AAED'),
        ('AppleMultitouchDriver', '26A716E7-84A3-300E-A09A-706C1FCB85A2'),
        ('AppleTopCaseHIDEventDriver', '87839D2C-962C-3D63-967A-51BFE41D2797')):
    directory = plugins if name.startswith('AppleTop') else ext
    path = directory / (name + '.kext') / 'Contents/MacOS' / name
    require(uuid + ' (x86_64)' in run('dwarfdump', '--uuid', path), name + ' UUID drift')
system = Path('/System/Library/Extensions')
live = plistlib.loads((system / info.relative_to(ext)).read_bytes())
require(live['IOKitPersonalities']['Mac SPI MT - TopCase - 641'] == match,
        'installed TopCase 641 personality differs from KDK')
require(all(match[k] is True for k in ('TrackpadEmbedded', 'MTEventSource', 'BuildAMDWithMTInit')),
        '641 configuration drift')
require(not {'MTBuiltIn', 'Multitouch ID', 'Sensor Dimensions', 'ReportDescriptor',
             'Transport'}.intersection(match), 'new 641 property constraint')
print('3 KDK UUIDs, installed 641 personality and 4 digitizer imports checked')
