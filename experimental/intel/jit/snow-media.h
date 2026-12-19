// SPDX-License-Identifier: GPL-2.0-or-later
// A disk image inserted into the running machine: a read-only USB disk or
// CD/DVD drive on its own root hub port, plugged in when an image arrives
// and unplugged when it is ejected. The SCSI and bulk-only models are those
// of the PowerPC board (src/scsi.c, src/usb_msc.c).
#pragma once
#include "../../../include/ohci.h"
#include "../../../include/usb_msc.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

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
    bool request_optical, request_eject, inserted, ready;
    unsigned inserts, ejects;
} SnowMedia;

static void snow_media_close(void *block)
{
    pt_block_close(block);
}

// Closing joins the image's worker thread: never on the CPU thread.
static inline void snow_media_retire(PtBlock *block)
{
    if (block) dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY,0),block,snow_media_close);
}

// Before the CPU runs, after the other USB devices are attached.
static inline void snow_media_init(SnowMedia *m,PtOhci *ohci)
{
    memset(m,0,sizeof *m);
    pthread_mutex_init(&m->lock,NULL);
    pt_event_init(&m->event);
    pt_usb_msc_init(&m->msc);
    m->ohci=ohci;
    pt_ohci_ports(ohci,SNOW_MEDIA_PORT+1);
    pthread_mutex_lock(&m->lock);
    m->ready=true;
    pthread_mutex_unlock(&m->lock);
}

// CPU owner, with the platform lock held on two processors.
static inline void snow_media_tick(SnowMedia *m,uint64_t ticks)
{
    if (!m->ohci) return;
    if (m->plugged) pt_usb_msc_service(&m->msc);
    if (ticks<m->settle) return;
    pthread_mutex_lock(&m->lock);
    if (m->plugged && m->request_eject && pt_usb_msc_quiescent(&m->msc)) {
        PtBlock *old=NULL;
        if (!pt_scsi_media(&m->msc.scsi,NULL,1,&old)) {
            pt_ohci_plug(m->ohci,SNOW_MEDIA_PORT,NULL);
            snow_media_retire(old);
            m->plugged=m->inserted=m->request_eject=false;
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
                snow_media_retire(block); // or not a whole number of sectors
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

// Any thread but the CPU's. Opens the image here; the CPU thread plugs it
// in. An image already inserted is ejected first. Returns 0 or an errno.
static inline int snow_media_insert(SnowMedia *m,const char *path,bool optical)
{
    PtBlock *block=optical ? pt_block_open_optical(path,&m->event) : pt_block_open(path,0,&m->event);
    if (!block) return errno ? errno : EIO;
    if (!pt_block_size(block) || pt_block_size(block)%(optical ? 2048 : 512)) {
        pt_block_close(block);
        return EFTYPE;
    }
    pthread_mutex_lock(&m->lock);
    PtBlock *stale=m->request;
    bool ready=m->ready;
    if (ready) {
        m->request=block;
        m->request_optical=optical;
        if (m->inserted) m->request_eject=true;
    }
    pthread_mutex_unlock(&m->lock);
    if (stale) pt_block_close(stale);
    if (!ready) {
        pt_block_close(block);
        return ENXIO;
    }
    return 0;
}

// Any thread. The guest holds a mounted volume locked: without force that
// is refused with EPERM, as a drive refuses to open a locked tray.
static inline int snow_media_eject(SnowMedia *m,bool force)
{
    pthread_mutex_lock(&m->lock);
    int e=!m->ready ? ENXIO : !m->inserted ? ENOENT : 0;
    // A racy read of the CPU owner's flag is good enough for a prompt.
    if (!e && !force && m->msc.scsi.locked) e=EPERM;
    if (!e) m->request_eject=true;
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
    m->ready=false;
    PtBlock *request=m->request;
    m->request=NULL;
    pthread_mutex_unlock(&m->lock);
    if (request) pt_block_close(request);
    if (m->msc.scsi.block) pt_block_close(m->msc.scsi.block);
    m->msc.scsi.block=NULL;
    printf("Disk images inserted=%u ejected=%u\n",m->inserts,m->ejects);
}
