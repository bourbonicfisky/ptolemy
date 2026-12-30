// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// One SQLite transaction per ATA write, including every scatter/gather part.
// The guest controls page numbers and data only. Never open the base for writing.
#include <sqlite3.h>

enum { OVERLAY_SEEN_BITS = 21, OVERLAY_SEEN_MASK = (1u << OVERLAY_SEEN_BITS) - 1u,
       OVERLAY_SEEN_WORDS = 1u << (OVERLAY_SEEN_BITS - 6) };

typedef struct {
    sqlite3 *db;
    sqlite3_stmt *get, *put, *range;
    uint64_t *seen;
    bool active;
} SnowOverlay;

static inline unsigned overlay_seen_bit(uint64_t page)
{
    return (unsigned)((page ^ (page >> OVERLAY_SEEN_BITS)) & OVERLAY_SEEN_MASK);
}

static inline void overlay_mark_seen(SnowOverlay *o, uint64_t page)
{
    if (!o->seen) return;
    unsigned b = overlay_seen_bit(page);
    o->seen[b >> 6] |= UINT64_C(1) << (b & 63);
}

static inline bool overlay_may_have(const SnowOverlay *o, uint64_t page)
{
    if (!o->seen) return true;
    unsigned b = overlay_seen_bit(page);
    return (o->seen[b >> 6] & (UINT64_C(1) << (b & 63))) != 0;
}

static bool overlay_sql(SnowOverlay *o,const char *sql)
{
    return sqlite3_exec(o->db,sql,NULL,NULL,NULL)==SQLITE_OK;
}

static bool overlay_checkpoint(SnowOverlay *o)
{
    sqlite3_stmt *mode=NULL;
    bool ok=sqlite3_prepare_v2(o->db,"PRAGMA journal_mode=DELETE",-1,&mode,NULL)==SQLITE_OK &&
            sqlite3_step(mode)==SQLITE_ROW;
    const unsigned char *value=ok ? sqlite3_column_text(mode,0) : NULL;
    ok=value && !sqlite3_stricmp((const char *)value,"delete");
    return sqlite3_finalize(mode)==SQLITE_OK && ok;
}

static bool overlay_close(SnowOverlay *o)
{
    sqlite3_finalize(o->get);
    sqlite3_finalize(o->put);
    sqlite3_finalize(o->range);
    // Return to the portable single-file format on an orderly stop.
    // SQLite alone coordinates recovery and removal of journal files.
    bool ok=!o->active || overlay_checkpoint(o);
    if (!ok)
        fputs("Saved disk checkpoint failed. Keep the SQLite sidecars with the disk.\n",stderr);
    if (o->db && sqlite3_close(o->db)!=SQLITE_OK) ok=false;
    free(o->seen);
    *o=(SnowOverlay){0};
    return ok;
}

static bool overlay_open(SnowOverlay *o,const char *path,int base)
{
    struct stat st, file;
    if (!path || !*path || o->db || fstat(base,&st)) return false;
    int fd=open(path,O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK,0600);
    if (fd<0) return false;
    bool valid=!fstat(fd,&file) && S_ISREG(file.st_mode) && file.st_nlink==1 &&
        file.st_uid==geteuid() && !(file.st_mode&077) &&
        (file.st_dev!=st.st_dev || file.st_ino!=st.st_ino);
    close(fd);
    if (!valid) return false;
    // Preserve the original file length, timestamp and exact QCOW2 header.
    uint8_t key[104+24];
    if (pread(base,key,104,0)!=104) return false;
    uint64_t meta[]={st.st_size,st.st_mtimespec.tv_sec,st.st_mtimespec.tv_nsec};
    memcpy(key+104,meta,sizeof meta);
    sqlite3_stmt *identity=NULL;
    bool fresh=file.st_size==0;
    bool ok=sqlite3_open_v2(path,&o->db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW,NULL)==SQLITE_OK &&
        sqlite3_db_readonly(o->db,"main")==0 &&
        overlay_sql(o,"PRAGMA trusted_schema=OFF; PRAGMA locking_mode=EXCLUSIVE;"
                      "PRAGMA synchronous=FULL; BEGIN EXCLUSIVE") &&
        (!fresh || overlay_sql(o,"CREATE TABLE base_v1(id INTEGER PRIMARY KEY, fingerprint BLOB NOT NULL);"
                                "CREATE TABLE pages(id INTEGER PRIMARY KEY, data BLOB NOT NULL)")) &&
        sqlite3_prepare_v2(o->db,fresh ? "INSERT INTO base_v1 VALUES(1,?)" :
                    "SELECT 1 FROM base_v1 WHERE id=1 AND fingerprint=?", -1,&identity,NULL)==SQLITE_OK &&
        sqlite3_bind_blob(identity,1,key,sizeof key,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_step(identity)==(fresh ? SQLITE_DONE : SQLITE_ROW);
    sqlite3_finalize(identity);
    // Change journal mode only after checking the base fingerprint under
    // the exclusive lock. One commit per ATA write, with FULL sync unless
    // snow_write_cache_enable leaves the syncs to the guest's flushes.
    // SQLite checkpoints the WAL when the last connection closes. A
    // crashed session must reopen with its sidecar in the same directory.
    ok=ok && overlay_sql(o,"COMMIT") &&
        overlay_sql(o,"PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL") &&
        sqlite3_prepare_v2(o->db,"SELECT data FROM pages WHERE id=?",-1,&o->get,NULL)==SQLITE_OK &&
        sqlite3_prepare_v2(o->db,"SELECT id,data FROM pages WHERE id BETWEEN ? AND ? ORDER BY id",
                           -1,&o->range,NULL)==SQLITE_OK &&
        sqlite3_prepare_v2(o->db,"INSERT OR REPLACE INTO pages VALUES(?,?)",-1,&o->put,NULL)==SQLITE_OK;
    // A full scan of a multi-GB save can take seconds before the first
    // kernel read. Larger saves use the indexed point/range queries
    // directly. A NULL filter always means "possibly present".
    if (ok && file.st_size <= (64 << 20)) {
        o->seen = calloc(OVERLAY_SEEN_WORDS, sizeof(uint64_t));
        if (o->seen && !fresh) {
            sqlite3_stmt *scan = NULL;
            if (sqlite3_prepare_v2(o->db, "SELECT id FROM pages", -1, &scan, NULL) == SQLITE_OK) {
                int r;
                while ((r = sqlite3_step(scan)) == SQLITE_ROW)
                    overlay_mark_seen(o, (uint64_t)sqlite3_column_int64(scan, 0));
                if (r != SQLITE_DONE) { free(o->seen); o->seen = NULL; }
                sqlite3_finalize(scan);
            } else {
                free(o->seen);
                o->seen = NULL;
            }
        }
    }
    o->active=ok;
    if (!ok) overlay_close(o);
    return ok;
}
