// SPDX-License-Identifier: GPL-2.0-or-later
#define _DARWIN_C_SOURCE
#include "x86-ahci.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>

// This backend never follows a backing path. An unsupported image or
// cluster descriptor fails the request rather than returning fabricated data.
enum { PAGE = 4096, MAX_DIRTY = 65536, CLUSTER_CACHE = 256 };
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

struct SnowDisk {
    SnowOverlay saved;
    int fd;
    const uint8_t *map;
    uint64_t length, size, l1;
    uint32_t l1_count, shift, dirty;
    Changed *buckets[8192];
    // The read-only image cannot be remapped by a guest write. Cache
    // only its validated cluster descriptors, never overlay contents.
    ClusterSlot cache[CLUSTER_CACHE];
};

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

bool snow_save_changes(SnowAHCI *a,const char *path)
{
    return a->disk && !a->commands && overlay_open(&a->disk->saved,path,a->disk->fd);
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

// A temporary session keeps the original bounded RAM overlay.
static bool transfer(SnowDisk *d, uint64_t offset, uint8_t *buf, size_t n, bool write)
{
    if (offset > d->size || n > d->size-offset) return false;
    while (n) {
        uint64_t page = offset / PAGE;
        unsigned at = offset % PAGE, bucket = page % 8192;
        size_t part = n < PAGE-at ? n : PAGE-at;
        if (d->saved.db) {
            if (!saved_part(d,page,at,buf,part,write)) return false;
            offset+=part;
            buf+=part;
            n-=part;
            continue;
        }
        Changed *c = d->buckets[bucket];
        while (c && c->page != page) c = c->next;
        if (write && !c) {
            if (d->dirty >= MAX_DIRTY || !(c = calloc(1,sizeof(*c)))) return false;
            size_t left = d->size - page*PAGE;
            if (!base_read(d, page*PAGE, c->data, left < PAGE ? left : PAGE)) {
                free(c);
                return false;
            }
            c->next = d->buckets[bucket];
            c->page = page;
            d->buckets[bucket] = c;
            d->dirty++;
        }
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
    if (address >= m->size || size > m->size-address) return NULL;
    return m->ram + address;
}

static void identify(uint64_t sectors, bool probe, uint16_t *id)
{
    id[0] = 0x0040; id[1] = 16383; id[3] = 16; id[6] = 63;
    id[47] = 0x8010; id[49] = 0x0300; id[53] = 7;
    id[54] = id[1]; id[55] = id[3]; id[56] = id[6];
    uint32_t cap28 = sectors > 0xfffffff ? 0xfffffff : sectors;
    memcpy(id+60, &cap28, 4);
    id[63] = 7; id[64] = 3;
    id[76] = 6; id[80] = 0x00f0; id[81] = 0x16;
    id[82] = id[85] = 0x4000;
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
    case 0xe0: // STANDBY IMMEDIATE. No spindle or deferred writes.
#ifdef PT_NATIVE_PROBE
        printf("AHCI standby immediate on port %d\n",port!=a->port);
#endif
        return true;
    case 0xe7: case 0xea: case 0xef: case 0x91: case 0xc6: return true;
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
#ifdef PT_NATIVE_PROBE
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
    if (op == 0xec) identify(capacity,port!=a->port,id);
    SnowOverlay *saved=&a->disk->saved;
    bool transaction=write && port==a->port && saved->db;
#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE)
    int changes=transaction ? sqlite3_total_changes(saved->db) : 0;
#endif
    if (transaction && !overlay_sql(saved,"BEGIN IMMEDIATE")) return false;
    uint32_t offset = 0;
    for (unsigned i=0; i<used; i++) {
        if (op == 0xec) memcpy(parts[i].data,(uint8_t *)id+offset,parts[i].size);
#ifdef PT_NATIVE_PROBE
        else if (port!=a->port) {
            uint8_t *data=a->probe_disk+lba*512+offset;
            if (write) memcpy(data,parts[i].data,parts[i].size);
            else memcpy(parts[i].data,data,parts[i].size);
        }
#endif
        else if (!transfer(a->disk,lba*512+offset,parts[i].data,parts[i].size,write)) {
            if (transaction) overlay_sql(saved,"ROLLBACK");
            return false;
        }
        if (!write && a->ram_written)
            a->ram_written(a->ram_written_ctx,(uint64_t)(parts[i].data-m->ram),parts[i].size);
        offset += parts[i].size;
    }
#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE)
    uint64_t start_commit=transaction ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0;
#endif
    if (transaction && !overlay_sql(saved,"COMMIT")) {
        overlay_sql(saved,"ROLLBACK");
        return false;
    }
#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE)
    if (transaction) {
        uint64_t elapsed=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start_commit;
        a->commit_ns+=elapsed;
        if (elapsed>a->max_commit_ns) a->max_commit_ns=elapsed;
        a->transactions++;
        if (sqlite3_total_changes(saved->db)==changes) a->unchanged++;
    }
#endif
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
#ifdef PT_NATIVE_PROBE
    if (a->probe_port[IS]&a->probe_port[IE]) a->is|=2;
#endif
    if ((a->ghc&2) && a->is && !(a->config[1]&1024)) __atomic_fetch_or(&a->bus.levels, 1u<<19, __ATOMIC_RELEASE);
    else __atomic_fetch_and(&a->bus.levels, ~(1u<<19), __ATOMIC_RELEASE);
}

static void complete(SnowAHCI *a, X86Memory *m, unsigned slot, uint32_t *p)
{
    uint64_t base = pair(p+CLB), fb = pair(p+FB);
    uint8_t *list = dma(m,base,1024), *rx = dma(m,fb,256);
    bool ready = (a->config[1]&4) && list && rx && !(base&1023) && !(fb&255) &&
                 (p[CMD]&17) == 17;
#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE)
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW), written=a->written_sectors;
#endif
    bool ok = ready && issue(a,m,list+slot*32,rx,p);
#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE)
    uint64_t elapsed=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start;
    a->service_ns+=elapsed;
    if (a->written_sectors!=written) a->write_ns+=elapsed;
#endif
    if (!ok) a->failures++;
    p[TFD] = ok ? 0x50 : 0x451;
    if (ready) {
        uint8_t *fis=rx+0x40;
        memset(fis,0,20);
        fis[0]=0x34; fis[1]=0x40; fis[2]=p[TFD]; fis[3]=p[TFD]>>8;
        fis[4]=fis[12]=1; fis[7]=0x40;
        if (a->ram_written) a->ram_written(a->ram_written_ctx,(uint64_t)(rx-m->ram)+0x40,20);
    }
    p[CI] &= ~(1u<<slot);
    p[IS] |= ok ? 1 : TFES|1;
}

static void reset(SnowAHCI *a)
{
    memset(a->port,0,sizeof(a->port));
    a->port[TFD]=0x50; a->port[SIG]=0x101; a->port[SSTS]=0x123;
    a->port[CMD]=6;
#ifdef PT_NATIVE_PROBE
    memcpy(a->probe_port,a->port,sizeof a->port);
#endif
    a->ghc=0x80000000; a->is=0;
    signal_port(a);
}

static bool mmio(X86Bus *bus, X86Memory *mem, uint64_t pa, unsigned bytes, uint64_t *v, bool store)
{
    SnowAHCI *a = (SnowAHCI *)bus;
    if ((pa & ~4095ull) != a->config[9] || bytes != 4 || !(a->config[1]&2)) return false;
    ++a->accesses;
    uint32_t offset = pa & 4095, value = *v;
    uint32_t *p = a->port;
    unsigned ports=1;
#ifdef PT_NATIVE_PROBE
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
            while (p[CI]) complete(a,mem,__builtin_ctz(p[CI]),p);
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

bool snow_detach(SnowAHCI *a)
{
    if (!a->disk) return true;
    bool ok=overlay_close(&a->disk->saved);
    if (a->disk->map) munmap((void *)a->disk->map, a->disk->length);
    if (a->disk->fd >= 0) close(a->disk->fd);
    for (unsigned i=0; i<8192; i++) {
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
