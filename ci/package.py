#!/usr/bin/env python3
"""Packs a built CrScreenshotDxe: the .efi file, the same as an .ffs file to insert into a DXE volume, its .depex, and
the license.

Usage: python3 ci/package.py ARCH OUTPUT_FOLDER
Needs WORKSPACE and EDK_TOOLS_PATH as edksetup.sh sets them, and the RELEASE build of the GCC toolchain.
"""
import os
import re
import subprocess
import sys
import tempfile
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAME = 'CrScreenshotDxe'


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    arch, out = sys.argv[1:]
    build = os.path.join(os.environ['WORKSPACE'], 'Build', NAME, 'RELEASE_GCC', arch)
    efi = os.path.join(build, NAME + '.efi')
    depex = os.path.join(build, NAME, NAME, 'OUTPUT', NAME + '.depex')
    with open(os.path.join(REPO, NAME + '.inf'), encoding='utf-8') as f:
        inf = dict(re.findall(r'^\s*(\w+)\s*=\s*(\S+)', f.read(), re.M))

    def tool(name, *args):
        subprocess.run([os.path.join(os.environ['EDK_TOOLS_PATH'], 'Source', 'C', 'bin', name), *args], check=True)

    os.makedirs(out, exist_ok=True)
    with tempfile.TemporaryDirectory() as folder:
        def path(name):
            return os.path.join(folder, name)

        tool('GenSec', '-s', 'EFI_SECTION_DXE_DEPEX', '-o', path('depex'), depex)
        tool('GenSec', '-s', 'EFI_SECTION_PE32', '-o', path('pe32'), efi)
        tool('GenSec', '-s', 'EFI_SECTION_USER_INTERFACE', '-n', NAME, '-o', path('ui'))
        tool('GenSec', '--sectionalign', '4', '--sectionalign', '4', '-o', path('sections'), path('pe32'), path('ui'))
        tool('GenSec', '-s', 'EFI_SECTION_COMPRESSION', '-c', 'PI_STD', '-o', path('compressed'), path('sections'))
        tool('GenFfs', '-t', 'EFI_FV_FILETYPE_DRIVER', '-g', inf['FILE_GUID'], '-o', path('ffs'),
             '-i', path('depex'), '-i', path('compressed'))
        package = os.path.join(out, '%s_v%s_%s.zip' % (NAME, inf['VERSION_STRING'], arch.lower()))
        with zipfile.ZipFile(package, 'w', zipfile.ZIP_DEFLATED) as z:
            z.write(efi, NAME + '.efi')
            z.write(path('ffs'), NAME + '.ffs')
            z.write(depex, NAME + '.depex')
            z.write(os.path.join(REPO, 'LICENSE'), 'LICENSE')
    print(package, os.path.getsize(package))


if __name__ == '__main__':
    main()
