// SPDX-License-Identifier: GPL-2.0-or-later
#define _DARWIN_C_SOURCE
#include "x86-ahci.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <dispatch/dispatch.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <limits.h>

// This backend never follows a backing path. An unsupported image or
// cluster descriptor fails the request rather than returning fabricated data.
// Reserve no pages up front. Leave room for one maximum sharing packet
// plus 512 MiB of other guest writes in a fresh temporary session.
// The restart reader and writer must enforce the same limit.
enum { PAGE = 4096, MAX_DIRTY = (2560u << 20) / PAGE, DIRTY_BUCKETS = 131072, CLUSTER_CACHE = 256 };
typedef struct {
    uint64_t cluster, physical;
    bool mapped;
} ClusterSlot;
typedef struct Changed {
    struct Changed *next;
    uint64_t page;
    uint8_t data[PAGE];
} Changed;

#include "xnu-overlay.h"

typedef struct {
    SnowOverlay *overlay;
    int log;         // the write-ahead log's own descriptor
    bool sync;       // a cache flush: sync the log, commit nothing
    bool checkpoint; // fold the log into the save after this commit
    bool ok;
    uint32_t done;   // atomic: nothing left but to wake the guest
    X86SMP *clock;
#ifdef PT_XNU_PROFILE
    uint64_t elapsed;
#endif
} CommitJob;

// Private to a temporary session crossing exec. Pin the original image at
// attach time so a same-capacity replacement cannot receive stale pages.
typedef struct {
    uint64_t device, inode, length, seconds, nanos;
} ImageIdentity;
typedef struct {
    uint64_t magic, size, pages;
    ImageIdentity image;
    SnowEFIVars nvram;
} RestartHeader;
#define RESTART_MAGIC UINT64_C(0x3252545350544e53)

struct SnowDisk {
    ImageIdentity image;
    SnowEFIVars nvram;
    bool nvram_dirty;
    dispatch_group_t commits;
    CommitJob job;
    // Only one non-NCQ command may be outstanding. Capture validated
    // addresses before dispatch, never reread guest descriptors on return.
    X86SMP *clock;
    uint8_t *pending_header, *pending_rx, *ram;
    uint32_t pending_bytes;
    unsigned pending_slot;
    // The drive's write cache. A write is committed to the log at once, so
    // it survives this program; a flush syncs the log with a barrier, so what
    // a power loss leaves is in order. Each commit has a number: synced is
    // the last one handed to the drive. Only the platform owner commits,
    // flushes and starts syncs.
    bool cached;
    int log, log_pages;
    dispatch_group_t syncs;
    uint64_t written, synced, sync_upto; // synced: atomic
    uint64_t unsynced_bytes, unsynced_since;
    bool syncing, sync_failed; // atomic
#ifdef PT_XNU_PROFILE
    int changes;
    uint64_t started;
#endif
    SnowOverlay saved;
    int fd;
    const uint8_t *map;
    uint64_t length, size, l1;
    uint32_t l1_count, shift, dirty;
    Changed *buckets[DIRTY_BUCKETS];
    // The read-only image cannot be remapped by a guest write. Cache
    // only its validated cluster descriptors, never overlay contents.
    ClusterSlot cache[CLUSTER_CACHE];
};

enum { LOG_PAGES = 1000, SYNC_BYTES = 1 << 20, INLINE_BYTES = 128 << 10 };
#define SYNC_AFTER_NS UINT64_C(1000000000)

static uint32_t be32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return __builtin_bswap32(v);
}

static uint64_t be64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return __builtin_bswap64(v);
}

static bool read_at(SnowDisk *d, uint64_t pos, void *buf, size_t n)
{
    if (pos > d->length || n > d->length - pos) return false;
    if (d->map) {
        memcpy(buf, d->map + pos, n);
        return true;
    }
    return pread(d->fd, buf, n, (off_t)pos) == (ssize_t)n;
}

static bool open_image(SnowDisk *d, const char *path)
{
    uint8_t h[104];
    struct stat st;
    d->fd = open(path, O_RDONLY | O_CLOEXEC);
    if (d->fd < 0 || fstat(d->fd, &st) || !S_ISREG(st.st_mode)) return false;
    d->image=(ImageIdentity){st.st_dev,st.st_ino,st.st_size,
                             st.st_mtimespec.tv_sec,st.st_mtimespec.tv_nsec};
    d->length = st.st_size;
    if (!read_at(d, 0, h, sizeof(h)) || be32(h) != 0x514649fb ||
        be32(h+4) != 3 || be64(h+8) || be32(h+16) || be32(h+32) ||
        be64(h+72) || be32(h+100) < 104) return false;
    d->shift = be32(h+20);
    d->size = be64(h+24);
    d->l1_count = be32(h+36);
    d->l1 = be64(h+40);
    if (d->shift < 12 || d->shift > 21 || !d->size || d->size % 512 ||
        d->size > (1ull<<44) || !d->l1 || d->l1 >= d->length ||
        d->l1 & ((1ull<<d->shift)-1) || d->l1_count > (d->length-d->l1)/8)
        return false;
    if (((d->size-1) >> (2*d->shift-3)) >= d->l1_count) return false;
    void *m = d->length ? mmap(NULL, d->length, PROT_READ, MAP_PRIVATE, d->fd, 0) : MAP_FAILED;
    if (m != MAP_FAILED) d->map = m;
    return true;
}

static bool base_read(SnowDisk *d, uint64_t offset, uint8_t *buf, size_t bytes)
{
    uint64_t mask = (1ull<<d->shift)-1;
    uint64_t cluster=offset>>d->shift;
    if (bytes>mask+1-(offset&mask)) return false;
    ClusterSlot *cs = &d->cache[cluster & (CLUSTER_CACHE - 1)];
    if (!cs->mapped || cluster!=cs->cluster) {
        uint64_t slot = d->l1 + 8*(offset >> (2*d->shift-3));
        uint64_t physical=0;
        for (unsigned level=0;level<2;level++) {
            uint8_t raw[8];
            if (!read_at(d,slot,raw,8)) return false;
            uint64_t desc=be64(raw)&~(1ull<<63);
            if (desc>>56 || (desc&mask&~(uint64_t)level)) return false;
            if (!desc || (level && (desc&1))) break;
            if (desc>=d->length) return false;
            if (level) physical=desc;
            else slot=desc+((cluster*8)&mask);
        }
        cs->cluster=cluster;
        cs->physical=physical;
        cs->mapped=true;
    }
    if (cs->physical) return read_at(d,cs->physical+(offset&mask),buf,bytes);
    memset(buf,0,bytes);
    return true;
}

