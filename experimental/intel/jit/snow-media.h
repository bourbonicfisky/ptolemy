// SPDX-License-Identifier: GPL-2.0-or-later
// A disk image inserted into the running machine: a read-only USB disk or
// CD/DVD drive on its own root hub port, plugged in when an image arrives
// and unplugged when it is ejected. The SCSI and bulk-only models are those
// of the PowerPC board (src/scsi.c, src/usb_msc.c).
// As on that board (media_change in src/firmware.c), a .iso/.cdr/.toast is
// a disc and a raw image is a disk as they are; any other image is attached
// by hdiutil without mounting, read-only, and the guest gets the raw
// device; a .zip is first unpacked into a fresh read-only HFS+ image; and a
// whole external disk, /dev/diskN, is unmounted from the Mac and its raw
// device opened for reading, through authopen where its permissions need
// that. Nothing here opens an image or a disk for writing.
#pragma once
#include "../../../include/ohci.h"
#include "../../../include/usb_msc.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <limits.h>
#include <glob.h>
#include <sys/stat.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;

enum { SNOW_MEDIA_PORT = 5, SNOW_MEDIA_EMPTY = 0, SNOW_MEDIA_INSERTED, SNOW_MEDIA_CHANGING };

typedef struct {
    PtUsbMsc msc; // CPU owner
    PtEvent event;
    PtOhci *ohci;
    bool plugged; // CPU owner
    uint64_t settle; // guest ticks before the port may be used again
    // Requests from the viewer, and the state it may read.
    pthread_mutex_t lock;
    PtBlock *request;
    bool request_optical, request_eject, force_eject, inserted, ready;
    dispatch_group_t retiring;
    unsigned inserts, ejects;
} SnowMedia;

// What has to be undone on the Mac when an image leaves the guest.
typedef struct SnowSource {
    struct SnowSource *next;
    PtBlock *block;
    ino_t device_inode;
    char device[32], mount[32], folder[PATH_MAX]; // hdiutil attachment; disk to mount again; zip scratch
} SnowSource;
static SnowSource *snow_sources;
static pthread_mutex_t snow_sources_lock=PTHREAD_MUTEX_INITIALIZER;

static inline int snow_media_tool(const char *const argv[],char *out,size_t n)
{
    char tmp[]="/tmp/ptolemy-media-XXXXXX";
    int fd=out ? mkstemp(tmp) : -1, status=0;
    if (out && fd<0) return errno;
    if (fd>=0) unlink(tmp);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (fd>=0) posix_spawn_file_actions_adddup2(&actions,fd,1);
    pid_t pid;
    int e=posix_spawnp(&pid,argv[0],&actions,NULL,(char *const *)argv,environ);
    posix_spawn_file_actions_destroy(&actions);
    if (!e) while (waitpid(pid,&status,0)<0) if (errno!=EINTR) { e=errno; break; }
    if (!e && (!WIFEXITED(status) || WEXITSTATUS(status))) e=EIO;
    if (fd>=0) {
        if (!e) {
            ssize_t k=pread(fd,out,n-1,0);
            out[k>0 ? k : 0]=0;
        }
        close(fd);
    }
    return e;
}

static inline void snow_source_undo(SnowSource *source)
{
    if (source->device[0]) {
        const char *argv[]={"hdiutil","detach","-quiet",source->device,NULL};
        // Never retry a detach on a device number recycled by macOS.
        for (int k=0;k<5;k++) {
            struct stat st;
            if (stat(source->device,&st) || st.st_ino!=source->device_inode || !snow_media_tool(argv,NULL,0)) break;
            if (k<4) sleep(1);
            else fprintf(stderr,"Could not detach the image at %s.\n",source->device);
        }
    }
    if (source->mount[0]) {
        const char *argv[]={"diskutil","quiet","mountDisk",source->mount,NULL};
        (void)snow_media_tool(argv,NULL,0);
    }
    if (source->folder[0]) {
        const char *argv[]={"rm","-rf",source->folder,NULL};
        (void)snow_media_tool(argv,NULL,0);
    }
    free(source);
}

// Closing joins the image's worker thread and may run hdiutil: never on
// the CPU thread while the machine runs.
static void snow_media_close(void *block)
{
    // Unlink before freeing the block. A new image can reuse its address.
    pthread_mutex_lock(&snow_sources_lock);
    SnowSource *found=NULL;
    for (SnowSource **at=&snow_sources; *at; at=&(*at)->next) {
        if ((*at)->block==block) { found=*at; *at=found->next; break; }
    }
    pthread_mutex_unlock(&snow_sources_lock);
    pt_block_close(block);
    if (found) snow_source_undo(found);
}

