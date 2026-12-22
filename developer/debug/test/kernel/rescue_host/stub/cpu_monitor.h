/* What rescue.c uses of the kernel's cpu_monitor.h, for the host test. */
#ifndef AROS_APPLE_CPU_MONITOR_H
#define AROS_APPLE_CPU_MONITOR_H
#include <stdint.h>
struct AROSCPUTopology { uint32_t count; };
const struct AROSCPUTopology *AROSCPUMonitorTopology(void);
unsigned AROSCPUCurrentIndex(void);
int AROSCPUIdle(unsigned cpu);
void *AROSCPUTask(unsigned cpu);
void AROSCPUMasks(unsigned cpu, uint32_t *exclusions, uint32_t *interrupts);
#endif
