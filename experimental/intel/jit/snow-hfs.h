// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Read whole files from an HFS+ volume on a disk or disc image, on the
// host, without mounting it: the kernel and driver cache a Mac's firmware
// would load from the startup volume. Read-only, bounded, and never
// trusting the image: every offset is checked against the fork it came
// from. Names are matched like the volume does for ASCII; a file kept
// compressed in its attributes (decmpfs) is reported, not read.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef bool (*SnowHfsRead)(void *ctx, uint64_t offset, void *buf, size_t n);

typedef struct {
    uint64_t size;
    uint32_t start[8], count[8];
} SnowHfsFork;

typedef struct {
    SnowHfsRead read;
    void *ctx;
    uint64_t base, bytes;   // the volume on the device
    uint64_t partition_bytes; // its partition, as the guest's IOMedia sizes it
    unsigned partition;     // 1-based entry in the partition map, 0: none
    bool gpt;
    uint8_t guid[16];       // GPT partitions: the entry's identifier, as IOKit prints it
    uint32_t block, blocks; // allocation block size and count
    SnowHfsFork catalog, extents;
    uint32_t catalog_node, catalog_root, extents_node, extents_root;
} SnowHfs;

// Keep the selected GPT identity after the temporary volume reader goes
// out of scope. An all-zero identifier cannot identify a root device.
static inline bool snow_hfs_root_guid(const SnowHfs *h,uint8_t guid[16])
{
    if (!h->gpt || !memcmp(h->guid,(uint8_t[16]){0},16)) return false;
    memcpy(guid,h->guid,16);
    return true;
}

enum { SNOW_HFS_OK, SNOW_HFS_MISSING, SNOW_HFS_COMPRESSED, SNOW_HFS_DAMAGED, SNOW_HFS_TOO_LARGE };

static inline uint16_t snow_hfs16(const uint8_t *p) { return (uint16_t)(p[0]<<8 | p[1]); }
static inline uint32_t snow_hfs32(const uint8_t *p) { return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3]; }
static inline uint64_t snow_hfs64(const uint8_t *p) { return (uint64_t)snow_hfs32(p)<<32 | snow_hfs32(p+4); }

static inline void snow_hfs_fork(SnowHfsFork *f, const uint8_t *p)
{
    f->size=snow_hfs64(p);
    for (unsigned i=0;i<8;i++) {
        f->start[i]=snow_hfs32(p+16+8*i);
        f->count[i]=snow_hfs32(p+20+8*i);
    }
}

static inline bool snow_hfs_volume_read(SnowHfs *h, uint64_t offset, void *buf, size_t n)
{
    if (offset>h->bytes || n>h->bytes-offset) return false;
    return h->read(h->ctx,h->base+offset,buf,n);
}

static bool snow_hfs_overflow(SnowHfs *h, uint8_t type, uint32_t id, uint32_t block, uint32_t start[8], uint32_t count[8]);

// Bytes of a fork. id and type find its further extents (type 0: data).
static bool snow_hfs_fork_read(SnowHfs *h, const SnowHfsFork *f, uint32_t id, uint8_t type,
                               uint64_t offset, void *buf, size_t n)
{
    if (offset>f->size || n>f->size-offset) return false;
    uint8_t *out=buf;
    uint32_t start[8], count[8];
    memcpy(start,f->start,sizeof start);
    memcpy(count,f->count,sizeof count);
    uint64_t first=0; // file block of start[0]
    unsigned groups=0;
    while (n) {
        uint64_t block=offset/h->block, at=first;
        bool found=false;
        for (unsigned i=0;i<8 && !found;i++) {
            if (!count[i]) break;
            if (block<at+count[i]) {
                uint64_t disk=(uint64_t)start[i]+(block-at);
                uint64_t run=(at+count[i]-block)*(uint64_t)h->block-offset%h->block;
                size_t part=n<run ? n : (size_t)run;
                if (start[i]>=h->blocks || count[i]>h->blocks-start[i] ||
                    !snow_hfs_volume_read(h,disk*h->block+offset%h->block,out,part)) return false;
                out+=part; offset+=part; n-=part;
                found=true;
            }
            at+=count[i];
        }
        if (found) continue;
        // Past these eight: the extents overflow file has the next group.
        if (f==&h->extents || at<=first || ++groups>65536 || at>UINT32_MAX ||
            !snow_hfs_overflow(h,type,id,(uint32_t)at,start,count)) return false;
        first=at;
    }
    return true;
}

