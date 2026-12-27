// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Put a few small files on an HFS+ volume from the host, without mounting
// it: the sharing helper and its login agent, before the guest starts.
//
// Only a volume that was shut down cleanly is touched (unmounted, not
// marked inconsistent or locked, an empty journal), and only in ways that
// need no growth of the volume's own files: a catalog with free nodes, one
// contiguous run of blocks per file. Anything else is refused and the
// volume left alone. Every change is worked out in memory first; nothing is
// written before snow_hfs_edit_commit, which the caller wraps in one atomic
// group of device writes.
#include "snow-hfs.h"
#include <time.h>

typedef bool (*SnowHfsWrite)(void *ctx, uint64_t offset, const void *buf, size_t n);

enum { SNOW_HFS_PAGES=768, SNOW_HFS_DATA=8, SNOW_HFS_LEVELS=16 };
enum { SNOW_HFS_NODE, SNOW_HFS_BITS }; // a catalog node, 4096 bytes of the allocation file

typedef struct { uint8_t kind; bool dirty; uint32_t index, bytes; uint8_t *data; } SnowHfsPage;

typedef struct {
    SnowHfs *h;
    uint8_t vh[512];
    SnowHfsFork allocation;
    uint32_t node;              // catalog node size
    SnowHfsPage page[SNOW_HFS_PAGES];
    unsigned pages;
    struct { uint64_t offset; const uint8_t *data; size_t bytes; } data[SNOW_HFS_DATA];
    unsigned datas;
    uint32_t next_search;       // allocation blocks below this are not looked at again
    uint32_t now;               // seconds since 1904
    const char *refusal;        // why the volume was left alone
} SnowHfsEdit;

static inline void snow_hfs_put16(uint8_t *p, uint32_t v) { p[0]=(uint8_t)(v>>8); p[1]=(uint8_t)v; }
static inline void snow_hfs_put32(uint8_t *p, uint32_t v) { p[0]=(uint8_t)(v>>24); p[1]=(uint8_t)(v>>16); p[2]=(uint8_t)(v>>8); p[3]=(uint8_t)v; }
static inline void snow_hfs_put64(uint8_t *p, uint64_t v) { snow_hfs_put32(p,(uint32_t)(v>>32)); snow_hfs_put32(p+4,(uint32_t)v); }

static inline bool snow_hfs_refuse(SnowHfsEdit *e, const char *why)
{
    if (!e->refusal) e->refusal=why;
    return false;
}

// The device offset of a byte of a fork, and how many bytes follow it in
// the same extent. Only the fork's first eight extents: the catalog and
// allocation files of the volumes written here have no more.
static inline bool snow_hfs_fork_at(const SnowHfs *h, const SnowHfsFork *f, uint64_t offset, uint64_t *device, uint64_t *run)
{
    if (offset>=f->size) return false;
    uint64_t block=offset/h->block, at=0;
    for (unsigned i=0;i<8 && f->count[i];i++) {
        if (block<at+f->count[i]) {
            if (f->start[i]>=h->blocks || f->count[i]>h->blocks-f->start[i]) return false;
            *device=((uint64_t)f->start[i]+(block-at))*h->block+offset%h->block;
            *run=(at+f->count[i]-block)*(uint64_t)h->block-offset%h->block;
            return true;
        }
        at+=f->count[i];
    }
    return false;
}

static inline bool snow_hfs_fork_whole(const SnowHfs *h, const SnowHfsFork *f)
{
    uint64_t blocks=0;
    for (unsigned i=0;i<8;i++) blocks+=f->count[i];
    return f->size && blocks*h->block>=f->size;
}

static inline void snow_hfs_edit_close(SnowHfsEdit *e)
{
    for (unsigned i=0;i<e->pages;i++) free(e->page[i].data);
    e->pages=0;
    e->datas=0;
}

static inline SnowHfsPage *snow_hfs_page(SnowHfsEdit *e, uint8_t kind, uint32_t index)
{
    for (unsigned i=0;i<e->pages;i++)
        if (e->page[i].kind==kind && e->page[i].index==index) return &e->page[i];
    const SnowHfsFork *f=kind==SNOW_HFS_NODE ? &e->h->catalog : &e->allocation;
    uint32_t unit=kind==SNOW_HFS_NODE ? e->node : 4096;
    uint64_t offset=(uint64_t)index*unit;
    if (e->pages==SNOW_HFS_PAGES || offset>=f->size) { snow_hfs_refuse(e,"the change is too large"); return NULL; }
    uint32_t bytes=f->size-offset<unit ? (uint32_t)(f->size-offset) : unit;
    if (kind==SNOW_HFS_NODE && bytes!=unit) { snow_hfs_refuse(e,"the catalog is damaged"); return NULL; }
    SnowHfsPage *p=&e->page[e->pages];
    if (!(p->data=malloc(unit))) return NULL;
    for (uint32_t done=0;done<bytes;) {
        uint64_t device, run;
        if (!snow_hfs_fork_at(e->h,f,offset+done,&device,&run)) { free(p->data); snow_hfs_refuse(e,"a volume file is fragmented"); return NULL; }
        uint32_t part=bytes-done<run ? bytes-done : (uint32_t)run;
        if (!snow_hfs_volume_read(e->h,device,p->data+done,part)) { free(p->data); snow_hfs_refuse(e,"the volume cannot be read"); return NULL; }
        done+=part;
    }
    p->kind=kind; p->index=index; p->bytes=bytes; p->dirty=false;
    e->pages++;
    return p;
}

