// SPDX-License-Identifier: GPL-2.0-or-later
// Disk images inserted into the running Snow Leopard machine.
#include "snow-media.h"
#include <assert.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

static uint8_t ram[1<<16];

static void image(char *path,size_t bytes)
{
    strcpy(path,"/tmp/ptolemy-media-XXXXXX");
    int fd=mkstemp(path);
    assert(fd>=0 && !ftruncate(fd,(off_t)bytes));
    close(fd);
}

int main(void)
{
    PtOhci o;
    SnowMedia m;
    pt_ohci_init(&o,(PtRam){.bytes=ram,.size=sizeof ram},NULL,NULL,NULL,NULL,NULL);
    snow_media_init(&m,&o);
    assert(o.nports==6 && (pt_ohci_read(&o,0x48)&255)==6);
    assert(!(pt_ohci_read(&o,0x54+4*SNOW_MEDIA_PORT)&1));
    assert(snow_media_state(&m)==SNOW_MEDIA_EMPTY && snow_media_eject(&m,false)==ENOENT);

    char disc[64], odd[64], disk[64];
    image(disc,64*2048);
    image(odd,2048+512);
    image(disk,128*512);
    assert(snow_media_insert(&m,"/nonexistent/image.iso",true));
    assert(snow_media_insert(&m,odd,true)); // not whole CD sectors
    assert(!snow_media_insert(&m,disc,true));
    assert(snow_media_state(&m)==SNOW_MEDIA_CHANGING);
    snow_media_tick(&m,1000);
    uint32_t port=pt_ohci_read(&o,0x54+4*SNOW_MEDIA_PORT);
    assert((port&1) && (port&0x10000)); // connected, with a connect change for the guest
    assert(m.msc.scsi.optical && m.msc.scsi.present && m.msc.scsi.read_only && m.msc.scsi.sector==2048);
    assert(snow_media_state(&m)==SNOW_MEDIA_INSERTED && m.inserts==1);

    // A mounted volume holds the medium: refuse unless forced.
    m.msc.scsi.locked=1;
    assert(snow_media_eject(&m,false)==EPERM && snow_media_state(&m)==SNOW_MEDIA_INSERTED);
    // Inserting another image must respect the same lock as Eject.
    assert(snow_media_insert(&m,disk,false)==EPERM);
    assert(snow_media_state(&m)==SNOW_MEDIA_INSERTED && !m.request);
    assert(!snow_media_eject(&m,true));
    snow_media_tick(&m,2000);
    port=pt_ohci_read(&o,0x54+4*SNOW_MEDIA_PORT);
    assert(!(port&1) && (port&0x10000) && m.ejects==1 && !m.msc.scsi.block);
    assert(snow_media_state(&m)==SNOW_MEDIA_EMPTY);

    // The port stays empty for a guest second before the next device.
    assert(!snow_media_insert(&m,disk,false));
    snow_media_tick(&m,2000+UINT64_C(999999999));
    assert(!(pt_ohci_read(&o,0x54+4*SNOW_MEDIA_PORT)&1) && snow_media_state(&m)==SNOW_MEDIA_CHANGING);
    snow_media_tick(&m,2000+UINT64_C(1000000000));
    assert((pt_ohci_read(&o,0x54+4*SNOW_MEDIA_PORT)&1) && !m.msc.scsi.optical && m.msc.scsi.sector==512);
    assert(m.msc.scsi.read_only);

    uint64_t t=UINT64_C(3000000000);
    // PREVENT raced a queued swap. Keep the current drive and cancel the swap.
    assert(!snow_media_insert(&m,disc,true));
    uint8_t prevent[6]={0x1e,0,0,0,1,0};
    m.msc.scsi.unit_attention=0;
    assert(!pt_scsi_command(&m.msc.scsi,prevent,sizeof prevent) && m.msc.scsi.locked);
    snow_media_tick(&m,t);
    assert(snow_media_state(&m)==SNOW_MEDIA_INSERTED && !m.request && !m.msc.scsi.optical);
    assert(snow_media_insert_any(&m,"unavailable.zip")==EPERM);
    prevent[4]=0;
    assert(!pt_scsi_command(&m.msc.scsi,prevent,sizeof prevent) && !m.msc.scsi.locked);
    puts("PASS locked media rejects replacement, including a late PREVENT command");
    // A second image replaces the first: unplug, settle, plug.
    assert(!snow_media_insert(&m,disc,true));
    snow_media_tick(&m,t);
    assert(!(pt_ohci_read(&o,0x54+4*SNOW_MEDIA_PORT)&1) && m.ejects==2);
    snow_media_tick(&m,t+UINT64_C(1000000000));
    assert((pt_ohci_read(&o,0x54+4*SNOW_MEDIA_PORT)&1) && m.msc.scsi.optical && m.inserts==3);

    // The guest's START STOP UNIT with LoEj should release the host image.
    uint8_t eject[6]={0x1b,0,0,0,2,0};
    m.msc.scsi.unit_attention=0;
    assert(!pt_scsi_command(&m.msc.scsi,eject,sizeof eject) && !m.msc.scsi.present);
    snow_media_tick(&m,t+UINT64_C(2000000000));
    assert(snow_media_state(&m)==SNOW_MEDIA_EMPTY && !m.msc.scsi.block && m.ejects==3);
    // Without the port (a machine from an older snapshot) nothing is plugged.
    o.nports=5;
    assert(!snow_media_insert(&m,disc,true));
    snow_media_tick(&m,t+UINT64_C(4000000000));
    assert(snow_media_state(&m)==SNOW_MEDIA_EMPTY && m.inserts==3);
    o.nports=6;

    assert(!snow_media_insert(&m,disc,true)); // left pending at shutdown
    snow_media_destroy(&m);
    assert(snow_media_insert(&m,disc,true)==ENXIO && snow_media_eject(&m,true)==ENXIO);
    assert(!m.retiring && snow_media_state(&m)==SNOW_MEDIA_EMPTY);
    puts("PASS guest eject releases the drive and shutdown drains image cleanup");
    unlink(disc); unlink(odd); unlink(disk);

    // Opt in with an unattached, disposable compressed DMG on macOS.
    if (getenv("PT_TEST_SNOW_DMG")) {
        const char *path=getenv("PT_TEST_SNOW_DMG");
        char raw[PATH_MAX+16], second[PATH_MAX+16], device[PATH_MAX];
        SnowSource *source=NULL,*other=NULL;
        assert(!snow_media_raw(path,raw,sizeof raw,&source) && source);
        assert(snow_media_raw(path,second,sizeof second,&other)==EBUSY && !other);
        struct stat st;
        assert(!stat(source->device,&st) && st.st_ino==source->device_inode);
        snow_source_undo(source); // failed installer probe
        assert(!snow_media_raw(path,raw,sizeof raw,&source) && source);
        strcpy(device,source->device);
        ino_t inode=source->device_inode;
        snow_media_init(&m,&o);
        assert(!snow_media_bind(&m,source,raw));
        snow_media_tick(&m,1);
        assert(snow_media_state(&m)==SNOW_MEDIA_INSERTED);
        snow_media_destroy(&m);
        assert(stat(device,&st) || st.st_ino!=inode);
        puts("PASS DMG probe cleanup, duplicate attachment refusal and USB handoff");
    }
    puts("PASS live disk images: hot-plug, locked eject refusal and force, settle time, replacement, shutdown");
    return 0;
}