typedef struct {
    uint8_t *node;
    uint32_t size;
    unsigned records;
} SnowHfsNode;

static bool snow_hfs_node(SnowHfs *h, const SnowHfsFork *f, uint32_t id, uint32_t size, uint32_t index, SnowHfsNode *n)
{
    if (!n->node && !(n->node=malloc(size))) return false;
    n->size=size;
    if ((uint64_t)index*size>=f->size || !snow_hfs_fork_read(h,f,id,0,(uint64_t)index*size,n->node,size)) return false;
    n->records=snow_hfs16(n->node+10);
    return n->records<=(size-14)/4;
}

// Record i of a node: its bytes and length, or NULL.
static const uint8_t *snow_hfs_record(const SnowHfsNode *n, unsigned i, uint32_t *length)
{
    if (i>=n->records) return NULL;
    uint32_t at=snow_hfs16(n->node+n->size-2*(i+1)), end=snow_hfs16(n->node+n->size-2*(i+2));
    if (at<14 || end<=at || end>n->size-2*(n->records+1)) return NULL;
    *length=end-at;
    return n->node+at;
}

// Descend to the leaf record whose key equals the target. compare()
// orders a record's key against the target (<0: the record sorts first).
// Returns the record's data after its key.
typedef int (*SnowHfsCompare)(const uint8_t *key, uint32_t key_bytes, const void *target);
static const uint8_t *snow_hfs_find(SnowHfs *h, const SnowHfsFork *f, uint32_t id, uint32_t size, uint32_t root,
                                    SnowHfsCompare compare, const void *target, SnowHfsNode *n, uint32_t *length)
{
    uint32_t index=root;
    for (unsigned depth=0;depth<16 && index;depth++) {
        if (!snow_hfs_node(h,f,id,size,index,n)) return NULL;
        int8_t kind=(int8_t)n->node[8];
        if (kind!=0 && kind!=-1) return NULL;
        uint32_t child=0;
        for (unsigned i=0;i<n->records;i++) {
            uint32_t bytes;
            const uint8_t *r=snow_hfs_record(n,i,&bytes);
            if (!r || bytes<2) return NULL;
            uint32_t key=2u+snow_hfs16(r);
            key+=key&1;
            if (key>bytes) return NULL;
            int order=compare(r+2,snow_hfs16(r),target);
            if (kind==-1) {
                if (order==0) { *length=bytes-key; return r+key; }
                if (order>0) return NULL;
            } else {
                if (order>0) break;
                if (bytes-key<4) return NULL;
                child=snow_hfs32(r+key);
            }
        }
        if (kind==-1) return NULL;
        index=child;
    }
    return NULL;
}

typedef struct { uint8_t type; uint32_t id, block; } SnowHfsExtentKey;
static int snow_hfs_extent_order(const uint8_t *key, uint32_t bytes, const void *target)
{
    const SnowHfsExtentKey *t=target;
    if (bytes<10) return -1;
    uint32_t id=snow_hfs32(key+2), block=snow_hfs32(key+6);
    if (id!=t->id) return id<t->id ? -1 : 1;
    if (key[0]!=t->type) return key[0]<t->type ? -1 : 1;
    return block<t->block ? -1 : block>t->block;
}

static unsigned snow_hfs_overflows; // lookups made, for the tests
static bool snow_hfs_overflow(SnowHfs *h, uint8_t type, uint32_t id, uint32_t block, uint32_t start[8], uint32_t count[8])
{
    SnowHfsExtentKey key={type,id,block};
    snow_hfs_overflows++;
    SnowHfsNode n={0};
    uint32_t length=0;
    const uint8_t *r=h->extents_node ? snow_hfs_find(h,&h->extents,3,h->extents_node,h->extents_root,
                                                    snow_hfs_extent_order,&key,&n,&length) : NULL;
    bool ok=r && length>=64;
    for (unsigned i=0;ok && i<8;i++) {
        start[i]=snow_hfs32(r+8*i);
        count[i]=snow_hfs32(r+4+8*i);
    }
    free(n.node);
    return ok;
}