// The journal of a cleanly unmounted volume holds nothing to replay.
static inline bool snow_hfs_journal_empty(SnowHfsEdit *e)
{
    uint8_t info[52], head[44];
    uint32_t block=snow_hfs32(e->vh+12);
    if (!block || block>=e->h->blocks || !snow_hfs_volume_read(e->h,(uint64_t)block*e->h->block,info,sizeof info)) return false;
    uint32_t flags=snow_hfs32(info);
    if (!(flags&1) || (flags&2)) return false; // not inside this volume
    if (flags&4) return true;                  // to be initialized: nothing in it
    uint64_t offset=snow_hfs64(info+36);
    if (!snow_hfs_volume_read(e->h,offset,head,sizeof head)) return false;
    uint64_t start=0, end=0;
    if (head[0]=='x' && head[1]=='L' && head[2]=='N' && head[3]=='J') { // written by a little-endian system
        for (unsigned k=0;k<8;k++) { start|=(uint64_t)head[8+k]<<(8*k); end|=(uint64_t)head[16+k]<<(8*k); }
    } else if (head[0]=='J' && head[1]=='N' && head[2]=='L' && head[3]=='x') {
        start=snow_hfs64(head+8); end=snow_hfs64(head+16);
    } else return false;
    return start==end;
}

// False: not a volume this code reads. True with e->refusal set: it can be
// looked at, and nothing will be written to it.
static inline bool snow_hfs_edit_open(SnowHfsEdit *e, SnowHfs *h)
{
    memset(e,0,sizeof *e);
    e->h=h;
    e->now=(uint32_t)((uint64_t)time(NULL)+UINT64_C(2082844800));
    if (!snow_hfs_volume_read(h,1024,e->vh,sizeof e->vh) || snow_hfs16(e->vh)!=0x482b)
        return snow_hfs_refuse(e,"not a Mac OS Extended volume");
    snow_hfs_fork(&e->allocation,e->vh+112);
    e->node=h->catalog_node;
    SnowHfsPage *head=snow_hfs_page(e,SNOW_HFS_NODE,0);
    // Big keys and variable-length index keys: every HFS+ catalog.
    if (!head || (int8_t)head->data[8]!=1 || (snow_hfs32(head->data+14+38)&6)!=6 || snow_hfs16(head->data+10)<3)
        return snow_hfs_refuse(e,"the catalog is not in the usual form");
    e->refusal=NULL;
    e->next_search=snow_hfs32(e->vh+52);
    if (e->next_search>=h->blocks) e->next_search=0;
    uint32_t attributes=snow_hfs32(e->vh+4);
    if (!(attributes&0x100) || (attributes&0x800)) snow_hfs_refuse(e,"the volume was not shut down cleanly");
    else if (attributes&0x8080) snow_hfs_refuse(e,"the volume is locked");
    else if (attributes&0x1000) snow_hfs_refuse(e,"the volume reuses file numbers");
    else if ((attributes&0x2000) && !snow_hfs_journal_empty(e)) snow_hfs_refuse(e,"the volume's journal is not empty");
    else if (snow_hfs32(e->vh+64)>=0xfffffff0u || snow_hfs32(e->vh+64)<16) snow_hfs_refuse(e,"the volume is out of file numbers");
    else if (!snow_hfs_fork_whole(h,&e->allocation) || !snow_hfs_fork_whole(h,&h->catalog) ||
             e->allocation.size<((uint64_t)h->blocks+7)/8) snow_hfs_refuse(e,"a volume file is fragmented");
    return true;
}

// ---- allocation ----

static inline int snow_hfs_bit(SnowHfsEdit *e, uint32_t block)
{
    SnowHfsPage *p=snow_hfs_page(e,SNOW_HFS_BITS,block/32768);
    uint32_t byte=block%32768/8;
    if (!p || byte>=p->bytes) return -1;
    return p->data[byte]>>(7-block%8)&1;
}

