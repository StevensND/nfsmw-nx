/* The probe renut_mem_where (port 1540): what mem_where_switch.cpp offers the renderer. */
#ifndef REX_MEM_WHERE_H
#define REX_MEM_WHERE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int period_ms;                             /* a slice about every so many ms (100 to 5,000); 0: nothing starts */
    int (*half)(void);                         /* not 0: an in-run A/B's off half */
    void (*emit)(const char* line);            /* a log line */
    unsigned (*thread)(const char* name);      /* the handle of the busiest thread whose name begins so, 0: none */
    void (*blocks)(void* to, void (*one)(void* to, uint64_t address, uint64_t size));  /* the GPU's memory blocks, one by one */
} RexMemWhereSetup;

/* Once; a second call does nothing. */
void RexMemWhereStart(const RexMemWhereSetup* setup);
/* Only where things lie, now, in the log: no thread. 'pieces': the heap's physical pieces too. */
void RexMemWhereMap(const RexMemWhereSetup* setup, bool pieces);
bool RexMemWhereOn(void);
/*
 * A frame's timestamps, from one thread, in the order of the frames: from ns[i] to ns[i + 1] the GPU did labels[i]'s work (label 0:
 * nothing of ours). 'seq' counts the frames, also those not handed over.
 */
void RexMemWhereFrame(uint64_t seq, int half, const uint64_t* ns, const uint32_t* labels, uint32_t marks, const char* (*name)(uint32_t label, size_t* length));

#ifdef __cplusplus
}
#endif

#endif
