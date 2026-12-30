/* CrScreenshotDxe.c

Copyright (c) 2016, Nikolaj Schlej, All rights reserved.

Redistribution and use in source and binary forms, 
with or without modification, are permitted provided that the following conditions are met:
- Redistributions of source code must retain the above copyright notice, 
  this list of conditions and the following disclaimer.
- Redistributions in binary form must reproduce the above copyright notice, 
  this list of conditions and the following disclaimer in the documentation 
  and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" 
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, 
THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. 
IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, 
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, 
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) 
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT 
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, 
EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

*/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleTextInEx.h>
#include <Protocol/SimpleFileSystem.h>

#include "lodepng.h" //PNG encoding library
#include "AppleEventMin.h" // Mac-specific keyboard input

// Determines the size of status square
#define STATUS_SQUARE_SIDE 5
#define STATUS_SQUARE_SIZE (STATUS_SQUARE_SIDE * STATUS_SQUARE_SIDE)

// Several screens and several screenshots in one second are numbered
#define MAX_FILE_NUMBER 9999

// The longest name is 0-terminated "YYYYMMDD_hhmmss_NNNN.png"
#define FILE_NAME_LENGTH (8+1+6+1+4+4+1)

STATIC
EFI_GUID
mAppleEventProtocolGuid = APPLE_EVENT_PROTOCOL_GUID;

// Signaled by the key handlers, its notification function takes the screenshots
STATIC
EFI_EVENT
mScreenshotEvent = NULL;

// Set as soon as the keys are registered with a SimpleTextInputEx instance
STATIC
BOOLEAN
mSimpleTextInExUsed = FALSE;

STATIC
BOOLEAN
IsRemovable (
    IN EFI_HANDLE Handle
    )
{
    EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
    EFI_STATUS Status = gBS->HandleProtocol(Handle, &gEfiBlockIoProtocolGuid, (VOID **) &BlockIo);
    return !EFI_ERROR (Status) && BlockIo->Media->RemovableMedia;
}

STATIC
EFI_STATUS
OpenWritableFs (
    IN  EFI_HANDLE        Handle,
    OUT EFI_FILE_PROTOCOL **WritableFs
    )
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *SimpleFs = NULL;
    EFI_FILE_PROTOCOL *Fs = NULL;
    EFI_FILE_PROTOCOL *File = NULL;
    
    // Get protocol pointer for current volume
    EFI_STATUS Status = gBS->HandleProtocol(Handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **) &SimpleFs);
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "OpenWritableFs: gBS->HandleProtocol returned %r\n", Status));
        return Status;
    }
    
    // Open the volume
    Status = SimpleFs->OpenVolume(SimpleFs, &Fs);
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "OpenWritableFs: SimpleFs->OpenVolume returned %r\n", Status));
        return Status;
    }
    
    // Try opening a file for writing
    Status = Fs->Open(Fs, &File, L"crsdtest.fil", EFI_FILE_MODE_CREATE | EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "OpenWritableFs: Fs->Open returned %r\n", Status));
        Fs->Close(Fs);
        return Status;
    }
    
    // Writable FS found
    File->Delete(File);
    *WritableFs = Fs;
    return EFI_SUCCESS;
}

STATIC
EFI_STATUS
FindWritableFs (
    OUT EFI_FILE_PROTOCOL **WritableFs
    )
{
    EFI_HANDLE *HandleBuffer = NULL;
    UINTN      HandleCount = 0;
    UINTN      Pass;
    UINTN      i;
    
    // Locate all the simple file system devices in the system
    EFI_STATUS Status = gBS->LocateHandleBuffer(ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &HandleCount, &HandleBuffer);
    if (EFI_ERROR (Status)) {
        return Status;
    }
    
    // Try removable volumes first, so that a USB drive is used and not the system partition of a disk
    Status = EFI_NOT_FOUND;
    for (Pass = 0; Pass < 2 && EFI_ERROR (Status); Pass++) {
        for (i = 0; i < HandleCount && EFI_ERROR (Status); i++) {
            if (IsRemovable(HandleBuffer[i]) == (Pass == 0)) {
                Status = OpenWritableFs(HandleBuffer[i], WritableFs);
            }
        }
    }
    
    // Free memory
    gBS->FreePool(HandleBuffer);
    
    return Status;
}

