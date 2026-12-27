#define _DARWIN_C_SOURCE
// SPDX-License-Identifier: GPL-2.0-or-later
// One explicit transfer at a time. No host pointers or paths on the wire.
// Guest can only access a staged payload. Host owns clipboard and file access.
#include "snow-bridge.h"
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static struct {
    unsigned kind,id;
    uint64_t size,pos;
    bool receiving,borrowed,internal;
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
static unsigned systemVersion;
unsigned sb_system(void)
{
    pthread_mutex_lock(&lock);
    unsigned version=systemVersion;
    pthread_mutex_unlock(&lock);
    return version;
}
static bool updated,wide;
// The helper's own account of itself, and the replacement on offer.
static struct {
    const uint8_t *bytes;
    unsigned size,tries,features;
    uint32_t crc,guest;
    bool automatic,tagged,wanted;
} offer;
static void clear_job(void);
static uint64_t seconds(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000000ull; }
// A helper that died while it was receiving itself must not hold the bridge.
static void reap(void)
{
    if (job.kind && job.internal && seconds()-last_poll>=10) clear_job();
}
void sb_offer(const void *image,unsigned size,bool automatic)
{
    pthread_mutex_lock(&lock);
    offer.bytes=image && size && size<=SB_MAX ? image : NULL;
    offer.size=offer.bytes ? size : 0;
    offer.crc=offer.bytes ? sb_crc(image,size) : 0;
    offer.automatic=automatic;
    offer.tries=0;
    offer.wanted=false;
    pthread_mutex_unlock(&lock);
}
static bool outdated(void) { return offer.tagged && offer.bytes && offer.guest!=offer.crc; }
int sb_helper(void)
{
    pthread_mutex_lock(&lock);
    int state=seconds()-last_poll<10 && helper ? 1 : 0;
    // Without a bundled helper to compare with, any helper is current.
    // One that could not replace itself counts as an older helper again.
    if (state) state=job.kind==SB_UPDATE ? 4 : !offer.bytes ? 2 : !offer.tagged ? 1 :
        !outdated() ? 2 : offer.tries<2 || offer.wanted ? 3 : 1;
    pthread_mutex_unlock(&lock);
    return state;
}
unsigned sb_features(void)
{
    pthread_mutex_lock(&lock);
    unsigned features=seconds()-last_poll<10 && offer.tagged ? offer.features : 0;
    pthread_mutex_unlock(&lock);
    return features;
}
bool sb_upgrade(void)
{
    pthread_mutex_lock(&lock);
    bool ok=enabled && outdated() && offer.tries<2 && seconds()-last_poll<10;
    if (ok) offer.wanted=true;
    pthread_mutex_unlock(&lock);
    return ok;
}
bool sb_wide(void)
{
    pthread_mutex_lock(&lock);
    bool value=wide;
    pthread_mutex_unlock(&lock);
    return value;
}
static unsigned modes;
unsigned sb_modes(void)
{
    pthread_mutex_lock(&lock);
    unsigned mask=modes;
    pthread_mutex_unlock(&lock);
    return mask;
}
bool sb_updated(void)
{
    pthread_mutex_lock(&lock);
    bool value=updated;
    pthread_mutex_unlock(&lock);
    return value;
}
int sb_status(void)
{
    pthread_mutex_lock(&lock);
    int status=seconds()-last_poll<10 ? helper : 0;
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
static bool begin(unsigned kind,const void *data,unsigned size,bool borrow)
{
    if (kind==SB_PICK) kind=size ? 0 : SB_PICK;
    else if (kind>SB_DISPLAY) kind=0;
    if (kind<SB_SEND || (kind==SB_DISPLAY && size!=4) || (kind==SB_EXPORT && (!size || size>SB_PATH_MAX)) || size>(kind>=SB_FILE ? SB_MAX : SB_TEXT_MAX) ||
        (size && !data) || ((kind==SB_GET || kind==SB_SHUTDOWN || kind==SB_RESTART) && size)) return false;
    pthread_mutex_lock(&lock);
    bool ok=false;
    reap();
    if (!job.kind && (kind==SB_PICK || kind==SB_GET || borrow || (job.bytes=malloc(size ? size : 1)))) {
        if (borrow) {
            job.borrowed=true;
            job.bytes=(uint8_t *)data;
        } else if (size) memcpy(job.bytes,data,size);
        if (!++serial) ++serial;
        job.kind=kind; job.id=serial; job.size=size;
        ok=true;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}
bool sb_begin(unsigned kind,const void *data,unsigned size)
{
    return begin(kind,data,size,false);
}
bool sb_tree(const void *data,uint64_t size)
{
    if (!data || !size || size>SB_TREE_MAX) return false;
    if (size<=SB_MAX) return begin(SB_TREE,data,(unsigned)size,true);
    pthread_mutex_lock(&lock);
    reap();
    bool ok=enabled && wide && !job.kind;
    if (ok) {
        if (!++serial) ++serial;
        job.kind=SB_TREE64; job.id=serial; job.size=size;
        job.borrowed=true; job.bytes=(uint8_t *)data;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}
// A short final chunk has exactly the remaining length. Advance only when
// every guest mapping has been checked and the whole copy succeeded.
SBRegs sb_bulk(SBRegs r,SBMove move,void *ctx)
{
    SBRegs out={0};
    pthread_mutex_lock(&lock);
    bool read=r.a==SB_MAGIC+SB_BULK_READ;
    if (enabled && job.kind && !job.result && job.id==r.b && job.pos<job.size &&
        (read || r.a==SB_MAGIC+SB_BULK_WRITE) && read!=job.receiving && move) {
        uint64_t left=job.size-job.pos;
        unsigned n=left>SB_CHUNK ? SB_CHUNK : (unsigned)left;
        if (move(ctx,(uint64_t)r.d<<32|r.c,job.bytes+job.pos,n,read)) {
            last_poll=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000000ull;
            job.pos+=n;
            out=(SBRegs){SB_MAGIC,job.id,n,job.kind};
        }
    }
    pthread_mutex_unlock(&lock);
    return out;
}
static SBRegs exchange(SBRegs r)
{
    if (r.a==SB_MAGIC+SB_CAPS) {
        // Every helper asks with zeros when it starts: forget its predecessor.
        if (!r.b && !r.c && !r.d) { offer.tagged=false; offer.features=0; }
        else if (r.b==SB_HELPER_TAG) { offer.tagged=true; offer.guest=r.c; offer.features=r.d; }
        return (SBRegs){SB_MAGIC,0,SB_CHUNK,SB_VERSION_TAG};
    }
    // Two attempts a session: a helper that cannot write its own file, or
    // comes back unchanged, is left alone.
    if (r.a==SB_MAGIC+SB_POLL && !job.kind && outdated() && r.d && offer.tries<2 &&
        (offer.automatic || offer.wanted)) {
        if (!++serial) ++serial;
        job.kind=SB_UPDATE; job.id=serial; job.size=offer.size;
        job.borrowed=job.internal=true;
        job.bytes=(uint8_t *)offer.bytes;
        offer.tries++;
        offer.wanted=false;
        puts("Sharing helper outdated: sending the bundled one");
    }
    SBRegs out={SB_MAGIC,job.id,(uint32_t)job.size,job.kind};
    if (job.kind==SB_TREE64) out.d|=(uint32_t)(job.size>>32)<<8;
    if (r.a==SB_MAGIC+SB_POLL) {
        updated=(r.d&0xffff0000u)==SB_CHUNK;
        wide=updated && r.b==SB_TREE64;
        modes=updated ? r.d&65535 : 0;
        last_poll=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000000ull;
        systemVersion=(r.c&0xffff0000u)==SB_VERSION_TAG ? (r.c>>8)&255 : 0;
        helper=(r.c&255)==1 ? 2 : 1;
        return job.result || (job.kind==SB_TREE64 && !wide) ? (SBRegs){SB_MAGIC,0,0,0} : out;
    }
    if (!job.kind || job.id!=r.b || job.result) return (SBRegs){0};
    if (job.kind==SB_TREE64 && r.a!=SB_MAGIC+SB_DONE && r.a!=SB_MAGIC+SB_FAIL)
        return (SBRegs){0};
    unsigned n=job.size-job.pos>8 ? 8 : (unsigned)(job.size-job.pos);
    uint32_t pair[2]={r.c,r.d};
    switch (r.a-SB_MAGIC) {
    case SB_READ:
        if (job.receiving || job.kind==SB_GET || job.kind==SB_PICK || !n) return (SBRegs){0};
        memset(pair,0,sizeof pair);
        memcpy(pair,job.bytes+job.pos,n);
        job.pos+=n; out.c=pair[0]; out.d=pair[1];
        break;
    case SB_SIZE: {
        // An export changes direction exactly once after the guest has
        // consumed the complete guest-side path. No host path is shared.
        if (job.receiving || job.pos!=job.size ||
            (job.kind!=SB_GET && job.kind!=SB_PICK && job.kind!=SB_EXPORT) ||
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
    // Nobody waits for the helper's own replacement.
    if (job.result && job.internal) {
        puts(job.result>0 ? "Sharing helper replaced itself" : "Sharing helper could not replace itself");
        clear_job();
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
    if (!job.borrowed) free(job.bytes);
    memset(&job,0,sizeof job);
}
void sb_cancel(void)
{
    pthread_mutex_lock(&lock);
    if (!job.internal) clear_job();
    pthread_mutex_unlock(&lock);
}
int sb_finish(void **bytes,unsigned *size)
{
    pthread_mutex_lock(&lock);
    int result=job.internal ? 0 : job.result;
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
