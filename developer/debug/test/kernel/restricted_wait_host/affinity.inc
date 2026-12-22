/* task.resource calls used by SetTaskAffinity and SetTaskChildAffinity.
 * The generated fixture adds their actual bodies after these definitions. */
#include <stdlib.h>
#define IntETask(t) ((struct IntETask *)(t))
#define FindTask(name) GET_THIS_TASK
#define KrnGetCPUCount() HOST_CPUS
#define EXEC_CPU_ONLINE(cpu) ((online >> (cpu)) & 1U)
#define KrnCPUInMask(cpu,m) ((*(uint32_t *)(m) >> (cpu)) & 1U)
#define KrnClearCPUMask(m) (*(uint32_t *)(m)=0)
#define KrnGetCPUMask(cpu,m) (*(uint32_t *)(m)|=1U<<(cpu))
#define KrnAllocCPUMask() calloc(1,sizeof(uint32_t))
#define KrnFreeCPUMask(m) free(m)
#define D(x)
static unsigned affinity_lock,affinity_disabled;
#define Disable() do { assert(!affinity_disabled);affinity_disabled=1; } while (0)
#define Enable() do { assert(affinity_disabled && !affinity_lock);affinity_disabled=0; } while (0)
#define EXEC_SPINLOCK_LOCK(lock,hook,mode) do { assert(affinity_disabled && !affinity_lock);affinity_lock=1; } while (0)
#define EXEC_SPINLOCK_UNLOCK(lock) do { assert(affinity_lock);affinity_lock=0; } while (0)
static void KrnScheduleCPU(void *mask)
{
 assert(!affinity_disabled && !affinity_lock);
 unsigned prior=host_irq_disable();
 for(unsigned cpu=0;cpu<HOST_CPUS;cpu++)
  if (EXEC_CPU_ONLINE(cpu) && KrnCPUInMask(cpu,mask)) {
   /* KrnScheduleCPU also permits the caller to interrupt itself. */
   if (cpu==host_cpu) posted[cpu]++;
   else krnIPIPost(cpu,IPI_SCHEDULE);
  }
 host_irq_restore(prior);
}