STATIC
EFI_STATUS
CreateScreenshotFile (
    IN  EFI_FILE_PROTOCOL *Fs,
    IN  EFI_TIME          *Time, // NULL without a clock
    OUT EFI_FILE_PROTOCOL **File
    )
{
    CHAR16     BaseName[FILE_NAME_LENGTH];
    CHAR16     FileName[FILE_NAME_LENGTH];
    EFI_STATUS Status = EFI_VOLUME_FULL;
    UINTN      i;
    
    if (Time != NULL) {
        UnicodeSPrint(BaseName, sizeof(BaseName), L"%04d%02d%02d_%02d%02d%02d", Time->Year, Time->Month, Time->Day, Time->Hour, Time->Minute, Time->Second);
    }
    else {
        UnicodeSPrint(BaseName, sizeof(BaseName), L"screenshot");
    }
    
    // Take the first free name: without a number, then with 2, 3 and so on
    UnicodeSPrint(FileName, sizeof(FileName), L"%s.png", BaseName);
    for (i = 2; i <= MAX_FILE_NUMBER; i++) {
        Status = Fs->Open(Fs, File, FileName, EFI_FILE_MODE_READ, 0);
        if (EFI_ERROR (Status)) {
            Status = Fs->Open(Fs, File, FileName, EFI_FILE_MODE_CREATE | EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
            break;
        }
        (*File)->Close(*File);
        Status = EFI_VOLUME_FULL;
        UnicodeSPrint(FileName, sizeof(FileName), L"%s_%d.png", BaseName, i);
    }
    
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "CreateScreenshotFile: Fs->Open of %s returned %r\n", FileName, Status));
    }
    return Status;
}

STATIC
EFI_STATUS
SaveImage (
    IN EFI_FILE_PROTOCOL             *Fs,
    IN EFI_TIME                      *Time,  // NULL without a clock
    IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Image, // Already in RGBA format
    IN UINT32                        ScreenWidth,
    IN UINT32                        ScreenHeight
    )
{
    EFI_FILE_PROTOCOL *File = NULL;
    UINT8      *PngFile = NULL;
    size_t     PngFileSize = 0;   // Size in bytes
    UINTN      WrittenSize;
    unsigned   Error;
    EFI_STATUS Status;
    
    // Encode raw RGB image to PNG format
    Error = lodepng_encode32_checked(&PngFile, &PngFileSize, (CONST UINT8*)Image, ScreenWidth, ScreenHeight);
    if (Error) {
        DEBUG((DEBUG_ERROR, "SaveImage: lodepng_encode32 returned %d\n", Error));
        lodepng_free(PngFile);
        return EFI_OUT_OF_RESOURCES;
    }
    
    // Write PNG image into a new file
    Status = CreateScreenshotFile(Fs, Time, &File);
    if (!EFI_ERROR (Status)) {
        WrittenSize = PngFileSize;
        Status = File->Write(File, &WrittenSize, PngFile);
        if (!EFI_ERROR (Status) && WrittenSize != PngFileSize) {
            Status = EFI_VOLUME_FULL;
        }
        if (!EFI_ERROR (Status)) {
            Status = File->Close(File);
        }
        else {
            // Don't leave a broken file behind
            DEBUG((DEBUG_ERROR, "SaveImage: File->Write returned %r\n", Status));
            File->Delete(File);
        }
    }
    
    lodepng_free(PngFile);
    return Status;
}