// Serialize only the defined bytes. Deleted entries, old name suffixes,
// volatile entries and unused contents of guest RAM never leave the VM.
static bool snow_nvram_filter(SnowEFIVars *dst,const SnowEFIVars *src)
{
    memset(dst,0,sizeof *dst);
    for (unsigned i=0;i<SNOW_EFI_SLOTS;i++) {
        const SnowEFIVariable *v=&src->slots[i];
        if (!v->size || !(v->attr&1)) continue;
        if ((v->attr!=3 && v->attr!=7) || v->size>sizeof v->data || !v->name[0]) return false;
        unsigned n=0;
        while (n<256 && v->name[n]) n++;
        if (n==256) return false;
        SnowEFIVariable *out=&dst->slots[i];
        out->guid=v->guid;
        out->attr=v->attr;
        out->size=v->size;
        memcpy(out->name,v->name,n*sizeof v->name[0]);
        memcpy(out->data,v->data,v->size);
    }
    return true;
}

void snow_efi_restore(SnowAHCI *a,void *ram)
{
    memcpy(ram,&a->disk->nvram,sizeof(SnowEFIVars));
}

bool snow_efi_capture(SnowAHCI *a,const void *ram)
{
    SnowEFIVars filtered;
    if (!snow_nvram_filter(&filtered,ram)) return false;
    if (memcmp(&filtered,&a->disk->nvram,sizeof filtered)) {
        a->disk->nvram=filtered;
        a->disk->nvram_dirty=true;
    }
    return true;
}