static inline bool snow_hfs_bits(SnowHfsEdit *e, uint32_t start, uint32_t count, bool used)
{
    for (uint32_t b=start;b<start+count;b++) {
        SnowHfsPage *p=snow_hfs_page(e,SNOW_HFS_BITS,b/32768);
        uint32_t byte=b%32768/8;
        if (!p || byte>=p->bytes) return false;
        uint8_t mask=(uint8_t)(0x80u>>(b%8));
        if (!(p->data[byte]&mask)==!used) return snow_hfs_refuse(e,"the allocation file disagrees with the catalog");
        p->data[byte]=used ? p->data[byte]|mask : p->data[byte]&(uint8_t)~mask;
        p->dirty=true;
    }
    uint32_t free_blocks=snow_hfs32(e->vh+48);
    if (used && free_blocks<count) return snow_hfs_refuse(e,"the volume is full");
    snow_hfs_put32(e->vh+48,used ? free_blocks-count : free_blocks+count);
    return true;
}

// One run of free blocks, at or after the volume's allocation pointer. A
// bounded stretch of the volume is examined.
static inline bool snow_hfs_allocate(SnowHfsEdit *e, uint32_t count, uint32_t *start)
{
    uint32_t blocks=e->h->blocks, limit=(64u<<20)/e->h->block*8;
    if (!count || count>blocks) return snow_hfs_refuse(e,"the volume is full");
    // From the pointer on, then once from the start of the volume.
    for (unsigned pass=0;pass<2;pass++) {
        uint32_t run=0, looked=0;
        for (uint32_t b=pass ? 0 : e->next_search;b<blocks && looked<limit;b++,looked++) {
            int bit=snow_hfs_bit(e,b);
            if (bit<0) return false;
            run=bit ? 0 : run+1;
            if (run==count) {
                *start=b+1-count;
                e->next_search=b+1<blocks ? b+1 : 0;
                return snow_hfs_bits(e,*start,count,true);
            }
        }
    }
    return snow_hfs_refuse(e,"no free space near the volume's allocation pointer");
}

// ---- catalog keys ----

// A key's order against (parent, an ASCII name), as the volume compares
// names: ASCII letters without case, ignorable characters skipped, and
// every other character after all of ASCII.
static inline bool snow_hfs_ignorable(uint16_t c)
{
    return (c>=0x200c && c<=0x200f) || (c>=0x202a && c<=0x202e) || (c>=0x206a && c<=0x206f) || c==0xfeff;
}
static inline int snow_hfs_key_order(const uint8_t *key, uint32_t bytes, uint32_t parent, const char *name, size_t length)
{
    if (bytes<6) return -1;
    uint32_t p=snow_hfs32(key);
    if (p!=parent) return p<parent ? -1 : 1;
    uint32_t n=snow_hfs16(key+4), i=0;
    size_t j=0;
    if (n>(bytes-6)/2) n=(bytes-6)/2;
    for (;;) {
        uint32_t a=0, b=0;
        while (i<n && !a) {
            uint16_t c=snow_hfs16(key+6+2*i++);
            if (snow_hfs_ignorable(c)) continue;
            a=c ? snow_hfs_fold(c) : 0xffff;
        }
        if (j<length) b=snow_hfs_fold((uint8_t)name[j++]);
        if (a!=b) return a<b ? -1 : 1;
        if (!a) return 0;
    }
}

typedef struct {
    unsigned depth;                       // levels walked, the leaf last
    uint32_t node[SNOW_HFS_LEVELS];
    unsigned slot[SNOW_HFS_LEVELS];       // index levels: the record followed; leaf: where the key is or belongs
    bool found;
} SnowHfsWalk;

static inline uint8_t *snow_hfs_rec(const SnowHfsEdit *e, uint8_t *node, unsigned i, uint32_t *bytes)
{
    unsigned records=snow_hfs16(node+10);
    if (i>=records) return NULL;
    uint32_t at=snow_hfs16(node+e->node-2*(i+1)), end=snow_hfs16(node+e->node-2*(i+2));
    if (at<14 || end<=at || end>e->node-2*(records+1)) return NULL;
    *bytes=end-at;
    return node+at;
}

// The bytes of a record after its key.
static inline uint8_t *snow_hfs_rec_data(const SnowHfsEdit *e, uint8_t *node, unsigned i, uint32_t *bytes)
{
    uint32_t all;
    uint8_t *r=snow_hfs_rec(e,node,i,&all);
    if (!r || all<2) return NULL;
    uint32_t key=2u+snow_hfs16(r);
    key+=key&1;
    if (key>all) return NULL;
    *bytes=all-key;
    return r+key;
}