STATIC
VOID
ShowStatus (
    IN UINT8 Red, 
    IN UINT8 Green, 
    IN UINT8 Blue
    )
{
    UINTN        HandleCount = 0;
    EFI_HANDLE   *HandleBuffer = NULL;
    EFI_GRAPHICS_OUTPUT_PROTOCOL  *GraphicsOutput = NULL;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL Square[STATUS_SQUARE_SIZE];
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Backup = NULL;
    UINTN i;
    
    // Locate all instances of GOP
    EFI_STATUS Status = gBS->LocateHandleBuffer(ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &HandleCount, &HandleBuffer);
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "ShowStatus: Graphics output protocol not found\n"));
        return;
    }
    
    // Allocate memory for the image parts below the squares
    Status = gBS->AllocatePool(EfiBootServicesData, HandleCount * sizeof(Square), (VOID **) &Backup);
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "ShowStatus: gBS->AllocatePool returned %r\n", Status));
        gBS->FreePool(HandleBuffer);
        return;
    }
    
    // Set square color
    for (i = 0 ; i < STATUS_SQUARE_SIZE; i++) {
        Square[i].Blue = Blue;
        Square[i].Green = Green;
        Square[i].Red = Red;
        Square[i].Reserved = 0x00;
    }
    
    // Backup current image and draw the status square on each GOP instance
    for (i = 0; i < HandleCount; i++) {
        Status = gBS->HandleProtocol(HandleBuffer[i], &gEfiGraphicsOutputProtocolGuid, (VOID **) &GraphicsOutput);
        if (!EFI_ERROR (Status)) {
            Status = GraphicsOutput->Blt(GraphicsOutput, &Backup[i * STATUS_SQUARE_SIZE], EfiBltVideoToBltBuffer, 0, 0, 0, 0, STATUS_SQUARE_SIDE, STATUS_SQUARE_SIDE, 0);
        }
        if (EFI_ERROR (Status)) {
            DEBUG((DEBUG_ERROR, "ShowStatus: can't use graphics output %d: %r\n", i, Status));
            HandleBuffer[i] = NULL;
            continue;
        }
        GraphicsOutput->Blt(GraphicsOutput, Square, EfiBltBufferToVideo, 0, 0, 0, 0, STATUS_SQUARE_SIDE, STATUS_SQUARE_SIDE, 0);
    }
    
    // Wait 500ms
    gBS->Stall(500*1000);
    
    // Restore the backups, the last one first, because several GOP instances can show the same screen
    for (i = HandleCount; i > 0; i--) {
        if (HandleBuffer[i - 1] == NULL) {
            continue;
        }
        Status = gBS->HandleProtocol(HandleBuffer[i - 1], &gEfiGraphicsOutputProtocolGuid, (VOID **) &GraphicsOutput);
        if (!EFI_ERROR (Status)) {
            GraphicsOutput->Blt(GraphicsOutput, &Backup[(i - 1) * STATUS_SQUARE_SIZE], EfiBltBufferToVideo, 0, 0, 0, 0, STATUS_SQUARE_SIDE, STATUS_SQUARE_SIDE, 0);
        }
    }
    
    // Free memory
    gBS->FreePool(Backup);
    gBS->FreePool(HandleBuffer);
}

