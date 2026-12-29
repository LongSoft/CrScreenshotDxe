#!/usr/bin/env python3
"""Tests CrScreenshotDxe in QEMU: boots UEFI firmware into its shell, loads the driver from a FAT disk, presses
LCtrl + LAlt + F12, and compares the PNG file on the disk with QEMU's own dump of the screen.

Usage: python3 ci/test.py ARCH DRIVER [--case NAME] [--jobs N] [--firmware FILE --variables FILE]
                          [--shell FILE] [--built-in] [--out FOLDER] [--timeout SECONDS]
  ARCH          X64 or AARCH64
  DRIVER        the CrScreenshotDxe.efi to test
  --case        run only this case, can be repeated; all of them by default
  --shell       a Shell.efi to boot from the disk, for firmware without a shell of its own
  --built-in    the driver is a part of the firmware already, so don't load it

On Ubuntu 24.04 it needs the packages mtools, python3-pil, and qemu-system-x86 with ovmf or qemu-system-arm with
qemu-efi-aarch64. The folder of --out gets the files of each case: the disk, the serial output, the screen dumps and
the screenshots.
"""
import argparse
import concurrent.futures
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time

from PIL import Image, ImageChops

MACHINES = {
    'X64': {
        'qemu': ['qemu-system-x86_64', '-machine', 'q35', '-cpu', 'max', '-vga', 'std'],
        'firmware': '/usr/share/OVMF/OVMF_CODE_4M.fd',
        'variables': '/usr/share/OVMF/OVMF_VARS_4M.fd',
        'keyboard': [],  # The PS/2 keyboard is a part of the machine
        'debug': ['-global', 'isa-debugcon.iobase=0x402', '-debugcon'],
        'USB keyboard': ['-device', 'usb-kbd,bus=usb.0'],
        'second screen': ['-device', 'secondary-vga,id=second'],
    },
    'AARCH64': {
        'qemu': ['qemu-system-aarch64', '-machine', 'virt', '-cpu', 'cortex-a72', '-device', 'virtio-gpu-pci'],
        'firmware': '/usr/share/AAVMF/AAVMF_CODE.no-secboot.fd',
        'variables': '/usr/share/AAVMF/AAVMF_VARS.fd',
        'keyboard': ['-device', 'usb-kbd,bus=usb.0'],
    },
}
PROMPT = re.compile(r'(Shell|FS\d+:\\[^>\r\n]*)> ')
CONTROL = re.compile(r'\x1b\[[0-9;?]*[A-Za-z]|\x1b[()][A-Z0-9]|[\x00\x0e\x0f]')


COLORS = {'yellow': (255, 255, 0), 'blue': (0, 0, 255), 'red': (255, 0, 0), 'green': (0, 255, 0)}


class Failed(Exception):
    pass


class Machine:
    """QEMU with the firmware's console on a serial port, and with QMP for the keyboard and the screen"""

    def __init__(self, folder, args, timeout):
        self.folder, self.timeout, self.text = folder, timeout, ''
        self.log = open(os.path.join(folder, 'serial.log'), 'wb')
        ours, qemus = socket.socketpair()
        serial, serial_qemu = socket.socketpair()
        for s in (qemus, serial_qemu):
            s.set_inheritable(True)
        args = args + ['-chardev', 'socket,id=qmp,fd=%d' % qemus.fileno(), '-mon', 'chardev=qmp,mode=control',
                       '-chardev', 'socket,id=com,fd=%d' % serial_qemu.fileno(), '-serial', 'chardev:com']
        self.process = subprocess.Popen(args, pass_fds=(qemus.fileno(), serial_qemu.fileno()))
        qemus.close()
        serial_qemu.close()
        self.serial, self.qmp = serial, ours.makefile('rw', encoding='utf-8')
        self.qmp_socket = ours
        ours.settimeout(60)
        json.loads(self.qmp.readline())
        self.command('qmp_capabilities')

    def command(self, name, **arguments):
        self.qmp.write(json.dumps({'execute': name, 'arguments': arguments}) + '\n')
        self.qmp.flush()
        while True:
            answer = json.loads(self.qmp.readline())
            if 'error' in answer:
                raise Failed('QEMU refused %s: %s' % (name, answer['error']['desc']))
            if 'return' in answer:
                return answer['return']

    def read(self, seconds):
        """Collects what the firmware prints for so long"""
        end = time.monotonic() + seconds
        while (left := end - time.monotonic()) > 0:
            self.serial.settimeout(left)
            try:
                data = self.serial.recv(65536)
            except TimeoutError:
                return
            if not data:
                raise Failed('QEMU has ended')
            self.log.write(data)
            self.log.flush()
            self.text = CONTROL.sub('', self.text + data.decode('utf-8', 'replace'))

    def wait(self, what, text, seconds=None):
        end = time.monotonic() + (seconds or self.timeout)
        while not re.search(text, self.text):
            if time.monotonic() > end:
                raise Failed('no %s after %d seconds' % (what, seconds or self.timeout))
            self.read(0.2)

    def shell(self, line, seconds=None):
        """Types a command into the shell and waits until it is ready for the next one. Returns what it printed"""
        self.text = ''
        for c in line + '\r':
            self.serial.sendall(c.encode())
            self.read(0.02)
        self.wait('prompt after "%s"' % line, PROMPT, seconds)
        return self.text

    def colors(self, seconds):
        """The colors of the top left pixel that show up for so long: the driver draws its status there"""
        seen, end = [], time.monotonic() + seconds
        while time.monotonic() < end:
            with_square = self.screen('status').getpixel((0, 0))
            if with_square not in seen:
                seen.append(with_square)
            self.read(0.05)
        return seen

    def screen(self, name, **device):
        path = os.path.join(self.folder, name + '.ppm')
        self.command('screendump', filename=path, **device)
        with Image.open(path) as image:
            return image.convert('RGB')

    def press(self, *keys, hold=100):
        self.command('send-key', keys=[{'type': 'qcode', 'data': k} for k in keys], **{'hold-time': hold})

    def type(self, line, seconds=None):
        """The same as shell, but on the keyboard"""
        self.text = ''
        for c in line + '\n':
            shift = ['shift'] if c.isupper() else []
            self.press(*shift, {' ': 'spc', '-': 'minus', '\n': 'ret'}.get(c, c.lower()), hold=20)
            self.read(0.1)
        self.wait('prompt after "%s" on the keyboard' % line, PROMPT, seconds)
        return self.text

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait()
        self.log.close()


