#define _DARWIN_C_SOURCE
// SPDX-License-Identifier: GPL-2.0-or-later
// One explicit transfer at a time. No host pointers or paths on the wire.
// Guest can only access a staged payload. Host owns clipboard and file access.
#include "snow-bridge.h"
#include <pthread.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static struct {
    unsigned kind,id,size,pos;
    bool receiving;
    int result;
    uint8_t *bytes;
} job;
// Set once by the launcher before starting either CPU. A login helper
// installed in the guest must exit when host sharing is disabled.
static bool enabled;
void sb_enable(void) { pthread_mutex_lock(&lock); enabled=true; pthread_mutex_unlock(&lock); }
static unsigned serial;
static uint64_t last_poll;
static int helper;
int sb_status(void)
{
    pthread_mutex_lock(&lock);
    int status=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000000ull-last_poll<10 ? helper : 0;
    pthread_mutex_unlock(&lock);
    return status;
}
unsigned sb_progress(void)
{
    pthread_mutex_lock(&lock);
    unsigned percent=job.size ? (unsigned)((uint64_t)job.pos*100/job.size) : 0;
    pthread_mutex_unlock(&lock);
    return percent;
}
bool sb_begin(unsigned kind,const void *data,unsigned size)
{
    if (kind<SB_SEND || kind>SB_EXPORT || (kind==SB_EXPORT && (!size || size>SB_PATH_MAX)) || size>(kind>=SB_FILE ? SB_MAX : SB_TEXT_MAX) ||
        (size && !data) || ((kind==SB_GET || kind==SB_SHUTDOWN) && size)) return false;
    pthread_mutex_lock(&lock);
    bool ok=false;
    if (!job.kind && (kind==SB_GET || (job.bytes=malloc(size ? size : 1)))) {
        if (size) memcpy(job.bytes,data,size);
        if (!++serial) ++serial;
        job.kind=kind; job.id=serial; job.size=size;
        ok=true;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}
static SBRegs exchange(SBRegs r)
{
    SBRegs out={SB_MAGIC,job.id,job.size,job.kind};
    if (r.a==SB_MAGIC+SB_POLL) {
        last_poll=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000000ull;
        helper=r.c==1 ? 2 : 1;
        return job.result ? (SBRegs){SB_MAGIC,0,0,0} : out;
    }
    if (!job.kind || job.id!=r.b || job.result) return (SBRegs){0};
    unsigned n=job.size-job.pos;
    if (n>8) n=8;
    uint32_t pair[2]={r.c,r.d};
    switch (r.a-SB_MAGIC) {
    case SB_READ:
        if (job.receiving || job.kind==SB_GET || !n) return (SBRegs){0};
        memset(pair,0,sizeof pair);
        memcpy(pair,job.bytes+job.pos,n);
        job.pos+=n; out.c=pair[0]; out.d=pair[1];
        break;
    case SB_SIZE: {
        // An export changes direction exactly once after the guest has
        // consumed the complete guest-side path. No host path is shared.
        if (job.receiving || job.pos!=job.size ||
            (job.kind!=SB_GET && job.kind!=SB_EXPORT) ||
            r.c>(job.kind==SB_EXPORT ? SB_MAX : SB_TEXT_MAX)) return (SBRegs){0};
        uint8_t *payload=malloc(r.c ? r.c : 1);
        if (!payload) return (SBRegs){0};
        free(job.bytes);
        job.bytes=payload;
        job.pos=0;
        job.size=r.c;
        job.receiving=true;
        break;
    }
    case SB_WRITE:
        if (!job.receiving || !n) return (SBRegs){0};
        memcpy(job.bytes+job.pos,pair,n);
        job.pos+=n;
        break;
    case SB_DONE:
        if (!job.bytes || (job.kind==SB_EXPORT && !job.receiving) || job.pos!=job.size) return (SBRegs){0};
        job.result=1;
        break;
    case SB_FAIL: job.result=-1; break;
    default: return (SBRegs){0};
    }
    return out;
}
SBRegs sb_call(SBRegs r)
{
    pthread_mutex_lock(&lock);
    SBRegs result=enabled ? exchange(r) : (SBRegs){0};
    pthread_mutex_unlock(&lock);
    return result;
}
static void clear_job(void)
{
    free(job.bytes);
    memset(&job,0,sizeof job);
}
void sb_cancel(void)
{
    pthread_mutex_lock(&lock);
    clear_job();
    pthread_mutex_unlock(&lock);
}
int sb_finish(void **bytes,unsigned *size)
{
    pthread_mutex_lock(&lock);
    int result=job.result;
    *bytes=NULL; *size=0;
    if (result) {
        if (result>0 && job.receiving) {
            *bytes=job.bytes; *size=job.size; job.bytes=NULL;
        }
        clear_job();
    }
    pthread_mutex_unlock(&lock);
    return result;
}