STATIC
VOID
TakeScreenshots (
    VOID
    )
{
    EFI_FILE_PROTOCOL *Fs = NULL;
    EFI_GRAPHICS_OUTPUT_PROTOCOL  *GraphicsOutput = NULL;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Image = NULL;
    UINTN      ImageSize;         // Size in pixels
    EFI_STATUS Status;
    UINTN      HandleCount = 0;
    EFI_HANDLE *HandleBuffer = NULL;
    UINT32     *Checksums = NULL; // Of the images saved so far
    UINTN      SavedCount = 0;
    BOOLEAN    Failed = FALSE;
    EFI_TIME   Time;
    BOOLEAN    HasTime;
    UINT32     Checksum;
    UINT32     ScreenWidth;
    UINT32     ScreenHeight;
    UINTN      i, j;

    // Find writable FS
    Status = FindWritableFs(&Fs);
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "TakeScreenshots: Can't find writable FS\n"));
        ShowStatus(0xFF, 0xFF, 0x00); //Yellow
        return;
    }
    
    // Locate all instances of GOP
    Status = gBS->LocateHandleBuffer(ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &HandleCount, &HandleBuffer);
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "TakeScreenshots: Graphics output protocol not found\n"));
        Fs->Close(Fs);
        return;
    }
    
    Status = gBS->AllocatePool(EfiBootServicesData, HandleCount * sizeof(UINT32), (VOID **) &Checksums);
    if (EFI_ERROR (Status)) {
        DEBUG((DEBUG_ERROR, "TakeScreenshots: gBS->AllocatePool returned %r\n", Status));
        HandleCount = 0;
        Failed = TRUE;
    }
    
    // All screenshots of one key press are named after the same time
    HasTime = !EFI_ERROR (gRT->GetTime(&Time, NULL));
    
    // For each GOP instance
    for (i = 0; i < HandleCount; i++) {
        do { // Break from do used instead of "goto error"
            // Handle protocol
            Status = gBS->HandleProtocol(HandleBuffer[i], &gEfiGraphicsOutputProtocolGuid, (VOID **) &GraphicsOutput);
            if (EFI_ERROR (Status)) {
                DEBUG((DEBUG_ERROR, "TakeScreenshots: gBS->HandleProtocol[%d] returned %r\n", i, Status));
                break;
            }
        
            // Set screen width, height and image size in pixels
            ScreenWidth  = GraphicsOutput->Mode->Info->HorizontalResolution;
            ScreenHeight = GraphicsOutput->Mode->Info->VerticalResolution;
            ImageSize = (UINTN)ScreenWidth * ScreenHeight;
            
            // Allocate memory for screenshot
            Status = gBS->AllocatePool(EfiBootServicesData, ImageSize * sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL), (VOID **) &Image);
            if (EFI_ERROR (Status)) {
                DEBUG((DEBUG_ERROR, "TakeScreenshots: gBS->AllocatePool returned %r\n", Status));
                break;
            }
        
            // Take screenshot
            Status = GraphicsOutput->Blt(GraphicsOutput, Image, EfiBltVideoToBltBuffer, 0, 0, 0, 0, ScreenWidth, ScreenHeight, 0);
            if (EFI_ERROR (Status)) {
                DEBUG((DEBUG_ERROR, "TakeScreenshots: GraphicsOutput->Blt returned %r\n", Status));
                break;
            }
            
            // Check for pitch black image (it means we are using a wrong GOP)
            for (j = 0; j < ImageSize; j++) {
                if (Image[j].Red != 0x00 || Image[j].Green != 0x00 || Image[j].Blue != 0x00)
                    break;
            }
            if (j == ImageSize) {
                DEBUG((DEBUG_INFO, "TakeScreenshots: GraphicsOutput->Blt returned pitch black image, skipped\n"));
                break;
            }
            
            // Convert BGR to RGBA with Alpha set to 0xFF
            for (j = 0; j < ImageSize; j++) {
                UINT8 Temp = Image[j].Blue;
                Image[j].Blue = Image[j].Red;
                Image[j].Red = Temp;
                Image[j].Reserved = 0xFF;
            }
            
            // Several GOP instances can show the same screen, save its image only once
            Status = gBS->CalculateCrc32(Image, ImageSize * sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL), &Checksum);
            if (EFI_ERROR (Status)) {
                DEBUG((DEBUG_ERROR, "TakeScreenshots: gBS->CalculateCrc32 returned %r\n", Status));
                break;
            }
            for (j = 0; j < SavedCount; j++) {
                if (Checksums[j] == Checksum)
                    break;
            }
            if (j < SavedCount) {
                DEBUG((DEBUG_INFO, "TakeScreenshots: image of GOP[%d] is already saved, skipped\n", i));
                break;
            }
            
            Status = SaveImage(Fs, HasTime ? &Time : NULL, Image, ScreenWidth, ScreenHeight);
            if (!EFI_ERROR (Status)) {
                Checksums[SavedCount++] = Checksum;
            }
        } while(0);
        
        if (EFI_ERROR (Status)) {
            Failed = TRUE;
        }
        
        // Free memory
        if (Image) {
            gBS->FreePool(Image);
            Image = NULL;
        }
    }
    
    // Free memory
    if (Checksums) {
        gBS->FreePool(Checksums);
    }
    gBS->FreePool(HandleBuffer);
    Fs->Close(Fs);
    
    // Show the result
    if (Failed) {
        ShowStatus(0xFF, 0x00, 0x00); //Red
    }
    else if (SavedCount == 0) {
        ShowStatus(0x00, 0x00, 0xFF); //Blue
    }
    else {
        ShowStatus(0x00, 0xFF, 0x00); //Green
    }
}