static inline bool snow_hfs_walk(SnowHfsEdit *e, uint32_t parent, const char *name, size_t length, SnowHfsWalk *w)
{
    SnowHfsPage *head=snow_hfs_page(e,SNOW_HFS_NODE,0);
    if (!head) return false;
    uint32_t index=snow_hfs32(head->data+16);
    memset(w,0,sizeof *w);
    for (unsigned depth=0;depth<SNOW_HFS_LEVELS && index;depth++) {
        SnowHfsPage *p=snow_hfs_page(e,SNOW_HFS_NODE,index);
        if (!p) return false;
        int8_t kind=(int8_t)p->data[8];
        unsigned records=snow_hfs16(p->data+10);
        if ((kind!=0 && kind!=-1) || records>(e->node-14)/4) return snow_hfs_refuse(e,"the catalog is damaged");
        w->node[depth]=index;
        w->depth=depth+1;
        unsigned at=0;
        int order=-1;
        for (;at<records;at++) {
            uint32_t bytes;
            uint8_t *r=snow_hfs_rec(e,p->data,at,&bytes);
            if (!r || bytes<2 || 2u+snow_hfs16(r)>bytes) return snow_hfs_refuse(e,"the catalog is damaged");
            order=snow_hfs_key_order(r+2,snow_hfs16(r),parent,name,length);
            if (order>=0) break;
        }
        if (kind==-1) {
            w->slot[depth]=at;
            w->found=at<records && order==0;
            return true;
        }
        // The last record whose key is not after the target.
        if (at==records || order>0) {
            if (!at) return snow_hfs_refuse(e,"the name sorts before the whole catalog");
            at--;
        }
        w->slot[depth]=at;
        uint32_t bytes;
        uint8_t *d=snow_hfs_rec_data(e,p->data,at,&bytes);
        if (!d || bytes<4) return snow_hfs_refuse(e,"the catalog is damaged");
        index=snow_hfs32(d);
    }
    return snow_hfs_refuse(e,"the catalog is damaged");
}

// ---- catalog nodes ----

static inline uint32_t snow_hfs_node_free(const SnowHfsEdit *e, const uint8_t *node)
{
    unsigned records=snow_hfs16(node+10);
    uint32_t end=snow_hfs16(node+e->node-2*(records+1));
    return e->node-2*(records+1)-end;
}

// Insert a whole record (key and data) as record `at`. The caller has
// checked the room: its bytes and two more for its offset.
static inline void snow_hfs_node_insert(const SnowHfsEdit *e, uint8_t *node, unsigned at, const uint8_t *record, uint32_t bytes)
{
    unsigned records=snow_hfs16(node+10);
    uint32_t start=snow_hfs16(node+e->node-2*(at+1)), end=snow_hfs16(node+e->node-2*(records+1));
    memmove(node+start+bytes,node+start,end-start);
    memcpy(node+start,record,bytes);
    // Offsets of the records from `at` on move up by one place and by the new bytes.
    for (unsigned i=records+1;i>at;i--)
        snow_hfs_put16(node+e->node-2*(i+1),snow_hfs16(node+e->node-2*i)+bytes);
    snow_hfs_put16(node+10,records+1);
}

// A free node of the catalog file, marked used and emptied.
static inline bool snow_hfs_node_new(SnowHfsEdit *e, uint32_t *index)
{
    SnowHfsPage *head=snow_hfs_page(e,SNOW_HFS_NODE,0);
    if (!head) return false;
    uint32_t total=snow_hfs32(head->data+36), free_nodes=snow_hfs32(head->data+40);
    if (!free_nodes) return snow_hfs_refuse(e,"the catalog has no free nodes");
    // The map: the header node's third record, then the record of each map node.
    uint32_t base=0, map=0;
    for (unsigned hop=0;hop<4096;hop++) {
        SnowHfsPage *p=snow_hfs_page(e,SNOW_HFS_NODE,map);
        if (!p) return false;
        uint32_t bytes;
        uint8_t *bits=snow_hfs_rec(e,p->data,map ? 0 : 2,&bytes);
        if (!bits || (map && (int8_t)p->data[8]!=2)) return snow_hfs_refuse(e,"the catalog is damaged");
        for (uint32_t i=0;i<bytes*8 && base+i<total;i++) {
            if (bits[i/8]&(0x80u>>(i%8))) continue;
            bits[i/8]|=(uint8_t)(0x80u>>(i%8));
            p->dirty=true;
            head=snow_hfs_page(e,SNOW_HFS_NODE,0);
            SnowHfsPage *fresh=snow_hfs_page(e,SNOW_HFS_NODE,base+i);
            if (!head || !fresh) return false;
            snow_hfs_put32(head->data+40,free_nodes-1);
            head->dirty=true;
            memset(fresh->data,0,e->node);
            snow_hfs_put16(fresh->data+e->node-2,14);
            fresh->dirty=true;
            *index=base+i;
            return true;
        }
        base+=bytes*8;
        map=snow_hfs32(p->data);
        if (!map || base>=total) break;
    }
    return snow_hfs_refuse(e,"the catalog has no free nodes");
}

