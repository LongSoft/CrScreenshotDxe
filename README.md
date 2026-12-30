# CrScreenshotDxe
UEFI DXE driver to take screenshots from GOP-compatible graphic consoles.

[This blog post in Russian](http://habrahabr.ru/post/274463/) explains more, here is just a description and usage.

## Description
This DXE driver tries to register keyboard shortcut (LCtrl + LAlt + F12) handler for all text input devices. The handler tries to find a writable FS, enumerates all GOP-capable video devices, takes screenshots from them and saves the result as PNG files on that writable FS. Removable drives are tried first. If several video devices show the same picture, it is saved only once.

The main goal is to be able to make BIOS Setup screenshots for systems without serial console redirection support, but it can also be used to take screenshot from UEFI shell, UEFI apps and UEFI bootloaders. 

To start the driver, you can either:
- Integrate it into DXE volume of your UEFI firmware using [UEFITool](https://github.com/LongSoft/UEFITool) or any other suitable software (don't forget a DepEx section to prevent too early start)
- Add it to an OptionROM of a PCIe device (will try it once I have a device needed)
- Let BDS dispatcher load it by copying it to ESP and creating a DriverXXXX variable, for example with `bcfg driver add 0 fs0:\CrScreenshotDxe.efi "CrScreenshotDxe"` in UEFI Shell (`bcfg driver rm 0` removes it)
- Load it from UEFI Shell with load command

The driver is not signed. With Secure Boot enabled the firmware doesn't load it from a file, unless you sign it with a key that the firmware trusts, so disable Secure Boot while you take screenshots.

## Build
It's a normal EDK2-compatible DXE driver, just add it to your package's DSC file to include in the build process.

To build it on its own, clone it next to EDK2 and use the DSC file from the `ci` folder. The [CI workflow](.github/workflows/main.yml) has all steps for GCC and Visual Studio. It builds the driver for X64, IA32 and AARCH64 and tests all of them:
```
build -p CrScreenshotDxe/ci/CrScreenshotDxe.dsc -a X64 -t GCC -b RELEASE
```

`ci/test.py` tests the driver in QEMU, its docstring tells how to use it.

## Usage
Load the driver, insert FAT32-formatted USB drive and press LCtrl + LAlt + F12 to take screenshots from all GOP-compatible graphic consoles available at the moment. 

The files are named after the current date and time, for example `20261230_235959.png`. If several screens show different pictures, all files of one key press have the same time, and the second one ends with `_2`, the third one with `_3` and so on. Existing files are never overwritten.

To indicate its status, the driver shows a small colored rectangle in top-left corner of the screen for half a second.

Rectangle color codes:
- White  - driver is loaded and has found a keyboard. If there is none yet, it waits for one
- Yellow - no writable FS found, screenshot is not taken
- Blue   - all GOPs are pitch black, screenshot is not taken
- Red    - something went wrong, at least one screenshot is not saved
- Green  - all screenshots are taken and saved to PNG files
