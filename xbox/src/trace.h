#ifndef JPB_XBOX_TRACE_H
#define JPB_XBOX_TRACE_H

/* Test-only event trace; see trace.c. */
void jpb_XboxTraceInit(void);
int jpb_XboxTraceEnabled(void);
void jpb_XboxTrace(const char *format, ...);
/* Main-thread stack: deepest use so far and total size (0 if unknown). */
unsigned jpb_XboxStackUsed(void);
unsigned jpb_XboxStackSize(void);
/* Bumped by every main loop; the watchdog fires when it stops. */
extern volatile unsigned jpb_XboxHeartbeat;

#endif