def make_disk(path, driver, shell=None, arch=None):
    """A FAT32 disk with the driver and maybe a shell to boot, without a partition table"""
    with open(path, 'wb') as f:
        f.truncate(64 << 20)
    subprocess.run(['mformat', '-i', path, '-F', '-v', 'CRSTEST', '::'], check=True)
    subprocess.run(['mcopy', '-i', path, driver, '::/CrScreenshotDxe.efi'], check=True)
    # Keeps the shell from waiting for a key, and tells that it is there
    script = path + '.nsh'
    with open(script, 'w', newline='') as f:
        f.write('@echo -off\r\necho SHELL-IS-UP\r\nfs0:\r\n')
    subprocess.run(['mcopy', '-i', path, script, '::/startup.nsh'], check=True)
    os.remove(script)
    if shell:
        subprocess.run(['mmd', '-i', path, '::/EFI', '::/EFI/BOOT'], check=True)
        subprocess.run(['mcopy', '-i', path, shell, '::/EFI/BOOT/BOOT%s.EFI' % {'X64': 'X64', 'AARCH64': 'AA64'}[arch]], check=True)


def files_of(disk, folder):
    """Copies the files of the disk to a folder and returns the screenshots and the names of the other ones"""
    os.makedirs(folder, exist_ok=True)
    subprocess.run(['mcopy', '-s', '-n', '-i', disk, '::/*', folder], check=True)
    names = sorted(os.listdir(folder))
    return [n for n in names if n.lower().endswith('.png')], [n for n in names if not n.lower().endswith('.png')]


def run(case, arch, args):
    folder = os.path.join(args.out, arch + '-' + case.__name__)
    shutil.rmtree(folder, ignore_errors=True)
    os.makedirs(folder)
    machine = MACHINES[arch]
    if getattr(case, 'needs', None) and case.needs not in machine:
        return 'skipped, this machine has no ' + case.needs
    disk = os.path.join(folder, 'disk.img')
    make_disk(disk, args.driver, args.shell, arch)
    variables = os.path.join(folder, 'variables.fd')
    shutil.copyfile(args.variables or machine['variables'], variables)
    firmware = args.firmware or machine['firmware']
    command = machine['qemu'] + [
        '-m', '512', '-display', 'none', '-nic', 'none', '-action', 'shutdown=poweroff',
        '-drive', 'if=pflash,unit=0,format=raw,readonly=on,file=' + firmware,
        '-drive', 'if=pflash,unit=1,format=raw,file=' + variables,
        '-device', 'qemu-xhci,id=usb', *machine['keyboard'],
        '-drive', 'if=none,id=stick,format=raw,file=%s%s' % (disk, getattr(case, 'drive', '')),
        '-device', 'usb-storage,bus=usb.0,drive=stick,removable=on']
    if getattr(case, 'needs', None):
        command += machine[case.needs]
    log = os.path.join(folder, 'debug.log')
    if 'debug' in machine:
        command += machine['debug'] + ['file:' + log]
    if hasattr(case, 'prepare'):
        command += case.prepare(disk, folder, args)
    qemu = Machine(folder, command, args.timeout)
    qemu.built_in = args.built_in
    try:
        qemu.wait('shell', 'SHELL-IS-UP')
        qemu.wait('prompt', PROMPT)
        started = time.monotonic()
        said = case(qemu, disk, folder)
        return '%s (%.0f s)' % (said, time.monotonic() - started)
    finally:
        qemu.close()
        # Only firmware of a DEBUG build writes something there. On AARCH64 it is among the serial output
        for path in (log, os.path.join(folder, 'serial.log')):
            if os.path.exists(path):
                with open(path, encoding='utf-8', errors='replace') as f:
                    bad = re.search(r'^.*\bASSERT\b.*$', f.read(), re.M)
                if bad:
                    raise Failed('the firmware says: ' + bad.group(0).strip())


