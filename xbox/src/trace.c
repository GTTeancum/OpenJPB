/* Test-only event trace beside the XBE (D:\OpenJPB-trace.txt), enabled by
   the marker D:\xbox-trace.txt. Every line is flushed to disk as it is
   written, so the file survives a hang that also cuts off the debug
   monitor.

   With the trace on, a watchdog thread above every game thread checks a
   heartbeat the main loops bump. If it stops for WATCHDOG_MS the watchdog
   logs where the main thread is (progress markers and every return-address
   candidate on its stack, to be resolved against build/OpenJPB.map), lowers
   the main thread to the lowest priority so the debug monitor can run again
   if the main thread is spinning, waits WATCHDOG_INSPECT_MS for inspection
   over the debug monitor, then reboots to the dashboard. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>
#include "trace.h"

#define WATCHDOG_MS 25000u
#define WATCHDOG_INSPECT_MS 45000u

static HANDLE trace_handle = INVALID_HANDLE_VALUE;
static int trace_enabled;
static DWORD trace_started;
static PKTHREAD main_thread;
volatile unsigned jpb_XboxHeartbeat;
volatile unsigned jpb_XboxWatchdogFired;

extern volatile unsigned jpb_XboxGpuStage;
extern volatile unsigned jpb_XboxFramePhase;
extern volatile unsigned jpb_XboxFrontendPhase;
extern volatile unsigned jpb_XboxFrontendFrame;
extern volatile unsigned jpb_XboxSmokeFrame;
extern volatile unsigned jpb_XboxTextureEvictions;
extern volatile unsigned jpb_XboxTextureReleased;
extern volatile unsigned jpb_XboxResolveFailures;
extern volatile unsigned jpb_XboxTextureFailure[4];
extern volatile unsigned jpb_XboxTextureCount;
extern volatile unsigned jpb_XboxMovieState;
extern volatile unsigned jpb_XboxIdleWaitSite;

static void write_line(const char *line, int length)
{
    DWORD written;
    IO_STATUS_BLOCK status;
    WriteFile(trace_handle, line, (DWORD)length, &written, NULL);
    NtFlushBuffersFile(trace_handle, &status);
}

void jpb_XboxTrace(const char *format, ...)
{
    char line[256];
    int length;
    va_list args;

    if (!trace_enabled) return;
    ++jpb_XboxHeartbeat;
    length = snprintf(line, sizeof(line), "%8lu ",
        (unsigned long)(GetTickCount() - trace_started));
    if (length < 0 || length >= (int)sizeof(line)) return;
    va_start(args, format);
    int body = vsnprintf(line + length, sizeof(line) - (size_t)length - 2,
        format, args);
    va_end(args);
    if (body < 0) return;
    length += body;
    if (length > (int)sizeof(line) - 3) length = (int)sizeof(line) - 3;
    line[length++] = '\r';
    line[length++] = '\n';
    write_line(line, length);
}

/* The loaded XBE's .text range, from the image header at 0x10000. */
static int text_range(uintptr_t *start, uintptr_t *end)
{
    const uint8_t *header = (const uint8_t *)0x10000;
    uint32_t count = *(const uint32_t *)(header + 0x11C);
    const uint8_t *table = (const uint8_t *)*(const uintptr_t *)(header + 0x120);
    for (uint32_t i = 0; i < count && i < 32; ++i) {
        const uint8_t *entry = table + 56u * i;
        const char *name = (const char *)*(const uintptr_t *)(entry + 20);
        if (name && strcmp(name, ".text") == 0) {
            *start = *(const uint32_t *)(entry + 4);
            *end = *start + *(const uint32_t *)(entry + 8);
            return 1;
        }
    }
    return 0;
}

/* Vblank-DPC watchdog (DISPATCH_LEVEL, no I/O): when the heartbeat stops
   for STALL_VBLANKS it records the thread the vblank interrupted, that
   thread's priority and the code addresses on its stack, then drops it to
   the lowest priority. A runaway high-priority thread starves the network,
   the debug monitor and the passive watchdog; this frees them. If this
   never fires, the hang is at interrupt level itself. */