// The volume's own ordering for the characters a path here may contain:
// ASCII letters compare without case.
static inline uint16_t snow_hfs_fold(uint16_t c) { return c>='A' && c<='Z' ? (uint16_t)(c+32) : c; }

typedef struct { uint32_t parent; const char *name; size_t length; } SnowHfsName;
static int snow_hfs_name_order(const uint8_t *key, uint32_t bytes, const void *target)
{
    const SnowHfsName *t=target;
    if (bytes<6) return -1;
    uint32_t parent=snow_hfs32(key);
    if (parent!=t->parent) return parent<t->parent ? -1 : 1;
    uint32_t length=snow_hfs16(key+4);
    if (length>(bytes-6)/2) return -1;
    for (uint32_t i=0;i<length && i<t->length;i++) {
        uint16_t a=snow_hfs_fold(snow_hfs16(key+6+2*i)), b=snow_hfs_fold((uint8_t)t->name[i]);
        if (a!=b) return a<b ? -1 : 1;
    }
    return length<t->length ? -1 : length>t->length;
}

static bool snow_hfs_tree(SnowHfs *h, const SnowHfsFork *f, uint32_t id, uint32_t *node, uint32_t *root)
{
    uint8_t head[64];
    if (f->size<512 || !snow_hfs_fork_read(h,f,id,0,0,head,sizeof head) || (int8_t)head[8]!=1) return false;
    *root=snow_hfs32(head+16);
    *node=snow_hfs16(head+32);
    return *node>=512 && *node<=32768 && !(*node&(*node-1)) && (uint64_t)*root**node<f->size;
}

static bool snow_hfs_mount(SnowHfs *h, uint64_t base, uint64_t bytes)
{
    uint8_t v[512];
    h->base=base; h->bytes=bytes;
    if (bytes<4096 || !snow_hfs_volume_read(h,1024,v,sizeof v)) return false;
    if (snow_hfs16(v)==0x4244 && snow_hfs16(v+124)==0x482b) {
        // An HFS wrapper around the HFS+ volume.
        uint64_t inner=(uint64_t)snow_hfs16(v+28)*512+(uint64_t)snow_hfs16(v+126)*snow_hfs32(v+20);
        uint64_t length=(uint64_t)snow_hfs16(v+128)*snow_hfs32(v+20);
        if (inner>=bytes || length>bytes-inner) return false;
        h->base=base+inner; h->bytes=length;
        if (!snow_hfs_volume_read(h,1024,v,sizeof v)) return false;
    }
    if (snow_hfs16(v)!=0x482b) return false; // 'H+': not case-sensitive HFSX
    h->block=snow_hfs32(v+40);
    h->blocks=snow_hfs32(v+44);
    if (h->block<512 || (h->block&(h->block-1)) || !h->blocks || (uint64_t)h->block*h->blocks>h->bytes) return false;
    snow_hfs_fork(&h->extents,v+192);
    snow_hfs_fork(&h->catalog,v+272);
    h->extents_node=0;
    if (!snow_hfs_tree(h,&h->extents,3,&h->extents_node,&h->extents_root)) h->extents_node=0;
    return snow_hfs_tree(h,&h->catalog,4,&h->catalog_node,&h->catalog_root);
}