static inline void snow_media_retire(SnowMedia *m,PtBlock *block)
{
    if (block) dispatch_group_async_f(m->retiring,dispatch_get_global_queue(QOS_CLASS_UTILITY,0),
                                      block,snow_media_close);
}

// Before the CPU runs, after the other USB devices are attached.
static inline void snow_media_init(SnowMedia *m,PtOhci *ohci)
{
    memset(m,0,sizeof *m);
    pthread_mutex_init(&m->lock,NULL);
    pt_event_init(&m->event);
    pt_usb_msc_init(&m->msc);
    m->ohci=ohci;
    m->retiring=dispatch_group_create();
    pt_ohci_ports(ohci,SNOW_MEDIA_PORT+1);
    pthread_mutex_lock(&m->lock);
    m->ready=true;
    pthread_mutex_unlock(&m->lock);
}

// m->lock protects drive replacement. PREVENT/ALLOW can also change on
// the CPU thread while the viewer checks whether to prompt.
static inline bool snow_media_locked(SnowMedia *m)
{
    return m->inserted && __atomic_load_n(&m->msc.scsi.locked,__ATOMIC_RELAXED);
}

// CPU owner, with the platform lock held on two processors.
static inline void snow_media_tick(SnowMedia *m,uint64_t ticks)
{
    if (!m->ohci) return;
    if (m->plugged) pt_usb_msc_service(&m->msc);
    if (ticks<m->settle) return;
    pthread_mutex_lock(&m->lock);
    if (m->plugged && m->request_eject && !m->force_eject && snow_media_locked(m)) {
        // PREVENT arrived after the request but before the command finished.
        snow_media_retire(m,m->request);
        m->request=NULL;
        m->request_eject=false;
        fputs("Snow Leopard locked the disk before it could be removed.\n",stderr);
    }
    // Finder's START STOP UNIT eject clears present. Allow the guest
    // to read its USB status before unplugging the empty drive.
    if (m->plugged && (m->request_eject || !m->msc.scsi.present) && pt_usb_msc_quiescent(&m->msc)) {
        PtBlock *old=NULL;
        if (!pt_scsi_media(&m->msc.scsi,NULL,1,&old)) {
            pt_ohci_plug(m->ohci,SNOW_MEDIA_PORT,NULL);
            snow_media_retire(m,old);
            m->plugged=m->inserted=m->request_eject=m->force_eject=false;
            m->ejects++;
            // The guest must see the port empty before another device appears.
            m->settle=ticks+UINT64_C(1000000000);
        }
    } else if (!m->plugged) {
        m->request_eject=false;
        if (m->request) {
            PtBlock *block=m->request;
            m->request=NULL;
            pt_usb_msc_init(&m->msc);
            if (m->request_optical) pt_scsi_init(&m->msc.scsi,1);
            // A machine restored from an older snapshot has no media port.
            if (SNOW_MEDIA_PORT>=m->ohci->nports || pt_scsi_media(&m->msc.scsi,block,1,NULL)) {
                snow_media_retire(m,block); // or not a whole number of sectors
            } else {
                PtUsbDevice device=pt_usb_msc_device(&m->msc);
                pt_ohci_plug(m->ohci,SNOW_MEDIA_PORT,&device);
                m->plugged=m->inserted=true;
                m->inserts++;
            }
        }
    }
    pthread_mutex_unlock(&m->lock);
}

// Any thread but the CPU's. The CPU thread plugs the opened image in. An
// image already inserted is ejected first. Returns 0 or an errno.
static inline int snow_media_submit(SnowMedia *m,PtBlock *block,bool optical)
{
    if (!pt_block_size(block) || pt_block_size(block)%(optical ? 2048 : 512)) return EFTYPE;
    pthread_mutex_lock(&m->lock);
    int e=!m->ready ? ENXIO : snow_media_locked(m) ? EPERM : 0;
    PtBlock *stale=NULL;
    if (!e) {
        stale=m->request;
        m->request=block;
        m->request_optical=optical;
        if (m->inserted) m->request_eject=true;
    }
    pthread_mutex_unlock(&m->lock);
    if (stale) snow_media_close(stale);
    return e;
}