#define STALL_VBLANKS (60u * 20u)
static uintptr_t text_lo, text_hi;
volatile unsigned jpb_XboxStallFired;
volatile uintptr_t jpb_XboxStallThread;
volatile int jpb_XboxStallPriority;
volatile int jpb_XboxStallBasePriority;
volatile unsigned jpb_XboxStallIsMain;
volatile uintptr_t jpb_XboxStallStack[3]; /* sp, limit, base */
volatile uint32_t jpb_XboxStallCode[48];
volatile unsigned jpb_XboxStallCodeCount;

void jpb_XboxStallCheck(void)
{
    static unsigned seen, vblanks;
    volatile uintptr_t marker = 0;
    if (!trace_enabled || jpb_XboxStallFired) return;
    if (jpb_XboxHeartbeat != seen) {
        seen = jpb_XboxHeartbeat;
        vblanks = 0;
        return;
    }
    if (++vblanks < STALL_VBLANKS) return;
    jpb_XboxStallFired = 1;
    PKTHREAD current = KeGetCurrentThread();
    jpb_XboxStallThread = (uintptr_t)current;
    jpb_XboxStallIsMain = current == main_thread;
    jpb_XboxStallPriority = current->Priority;
    jpb_XboxStallBasePriority = current->BasePriority;
    {
        uintptr_t sp = (uintptr_t)&marker;
        uintptr_t limit = (uintptr_t)current->StackLimit;
        uintptr_t base = (uintptr_t)current->StackBase;
        jpb_XboxStallStack[0] = sp;
        jpb_XboxStallStack[1] = limit;
        jpb_XboxStallStack[2] = base;
        if (text_hi && sp >= limit && sp < base) {
            const uintptr_t *p = (const uintptr_t *)sp;
            for (; (uintptr_t)p < base && jpb_XboxStallCodeCount < 48; ++p)
                if (*p >= text_lo && *p < text_hi)
                    jpb_XboxStallCode[jpb_XboxStallCodeCount++] = (uint32_t)*p;
        }
    }
    if (current->Priority > 0) KeSetPriorityThread(current, 1);
}

/* Main-thread stack high-water mark: the free part of the stack is painted
   at start-up and the deepest overwritten dword is found on demand. */
#define STACK_PAINT 0xA5A5A5A5u
static uintptr_t stack_limit, stack_base;

static void paint_stack(void)
{
    volatile uintptr_t marker = 0;
    uintptr_t sp = (uintptr_t)&marker;
    stack_limit = (uintptr_t)main_thread->StackLimit;
    stack_base = (uintptr_t)main_thread->StackBase;
    if (sp <= stack_limit + 1024 || sp > stack_base) { stack_limit = 0; return; }
    for (uint32_t *p = (uint32_t *)stack_limit; (uintptr_t)p < sp - 512; ++p)
        *p = STACK_PAINT;
}

unsigned jpb_XboxStackUsed(void)
{
    if (!stack_limit) return 0;
    const uint32_t *p = (const uint32_t *)stack_limit;
    while ((uintptr_t)p < stack_base && *p == STACK_PAINT) ++p;
    return (unsigned)(stack_base - (uintptr_t)p);
}

unsigned jpb_XboxStackSize(void)
{
    return stack_limit ? (unsigned)(stack_base - stack_limit) : 0;
}

static void dump_stall(void)
{
    if (!jpb_XboxStallFired) {
        jpb_XboxTrace("stall: vblank watchdog did not fire");
        return;
    }
    jpb_XboxTrace("stall: interrupted thread %08lx main %u priority %d base %d "
        "sp %08lx stack %08lx..%08lx", (unsigned long)jpb_XboxStallThread,
        jpb_XboxStallIsMain, jpb_XboxStallPriority, jpb_XboxStallBasePriority,
        (unsigned long)jpb_XboxStallStack[0],
        (unsigned long)jpb_XboxStallStack[1],
        (unsigned long)jpb_XboxStallStack[2]);
    for (unsigned i = 0; i < jpb_XboxStallCodeCount; ++i)
        jpb_XboxTrace("stall: code %08lx", (unsigned long)jpb_XboxStallCode[i]);
}