// The first HFS+ volume of the device: in a GUID partition table, in an
// Apple partition map, or the whole device.
static inline bool snow_hfs_open(SnowHfs *h, SnowHfsRead read, void *ctx, uint64_t device_bytes)
{
    static const uint8_t hfs[16]={0,0x53,0x46,0x48,0,0,0xaa,0x11,0xaa,0x11,0,0x30,0x65,0x43,0xec,0xac};
    uint8_t b[512];
    *h=(SnowHfs){.read=read,.ctx=ctx};
    if (device_bytes<4096 || !read(ctx,512,b,sizeof b)) return false;
    if (!memcmp(b,"EFI PART",8)) {
        uint64_t table=0;
        for (unsigned k=0;k<8;k++) table|=(uint64_t)b[72+k]<<(8*k);
        uint32_t count=(uint32_t)b[80]|(uint32_t)b[81]<<8|(uint32_t)b[82]<<16|(uint32_t)b[83]<<24;
        uint32_t each=(uint32_t)b[84]|(uint32_t)b[85]<<8;
        if (each<128 || each>512 || table<2 || table>=device_bytes/512) return false;
        for (uint32_t i=0;i<count && i<128;i++) {
            uint8_t e[512];
            if (!read(ctx,table*512+(uint64_t)i*each,e,each)) return false;
            if (memcmp(e,hfs,16)) continue;
            uint64_t first=0, last=0;
            for (unsigned k=0;k<8;k++) { first|=(uint64_t)e[32+k]<<(8*k); last|=(uint64_t)e[40+k]<<(8*k); }
            if (first<=table || last<first || last>=device_bytes/512) continue;
            if (!snow_hfs_mount(h,first*512,(last-first+1)*512)) continue;
            static const unsigned order[]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
            for (unsigned k=0;k<16;k++) h->guid[k]=e[16+order[k]];
            h->gpt=true;
            h->partition=i+1;
            h->partition_bytes=(last-first+1)*512;
            return true;
        }
        return false;
    }
    // An Apple partition map counts in the blocks its driver descriptor
    // names: 2048 bytes on a disc, whatever the device's own sectors are.
    uint8_t d[512];
    uint32_t unit=512;
    if (read(ctx,0,d,sizeof d) && d[0]=='E' && d[1]=='R') {
        unit=snow_hfs16(d+2);
        if (unit<512 || unit>4096 || (unit&(unit-1))) unit=512;
    }
    if (unit!=512 && !read(ctx,unit,b,sizeof b)) return false;
    if (!(b[0]=='P' && b[1]=='M') && unit!=512) {
        unit=512;
        if (!read(ctx,unit,b,sizeof b)) return false;
    }
    if (b[0]=='P' && b[1]=='M') {
        uint32_t entries=snow_hfs32(b+4);
        for (uint32_t i=0;i<entries && i<64;i++) {
            if (!read(ctx,unit*(uint64_t)(i+1),b,sizeof b) || b[0]!='P' || b[1]!='M') return false;
            if (strncmp((const char *)b+48,"Apple_HFS",32)) continue;
            uint64_t start=(uint64_t)snow_hfs32(b+8)*unit, bytes=(uint64_t)snow_hfs32(b+12)*unit;
            if (start>=device_bytes || bytes>device_bytes-start) continue;
            if (!snow_hfs_mount(h,start,bytes)) continue;
            h->partition=i+1;
            h->partition_bytes=bytes;
            return true;
        }
        return false;
    }
    return snow_hfs_mount(h,0,device_bytes);
}

// One item by absolute path: the first bytes of its catalog record.
typedef struct {
    bool folder;
    uint32_t id, modified; // seconds since 1904, as the volume keeps them
    uint8_t flags;         // the owner flags byte that marks compression
    SnowHfsFork fork;      // files only
} SnowHfsItem;
static inline bool snow_hfs_item(SnowHfs *h, const char *path, SnowHfsItem *item)
{
    uint32_t parent=2;
    SnowHfsNode n={0};
    bool found=false;
    while (*path=='/') path++;
    while (*path) {
        size_t length=strcspn(path,"/");
        SnowHfsName name={parent,path,length};
        uint32_t size=0;
        const uint8_t *r=snow_hfs_find(h,&h->catalog,4,h->catalog_node,h->catalog_root,snow_hfs_name_order,&name,&n,&size);
        if (!r || size<2) break;
        unsigned type=snow_hfs16(r);
        path+=length;
        while (*path=='/') path++;
        if (type==1 && size>=88 && *path) { parent=snow_hfs32(r+8); continue; }
        if (*path || !((type==1 && size>=88) || (type==2 && size>=248))) break;
        *item=(SnowHfsItem){ .folder=type==1, .id=snow_hfs32(r+8), .modified=snow_hfs32(r+16), .flags=r[41] };
        if (type==2) snow_hfs_fork(&item->fork,r+88);
        found=true;
        break;
    }
    free(n.node);
    return found;
}