// Insert a record at level `level` of a walk, splitting upward as needed.
static inline bool snow_hfs_insert_at(SnowHfsEdit *e, SnowHfsWalk *w, unsigned level, unsigned at, const uint8_t *record, uint32_t bytes)
{
    SnowHfsPage *p=snow_hfs_page(e,SNOW_HFS_NODE,w->node[level]);
    if (!p) return false;
    if (bytes+2>e->node-14-4 || (bytes&1)) return snow_hfs_refuse(e,"the record is too large");
    if (snow_hfs_node_free(e,p->data)>=bytes+2) {
        snow_hfs_node_insert(e,p->data,at,record,bytes);
        p->dirty=true;
        return true;
    }
    // Split: the upper records move to a new node on the right.
    uint32_t right_index;
    if (!snow_hfs_node_new(e,&right_index)) return false;
    p=snow_hfs_page(e,SNOW_HFS_NODE,w->node[level]);
    SnowHfsPage *q=snow_hfs_page(e,SNOW_HFS_NODE,right_index);
    if (!p || !q) return false;
    unsigned records=snow_hfs16(p->data+10);
    uint32_t used=snow_hfs16(p->data+e->node-2*(records+1))-14, sum=0;
    unsigned mid=0;
    while (mid<records) {
        uint32_t next=snow_hfs16(p->data+e->node-2*(mid+2))-snow_hfs16(p->data+e->node-2*(mid+1));
        if (sum+next>(used+bytes)/2 && mid) break;
        sum+=next;
        mid++;
    }
    if (mid==records) mid=records-1;
    if (!mid || records<2) return snow_hfs_refuse(e,"a catalog node cannot be split");
    uint32_t cut=snow_hfs16(p->data+e->node-2*(mid+1)), end=snow_hfs16(p->data+e->node-2*(records+1));
    memcpy(q->data+14,p->data+cut,end-cut);
    for (unsigned i=mid;i<=records;i++)
        snow_hfs_put16(q->data+e->node-2*(i-mid+1),snow_hfs16(p->data+e->node-2*(i+1))-cut+14);
    snow_hfs_put16(q->data+10,records-mid);
    q->data[8]=p->data[8]; q->data[9]=p->data[9];
    memset(p->data+cut,0,end-cut);
    for (unsigned i=mid+1;i<=records;i++) snow_hfs_put16(p->data+e->node-2*(i+1),0);
    snow_hfs_put16(p->data+10,mid);
    uint32_t after=snow_hfs32(p->data);
    snow_hfs_put32(q->data,after);
    snow_hfs_put32(q->data+4,w->node[level]);
    snow_hfs_put32(p->data,right_index);
    p->dirty=q->dirty=true;
    if (after) {
        SnowHfsPage *n=snow_hfs_page(e,SNOW_HFS_NODE,after);
        if (!n) return false;
        snow_hfs_put32(n->data+4,right_index);
        n->dirty=true;
    } else if ((int8_t)p->data[8]==-1) {
        SnowHfsPage *head=snow_hfs_page(e,SNOW_HFS_NODE,0);
        if (!head) return false;
        snow_hfs_put32(head->data+28,right_index);
        head->dirty=true;
    }
    p=snow_hfs_page(e,SNOW_HFS_NODE,w->node[level]);
    q=snow_hfs_page(e,SNOW_HFS_NODE,right_index);
    SnowHfsPage *into=at<=mid ? p : q;
    unsigned place=at<=mid ? at : at-mid;
    if (at==mid) { // either side: the one with room, the left by preference
        if (snow_hfs_node_free(e,p->data)<bytes+2) { into=q; place=0; }
    }
    if (snow_hfs_node_free(e,into->data)<bytes+2) return snow_hfs_refuse(e,"a catalog node cannot be split");
    snow_hfs_node_insert(e,into->data,place,record,bytes);
    // The parent's record for the new node: its first key and its number.
    uint8_t up[2+520+4];
    uint32_t first;
    uint8_t *r=snow_hfs_rec(e,q->data,0,&first);
    if (!r) return snow_hfs_refuse(e,"the catalog is damaged");
    uint32_t key=2u+snow_hfs16(r);
    key+=key&1;
    if (key>first || key>sizeof up-4) return snow_hfs_refuse(e,"the catalog is damaged");
    memcpy(up,r,key);
    snow_hfs_put32(up+key,right_index);
    if (level) return snow_hfs_insert_at(e,w,level-1,w->slot[level-1]+1,up,key+4);
    // The root split: a new root above the two.
    uint32_t root;
    if (!snow_hfs_node_new(e,&root)) return false;
    SnowHfsPage *top=snow_hfs_page(e,SNOW_HFS_NODE,root), *head=snow_hfs_page(e,SNOW_HFS_NODE,0);
    p=snow_hfs_page(e,SNOW_HFS_NODE,w->node[level]);
    if (!top || !head || !p) return false;
    top->data[8]=0;
    top->data[9]=(uint8_t)(p->data[9]+1);
    uint8_t left[2+520+4];
    r=snow_hfs_rec(e,p->data,0,&first);
    if (!r) return snow_hfs_refuse(e,"the catalog is damaged");
    uint32_t left_key=2u+snow_hfs16(r);
    left_key+=left_key&1;
    if (left_key>first || left_key>sizeof left-4) return snow_hfs_refuse(e,"the catalog is damaged");
    memcpy(left,r,left_key);
    snow_hfs_put32(left+left_key,w->node[level]);
    snow_hfs_node_insert(e,top->data,0,left,left_key+4);
    snow_hfs_node_insert(e,top->data,1,up,key+4);
    snow_hfs_put32(head->data+16,root);
    snow_hfs_put16(head->data+14,snow_hfs16(head->data+14)+1u);
    head->dirty=top->dirty=true;
    return true;
}