static void dump_main_thread(void)
{
    uintptr_t text_start = 0, text_end = 0;
    const uintptr_t *sp = (const uintptr_t *)main_thread->KernelStack;
    const uintptr_t *top = (const uintptr_t *)main_thread->StackBase;
    unsigned found = 0;

    jpb_XboxTrace("watchdog: main thread stalled (heartbeat %u) state %u "
        "priority %d base %d", jpb_XboxHeartbeat,
        (unsigned)main_thread->State, (int)main_thread->Priority,
        (int)main_thread->BasePriority);
    jpb_XboxTrace("watchdog: gpu stage %u frame phase %u frontend phase %u "
        "frontend frame %u smoke frame %u movie state %u idle wait site %u",
        jpb_XboxGpuStage, jpb_XboxFramePhase, jpb_XboxFrontendPhase,
        jpb_XboxFrontendFrame, jpb_XboxSmokeFrame, jpb_XboxMovieState,
        jpb_XboxIdleWaitSite);
    jpb_XboxTrace("watchdog: textures %u evictions %u released %u "
        "resolve failures %u last failure %u %ux%u type %u",
        jpb_XboxTextureCount, jpb_XboxTextureEvictions,
        jpb_XboxTextureReleased, jpb_XboxResolveFailures,
        jpb_XboxTextureFailure[0], jpb_XboxTextureFailure[1],
        jpb_XboxTextureFailure[2], jpb_XboxTextureFailure[3]);
    if (!text_range(&text_start, &text_end)) {
        jpb_XboxTrace("watchdog: no .text range");
        return;
    }
    jpb_XboxTrace("watchdog: stack %p..%p text %08lx..%08lx", (void *)sp,
        (void *)top, (unsigned long)text_start, (unsigned long)text_end);
    if (!sp || !top || sp >= top) return;
    for (; sp < top && found < 96; ++sp) {
        if (*sp >= text_start && *sp < text_end) {
            jpb_XboxTrace("watchdog: stack %p code %08lx", (void *)sp,
                (unsigned long)*sp);
            ++found;
        }
    }
}

static DWORD WINAPI watchdog(LPVOID unused)
{
    unsigned seen = jpb_XboxHeartbeat;
    DWORD last_change = GetTickCount();
    (void)unused;
    for (;;) {
        Sleep(500);
        if (jpb_XboxHeartbeat != seen) {
            seen = jpb_XboxHeartbeat;
            last_change = GetTickCount();
            continue;
        }
        if (GetTickCount() - last_change < WATCHDOG_MS) continue;
        jpb_XboxWatchdogFired = 1;
        dump_stall();
        dump_main_thread();
        KeSetPriorityThread(main_thread, 1);
        jpb_XboxTrace("watchdog: main thread lowered; rebooting in %u ms",
            WATCHDOG_INSPECT_MS);
        Sleep(WATCHDOG_INSPECT_MS);
        jpb_XboxTrace("watchdog: rebooting");
        HalReturnToFirmware(HalRebootRoutine);
        for (;;) Sleep(1000);
    }
    return 0;
}

void jpb_XboxTraceInit(void)
{
    if (GetFileAttributesA("D:\\xbox-trace.txt") == INVALID_FILE_ATTRIBUTES)
        return;
    trace_handle = CreateFileA("D:\\OpenJPB-trace.txt", GENERIC_WRITE, 0,
        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (trace_handle == INVALID_HANDLE_VALUE) return;
    trace_started = GetTickCount();
    (void)text_range(&text_lo, &text_hi);
    main_thread = KeGetCurrentThread();
    paint_stack();
    trace_enabled = 1;
    main_thread = KeGetCurrentThread();
    HANDLE thread = CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    if (thread) {
        SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL);
        CloseHandle(thread);
    }
    jpb_XboxTrace("trace on; main thread priority %d stack %u bytes used %u",
        (int)main_thread->Priority, jpb_XboxStackSize(), jpb_XboxStackUsed());
}

int jpb_XboxTraceEnabled(void)
{
    return trace_enabled;
}