// The names in a folder that begin with prefix (ASCII), in catalog order.
// each() gets a name of up to 127 ASCII characters; longer ones and others
// are passed over. It returns false to stop.
typedef bool (*SnowHfsEach)(void *ctx, const char *name);
static inline void snow_hfs_names(SnowHfs *h, uint32_t folder, const char *prefix, SnowHfsEach each, void *ctx)
{
    SnowHfsNode n={0};
    SnowHfsName first={folder,prefix,strlen(prefix)};
    uint32_t index=h->catalog_root;
    for (unsigned depth=0;depth<16 && index;depth++) {
        if (!snow_hfs_node(h,&h->catalog,4,h->catalog_node,index,&n)) goto done;
        int8_t kind=(int8_t)n.node[8];
        if (kind==-1) break;
        if (kind) goto done;
        uint32_t child=0;
        for (unsigned i=0;i<n.records;i++) {
            uint32_t bytes;
            const uint8_t *r=snow_hfs_record(&n,i,&bytes);
            if (!r || bytes<2) goto done;
            uint32_t key=2u+snow_hfs16(r);
            key+=key&1;
            if (key>bytes || bytes-key<4) goto done;
            if (child && snow_hfs_name_order(r+2,snow_hfs16(r),&first)>0) break;
            child=snow_hfs32(r+key);
        }
        index=child;
    }
    // Leaves are linked. A folder's names are adjacent.
    for (unsigned leaves=0;index && leaves<4096 && n.node && (int8_t)n.node[8]==-1;leaves++) {
        for (unsigned i=0;i<n.records;i++) {
            uint32_t bytes;
            const uint8_t *r=snow_hfs_record(&n,i,&bytes);
            if (!r || bytes<8) goto done;
            uint32_t key=2u+snow_hfs16(r);
            if (key>bytes || key<8) goto done;
            if (snow_hfs_name_order(r+2,snow_hfs16(r),&first)<0) continue;
            uint32_t length=snow_hfs16(r+6);
            if (snow_hfs32(r+2)!=folder || length>(key-8)/2 || length<first.length) goto done;
            char name[128];
            bool plain=length<sizeof name;
            for (uint32_t j=0;j<length && plain;j++) {
                uint16_t c=snow_hfs16(r+8+2*j);
                plain=c>0 && c<128;
                name[j]=(char)c;
            }
            for (size_t j=0;j<first.length;j++)
                if (snow_hfs_fold(snow_hfs16(r+8+2*j))!=snow_hfs_fold((uint8_t)prefix[j])) goto done;
            if (!plain) continue;
            name[length]=0;
            if (!each(ctx,name)) goto done;
        }
        index=snow_hfs32(n.node);
        if (index && !snow_hfs_node(h,&h->catalog,4,h->catalog_node,index,&n)) goto done;
    }
done:
    free(n.node);
}

// A whole file by absolute path, for the caller to free. *status is one of
// SNOW_HFS_*. Nothing above limit bytes is read.
static inline uint8_t *snow_hfs_file(SnowHfs *h, const char *path, size_t limit, size_t *bytes, int *status)
{
    SnowHfsItem item;
    uint8_t *data;
    *status=SNOW_HFS_MISSING;
    *bytes=0;
    if (!snow_hfs_item(h,path,&item) || item.folder) return NULL;
    if (item.flags&0x20) { *status=SNOW_HFS_COMPRESSED; return NULL; }
    if (item.fork.size>limit) { *status=SNOW_HFS_TOO_LARGE; return NULL; }
    *status=SNOW_HFS_DAMAGED;
    if (!item.fork.size || !(data=malloc((size_t)item.fork.size))) return NULL;
    if (!snow_hfs_fork_read(h,&item.fork,item.id,0,0,data,(size_t)item.fork.size)) { free(data); return NULL; }
    *bytes=(size_t)item.fork.size;
    *status=SNOW_HFS_OK;
    return data;
}