static inline uint32_t snow_hfs_key(uint8_t *out, uint32_t parent, const char *name, size_t length)
{
    snow_hfs_put16(out,(uint32_t)(6+2*length));
    snow_hfs_put32(out+2,parent);
    snow_hfs_put16(out+6,(uint32_t)length);
    for (size_t i=0;i<length;i++) snow_hfs_put16(out+8+2*i,(uint8_t)name[i]);
    return (uint32_t)(8+2*length);
}

// A new leaf record under (parent, name). Refused when the key exists.
static inline bool snow_hfs_add(SnowHfsEdit *e, uint32_t parent, const char *name, size_t length, const uint8_t *data, uint32_t bytes)
{
    uint8_t record[8+2*255+256];
    SnowHfsWalk w;
    if (length>255 || bytes>256 || (bytes&1)) return snow_hfs_refuse(e,"the record is too large");
    for (size_t i=0;i<length;i++)
        if ((uint8_t)name[i]<0x20 || (uint8_t)name[i]>0x7e || name[i]==':' || name[i]=='/') return snow_hfs_refuse(e,"the name is not plain ASCII");
    if (!snow_hfs_walk(e,parent,name,length,&w)) return false;
    if (w.found) return snow_hfs_refuse(e,"the name is taken");
    uint32_t key=snow_hfs_key(record,parent,name,length);
    memcpy(record+key,data,bytes);
    if (!snow_hfs_insert_at(e,&w,w.depth-1,w.slot[w.depth-1],record,key+bytes)) return false;
    SnowHfsPage *head=snow_hfs_page(e,SNOW_HFS_NODE,0);
    if (!head) return false;
    snow_hfs_put32(head->data+20,snow_hfs32(head->data+20)+1);
    head->dirty=true;
    return true;
}

// The record of (parent, name) in the edit's own pages, to read or change
// in place. *page is marked dirty by the caller that changes it.
static inline uint8_t *snow_hfs_get(SnowHfsEdit *e, uint32_t parent, const char *name, size_t length, uint32_t *bytes, SnowHfsPage **page)
{
    SnowHfsWalk w;
    if (!snow_hfs_walk(e,parent,name,length,&w) || !w.found) return NULL;
    SnowHfsPage *p=snow_hfs_page(e,SNOW_HFS_NODE,w.node[w.depth-1]);
    if (!p) return NULL;
    if (page) *page=p;
    return snow_hfs_rec_data(e,p->data,w.slot[w.depth-1],bytes);
}

// A folder's own record, found through its thread.
static inline uint8_t *snow_hfs_folder(SnowHfsEdit *e, uint32_t id, SnowHfsPage **page)
{
    uint32_t bytes;
    uint8_t *t=snow_hfs_get(e,id,"",0,&bytes,NULL);
    if (!t || bytes<10 || snow_hfs16(t)!=3) return NULL;
    uint32_t parent=snow_hfs32(t+4), length=snow_hfs16(t+8);
    char name[256];
    if (length>255 || bytes<10+2*length) return NULL;
    for (uint32_t i=0;i<length;i++) {
        uint16_t c=snow_hfs16(t+10+2*i);
        if (c<0x20 || c>0x7e) { snow_hfs_refuse(e,"a folder on the way has a name that is not plain ASCII"); return NULL; }
        name[i]=(char)c;
    }
    uint8_t *r=snow_hfs_get(e,parent,name,length,&bytes,page);
    return r && bytes>=88 && snow_hfs16(r)==1 && snow_hfs32(r+8)==id ? r : NULL;
}

// The folder at a path of plain names below a folder (2: the root): its
// number, or 0.
static inline uint32_t snow_hfs_resolve(SnowHfsEdit *e, uint32_t parent, const char *path)
{
    while (*path=='/') path++;
    while (*path) {
        size_t length=strcspn(path,"/");
        uint32_t bytes;
        uint8_t *r=snow_hfs_get(e,parent,path,length,&bytes,NULL);
        if (!r || bytes<88 || snow_hfs16(r)!=1) return 0;
        parent=snow_hfs32(r+8);
        path+=length;
        while (*path=='/') path++;
    }
    return parent;
}

static inline bool snow_hfs_adopt(SnowHfsEdit *e, uint32_t parent)
{
    SnowHfsPage *page;
    uint8_t *r=snow_hfs_folder(e,parent,&page);
    if (!r) return snow_hfs_refuse(e,"the folder's own record was not found");
    snow_hfs_put32(r+4,snow_hfs32(r+4)+1);
    snow_hfs_put32(r+16,e->now);
    page->dirty=true;
    return true;
}