static bool snow_nvram_store(SnowDisk *d)
{
    sqlite3_stmt *q=NULL;
    bool ok=sqlite3_prepare_v2(d->saved.db,"INSERT OR REPLACE INTO nvram_v1 VALUES(1,?)",-1,&q,NULL)==SQLITE_OK &&
        sqlite3_bind_blob(q,1,&d->nvram,sizeof d->nvram,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_step(q)==SQLITE_DONE;
    return sqlite3_finalize(q)==SQLITE_OK && ok;
}

bool snow_save_changes(SnowAHCI *a,const char *path)
{
    SnowDisk *d=a->disk;
    if (!d || a->commands || !overlay_open(&d->saved,path,d->fd)) return false;
    sqlite3_stmt *q=NULL;
    bool ok=overlay_sql(&d->saved,"CREATE TABLE IF NOT EXISTS nvram_v1(id INTEGER PRIMARY KEY, vars BLOB NOT NULL)") &&
        sqlite3_prepare_v2(d->saved.db,"SELECT vars FROM nvram_v1 WHERE id=1",-1,&q,NULL)==SQLITE_OK;
    if (ok) {
        int rc=sqlite3_step(q);
        ok=rc==SQLITE_DONE || (rc==SQLITE_ROW && sqlite3_column_type(q,0)==SQLITE_BLOB &&
            sqlite3_column_bytes(q,0)==sizeof d->nvram && sqlite3_column_blob(q,0));
        if (ok && rc==SQLITE_ROW) {
            SnowEFIVars raw;
            memcpy(&raw,sqlite3_column_blob(q,0),sizeof raw);
            ok=snow_nvram_filter(&d->nvram,&raw);
        }
    }
    sqlite3_finalize(q);
    if (!ok) overlay_close(&d->saved);
    return ok;
}

#ifdef PT_AHCI_TEST
void snow_test_commit_hook(SnowAHCI *a,int (*hook)(void *))
{
    sqlite3_commit_hook(a->disk->saved.db,hook,NULL);
}
#endif

#ifdef PT_AHCI_TEST
static bool (*test_sync)(void);
void snow_test_sync_hook(bool (*hook)(void)) { test_sync=hook; }
#endif

// The log's frames are chained by checksum, so whatever part of it reaches
// the drive replays as a prefix of the guest's writes, never out of order.
static bool sync_log(int fd)
{
#ifdef PT_AHCI_TEST
    if (test_sync && !test_sync()) return false;
#endif
    return !fcntl(fd,F_BARRIERFSYNC,0) || !fsync(fd);
}

bool snow_async_enable(SnowAHCI *a,X86SMP *clock)
{
    SnowDisk *d=a->disk;
    if (!d || !d->saved.db || a->commands || d->commits) return false;
    d->clock=clock;
    d->commits=dispatch_group_create();
    return d->commits!=NULL;
}

static void commit_job(void *context)
{
    CommitJob *job=context;
#ifdef PT_XNU_PROFILE
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#endif
    if (job->sync) job->ok=sync_log(job->log);
    else {
        job->ok=overlay_sql(job->overlay,"COMMIT");
        if (!job->ok) overlay_sql(job->overlay,"ROLLBACK");
        // The write is saved either way. A checkpoint that fails is tried
        // again after the next one.
        else if (job->checkpoint)
            sqlite3_wal_checkpoint_v2(job->overlay->db,NULL,SQLITE_CHECKPOINT_PASSIVE,NULL,NULL);
    }
#ifdef PT_XNU_PROFILE
    job->elapsed=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start;
#endif
    __atomic_store_n(&job->done,1,__ATOMIC_RELEASE);
}

// Guest programs that bypass the file cache wait for each small write. Left
// to the next device service, this answer could reach them a millisecond late.
static void commit_behind(void *context)
{
    CommitJob *job=context;
    commit_job(job);
    if (!job->clock) return;
    __atomic_store_n(&job->clock->disk_done,1,__ATOMIC_RELEASE);
    x86_smp_wake_all(job->clock);
}

static int log_grew(void *context,sqlite3 *db,const char *name,int pages)
{
    (void)db; (void)name;
    ((SnowDisk *)context)->log_pages=pages;
    return SQLITE_OK;
}

static bool cache_mode(SnowDisk *d,bool on)
{
    if (!overlay_sql(&d->saved,on ? "PRAGMA synchronous=NORMAL" : "PRAGMA synchronous=FULL")) return false;
    d->cached=on;
    return true;
}

bool snow_write_cache_enable(SnowAHCI *a)
{
    SnowDisk *d=a->disk;
    if (!d || !d->commits || d->syncs || a->commands) return false;
    // SQLite creates the log with its first write and keeps the file until
    // the save is closed. Nothing takes locks on it. Its name must reach the
    // drive too: a flush syncs only the file.
    char path[PATH_MAX];
    const char *name=sqlite3_db_filename(d->saved.db,"main");
    struct stat st;
    if (!name || snprintf(path,sizeof path,"%s-wal",name)>=(int)sizeof path ||
        !overlay_sql(&d->saved,"UPDATE base_v1 SET fingerprint=fingerprint WHERE id=1")) return false;
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if (fd<0) return false;
    char *slash=strrchr(path,'/');
    if (slash) slash[slash==path]=0;
    int folder=open(slash ? path : ".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    bool named=folder>=0 && !fsync(folder);
    if (folder>=0) close(folder);
    if (!named || fstat(fd,&st) || !S_ISREG(st.st_mode) || !(d->syncs=dispatch_group_create())) { close(fd); return false; }
    if (!cache_mode(d,true)) {
        close(fd);
        dispatch_release(d->syncs);
        d->syncs=NULL;
        return false;
    }
    d->log=fd;
    sqlite3_wal_hook(d->saved.db,log_grew,d); // replaces SQLite's own checkpoints
    return true;
}

static void mark_synced(SnowDisk *d,uint64_t upto)
{
    uint64_t was=__atomic_load_n(&d->synced,__ATOMIC_ACQUIRE);
    while (was<upto && !__atomic_compare_exchange_n(&d->synced,&was,upto,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {}
}

static void note_write(SnowDisk *d,uint32_t bytes)
{
    if (!d->cached) return;
    if (d->written==__atomic_load_n(&d->synced,__ATOMIC_ACQUIRE))
        d->unsynced_since=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    d->written++;
    d->unsynced_bytes+=bytes;
}

static void sync_job(void *context)
{
    SnowDisk *d=context;
    if (sync_log(d->log)) mark_synced(d,d->sync_upto);
    else __atomic_store_n(&d->sync_failed,true,__ATOMIC_RELEASE);
    __atomic_store_n(&d->syncing,false,__ATOMIC_RELEASE);
}

// Like a drive emptying its cache when idle: writes the guest does not
// flush are synced within about a second, without holding up any command.
static void sync_behind(SnowDisk *d)
{
    if (!d->cached || d->written==__atomic_load_n(&d->synced,__ATOMIC_ACQUIRE) ||
        __atomic_load_n(&d->syncing,__ATOMIC_ACQUIRE)) return;
    uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (d->unsynced_bytes<SYNC_BYTES && now-d->unsynced_since<SYNC_AFTER_NS) return;
    d->unsynced_bytes=0;
    d->unsynced_since=now;
    d->sync_upto=d->written;
    __atomic_store_n(&d->syncing,true,__ATOMIC_RELEASE);
    dispatch_group_async_f(d->syncs,dispatch_get_global_queue(QOS_CLASS_UTILITY,0),d,sync_job);
}

// Everything the guest wrote was handed to the drive. A sync that failed behind
// its back is reported once, by the first flush after it.
static bool cache_clean(SnowDisk *d,bool *ok)
{
    *ok=!__atomic_exchange_n(&d->sync_failed,false,__ATOMIC_ACQ_REL);
    return !*ok || d->written==__atomic_load_n(&d->synced,__ATOMIC_ACQUIRE);
}

static bool flush_now(SnowDisk *d)
{
    bool ok;
    if (!d->cached || cache_clean(d,&ok)) return !d->cached || ok;
    if (!sync_log(d->log)) return false;
    mark_synced(d,d->written);
    return true;
}

static bool saved_part(SnowDisk *d,uint64_t page,unsigned at,uint8_t *buf,size_t n,bool write)
{
    SnowOverlay *o=&d->saved;
    uint8_t bytes[PAGE];
    if (!overlay_may_have(o,page)) {
        if (!write) return base_read(d,page*PAGE+at,buf,n);
        uint64_t left=d->size-page*PAGE;
        if (left<PAGE) memset(bytes+left,0,PAGE-left);
        if (!base_read(d,page*PAGE,bytes,left<PAGE ? left : PAGE)) return false;
        if (!memcmp(bytes+at,buf,n)) return true;
    } else {
        if (sqlite3_bind_int64(o->get,1,page)!=SQLITE_OK) return false;
        int result=sqlite3_step(o->get);
        if (result==SQLITE_DONE) {
            sqlite3_reset(o->get);
            if (!write) return base_read(d,page*PAGE+at,buf,n);
            uint64_t left=d->size-page*PAGE;
            if (left<PAGE) memset(bytes+left,0,PAGE-left);
            if (!base_read(d,page*PAGE,bytes,left<PAGE ? left : PAGE)) return false;
            if (!memcmp(bytes+at,buf,n)) return true;
        } else {
            const uint8_t *data=result==SQLITE_ROW && sqlite3_column_type(o->get,0)==SQLITE_BLOB &&
                sqlite3_column_bytes(o->get,0)==PAGE ? sqlite3_column_blob(o->get,0) : NULL;
            if (!data) { sqlite3_reset(o->get); return false; }
            // Read the current transaction on every fragment. Earlier DMA
            // fragments of this command may already have changed this page.
            bool changed=write && memcmp(data+at,buf,n);
            if (!write) memcpy(buf,data+at,n);
            else if (changed && n<PAGE) memcpy(bytes,data,PAGE);
            sqlite3_reset(o->get);
            if (!changed) return true;
        }
    }
    memcpy(bytes+at,buf,n);
    overlay_mark_seen(o,page);
    bool ok=sqlite3_bind_int64(o->put,1,page)==SQLITE_OK &&
       sqlite3_bind_blob(o->put,2,bytes,PAGE,SQLITE_TRANSIENT)==SQLITE_OK &&
       sqlite3_step(o->put)==SQLITE_DONE;
    sqlite3_reset(o->put);
    return ok;
}

// A read command visits consecutive disk pages even when its guest DMA
// buffers are scattered. Keep the current SQLite row across fragments,
// opening the cursor only if the bitmap indicates a possible saved page.
typedef struct {
    uint64_t last, page;
    const uint8_t *data;
    sqlite3_stmt *stmt;
} SavedRead;

static bool saved_read(SnowDisk *d,SavedRead *r,uint64_t offset,uint8_t *buf,size_t n)
{
    while (n) {
        uint64_t page=offset/PAGE;
        unsigned at=offset%PAGE;
        size_t part=n<PAGE-at ? n : PAGE-at;
        if (!r->stmt && overlay_may_have(&d->saved,page)) {
            r->stmt=d->saved.range;
            if (sqlite3_bind_int64(r->stmt,1,page)!=SQLITE_OK ||
                sqlite3_bind_int64(r->stmt,2,r->last)!=SQLITE_OK) return false;
        }
        if (r->stmt && r->page!=UINT64_MAX && (!r->data || r->page<page)) {
            int result=sqlite3_step(r->stmt);
            if (result==SQLITE_DONE) {
                r->page=UINT64_MAX; // Do not step again after DONE.
                r->data=NULL;
            } else {
                if (result!=SQLITE_ROW || sqlite3_column_type(r->stmt,1)!=SQLITE_BLOB ||
                    sqlite3_column_bytes(r->stmt,1)!=PAGE) return false;
                r->page=sqlite3_column_int64(r->stmt,0);
                r->data=sqlite3_column_blob(r->stmt,1);
                if (!r->data || r->page<page || r->page>r->last) return false;
            }
        }
        if (r->data && r->page==page) memcpy(buf,r->data+at,part);
        else if (!base_read(d,offset,buf,part)) return false;
        offset+=part;
        buf+=part;
        n-=part;
    }
    return true;
}

static Changed *changed_page(SnowDisk *d,uint64_t page)
{
    Changed *c=d->buckets[page%DIRTY_BUCKETS];
    while (c && c->page!=page) c=c->next;
    return c;
}

static void insert_change(SnowDisk *d,Changed *c)
{
    unsigned bucket=c->page%DIRTY_BUCKETS;
    c->next=d->buckets[bucket];
    d->buckets[bucket]=c;
    d->dirty++;
}

// The DMA list spans one contiguous disk range. Reserve every missing
// page before touching any existing data, even across DMA fragments.
static bool prepare_write(SnowDisk *d,uint64_t offset,size_t bytes)
{
    Changed *pending=NULL;
    unsigned count=d->dirty;
    for (uint64_t page=offset/PAGE; page<=(offset+bytes-1)/PAGE; page++) {
        if (changed_page(d,page)) continue;
        if (count>=MAX_DIRTY) goto fail;
        Changed *c=calloc(1,sizeof *c);
        if (!c) goto fail;
        c->page=page;
        c->next=pending;
        pending=c;
        size_t left=d->size-page*PAGE;
        if (!base_read(d,page*PAGE,c->data,left<PAGE ? left : PAGE)) goto fail;
        count++;
    }
    while (pending) {
        Changed *c=pending;
        pending=c->next;
        insert_change(d,c);
    }
    return true;
fail:
    while (pending) {
        Changed *next=pending->next;
        free(pending);
        pending=next;
    }
    return false;
}

// A temporary session keeps the original bounded RAM overlay.
static bool transfer(SnowDisk *d, uint64_t offset, uint8_t *buf, size_t n, bool write)
{
    if (offset > d->size || n > d->size-offset) return false;
    while (n) {
        uint64_t page = offset / PAGE;
        unsigned at = offset % PAGE;
        size_t part = n < PAGE-at ? n : PAGE-at;
        if (d->saved.db) {
            if (!saved_part(d,page,at,buf,part,write)) return false;
            offset+=part;
            buf+=part;
            n-=part;
            continue;
        }
        Changed *c=changed_page(d,page);
        if (write && !c) return false; // prepare_write reserves the full request
        if (write) memcpy(c->data+at, buf, part);
        else if (c) memcpy(buf, c->data+at, part);
        else if (!base_read(d, offset, buf, part)) return false;
        offset += part;
        buf += part;
        n -= part;
    }
    return true;
}
static bool config(X86Bus *bus, uint32_t addr, unsigned bytes, uint64_t *v, bool store)
{
    SnowAHCI *a = (SnowAHCI *)bus;
    unsigned bdf = addr >> 8, offset = addr & 255, index = offset >> 2;
    unsigned shift = (offset & 3) * 8;
    uint32_t mask = UINT32_MAX >> (32 - bytes * 8);
    if (bdf == 0) {
        static const uint32_t bridge[64] = {0x29c08086, 6, 0x06000002};
        if (!store) *v = (bridge[index] >> shift) & mask;
        return true;
    }
    // Class 03, firmware-owned linear framebuffer at 02.0. No VGA ports.
    // Expose the same reserved physical bytes described in boot_args.
    if (bdf == 2*8) {
        ++a->video_probes;
        uint32_t *reg = a->video+index;
        if (store) {
            uint32_t bits = (index == 1 ? 0x407 : index == 4 ? ~(X86_VIDEO_SIZE-1u) :
                             index == 3 ? 65535 : 0) & (mask << shift);
            *reg = (*reg & ~bits) | ((*v << shift) & bits);
        } else *v = (*reg >> shift) & mask;
        return true;
    }
    if (bdf != 5*8) {
        if (!store) *v = mask;
        return true;
    }
    ++a->probes;
    if (store) snow_ahci_poll(a,true);
    uint32_t *reg = a->config+index;
    if (store) {
        uint32_t bits = (index == 1 ? 0x407 : index == 9 ? 0xfffff000 :
                         index == 15 ? 255 : index == 3 ? 65535 : 0) & (mask << shift);
        *reg = (*reg & ~bits) | ((*v << shift) & bits);
    } else *v = (*reg >> shift) & mask;
    return true;
}
// Single non-NCQ port. Structures are little endian in both the guest and host.
enum { CLB=0, FB=2, IS=4, IE=5, CMD=6, TFD=8, SIG=9, SSTS=10, SCTL=11,
       SERR=12, SACT=13, CI=14, TFES=1u<<30 };
static uint32_t word(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v,p,4);
    return v;
}

static uint64_t pair(const void *p)
{
    uint64_t v;
    memcpy(&v,p,8);
    return v;
}

static uint8_t *dma(X86Memory *m, uint64_t address, size_t size)
{
    if (!x86_dma_range(m->size,address,size)) return NULL;
    return m->ram + address;
}

// The installed system occupies GPT entry two. Read through the same
// overlay as the guest, and never pass guest-supplied strings to the EFI tree.
// Host reads before the first command, through the same overlay.
uint64_t snow_disk_size(SnowAHCI *a)
{
    return a->disk ? a->disk->size : 0;
}

bool snow_disk_read(SnowAHCI *a,uint64_t offset,void *buf,size_t n)
{
    SnowDisk *d=a->disk;
    if (!d || d->pending_header || offset>d->size || n>d->size-offset) return false;
    if (!d->saved.db || n<=PAGE) return transfer(d,offset,buf,n,false);
    SavedRead cursor={.last=(offset+n-1)/PAGE};
    bool ok=saved_read(d,&cursor,offset,buf,n);
    if (cursor.stmt) sqlite3_reset(cursor.stmt);
    return ok;
}

// Host writes before the first command, as one group: a saved session
// commits them together or not at all.
bool snow_disk_edit_begin(SnowAHCI *a)
{
    SnowDisk *d=a->disk;
    if (!d || d->pending_header) return false;
    return !d->saved.db || overlay_sql(&d->saved,"BEGIN IMMEDIATE");
}

bool snow_disk_write(SnowAHCI *a,uint64_t offset,const void *buf,size_t n)
{
    SnowDisk *d=a->disk;
    if (!d || d->pending_header || !n || offset>d->size || n>d->size-offset) return false;
    if (!d->saved.db && !prepare_write(d,offset,n)) return false;
    return transfer(d,offset,(uint8_t *)(uintptr_t)buf,n,true);
}

bool snow_disk_edit_end(SnowAHCI *a,bool keep)
{
    SnowDisk *d=a->disk;
    if (!d) return false;
    if (!d->saved.db) return keep;
    if (keep && overlay_sql(&d->saved,"COMMIT")) return true;
    overlay_sql(&d->saved,"ROLLBACK");
    return false;
}

bool snow_root_guid(SnowAHCI *a,uint8_t guid[16])
{
    static const uint8_t hfs[16]={0,0x53,0x46,0x48,0,0,0xaa,0x11,
                                   0xaa,0x11,0,0x30,0x65,0x43,0xec,0xac};
    uint8_t header[512],entry[128];
    SnowDisk *d=a->disk;
    if (!d || d->pending_header || !transfer(d,512,header,sizeof header,false) ||
        memcmp(header,"EFI PART",8) || word(header+80)<2 || word(header+84)!=128) return false;
    uint64_t table=pair(header+72);
    if (table<2 || table>=d->size/512 ||
        !transfer(d,table*512+128,entry,sizeof entry,false) ||
        memcmp(entry,hfs,16) || !memcmp(entry+16,(uint8_t[16]){0},16) ||
        pair(entry+32)<=table || pair(entry+32)>pair(entry+40) ||
        pair(entry+40)>=d->size/512) return false;
    // EFI stores the first three UUID fields little endian.
    static const unsigned order[]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
    for (unsigned i=0;i<16;i++) guid[i]=entry[16+order[i]];
    return true;
}

static void identify(uint64_t sectors, bool probe, bool cache, bool cached, uint16_t *id)
{
    id[0] = 0x0040; id[1] = 16383; id[3] = 16; id[6] = 63;
    id[47] = 0x8010; id[49] = 0x0300; id[53] = 7;
    id[54] = id[1]; id[55] = id[3]; id[56] = id[6];
    uint32_t cap28 = sectors > 0xfffffff ? 0xfffffff : sectors;
    memcpy(id+60, &cap28, 4);
    id[63] = 7; id[64] = 3;
    id[76] = 6; id[80] = 0x00f0; id[81] = 0x16;
    id[82] = id[85] = 0x4000;
    if (cache) id[82] |= 0x20; // a write cache, and whether it is on
    if (cached) id[85] |= 0x20;
    id[83] = id[86] = 0x7400; // LBA48, FLUSH CACHE and FLUSH CACHE EXT
    id[84] = id[87] = 0x4000;
    id[88] = 0x407f;
    memcpy(id+100, &sectors, 8);
    id[217] = 1;
    const char *field[] = {probe ? "PT0000000002" : "PT0000000001", "1.0", "Ptolemy SATA Disk"};
    const unsigned start[] = {10,23,27}, width[] = {20,8,40};
    for (unsigned i = 0; i < 3; i++)
        for (unsigned j = 0; j < width[i]; j++)
            ((uint8_t *)(id+start[i]))[j^1] = j < strlen(field[i]) ? field[i][j] : ' ';
    uint8_t *raw=(uint8_t *)id;
    raw[510]=0xa5;
    for (unsigned i=0;i<511;i++) raw[511]-=raw[i];
}

// The worker finishes the command. snow_ahci_poll reports it to the guest.
static void start_job(SnowAHCI *a,X86Memory *m,uint8_t *h,uint8_t *rx,uint32_t bytes)
{
    SnowDisk *d=a->disk;
    d->pending_header=h;
    d->pending_rx=rx;
    d->pending_slot=__builtin_ctz(a->port[CI]);
    d->pending_bytes=bytes;
    d->ram=m->ram;
    d->job.clock=d->clock;
    if (d->clock) __atomic_store_n(&d->clock->disk_wait,1,__ATOMIC_RELEASE);
    dispatch_group_async_f(d->commits,
        dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),&d->job,commit_behind);
}

static bool flush_cache(SnowAHCI *a,X86Memory *m,uint8_t *h,uint8_t *rx,uint32_t *port)
{
    SnowDisk *d=a->disk;
    bool ok;
    if (port!=a->port || !d->cached) return true;
    if (port[CI] & (port[CI]-1)) return flush_now(d);
    if (cache_clean(d,&ok)) return ok;
    d->job=(CommitJob){.overlay=&d->saved,.log=d->log,.sync=true};
    start_job(a,m,h,rx,0);
    return true;
}

// Validate the entire scatter list and copy descriptors before DMA.
// A guest buffer is allowed to alias a descriptor page.
static bool issue(SnowAHCI *a, X86Memory *m, uint8_t *h, uint8_t *rx, uint32_t *port)
{
    unsigned count = word(h)>>16;
    uint64_t ctba = pair(h+8);
    if ((ctba & 127) || count > 1024 || (h[0]&31) < 5) return false;
    uint8_t *f = dma(m,ctba,128+16*count);
    if (!f || f[0] != 0x27 || (h[0]&32)) return false;
    ++a->commands;
    uint8_t op = f[2];
    if (!(f[1]&128)) return true; // software reset control FIS
    bool write = false, extended = false;
    switch (op) {
    case 0xe6: // ATA SLEEP. No spindle to stop, but a drive empties its cache first.
    case 0xe0: // STANDBY IMMEDIATE.
#ifdef PT_NATIVE_PROBE
        printf("AHCI power command %#x on port %d\n",op,port!=a->port);
#endif
        return flush_cache(a,m,h,rx,port);
    case 0xe7: case 0xea: return flush_cache(a,m,h,rx,port);
    case 0xef: // SET FEATURES: 02h and 82h turn the write cache on and off.
        if (port!=a->port || !a->disk->syncs || (f[3]&0x7f)!=2) return true;
        if (f[3]==2) return a->disk->cached || cache_mode(a->disk,true);
        return flush_now(a->disk) && cache_mode(a->disk,false);
    case 0x91: case 0xc6: return true;
    case 0xec: break;
    case 0x35: case 0x34: extended=true; write=true; break;
    case 0x25: case 0x24: extended=true; break;
    case 0xca: case 0x30: write=true; break;
    case 0xc8: case 0x20: break;
    default:
#ifdef PT_NATIVE_PROBE
        printf("AHCI unsupported command %#x on port %d\n",op,port!=a->port);
#endif
        return false;
    }
    if (!!(h[0]&64) != write) return false;
    uint64_t lba = word(f+4)&0xffffff;
    unsigned sectors = f[12];
    if (extended) {
        lba |= (uint64_t)(word(f+8)&0xffffff)<<24;
        sectors |= f[13]<<8;
    } else lba |= (uint64_t)(f[7]&15)<<24;
    if (!sectors) sectors = extended ? 65536 : 256;
    if (op == 0xec) { sectors=1; lba=0; }
    uint64_t capacity=a->disk->size/512;
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
    if (port!=a->port) capacity=16384;
#endif
    if (lba>=capacity || sectors>capacity-lba) return false;
    uint32_t bytes = sectors*512, remaining = bytes;
    struct { uint8_t *data; unsigned size; } parts[1024];
    unsigned used = 0;
    for (; used<count && remaining; used++) {
        uint8_t *desc = f+128+used*16;
        uint64_t addr = pair(desc);
        unsigned length = (word(desc+12)&0x3fffff)+1;
        if (length > remaining) length = remaining;
        parts[used].data = dma(m,addr,length);
        if ((addr&1) || (length&1) || !parts[used].data) return false;
        parts[used].size = length;
        remaining -= length;
    }
    if (remaining) return false;
    uint16_t id[256] = {0};
    if (op == 0xec) identify(capacity,port!=a->port,port==a->port && a->disk->syncs,port==a->port && a->disk->cached,id);
    SnowOverlay *saved=&a->disk->saved;
    if (write && port==a->port && !saved->db && !prepare_write(a->disk,lba*512,bytes))
        return false;
    bool transaction=write && port==a->port && saved->db;
#ifdef PT_XNU_PROFILE
    int changes=transaction ? sqlite3_total_changes(saved->db) : 0;
#endif
    if (transaction && !overlay_sql(saved,"BEGIN IMMEDIATE")) return false;
    bool range=!write && port==a->port && saved->db && bytes>PAGE;
    SavedRead cursor={.last=(lba*512+bytes-1)/PAGE};
    uint32_t offset = 0;
    for (unsigned i=0; i<used; i++) {
        if (op == 0xec) memcpy(parts[i].data,(uint8_t *)id+offset,parts[i].size);
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
        else if (port!=a->port) {
            uint8_t *data=a->probe_disk+lba*512+offset;
            if (write) memcpy(data,parts[i].data,parts[i].size);
            else memcpy(parts[i].data,data,parts[i].size);
        }
#endif
        else if (range) {
            if (!saved_read(a->disk,&cursor,lba*512+offset,parts[i].data,parts[i].size)) {
                if (cursor.stmt) sqlite3_reset(cursor.stmt);
                return false;
            }
        } else if (!transfer(a->disk,lba*512+offset,parts[i].data,parts[i].size,write)) {
            if (transaction) overlay_sql(saved,"ROLLBACK");
            return false;
        }
        if (!write && a->ram_written)
            a->ram_written(a->ram_written_ctx,(uint64_t)(parts[i].data-m->ram),parts[i].size);
        offset += parts[i].size;
    }
    if (cursor.stmt) sqlite3_reset(cursor.stmt);
    if (transaction) {
        SnowDisk *d=a->disk;
        d->job=(CommitJob){.overlay=saved,.checkpoint=d->syncs && d->log_pages>=LOG_PAGES};
        // With the cache on a commit only appends to the log. Do that here:
        // the worker's answer would arrive up to a millisecond later. But a
        // sync of the log may hold up an append, and this thread must not wait.
        bool quick=d->cached && !d->job.checkpoint && bytes<=INLINE_BYTES &&
            !__atomic_load_n(&d->syncing,__ATOMIC_ACQUIRE);
        if (d->commits && !quick && !(port[CI] & (port[CI]-1))) {
#ifdef PT_XNU_PROFILE
            d->changes=changes;
#endif
            start_job(a,m,h,rx,bytes);
            return true;
        }
        commit_job(&d->job);
        if (!d->job.ok) return false;
        note_write(d,bytes);
#ifdef PT_XNU_PROFILE
        a->commit_ns+=d->job.elapsed;
        if (d->job.elapsed>a->max_commit_ns) a->max_commit_ns=d->job.elapsed;
        a->transactions++;
        if (sqlite3_total_changes(saved->db)==changes) a->unchanged++;
#endif
    }
    if (op == 0xec || op == 0x20 || op == 0x24) {
        memset(rx+0x20,0,20);
        rx[0x20]=0x5f; rx[0x21]=0x60; rx[0x22]=0x58; rx[0x2f]=0x50;
        rx[0x30]=bytes; rx[0x31]=bytes>>8;
        if (a->ram_written) a->ram_written(a->ram_written_ctx,(uint64_t)(rx-m->ram)+0x20,20);
        port[IS] |= 2;
    }
    if (op != 0xec) {
        if (write) a->written_sectors += sectors;
        else a->read_sectors += sectors;
    }
    memcpy(h+4,&bytes,4);
    if (a->ram_written) a->ram_written(a->ram_written_ctx,(uint64_t)(h-m->ram)+4,4);
    return true;
}

static void signal_port(SnowAHCI *a)
{
    if (a->port[IS] & a->port[IE]) a->is |= 1;
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
    if (a->probe_port[IS]&a->probe_port[IE]) a->is|=2;
#endif
    if ((a->ghc&2) && a->is && !(a->config[1]&1024)) __atomic_fetch_or(&a->bus.levels, 1u<<19, __ATOMIC_RELEASE);
    else __atomic_fetch_and(&a->bus.levels, ~(1u<<19), __ATOMIC_RELEASE);
}

static void finish_slot(SnowAHCI *a,uint8_t *ram,unsigned slot,uint32_t *p,uint8_t *rx,bool ok)
{
    if (!ok) a->failures++;
    p[TFD] = ok ? 0x50 : 0x451;
    if (rx) {
        uint8_t *fis=rx+0x40;
        memset(fis,0,20);
        fis[0]=0x34; fis[1]=0x40; fis[2]=p[TFD]; fis[3]=p[TFD]>>8;
        fis[4]=fis[12]=1; fis[7]=0x40;
        if (a->ram_written) a->ram_written(a->ram_written_ctx,(uint64_t)(rx-ram)+0x40,20);
    }
    p[CI] &= ~(1u<<slot);
    p[IS] |= ok ? 1 : TFES|1;
}

void snow_ahci_poll(SnowAHCI *a,bool wait)
{
    SnowDisk *d=a->disk;
    if (!d) return;
    if (!d->pending_header) { sync_behind(d); return; }
    if (!wait && !__atomic_load_n(&d->job.done,__ATOMIC_ACQUIRE)) return;
    dispatch_group_wait(d->commits,DISPATCH_TIME_FOREVER); // once done, only for its wake
    if (d->clock) __atomic_store_n(&d->clock->disk_done,0,__ATOMIC_RELEASE);
    if (d->job.sync) {
        // No command could write while the flush was outstanding.
        if (d->job.ok) mark_synced(d,d->written);
    } else if (d->job.ok) {
        note_write(d,d->pending_bytes);
        a->written_sectors+=d->pending_bytes/512;
        memcpy(d->pending_header+4,&d->pending_bytes,4);
        if (a->ram_written)
            a->ram_written(a->ram_written_ctx,(uint64_t)(d->pending_header-d->ram)+4,4);
    }
#ifdef PT_XNU_PROFILE
    uint64_t elapsed=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-d->started;
    a->service_ns+=elapsed;
    if (elapsed>a->max_service_ns) a->max_service_ns=elapsed;
    if (d->job.ok && !d->job.sync) {
        a->write_ns+=elapsed;
        a->commit_ns+=d->job.elapsed;
        if (d->job.elapsed>a->max_commit_ns) a->max_commit_ns=d->job.elapsed;
        a->transactions++;
        if (sqlite3_total_changes(d->saved.db)==d->changes) a->unchanged++;
    }
#endif
    finish_slot(a,d->ram,d->pending_slot,a->port,d->pending_rx,d->job.ok);
    d->pending_header=NULL;
    if (d->clock) __atomic_store_n(&d->clock->disk_wait,0,__ATOMIC_RELEASE);
    signal_port(a);
}

static void complete(SnowAHCI *a, X86Memory *m, unsigned slot, uint32_t *p)
{
    uint64_t base = pair(p+CLB), fb = pair(p+FB);
    uint8_t *list = dma(m,base,1024), *rx = dma(m,fb,256);
    bool ready = (a->config[1]&4) && list && rx && !(base&1023) && !(fb&255) &&
                 (p[CMD]&17) == 17;
#ifdef PT_XNU_PROFILE
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW), written=a->written_sectors;
#endif
    bool ok = ready && issue(a,m,list+slot*32,rx,p);
    if (a->disk->pending_header) {
#ifdef PT_XNU_PROFILE
        a->disk->started=start;
#endif
        return;
    }
#ifdef PT_XNU_PROFILE
    uint64_t elapsed=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start;
    a->service_ns+=elapsed;
    if (elapsed>a->max_service_ns) a->max_service_ns=elapsed;
    if (a->written_sectors!=written) a->write_ns+=elapsed;
#endif
    finish_slot(a,m->ram,slot,p,ready ? rx : NULL,ok);
}

static void reset(SnowAHCI *a)
{
    memset(a->port,0,sizeof(a->port));
    a->port[TFD]=0x50; a->port[SIG]=0x101; a->port[SSTS]=0x123;
    a->port[CMD]=6;
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
    memcpy(a->probe_port,a->port,sizeof a->port);
#endif
    a->ghc=0x80000000; a->is=0;
    signal_port(a);
}

// Suspend to RAM takes the controller's power: it comes back as after a
// controller reset, with interrupts off, and the driver sets it up again.
bool snow_ahci_power_loss(SnowAHCI *a)
{
    // Finish DMA before the waking driver can reuse its command buffers.
    // Reset discards port status, so propagate a failed commit separately.
    unsigned failures=a->failures;
    snow_ahci_poll(a,true);
    bool flushed=!a->disk || flush_now(a->disk);
    reset(a);
    return flushed && a->failures==failures;
}

static bool mmio(X86Bus *bus, X86Memory *mem, uint64_t pa, unsigned bytes, uint64_t *v, bool store)
{
    SnowAHCI *a = (SnowAHCI *)bus;
    if ((pa & ~4095ull) != a->config[9] || bytes != 4 || !(a->config[1]&2)) return false;
    ++a->accesses;
    uint32_t offset = pa & 4095, value = *v;
    // Snow Leopard writes PxIE immediately after ringing PxCI. Interrupt
    // masks and acknowledgments only touch controller state, never the
    // worker's transaction. Apply them before publishing a new completion
    // so clearing an old interrupt cannot swallow the new one. Reset,
    // command issue (including flush) and DMA changes still drain.
    bool interrupt_control=store && (offset==8 || offset==0x100+4*IS ||
        offset==0x100+4*IE || offset==0x100+4*SERR);
    if (!interrupt_control) snow_ahci_poll(a,store);
    uint32_t *p = a->port;
    unsigned ports=1;
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
    if (a->probe_disk) {
        ports=3;
        if (offset>=0x180 && offset<0x200) {
            offset-=0x80;
            p=a->probe_port;
        }
    }
#endif
    if (offset >= 0x100 && offset < 0x180) {
        unsigned reg = (offset-0x100)/4;
        if (!store) { *v=p[reg]; return true; }
        switch (reg) {
        case 0: case 1: case 2: case 3: case IE: p[reg]=value; break;
        case IS: case SERR: p[reg] &= ~value; break;
        case SCTL:
            p[SCTL]=value;
            p[SSTS]=(value&15)==1 ? 1 : 0x123;
            if (!(value&15)) { p[TFD]=0x50; p[SIG]=0x101; }
            break;
        case CMD:
            p[CMD]=(value&0x0f00001f)|((value&1)<<15)|((value&16)<<10);
            if ((value&16) && (a->config[1]&4)) {
                uint8_t *rx=dma(mem,pair(p+FB),256);
                if (rx && !(p[FB]&255)) {
                    rx[64]=0x34; rx[66]=0x50; rx[68]=rx[76]=1;
                }
            }
            break;
        case CI:
            p[CI] |= value;
            while (p[CI] && !a->disk->pending_header) complete(a,mem,__builtin_ctz(p[CI]),p);
            break;
        }
    } else if (!store) {
        *v = offset==0 ? 0x80201f00+(ports>>1) : offset==4 ? a->ghc : offset==8 ? a->is :
             offset==12 ? ports : offset==16 ? 0x00010100 : 0;
        return true;
    } else if (offset==4) {
        if (value&1) reset(a);
        else a->ghc=0x80000000|(value&2);
    } else if (offset==8) a->is &= ~value;
    signal_port(a);
    return true;
}

bool snow_attach(SnowAHCI *a, const char *path)
{
    *a = (SnowAHCI){.bus = {.config=config, .mmio=mmio, .rtc={.epoch=time(NULL), .cmos={[10]=0x26,[11]=2,[13]=128}}},
        .video = {0x00015054, 2, 0x03000001, [4]=X86_VIDEO_BASE|8, [15]=255},
        .config = {0x26818086, 6, 0x01060102, [9]=0xf8000000, [11]=0x26818086, [15]=0x113}};
    if (!path || !(a->disk=calloc(1,sizeof(SnowDisk)))) return false;
    if (!open_image(a->disk,path)) { snow_detach(a); return false; }
    reset(a);
    return true;
}

int snow_changes_export(SnowAHCI *a)
{
    SnowDisk *d=a->disk;
    if (!d || d->saved.db) return -1;
    char path[]="/tmp/ptolemy-restart.XXXXXX";
    const char *tmp=getenv("TMPDIR");
    char local[1024];
    int fd=-1;
    if (tmp && snprintf(local,sizeof local,"%s/ptolemy-restart.XXXXXX",tmp)<(int)sizeof local) {
        fd=mkstemp(local);
        if (fd>=0) unlink(local);
    }
    if (fd<0) {
        fd=mkstemp(path);
        if (fd>=0) unlink(path);
    }
    if (fd<0) return -1;
    if (fd<=STDERR_FILENO) {
        int copy=fcntl(fd,F_DUPFD,STDERR_FILENO+1);
        close(fd);
        if (copy<0) return -1;
        fd=copy;
    }
    RestartHeader head={RESTART_MAGIC,d->size,d->dirty,d->image,d->nvram};
    bool ok=write(fd,&head,sizeof head)==(ssize_t)sizeof head;
    for (unsigned i=0; ok && i<DIRTY_BUCKETS; i++)
        for (Changed *c=d->buckets[i]; ok && c; c=c->next)
            ok=write(fd,&c->page,8)==8 && write(fd,c->data,PAGE)==PAGE;
    if (!ok || lseek(fd,0,SEEK_SET)) { close(fd); return -1; }
    return fd;
}

bool snow_changes_import(SnowAHCI *a,int fd)
{
    SnowDisk *d=a->disk;
    RestartHeader head;
    struct stat st;
    uint64_t page;
    // Only a fresh disk may enter the import/rollback path. A rejected
    // second import must leave the running session's changed pages intact.
    if (!d || d->saved.db || a->commands || d->dirty) {
        close(fd);
        return false;
    }
    bool ok=!fstat(fd,&st) && S_ISREG(st.st_mode) &&
        read(fd,&head,sizeof head)==(ssize_t)sizeof head &&
        head.magic==RESTART_MAGIC && head.size==d->size &&
        !memcmp(&head.image,&d->image,sizeof d->image) && head.pages<=MAX_DIRTY &&
        st.st_size==(off_t)(sizeof head+head.pages*(sizeof page+PAGE));
    SnowEFIVars restored;
    if (ok) ok=snow_nvram_filter(&restored,&head.nvram);
    while (ok && d->dirty<head.pages) {
        Changed *c=NULL;
        ok=read(fd,&page,sizeof page)==(ssize_t)sizeof page &&
            page<(d->size+PAGE-1)/PAGE && !changed_page(d,page) &&
            (c=calloc(1,sizeof *c)) && read(fd,c->data,PAGE)==PAGE;
        if (ok) {
            c->page=page;
            insert_change(d,c);
        } else free(c);
    }
    close(fd);
    if (ok) d->nvram=restored;
    if (!ok) {
        // All or nothing: a partial carry would be a corrupt disk.
        for (unsigned i=0; i<DIRTY_BUCKETS; i++) {
            for (Changed *c=d->buckets[i], *next; c; c=next) { next=c->next; free(c); }
            d->buckets[i]=NULL;
        }
        d->dirty=0;
    }
    return ok;
}

bool snow_detach(SnowAHCI *a)
{
    if (!a->disk) return true;
    bool ok=true;
    if (a->disk->commits) {
        // Shutdown may have already dropped DMA hooks. Only join here.
        dispatch_group_wait(a->disk->commits,DISPATCH_TIME_FOREVER);
        if (a->disk->pending_header) {
            ok=a->disk->job.ok;
            if (a->disk->clock) {
                __atomic_store_n(&a->disk->clock->disk_wait,0,__ATOMIC_RELEASE);
                __atomic_store_n(&a->disk->clock->disk_done,0,__ATOMIC_RELEASE);
            }
        }
        dispatch_release(a->disk->commits);
    }
    if (a->disk->syncs) {
        dispatch_group_wait(a->disk->syncs,DISPATCH_TIME_FOREVER);
        ok=!a->disk->sync_failed && ok;
        dispatch_release(a->disk->syncs);
        close(a->disk->log);
    }
    if (ok && a->disk->saved.db && a->disk->nvram_dirty)
        ok=snow_nvram_store(a->disk);
    ok=overlay_close(&a->disk->saved) && ok;
    if (a->disk->map) munmap((void *)a->disk->map, a->disk->length);
    if (a->disk->fd >= 0) close(a->disk->fd);
    for (unsigned i=0; i<DIRTY_BUCKETS; i++) {
        Changed *c=a->disk->buckets[i];
        while(c) {
            Changed *next=c->next;
            free(c);
            c=next;
        }
    }
    free(a->disk);
    a->disk=NULL;
    return ok;
}