def load(qemu):
    if qemu.built_in:
        return
    out = qemu.shell('load CrScreenshotDxe.efi')
    if not re.search(r"loaded at [0-9A-F]+ - Success", out):
        raise Failed('the shell did not load the driver: ' + out)


def shoot(qemu, status='green', seconds=None):
    """Presses the keys, checks the color of the status and that the shell still gets what is typed.
    Returns the screen as it was before"""
    qemu.read(1)
    before = qemu.screen('before')
    qemu.press('ctrl', 'alt', 'f12')
    seen = qemu.colors(4)
    if COLORS[status] not in seen or len([c for c in seen if c in COLORS.values()]) != 1:
        raise Failed('the status is not %s, the colors were %s' % (status, seen))
    if qemu.screen('after').getpixel((0, 0)) != before.getpixel((0, 0)):
        raise Failed('the status square is still on the screen')
    if not re.search('still-alive.*still-alive', qemu.type('echo still-alive', seconds), re.S):
        raise Failed('keys got lost after the screenshot: ' + repr(qemu.text[-200:]))
    return before


def shutdown(qemu, disk, folder):
    """Lets the firmware end the machine, so that everything is on the disk"""
    qemu.serial.sendall(b'reset -s\r')
    try:
        qemu.process.wait(60)
    except subprocess.TimeoutExpired:
        raise Failed('the shell does not shut the machine down')
    return files_of(disk, os.path.join(folder, 'files'))


def check(folder, pictures, screens):
    """Every picture has to be equal to one of the screens, and every screen has to have one picture"""
    if len(pictures) != len(screens):
        raise Failed('%d screenshots instead of %d: %s' % (len(pictures), len(screens), ', '.join(pictures)))
    left = list(screens)
    for name in pictures:
        with Image.open(os.path.join(folder, 'files', name)) as picture:
            picture = picture.convert('RGB')
        same = [s for s in left if s.size == picture.size and not ImageChops.difference(s, picture).getbbox()]
        if not same:
            raise Failed('%s with %dx%d pixels is not equal to the screen' % (name, *picture.size))
        left.remove(same[0])
    return 'equal to the screen: ' + ', '.join(pictures)


def clean(names):
    """Fails if the driver leaves something else than screenshots on the disk"""
    more = set(names) - {'CrScreenshotDxe.efi', 'startup.nsh', 'NvVars', 'EFI'}
    if more:
        raise Failed('other files are on the disk: ' + ', '.join(sorted(more)))


def one_screenshot(qemu, disk, folder):
    """One press of the keys gives one PNG file, equal to the screen, and the shell goes on"""
    load(qemu)
    before = shoot(qemu)
    pictures, others = shutdown(qemu, disk, folder)
    clean(others)
    return check(folder, pictures, [before])


def usb_keyboard(qemu, disk, folder):
    """The same with a USB keyboard beside the PS/2 one"""
    return one_screenshot(qemu, disk, folder)


def two_presses(qemu, disk, folder):
    """The second press gives a second file"""
    load(qemu)
    screens = [shoot(qemu), shoot(qemu)]
    pictures, others = shutdown(qemu, disk, folder)
    clean(others)
    return check(folder, pictures, screens)


def two_screens(qemu, disk, folder):
    """Two graphics cards give one file while both show the same, and two files when they don't"""
    load(qemu)
    screens = [shoot(qemu)]
    # Without the console's drivers the second one keeps its picture, and only the first one shows what comes next
    handles = re.findall(r'^([0-9A-F]+): ConsoleOut .*GraphicsOutput', qemu.shell('dh -p GraphicsOutput'), re.M)
    if len(handles) != 2:
        raise Failed('the firmware uses %d screens instead of two' % len(handles))
    qemu.shell('disconnect ' + handles[1])
    qemu.shell('echo only-on-the-first-screen')
    qemu.read(1)
    screens += [qemu.screen('first'), qemu.screen('second', device='second')]
    if screens[1].size == screens[2].size and not ImageChops.difference(screens[1], screens[2]).getbbox():
        raise Failed('both screens still show the same')
    shoot(qemu)
    pictures, others = shutdown(qemu, disk, folder)
    clean(others)
    return check(folder, pictures, screens)


