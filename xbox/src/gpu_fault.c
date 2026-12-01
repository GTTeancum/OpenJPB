/* GPU fault recovery. pbkit's PGRAPH error handler runs in the GPU DPC and
   used to spin there forever after printing its error screen, which at
   DISPATCH_LEVEL also starves the debug monitor's network threads: the
   console needed a power cycle after every GPU fault. The handler now calls
   jpb_XboxGpuFaultRaise, which records the trap registers and wakes a
   standby thread. That thread writes OpenJPB-gpufault.txt beside the XBE
   (D:, falling back to the root of E:) and reboots to the dashboard, where
   the debug monitor is reachable again. The debug monitor's own E: is the
   devkit folder, not the partition root, so only the copy beside the XBE
   can be fetched remotely (e.g. F:\OpenJPB\OpenJPB-gpufault.txt). */
#include <hal/debug.h>
#include <hal/xbox.h>
#include <nxdk/mount.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>

#define JPB_XBOX_GPU_FAULT_MAGIC 0x544c4647u /* "GFLT" */

/* Host-readable over the debug monitor: [0] magic once a fault was raised,
   [1] faults seen, [2] NSOURCE, [3] trapped method, [4] data low,
   [5] data high, [6] parameter A, [7] parameter B, [8] channel class,
   [9] trapped channel id. */
volatile uint32_t jpb_XboxGpuFault[10];

/* pbkit_core.c: set when a bounded wait in the GPU interrupt path ran out
   (nsource "HANG"); see jpb_dpc_hang. */
extern volatile uint32_t jpb_XboxGpuHang[10];
/* What the main thread was doing (gpu.c, main.c, movie.c). */
extern volatile unsigned jpb_XboxGpuStage;
extern volatile unsigned jpb_XboxIdleWaitSite;
extern volatile unsigned jpb_XboxFramePhase;
extern volatile unsigned jpb_XboxFrontendPhase;
extern volatile unsigned jpb_XboxFrontendFrame;
extern volatile unsigned jpb_XboxSmokeFrame;
extern volatile unsigned jpb_XboxMovieState;

static KEVENT fault_event;
static int standby_started;

static void write_report(void)
{
    /* Beside the XBE first: the debug monitor's E: is the devkit folder, not
       the partition root, so only this copy can be fetched remotely
       (F:\OpenJPB\OpenJPB-gpufault.txt on the test console). */
    FILE *file = fopen("D:\\OpenJPB-gpufault.txt", "wb");
    if (!file) {
        if (!nxIsDriveMounted('E') &&
            !nxMountDrive('E', "\\Device\\Harddisk0\\Partition1\\"))
            return;
        file = fopen("E:\\OpenJPB-gpufault.txt", "wb");
    }
    if (!file) return;
    fprintf(file,
        "OpenJPB GPU fault\r\n"
        "nsource=%08lx\r\nmethod=%04lx\r\ndata_low=%08lx\r\ndata_high=%08lx\r\n"
        "param_a=%08lx\r\nparam_b=%08lx\r\nclass=%lx\r\nchannel=%lu\r\nfaults=%lu\r\n",
        (unsigned long)jpb_XboxGpuFault[2], (unsigned long)jpb_XboxGpuFault[3],
        (unsigned long)jpb_XboxGpuFault[4], (unsigned long)jpb_XboxGpuFault[5],
        (unsigned long)jpb_XboxGpuFault[6], (unsigned long)jpb_XboxGpuFault[7],
        (unsigned long)jpb_XboxGpuFault[8], (unsigned long)jpb_XboxGpuFault[9],
        (unsigned long)jpb_XboxGpuFault[1]);
    fprintf(file,
        "hang_site=%lu pmc_intr=%08lx pgraph_intr=%08lx hang_nsource=%08lx "
        "pgraph_status=%08lx trapped_addr=%08lx dma_get=%08lx dma_put=%08lx "
        "cache1_status=%02lx pfifo_intr=%08lx\r\n",
        (unsigned long)jpb_XboxGpuHang[0], (unsigned long)jpb_XboxGpuHang[1],
        (unsigned long)jpb_XboxGpuHang[2], (unsigned long)jpb_XboxGpuHang[3],
        (unsigned long)jpb_XboxGpuHang[4], (unsigned long)jpb_XboxGpuHang[5],
        (unsigned long)jpb_XboxGpuHang[6], (unsigned long)jpb_XboxGpuHang[7],
        (unsigned long)jpb_XboxGpuHang[8], (unsigned long)jpb_XboxGpuHang[9]);
    fprintf(file,
        "gpu_stage=%u idle_wait_site=%u frame_phase=%u frontend_phase=%u "
        "frontend_frame=%u frame=%u movie_state=%u\r\n",
        jpb_XboxGpuStage, jpb_XboxIdleWaitSite, jpb_XboxFramePhase,
        jpb_XboxFrontendPhase, jpb_XboxFrontendFrame, jpb_XboxSmokeFrame,
        jpb_XboxMovieState);
    fflush(file);
    fclose(file);
}

static DWORD WINAPI standby(LPVOID unused)
{
    (void)unused;
    KeWaitForSingleObject(&fault_event, Executive, KernelMode, FALSE, NULL);
    /* Leave the error screen up briefly for anyone watching the TV. */
    Sleep(3000);
    write_report();
    HalReturnToFirmware(HalRebootRoutine);
    for (;;) Sleep(1000);
    return 0;
}

void jpb_XboxGpuFaultInit(void)
{
    if (standby_started) return;
    KeInitializeEvent(&fault_event, NotificationEvent, FALSE);
    HANDLE thread = CreateThread(NULL, 0, standby, NULL, 0, NULL);
    if (!thread) return;
    SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL);
    CloseHandle(thread);
    standby_started = 1;
}

/* Callable at DISPATCH_LEVEL. Returns 1 if the standby thread will reboot. */
int jpb_XboxGpuFaultRaise(uint32_t nsource, uint32_t method, uint32_t data_low,
    uint32_t data_high, uint32_t param_a, uint32_t param_b, uint32_t grclass,
    uint32_t channel)
{
    ++jpb_XboxGpuFault[1];
    if (jpb_XboxGpuFault[0] != JPB_XBOX_GPU_FAULT_MAGIC) {
        jpb_XboxGpuFault[2] = nsource;
        jpb_XboxGpuFault[3] = method;
        jpb_XboxGpuFault[4] = data_low;
        jpb_XboxGpuFault[5] = data_high;
        jpb_XboxGpuFault[6] = param_a;
        jpb_XboxGpuFault[7] = param_b;
        jpb_XboxGpuFault[8] = grclass;
        jpb_XboxGpuFault[9] = channel;
        jpb_XboxGpuFault[0] = JPB_XBOX_GPU_FAULT_MAGIC;
    }
    if (!standby_started) return 0;
    KeSetEvent(&fault_event, 0, FALSE);
    return 1;
}