static inline void snow_hfs_owner(uint8_t *p, uint32_t mode)
{
    memset(p,0,16); // root, wheel, no flags
    snow_hfs_put16(p+10,mode);
}

static inline bool snow_hfs_thread(SnowHfsEdit *e, uint32_t id, unsigned type, uint32_t parent, const char *name, size_t length)
{
    uint8_t t[10+2*255]={0};
    snow_hfs_put16(t,type);
    snow_hfs_put32(t+4,parent);
    snow_hfs_put16(t+8,(uint32_t)length);
    for (size_t i=0;i<length;i++) snow_hfs_put16(t+10+2*i,(uint8_t)name[i]);
    return snow_hfs_add(e,id,"",0,t,(uint32_t)(10+2*length));
}

// A folder (owned by root, mode 0755) in an existing one: its number, new
// or as it was. 0: refused.
static inline uint32_t snow_hfs_make_folder(SnowHfsEdit *e, uint32_t parent, const char *name)
{
    size_t length=strlen(name);
    uint32_t bytes;
    if (e->refusal || !parent) return 0;
    uint8_t *r=snow_hfs_get(e,parent,name,length,&bytes,NULL);
    if (r) {
        if (bytes<88 || snow_hfs16(r)!=1) { snow_hfs_refuse(e,"a file is where a folder belongs"); return 0; }
        return snow_hfs32(r+8);
    }
    if (e->refusal) return 0;
    uint32_t id=snow_hfs32(e->vh+64);
    uint8_t f[88]={0};
    snow_hfs_put16(f,1);
    snow_hfs_put32(f+8,id);
    for (unsigned k=12;k<=24;k+=4) snow_hfs_put32(f+k,e->now);
    snow_hfs_owner(f+32,040755);
    if (!snow_hfs_add(e,parent,name,length,f,sizeof f) || !snow_hfs_thread(e,id,3,parent,name,length) ||
        !snow_hfs_adopt(e,parent)) return 0;
    snow_hfs_put32(e->vh+64,id+1);
    snow_hfs_put32(e->vh+36,snow_hfs32(e->vh+36)+1);
    return id;
}

// Queue a file's contents into one new run of blocks; fills its fork.
static inline bool snow_hfs_place(SnowHfsEdit *e, const uint8_t *data, size_t bytes, uint8_t fork[80])
{
    uint32_t count=(uint32_t)((bytes+e->h->block-1)/e->h->block), start=0;
    memset(fork,0,80);
    if (!bytes) return true;
    if (bytes>(16u<<20) || e->datas==SNOW_HFS_DATA) return snow_hfs_refuse(e,"the change is too large");
    if (!snow_hfs_allocate(e,count,&start)) return false;
    snow_hfs_put64(fork,bytes);
    snow_hfs_put32(fork+12,count);
    snow_hfs_put32(fork+16,start);
    snow_hfs_put32(fork+20,count);
    e->data[e->datas].offset=(uint64_t)start*e->h->block;
    e->data[e->datas].data=data;
    e->data[e->datas].bytes=bytes;
    e->datas++;
    return true;
}

// A file (owned by root) with these contents in an existing folder, new or
// in place of the contents of the one there. data stays the caller's until
// the commit.
static inline bool snow_hfs_put_file(SnowHfsEdit *e, uint32_t parent, const char *name, const uint8_t *data, size_t bytes, uint32_t mode)
{
    size_t length=strlen(name);
    uint32_t size;
    SnowHfsPage *page;
    uint8_t fork[80];
    if (e->refusal || !parent) return false;
    uint8_t *r=snow_hfs_get(e,parent,name,length,&size,&page);
    if (r) {
        if (size<248 || snow_hfs16(r)!=2) return snow_hfs_refuse(e,"a folder is where a file belongs");
        if ((r[41]&0x20) || snow_hfs64(r+168) || (snow_hfs16(r+42)&0170000)!=0100000)
            return snow_hfs_refuse(e,"the file there is not a plain one");
        uint32_t held=0, start[8], count[8];
        for (unsigned i=0;i<8;i++) { start[i]=snow_hfs32(r+104+8*i); count[i]=snow_hfs32(r+108+8*i); held+=count[i]; }
        if (held!=snow_hfs32(r+100)) return snow_hfs_refuse(e,"the file there is fragmented");
        if (!snow_hfs_place(e,data,bytes,fork)) return false;
        for (unsigned i=0;i<8;i++) {
            if (!count[i]) continue;
            if (start[i]>=e->h->blocks || count[i]>e->h->blocks-start[i]) return snow_hfs_refuse(e,"the catalog is damaged");
            if (!snow_hfs_bits(e,start[i],count[i],false)) return false;
        }
        // Allocating may have loaded pages, never moved this record.
        r=snow_hfs_get(e,parent,name,length,&size,&page);
        if (!r) return false;
        memcpy(r+88,fork,80);
        snow_hfs_put32(r+16,e->now);
        snow_hfs_put32(r+20,e->now);
        snow_hfs_owner(r+32,0100000|mode);
        page->dirty=true;
        return true;
    }
    if (e->refusal) return false;
    uint32_t id=snow_hfs32(e->vh+64);
    uint8_t f[248]={0};
    snow_hfs_put16(f,2);
    snow_hfs_put16(f+2,2); // has a thread record
    snow_hfs_put32(f+8,id);
    for (unsigned k=12;k<=24;k+=4) snow_hfs_put32(f+k,e->now);
    snow_hfs_owner(f+32,0100000|mode);
    if (!snow_hfs_place(e,data,bytes,f+88)) return false;
    if (!snow_hfs_add(e,parent,name,length,f,sizeof f) || !snow_hfs_thread(e,id,4,parent,name,length) ||
        !snow_hfs_adopt(e,parent)) return false;
    snow_hfs_put32(e->vh+64,id+1);
    snow_hfs_put32(e->vh+32,snow_hfs32(e->vh+32)+1);
    return true;
}

