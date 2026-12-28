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


def check_boot(path, keyboard):
    data = path.read_bytes()
    require(struct.unpack_from('<4I', data)[:2] == (0xfeedfacf, 0x1000007)
            and struct.unpack_from('<I', data, 12)[0] == 11, 'expected x86_64 MH_KEXT_BUNDLE')
    symbols = {s: int(a, 16) for a, s in re.findall(
        r'^([0-9a-f]{16}) . (\S+)$', run('nm', '-n', path), re.M)}
    sections = {(seg, sect): (int(vm, 16), int(size, 16), int(offset))
                for sect, seg, vm, size, offset in re.findall(
                    r'sectname (\S+)\s+segname (\S+)\s+addr (0x\w+)\s+size (0x\w+)\s+offset (\d+)',
                    run('otool', '-l', path))}
    # x86_64 local, absolute, eight-byte UNSIGNED relocations to __text.
    reloc = {int(a, 16) for a in re.findall(
        r'^([0-9a-f]+)\s+False\s+(?:\?\(\s*3\)|quad)\s+False\s+UNSIGND\s+False\s+\d+ \(__TEXT,__text\)$',
        run('otool', '-rv', path), re.M)}
    text, length, _ = sections['__TEXT', '__text']

    def target(section, addr, label):
        vm, size, off = sections['__DATA', section]
        require(vm <= addr <= vm + size - 8, label + ' outside ' + section)
        ptr, = struct.unpack_from('<Q', data, off + addr - vm)
        require(ptr and text <= ptr < text + length and addr in reloc,
                f'{label}: invalid pointer/relocation {ptr:#x}')
        return ptr

    require('_kmod_info' in symbols, 'missing _kmod_info')
    entries = []
    # SDK pack(4), also asserted in Module.hpp.
    for offset, name in ((180, 'moduleStart'), (188, 'moduleStop')):
        ptr = target('__data', symbols['_kmod_info'] + offset, name)
        require(ptr == symbols.get(f'__ZL{len(name)}{name}P9kmod_infoPv'), name + ' target')
        entries.append(hex(ptr))
    classes = ['12' + path.name, '16FLMHSet1Provider' if keyboard else '8FLMHLpss']
    for cls in classes:
        require('__ZN' + cls + '10gMetaClassE' in symbols, 'missing metaclass ' + cls)
    vm, size, _ = sections.get(('__DATA', '__mod_init_func'), (0, 0, 0))
    require(size >= 8 * len(classes) and size % 8 == 0, 'missing metaclass initializers')
    init = {target('__mod_init_func', a, 'initializer') for a in range(vm, vm + size, 8)}
    for unit in (path.name, 'Hid'):
        require(symbols.get('__GLOBAL__sub_I_' + unit + '.cpp') in init, unit + ' initializer')
    require(len(init) >= len(classes), 'duplicate initializers')
    print(path.name, 'kmod start/stop', *entries, 'relocated __text, initializers', len(init))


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
keyboard = binary.name == 'FLMHKeyboard'
check_boot(binary, keyboard)
if keyboard:
    del providers['IOPCIFamily']
undefined = set(run('nm', '-ju', binary).split())
require(undefined and 'cxa_pure_virtual' not in run('nm', binary), 'empty imports or pure virtual')
owner = {'__ZN11IOPCIDevice9metaClassE', '__ZN10IOWorkLoop8workLoopEv',
         '__ZN18IOTimerEventSource16timerEventSourceEP8OSObjectPFvS1_PS_E',
         '__ZN22IOInterruptEventSource20interruptEventSourceEP8OSObjectPFvS1_PS_iEP9IOServicei'}
if keyboard:
    owner.remove('__ZN11IOPCIDevice9metaClassE')
    owner.add('_mach_absolute_time')
else:
    owner.add('_IOSleep')
require((undefined & owner) == (owner if start else set()), 'wrong START owner imports')
print(f'START={start} {binary.name} import gate checked')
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
for key, value in dict(CFBundleInfoDictionaryVersion='6.0', CFBundleShortVersionString='0.1.0',
                       OSBundleCompatibleVersion='0.1.0', OSBundleRequired='Root').items():
    require(info.get(key) == value, 'invalid ' + key)
if start:
    kc = '/System/Library/KernelCollections/BootKernelExtensions.kc'
    bundle = binary.parents[2].resolve()
    # kmutil accepts a file here with exit 0 even when it cannot enumerate it.
    report = run('kmutil', 'libraries', '--repository', '/System/Library/Extensions',
                 '--bundle-path', bundle)
    found = set(re.findall(r'^\s*(\S+) in ' + re.escape(kc) + ':', report, re.M))
    require(undefined <= found, f'kmutil missing BootKC imports: {sorted(undefined - found)}')
    print(binary.name, 'kmutil libraries BootKC resolved', len(found), 'imports')