STATIC
VOID
EFIAPI
ScreenshotEventHandler (
    IN EFI_EVENT Event,
    IN VOID      *Context
    )
{
    TakeScreenshots();
}

// Firmware can call the key handlers at TPL_NOTIFY, where access to files is not allowed,
// so they only signal the event, which is then handled at TPL_CALLBACK
STATIC
EFI_STATUS
EFIAPI
SimpleTextInExKeyHandler (
    IN EFI_KEY_DATA *KeyData
    )
{
    return gBS->SignalEvent(mScreenshotEvent);
}

STATIC
VOID
EFIAPI
AppleEventKeyHandler (
    IN APPLE_EVENT_INFORMATION  *Information,
    IN VOID                     *NotifyContext
    )
{
    // Don't take the same screenshot twice if both protocols get the keys
    if (mSimpleTextInExUsed) {
        return;
    }

    // Ignore invalid information if it happened to arrive
    if (Information == NULL || (Information->EventType & APPLE_EVENT_TYPE_KEY_UP) == 0 || Information->KeyData == NULL) {
        return;
    }

    // Apple calls ALT key by the name of OPTION key
    if (Information->KeyData->InputKey.ScanCode == SCAN_F12
        && Information->Modifiers == (APPLE_MODIFIER_LEFT_CONTROL|APPLE_MODIFIER_LEFT_OPTION)) {
        // Take a screenshot
        gBS->SignalEvent(mScreenshotEvent);
    }
}

STATIC
EFI_STATUS
RegisterSimpleTextInEx (
    IN EFI_HANDLE Handle
    )
{
    EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *SimpleTextInEx = NULL;
    EFI_KEY_DATA                      KeyStroke;
    VOID                              *KeyHandle;
    EFI_STATUS                        Status;

    Status = gBS->HandleProtocol (Handle, &gEfiSimpleTextInputExProtocolGuid, (VOID **) &SimpleTextInEx);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "RegisterSimpleTextInEx: gBS->HandleProtocol returned %r\n", Status));
        return Status;
    }

    // Set keystroke to be LCtrl+LAlt+F12
    KeyStroke.Key.ScanCode = SCAN_F12;
    KeyStroke.Key.UnicodeChar = 0;
    KeyStroke.KeyState.KeyShiftState = EFI_SHIFT_STATE_VALID | EFI_LEFT_CONTROL_PRESSED | EFI_LEFT_ALT_PRESSED;
    KeyStroke.KeyState.KeyToggleState = 0;

    // Register key notification function
    Status = SimpleTextInEx->RegisterKeyNotify (SimpleTextInEx, &KeyStroke, SimpleTextInExKeyHandler, &KeyHandle);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "RegisterSimpleTextInEx: SimpleTextInEx->RegisterKeyNotify returned %r\n", Status));
        return Status;
    }

    mSimpleTextInExUsed = TRUE;
    return EFI_SUCCESS;
}

STATIC
EFI_STATUS
RegisterAppleEvent (
    IN EFI_HANDLE Handle
    )
{
    APPLE_EVENT_PROTOCOL *AppleEvent = NULL;
    APPLE_EVENT_HANDLE   AppleEventHandle;
    EFI_STATUS           Status;

    Status = gBS->HandleProtocol (Handle, &mAppleEventProtocolGuid, (VOID **) &AppleEvent);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "RegisterAppleEvent: gBS->HandleProtocol returned %r\n", Status));
        return Status;
    }

    // Check protocol interface compatibility
    if (AppleEvent->Revision < APPLE_EVENT_PROTOCOL_REVISION) {
        DEBUG ((DEBUG_ERROR, "RegisterAppleEvent: outdated revision %d, expected %d\n", AppleEvent->Revision, APPLE_EVENT_PROTOCOL_REVISION));
        return EFI_UNSUPPORTED;
    }

    // Register key handler, which will later determine LCtrl+LAlt+F12 combination
    Status = AppleEvent->RegisterHandler (APPLE_EVENT_TYPE_KEY_UP, AppleEventKeyHandler, &AppleEventHandle, NULL);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "RegisterAppleEvent: AppleEvent->RegisterHandler returned %r\n", Status));
    }
    return Status;
}