// Write everything out: file contents, the allocation file, the catalog,
// the volume header last. The caller makes the writes one atomic group.
static inline bool snow_hfs_edit_commit(SnowHfsEdit *e, SnowHfsWrite write, void *ctx)
{
    if (e->refusal) return false;
    SnowHfs *h=e->h;
    uint8_t *zero=calloc(1,h->block);
    if (!zero) return false;
    bool ok=true;
    for (unsigned i=0;ok && i<e->datas;i++) {
        ok=write(ctx,h->base+e->data[i].offset,e->data[i].data,e->data[i].bytes);
        size_t tail=e->data[i].bytes%h->block;
        if (ok && tail) ok=write(ctx,h->base+e->data[i].offset+e->data[i].bytes,zero,h->block-tail);
    }
    free(zero);
    for (unsigned i=0;ok && i<e->pages;i++) {
        SnowHfsPage *p=&e->page[i];
        if (!p->dirty) continue;
        const SnowHfsFork *f=p->kind==SNOW_HFS_NODE ? &h->catalog : &e->allocation;
        uint64_t offset=(uint64_t)p->index*(p->kind==SNOW_HFS_NODE ? e->node : 4096);
        for (uint32_t done=0;ok && done<p->bytes;) {
            uint64_t device, run;
            if (!snow_hfs_fork_at(h,f,offset+done,&device,&run)) { ok=false; break; }
            uint32_t part=p->bytes-done<run ? p->bytes-done : (uint32_t)run;
            ok=write(ctx,h->base+device,p->data+done,part);
            done+=part;
        }
    }
    if (!ok) return snow_hfs_refuse(e,"the device refused a write");
    snow_hfs_put32(e->vh+20,e->now);
    snow_hfs_put32(e->vh+52,e->next_search);
    snow_hfs_put32(e->vh+68,snow_hfs32(e->vh+68)+1);
    if (!write(ctx,h->base+1024,e->vh,sizeof e->vh)) return snow_hfs_refuse(e,"the device refused a write");
    return true;
}

// Visit the folders directly inside one, by plain ASCII name (others are
// skipped). Stops when visit returns false.
typedef bool (*SnowHfsVisit)(void *ctx, uint32_t id, const char *name);
static inline bool snow_hfs_each_folder(SnowHfsEdit *e, uint32_t parent, SnowHfsVisit visit, void *ctx)
{
    SnowHfsWalk w;
    if (!snow_hfs_walk(e,parent,"",0,&w)) return false;
    uint32_t index=w.node[w.depth-1];
    unsigned at=w.slot[w.depth-1];
    for (unsigned hops=0;index && hops<65536;hops++) {
        SnowHfsPage *p=snow_hfs_page(e,SNOW_HFS_NODE,index);
        if (!p) return false;
        unsigned records=snow_hfs16(p->data+10);
        uint32_t next=snow_hfs32(p->data);
        for (;at<records;at++) {
            uint32_t bytes, size;
            uint8_t *r=snow_hfs_rec(e,p->data,at,&bytes);
            if (!r || bytes<8) return false;
            uint32_t owner=snow_hfs32(r+2), length=snow_hfs16(r+6);
            if (owner>parent) return true;
            if (owner<parent || !length || length>255 || 8+2*length>bytes) continue;
            uint8_t *d=snow_hfs_rec_data(e,p->data,at,&size);
            if (!d || size<88 || snow_hfs16(d)!=1) continue;
            char name[256];
            bool plain=true;
            for (uint32_t i=0;i<length;i++) {
                uint16_t c=snow_hfs16(r+8+2*i);
                if (c<0x20 || c>0x7e) plain=false;
                name[i]=(char)c;
            }
            name[length]=0;
            uint32_t id=snow_hfs32(d+8);
            if (plain && !visit(ctx,id,name)) return true;
            p=snow_hfs_page(e,SNOW_HFS_NODE,index); // the visit may have loaded pages, which never moves one
            if (!p) return false;
        }
        index=next;
        at=0;
    }
    return true;
}