libraries = {}
allowed = set()
for name in ('IOHIDFamily', 'IOPCIFamily', 'BSDKernel', 'IOKit', 'Libkern', 'Mach'):
    if keyboard and name == 'IOPCIFamily':
        continue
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
cls = '12' + binary.name
derived = table(binary, cls)
require(len(base) == len(derived) == 328, 'vtable size drift')
for i, (old, new) in enumerate(zip(base, derived)):
    if old & new:
        continue
    if '___cxa_pure_virtual' in old:
        require(f'__ZNK{cls}19newReportDescriptorEPP18IOMemoryDescriptor' in new,
                'newReportDescriptor ABI')
        print('newReportDescriptor slot', i)
        continue
    # Compare mangled method names/signatures after stripping the class.
    def methods(names):
        return {re.sub(r'^__ZN(K?)(?:11IOHIDDevice|12FLMHTouchpad|12FLMHKeyboard|9IOService|8OSObject)', r'\1', n)
                for n in names}
    require(methods(old) & methods(new), f'slot {i}: {old} -> {new}')
if keyboard:
    for method in ('newVendorIDNumber', 'newProductIDNumber', 'newManufacturerString', 'newProductString'):
        symbol = f'__ZNK12FLMHKeyboard{len(method)}{method}Ev'
        slots = [i for i, names in enumerate(derived) if symbol in names]
        require(len(slots) == 1, f'missing keyboard override {method}')
        print(method, 'slot', slots[0])
print(len(base), 'IOHIDDevice slots checked')

if keyboard:
    match = dict(IOProviderClass="IOACPIPlatformDevice", IONameMatch="PNP0303") if start else dict(IOProviderClass="FLMHSet1Provider")
    driver = "FLMHSet1Provider" if start else "FLMHKeyboard"
    match.update(IOClass=driver, CFBundleIdentifier="org.hacktion.FLMHKeyboard")
    require(info["IOKitPersonalities"] == {driver: match}, "keyboard START personality mismatch")

# The PCI or ACPI owner inherits IOService. Unlike the kexts the release kernel
# uses unslid virtual addresses, with segment-specific file offsets.
kernel = providers['kernel']
symbols = {}
addresses = {}
for value, symbol in re.findall(r'^([0-9a-f]{16}) . (\S+)$', run('nm', '-n', kernel), re.M):
    addresses[symbol] = int(value, 16)
    symbols.setdefault(int(value, 16), set()).add(symbol)
vt = addresses['__ZTV9IOService']
vm, offset = re.search(r'segname __DATA_CONST\s+vmaddr (0x\w+)\s+vmsize \S+\s+fileoff (\d+)',
                       run('otool', '-l', kernel)).groups()
owner_class = '16FLMHSet1Provider' if keyboard else '8FLMHLpss'
owner_slots = table(binary, owner_class)
require(len(owner_slots) == 266 and addresses['_kOSBooleanTrue'] - vt == 8 * 269,
        'IOService vtable size drift')
pointers = struct.unpack_from('<266Q', kernel.read_bytes(), int(offset) + vt - int(vm, 16) + 16)
for i, (pointer, actual) in enumerate(zip(pointers, owner_slots)):
    expected = symbols[pointer]
    override = {re.sub(r'^__ZN(K?)(9IOService|8OSObject)', r'__ZN\g<1>' + owner_class, name)
                .replace('EjPS_', 'EjP9IOService').replace('EPS_', 'EP9IOService').replace('EmPS_', 'EmP9IOService')
                for name in expected}
    require((expected | override) & actual, f'IOService slot {i}: {expected} -> {actual}')
    if '__ZN9IOService13setPowerStateEmPS_' in expected:
        require((f'__ZN{owner_class}13setPowerStateEmP9IOService' if start else
                 '__ZN9IOService13setPowerStateEmPS_') in actual, 'PM owner override')
        print('setPowerState slot', i)
print(len(owner_slots), 'IOService slots checked')

if keyboard:
    sys.exit(0)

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
        if isinstance(entry, dict) and entry.get('VendorID') == 0x464c:
            require(entry.get('ProductID') != 0x4d48 and 0x4d48 not in entry.get('ProductIDArray', []),
                    f'local PS/2 identity collision in {path}')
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