def names_taken(qemu, disk, folder):
    """Files that are there already are kept"""
    load(qemu)
    before = shoot(qemu)
    pictures, others = shutdown(qemu, disk, folder)
    old = [n for n in pictures if n.startswith('0100')]
    for n in old:
        with open(os.path.join(folder, 'files', n), 'rb') as f:
            if f.read() != OLD:
                raise Failed('the driver has overwritten ' + n)
    if len(old) != TAKEN:
        raise Failed('%d of %d files are left' % (len(old), TAKEN))
    clean(others)
    return check(folder, [n for n in pictures if n not in old], [before])


def read_only_disk(qemu, disk, folder):
    """Without a writable disk the status is yellow"""
    load(qemu)
    shoot(qemu, 'yellow')
    pictures, others = shutdown(qemu, disk, folder)
    clean(others)
    return check(folder, pictures, [])


def stick_and_disk(qemu, disk, folder):
    """The screenshot goes to the USB stick and not to the internal disk, whichever comes first"""
    qemu.shell('fs0:')
    if 'CrScreenshotDxe.efi' not in qemu.shell('ls'):
        qemu.shell('fs1:')
    load(qemu)
    before = shoot(qemu)
    pictures, others = shutdown(qemu, disk, folder)
    clean(others)
    wrong, _ = files_of(os.path.join(folder, 'internal.img'), os.path.join(folder, 'internal'))
    if wrong:
        raise Failed('the screenshot is on the internal disk')
    return check(folder, pictures, [before])


def driver_variable(qemu, disk, folder):
    """The firmware loads the driver itself, because of a Driver#### variable"""
    out = qemu.shell('bcfg driver add 0 CrScreenshotDxe.efi Screenshots')
    if 'Add Driver0000' not in out:
        raise Failed('bcfg: ' + out)
    qemu.text = ''
    qemu.serial.sendall(b'reset\r')
    qemu.wait('shell after the reset', 'SHELL-IS-UP')
    qemu.wait('prompt', PROMPT)
    before = shoot(qemu)
    pictures, others = shutdown(qemu, disk, folder)
    clean(others)
    return check(folder, pictures, [before])


def take_names(disk, folder, args):
    """A file for every second in which the test can press the keys"""
    names = []
    for i in range(TAKEN):
        names.append(os.path.join(folder, '0100%02d%02d.png' % (i // 60, i % 60)))
        with open(names[-1], 'wb') as f:
            f.write(OLD)
    subprocess.run(['mcopy', '-i', disk, *names, '::/'], check=True)
    for n in names:
        os.remove(n)
    return ['-rtc', 'base=2026-01-01T00:00:00']


def internal_disk(disk, folder, args):
    path = os.path.join(folder, 'internal.img')
    make_disk(path, args.driver)
    subprocess.run(['mdel', '-i', path, '::/CrScreenshotDxe.efi'], check=True)
    return ['-drive', 'if=none,id=internal,format=raw,file=' + path, '-device', 'virtio-blk-pci,drive=internal']


OLD, TAKEN = b'not a screenshot', 300
usb_keyboard.needs = 'USB keyboard'
two_screens.needs = 'second screen'
read_only_disk.drive = ',readonly=on'
names_taken.prepare = take_names
stick_and_disk.prepare = internal_disk

CASES = [one_screenshot, usb_keyboard, two_presses, two_screens, names_taken, read_only_disk, stick_and_disk, driver_variable]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('arch', choices=MACHINES)
    parser.add_argument('driver')
    parser.add_argument('--case', action='append', choices=[c.__name__ for c in CASES])
    parser.add_argument('--firmware')
    parser.add_argument('--variables')
    parser.add_argument('--shell')
    parser.add_argument('--built-in', action='store_true')
    parser.add_argument('--out', default='test-results')
    parser.add_argument('--timeout', type=int, default=180)
    parser.add_argument('--jobs', type=int, default=2, help='how many cases run at the same time')
    args = parser.parse_args()
    bad = 0

    def result(case):
        try:
            return 'ok  ', run(case, args.arch, args)
        except Failed as e:
            return 'FAIL', e

    cases = [c for c in CASES if not args.case or c.__name__ in args.case]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for case, (word, said) in zip(cases, pool.map(result, cases)):
            print('%s %s %s: %s' % (word, args.arch, case.__name__, said), flush=True)
            bad += word == 'FAIL'
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
