## @file
#  Builds CrScreenshotDxe on its own, without adding it to the DSC file of another package.
#
#  The folder of this repository has to be named CrScreenshotDxe and to lie in the EDK2 workspace,
#  with EDK2 itself in PACKAGES_PATH:
#
#    build -p CrScreenshotDxe/ci/CrScreenshotDxe.dsc -a X64 -t GCC -b RELEASE
##

[Defines]
  PLATFORM_NAME                  = CrScreenshotDxe
  PLATFORM_GUID                  = 6F0C2D0B-6B0E-4C53-9C0B-5C3C5E0B7A41
  PLATFORM_VERSION               = 1.0
  DSC_SPECIFICATION              = 0x0001001C
  OUTPUT_DIRECTORY               = Build/CrScreenshotDxe
  SUPPORTED_ARCHITECTURES        = IA32|X64|AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE|NOOPT
  SKUID_IDENTIFIER               = DEFAULT

!include MdePkg/MdeLibs.dsc.inc

[LibraryClasses]
  BaseLib|MdePkg/Library/BaseLib/BaseLib.inf
  BaseMemoryLib|MdePkg/Library/BaseMemoryLib/BaseMemoryLib.inf
  DebugLib|MdePkg/Library/BaseDebugLibNull/BaseDebugLibNull.inf
  PcdLib|MdePkg/Library/BasePcdLibNull/BasePcdLibNull.inf
  PrintLib|MdePkg/Library/BasePrintLib/BasePrintLib.inf
  UefiBootServicesTableLib|MdePkg/Library/UefiBootServicesTableLib/UefiBootServicesTableLib.inf
  UefiDriverEntryPoint|MdePkg/Library/UefiDriverEntryPoint/UefiDriverEntryPoint.inf
  UefiRuntimeServicesTableLib|MdePkg/Library/UefiRuntimeServicesTableLib/UefiRuntimeServicesTableLib.inf

[Components]
  CrScreenshotDxe/CrScreenshotDxe.inf
