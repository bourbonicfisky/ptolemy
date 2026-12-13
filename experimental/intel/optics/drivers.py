"""Read exact ATI PCI matches from a trusted Snow Leopard Extensions directory."""
import argparse
from pathlib import Path
import plistlib
import re
import subprocess


def ids(personality):
    names = personality.get('IONameMatch', [])
    for name in [names] if isinstance(names, str) else names:
        match = re.fullmatch(r'pci1002,([0-9a-f]{4})', name, re.I)
        if match:
            yield int(match[1], 16)
    for key in ('IOPCIMatch', 'IOPCIPrimaryMatch'):
        for word in personality.get(key, '').split():
            # Exclude masks, especially the vendor-only ATISupport match.
            match = re.fullmatch(r'0x([0-9a-f]{4})1002', word, re.I)
            if match:
                yield int(match[1], 16)


def matches(root):
    categories = {'IOFramebuffer': {}, 'IOAccelerator': {}}
    for bundle in sorted(root.glob('ATI*.kext')):
        info = plistlib.loads((bundle / 'Contents/Info.plist').read_bytes())
        for personality in info.get('IOKitPersonalities', {}).values():
            table = categories.get(personality.get('IOMatchCategory'))
            if table is None or personality.get('IOProviderClass') != 'IOPCIDevice':
                continue
            for device in ids(personality):
                table.setdefault(device, set()).add(bundle.stem)
    return categories['IOFramebuffer'], categories['IOAccelerator']


def inspect(root):
    controllers, accelerators = matches(root)
    common = sorted(controllers.keys() & accelerators.keys())
    if not common:
        raise SystemExit('No paired exact ATI matches')
    for device in common:
        print(f'1002:{device:04x}', *sorted(controllers[device]), *sorted(accelerators[device]))
    for bundle in ('ATI1600Controller.kext', 'ATIRadeonX1000.kext',
                   'ATIRadeonX1000GA.plugin', 'ATIRadeonX1000GLDriver.bundle'):
        contents = root / bundle / 'Contents'
        info = plistlib.loads((contents / 'Info.plist').read_bytes())
        executable = contents / 'MacOS' / info['CFBundleExecutable']
        archs = subprocess.check_output(['lipo', '-archs', executable], text=True).split()
        print(bundle, *archs)
        if 'x86_64' not in archs:
            raise SystemExit(f'{bundle} lacks x86_64')
    if ('ATI1600Controller' not in controllers.get(0x71c5, set()) or
            'ATIRadeonX1000' not in accelerators.get(0x71c5, set())):
        raise SystemExit('Missing X1600 controller or accelerator match')
    print('R300 1002:4e44 exact accelerators:', sorted(accelerators.get(0x4e44, set())))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('extensions', type=Path)
    inspect(parser.parse_args().extensions)