// An image the guest can read as it is.
static inline int snow_media_insert(SnowMedia *m,const char *path,bool optical)
{
    PtBlock *block=optical ? pt_block_open_optical(path,&m->event) : pt_block_open(path,0,&m->event);
    if (!block) return errno ? errno : EIO;
    int e=snow_media_submit(m,block,optical);
    if (e) pt_block_close(block);
    return e;
}

static inline bool snow_media_is_disk(const char *path)
{
    return !strncmp(path,"/dev/disk",9) && path[9] && strlen(path)<sizeof ((SnowSource *)0)->mount &&
        strspn(path+9,"0123456789")==strlen(path+9);
}

// hdiutil can return a device that the user already has attached. Only
// take ownership of new whole disks. Refuse a reused device before reading it.
static inline int snow_media_attach(SnowSource *source,const char *path,char *raw,size_t n)
{
    glob_t prior={0};
    int g=glob("/dev/disk[0-9]*",GLOB_NOSORT|GLOB_ERR,NULL,&prior);
    if (g && g!=GLOB_NOMATCH) { globfree(&prior); return EIO; }
    char out[4096];
    const char *attach[]={"hdiutil","attach","-nomount","-readonly","-noverify","-noautofsck",path,NULL};
    int e=snow_media_tool(attach,out,sizeof out);
    if (!e) {
        e=EIO;
        char *next=NULL;
        for (char *device=strtok_r(out," \t\r\n",&next); device; device=strtok_r(NULL," \t\r\n",&next)) {
            if (!snow_media_is_disk(device)) continue;
            for (size_t i=0;i<prior.gl_pathc;i++) {
                if (!strcmp(device,prior.gl_pathv[i])) { e=EBUSY; break; }
            }
            struct stat st;
            if (e==EBUSY || stat(device,&st)) break;
            strcpy(source->device,device);
            source->device_inode=st.st_ino;
            e=(size_t)snprintf(raw,n,"/dev/r%s",device+5)<n ? 0 : ENAMETOOLONG;
            break;
        }
    }
    globfree(&prior);
    return e;
}

// Consumes the source even when the drive refuses it.
static inline int snow_media_bind(SnowMedia *m,SnowSource *source,const char *raw)
{
    source->block=pt_block_open(raw,0,&m->event);
    if (!source->block) {
        int e=errno ? errno : EIO;
        snow_source_undo(source);
        return e;
    }
    pthread_mutex_lock(&snow_sources_lock);
    source->next=snow_sources;
    snow_sources=source;
    pthread_mutex_unlock(&snow_sources_lock);
    int e=snow_media_submit(m,source->block,false);
    if (e) snow_media_close(source->block);
    return e;
}

// Keep the installer attachment alive between the boot-file probe and
// USB insertion. The caller undoes it if the kernel cannot be loaded.
static inline int snow_media_raw(const char *path,char *raw,size_t n,SnowSource **owned)
{
    *owned=NULL;
    if (pt_block_media(path)!=PT_MEDIA_ATTACH) return (size_t)snprintf(raw,n,"%s",path)<n ? 0 : ENAMETOOLONG;
    SnowSource *source=calloc(1,sizeof *source);
    if (!source) return ENOMEM;
    int e=snow_media_attach(source,path,raw,n);
    if (e) snow_source_undo(source);
    else *owned=source;
    return e;
}