typedef
EFI_STATUS
(*REGISTER_KEYS) (
    IN EFI_HANDLE Handle
    );

typedef struct {
    EFI_GUID      *Protocol;
    REGISTER_KEYS RegisterKeys;
    EFI_EVENT     Event;        // Signaled for each new instance of the protocol
    VOID          *Registration;
} KEYBOARD_PROTOCOL;

STATIC
KEYBOARD_PROTOCOL
mKeyboardProtocols[] = {
    { &gEfiSimpleTextInputExProtocolGuid, RegisterSimpleTextInEx, NULL, NULL },
    { &mAppleEventProtocolGuid,           RegisterAppleEvent,     NULL, NULL }
};

#define KEYBOARD_PROTOCOL_COUNT (sizeof(mKeyboardProtocols) / sizeof(mKeyboardProtocols[0]))

// Registers the keys with all keyboards that are new since the last call
STATIC
VOID
EFIAPI
KeyboardEventHandler (
    IN EFI_EVENT Event,
    IN VOID      *Context
    )
{
    STATIC BOOLEAN    ReadyShown = FALSE;
    KEYBOARD_PROTOCOL *Keyboard = (KEYBOARD_PROTOCOL *) Context;
    BOOLEAN           Registered = FALSE;
    EFI_HANDLE        Handle;
    UINTN             HandleSize = sizeof(Handle);

    // Each call returns one handle
    while (!EFI_ERROR (gBS->LocateHandle (ByRegisterNotify, NULL, Keyboard->Registration, &HandleSize, &Handle))) {
        if (!EFI_ERROR (Keyboard->RegisterKeys (Handle))) {
            Registered = TRUE;
        }
        HandleSize = sizeof(Handle);
    }

    // Show that the driver is ready as soon as it has the first keyboard
    if (Registered && !ReadyShown) {
        ReadyShown = TRUE;
        ShowStatus(0xFF, 0xFF, 0xFF); //White
    }
}

EFI_STATUS
EFIAPI
CrScreenshotDxeEntry (
    IN EFI_HANDLE         ImageHandle,
    IN EFI_SYSTEM_TABLE   *SystemTable
    )
{
    EFI_STATUS Status;
    UINTN      i;

    // Create the event that key handlers signal
    Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, ScreenshotEventHandler, NULL, &mScreenshotEvent);

    // Create the events for new keyboards, because they can be connected after the start of this driver
    for (i = 0; i < KEYBOARD_PROTOCOL_COUNT && !EFI_ERROR (Status); i++) {
        Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, KeyboardEventHandler, &mKeyboardProtocols[i], &mKeyboardProtocols[i].Event);
        if (!EFI_ERROR (Status)) {
            Status = gBS->RegisterProtocolNotify (mKeyboardProtocols[i].Protocol, mKeyboardProtocols[i].Event, &mKeyboardProtocols[i].Registration);
        }
    }

    // Don't stay in memory if something went wrong
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "CrScreenshotDxeEntry: can't create events, %r\n", Status));
        for (i = 0; i < KEYBOARD_PROTOCOL_COUNT; i++) {
            if (mKeyboardProtocols[i].Event != NULL) {
                gBS->CloseEvent (mKeyboardProtocols[i].Event);
            }
        }
        if (mScreenshotEvent != NULL) {
            gBS->CloseEvent (mScreenshotEvent);
        }
        return Status;
    }

    // Register the keys with the keyboards that are there already
    for (i = 0; i < KEYBOARD_PROTOCOL_COUNT; i++) {
        KeyboardEventHandler (mKeyboardProtocols[i].Event, &mKeyboardProtocols[i]);
    }

    return EFI_SUCCESS;
}
