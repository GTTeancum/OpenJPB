/* Replaces nxdk's _xbox_assert (pdclib/platform/xbox/functions/assert/
   assert.c), which every assert() in the linked nxdk libraries calls: winapi
   file, memory and synchronisation wrappers, hal video and others. nxdk's
   version prints to the debug framebuffer, which is not on screen while
   pbkit owns scanout, then executes cli/hlt: the console locks up with the
   last game frame showing, no network, no debug monitor, and only a power
   cycle recovers it.

   This version shows the message on the TV, writes D:\OpenJPB-assert.txt
   (beside the XBE, fetchable over the debug monitor) when it is called below
   DISPATCH_LEVEL, and reboots to the dashboard after leaving the message up
   for a while. At DISPATCH_LEVEL or above no file I/O or wait is possible,
   so it shows the message and halts as before. Being defined in the title,
   it takes precedence over the library member. */
#include <hal/debug.h>
#include <pbkit/pbkit.h>
#include <stdio.h>
#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>

#define ASSERT_SHOW_MS 15000

/* Host-readable over the debug monitor until the reboot. */
char jpb_XboxAssertMessage[512];

static volatile LONG asserting;

static void write_report(void)
{
    HANDLE file = CreateFileA("D:\\OpenJPB-assert.txt", GENERIC_WRITE, 0,
        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written;
    IO_STATUS_BLOCK status;
    DWORD length = 0;
    while (length < sizeof(jpb_XboxAssertMessage) &&
           jpb_XboxAssertMessage[length])
        ++length;
    WriteFile(file, jpb_XboxAssertMessage, length, &written, NULL);
    NtFlushBuffersFile(file, &status);
    CloseHandle(file);
}

void _xbox_assert(char const * const expression, char const * const file_name,
    char const * const function_name, unsigned long line)
{
    /* A second failure while reporting (or from another thread) only halts. */
    if (InterlockedExchange(&asserting, 1) == 0) {
        snprintf(jpb_XboxAssertMessage, sizeof(jpb_XboxAssertMessage),
            "OpenJPB assertion failed\r\nexpression: %s\r\nfunction: %s\r\n"
            "file: %s\r\nline: %lu\r\nirql: %u\r\n",
            expression ? expression : "?", function_name ? function_name : "?",
            file_name ? file_name : "?", line, (unsigned)KeGetCurrentIrql());
        debugPrint("\n%s", jpb_XboxAssertMessage);
        pb_show_debug_screen();
        if (KeGetCurrentIrql() < DISPATCH_LEVEL) {
            write_report();
            Sleep(ASSERT_SHOW_MS);
            HalReturnToFirmware(HalRebootRoutine);
        }
    }
    __asm__ __volatile__("cli\n1:\nhlt\njmp 1b\n");
    for (;;) {}
}