// Any image, .zip or whole external disk: host work (hdiutil, diskutil,
// authopen's password prompt) happens here, on the caller's thread, and
// may take a while. EBUSY: a volume of the disk is in use on the Mac.
static inline int snow_media_insert_any(SnowMedia *m,const char *path)
{
    // Do not unmount a host volume or unpack a ZIP for a locked slot.
    // Recheck at submission since host preparation may take some time.
    pthread_mutex_lock(&m->lock);
    int unavailable=!m->ready ? ENXIO : snow_media_locked(m) ? EPERM : 0;
    pthread_mutex_unlock(&m->lock);
    if (unavailable) return unavailable;
    const char *dot=strrchr(path,'.');
    bool zip=dot && !strcasecmp(dot,".zip"), disk=snow_media_is_disk(path);
    int kind=zip ? PT_MEDIA_ATTACH : disk ? PT_MEDIA_DISK : pt_block_media(path);
    if (kind!=PT_MEDIA_ATTACH && !disk) return snow_media_insert(m,path,kind==PT_MEDIA_OPTICAL);
    SnowSource *source=calloc(1,sizeof *source);
    if (!source) return ENOMEM;
    char raw[PATH_MAX+16];
    snprintf(raw,sizeof raw,"%s",path);
    int e=0, handed=-1;
    if (disk) {
        char device[40];
        const char *unmount[]={"diskutil","quiet","unmountDisk",path,NULL},
                   *authopen[]={"/usr/libexec/authopen","-stdoutpipe","-o","0",device,NULL};
        snprintf(raw,sizeof raw,"/dev/r%s",path+5);
        if (snow_media_tool(unmount,NULL,0)) e=EBUSY;
        else {
            strcpy(source->mount,path);
            if (access(raw,R_OK)) {
                strcpy(device,raw);
                if ((handed=pt_block_descriptor(authopen))<0) e=EACCES;
                else snprintf(raw,sizeof raw,"/dev/fd/%d",handed);
            }
        }
    }
    if (zip) {
        const char *tmpdir=getenv("TMPDIR");
        snprintf(source->folder,sizeof source->folder,"%s/ptolemy-zip-XXXXXX",tmpdir && *tmpdir ? tmpdir : "/tmp");
        if (!mkdtemp(source->folder)) {
            e=errno;
            source->folder[0]=0;
        } else {
            char files[PATH_MAX+16], image[PATH_MAX+16], volume[256];
            snprintf(files,sizeof files,"%s/files",source->folder);
            snprintf(image,sizeof image,"%s/image.dmg",source->folder);
            const char *leaf=strrchr(path,'/');
            snprintf(volume,sizeof volume,"%s",leaf ? leaf+1 : path);
            char *extension=strrchr(volume,'.');
            if (extension && extension!=volume) *extension=0;
            const char *unzip[]={"ditto","-x","-k",path,files,NULL},
                       *modes[]={"find",files,"-path","*.app/Contents/MacOS/*","-type","f","-exec","chmod","a+x","{}","+",NULL},
                       *make[]={"hdiutil","create","-quiet","-srcfolder",files,"-volname",volume,
                                "-fs","HFS+","-format","UDRO",image,NULL};
            if (!(e=snow_media_tool(unzip,NULL,0)) && !(e=snow_media_tool(modes,NULL,0)) &&
                !(e=snow_media_tool(make,NULL,0))) snprintf(raw,sizeof raw,"%s",image);
        }
    }
    if (!e && kind==PT_MEDIA_ATTACH) e=snow_media_attach(source,raw,raw,sizeof raw);
    if (!e) e=snow_media_bind(m,source,raw);
    else snow_source_undo(source);
    if (handed>=0) close(handed);
    return e;
}

// Any thread. The guest holds a mounted volume locked: without force that
// is refused with EPERM, as a drive refuses to open a locked tray.
static inline int snow_media_eject(SnowMedia *m,bool force)
{
    pthread_mutex_lock(&m->lock);
    int e=!m->ready ? ENXIO : !m->inserted ? ENOENT : 0;
    if (!e && !force && snow_media_locked(m)) e=EPERM;
    if (!e) {
        m->request_eject=true;
        m->force_eject=force;
    }
    pthread_mutex_unlock(&m->lock);
    return e;
}

static inline int snow_media_state(SnowMedia *m)
{
    pthread_mutex_lock(&m->lock);
    int state=m->request || m->request_eject ? SNOW_MEDIA_CHANGING : m->inserted ? SNOW_MEDIA_INSERTED : SNOW_MEDIA_EMPTY;
    pthread_mutex_unlock(&m->lock);
    return state;
}

// After every CPU thread has stopped.
static inline void snow_media_destroy(SnowMedia *m)
{
    if (!m->ohci) return;
    pthread_mutex_lock(&m->lock);
    m->ready=m->inserted=m->plugged=m->request_eject=m->force_eject=false;
    m->ohci=NULL;
    PtBlock *request=m->request;
    m->request=NULL;
    pthread_mutex_unlock(&m->lock);
    if (request) snow_media_close(request);
    if (m->msc.scsi.block) snow_media_close(m->msc.scsi.block);
    m->msc.scsi.block=NULL;
    // A restart replaces the process. Finish detach/remount work first.
    dispatch_group_wait(m->retiring,DISPATCH_TIME_FOREVER);
    dispatch_release(m->retiring);
    m->retiring=NULL;
    printf("Disk images inserted=%u ejected=%u\n",m->inserts,m->ejects);
}
