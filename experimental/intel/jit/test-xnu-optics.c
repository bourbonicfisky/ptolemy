// SPDX-License-Identifier: GPL-2.0-or-later
#include "x86-system.h"
#include "xnu-optics.h"
#include "../../../src/optics/executor.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef PT_XNU_PRIMARY
const PtPanelMode *xnu_panel=pt_panels;
#endif
static SnowGPU g;
static uint8_t ram[12288];
static uint32_t access32(uint64_t pa, bool write, uint32_t value)
{
    uint64_t v=value;
    assert(snow_gpu_access(&g,pa,4,&v,write));
    return v;
}

int main(int argc, char **argv)
{
#ifdef PT_XNU_PRIMARY
    if (argc==3) {
        assert(strlen(argv[2])==1 && argv[2][0]>='0' && argv[2][0]<='3');
        xnu_panel=&pt_panels[argv[2][0]-'0'];
        argc--;
    }
#endif
    X86Memory mem={.ram=ram,.size=sizeof ram};
    if (!pt_optics_has_metal()) return 77;
    X86Bus bus={0};
    assert(snow_gpu_open(&g,&mem,&bus));
    uint64_t v=0, off=0;
    assert(snow_gpu_config(&g,0,4,&v,false) && v==0x71c51002);
#ifdef PT_XNU_PRIMARY
    assert(snow_gpu_config(&g,8,4,&v,false) && v==0x03000000);
#else
    assert(snow_gpu_config(&g,8,4,&v,false) && v==0x03800000);
#endif
    assert(snow_gpu_config(&g,0x8c,4,&v,false) && (v&0x3ff)==0x101);
    assert(snow_gpu_config(&g,0x92,2,&v,false) && (v&0x3ff)==0x101);
    v=UINT32_MAX;
    uint32_t bar0_mask=~(2u*g.vram_bytes-1u)|8u;
    assert(g.vram_bytes==(256u<<20) || getenv("PT_XNU_VRAM"));
    assert(snow_gpu_config(&g,16,4,&v,true) && g.pci[4]==bar0_mask);
    v=0x80000008;
    assert(snow_gpu_config(&g,16,4,&v,true));
    uint64_t fb=0x80000000, reg=0xf8200000;
    assert(!snow_gpu_access(&g,reg+0x714,4,&v,true));
    assert(!snow_gpu_access(&g,fb+2u*(uint64_t)g.vram_bytes,4,&v,true));
    assert(!snow_gpu_access(&g,reg+1,4,&v,true));
    v=6;
    assert(snow_gpu_config(&g,4,2,&v,true));
#ifdef PT_XNU_PRIMARY
    access32(reg+0x6488,true,254);
    access32(reg+0x6494,true,0x12345678);
    assert(access32(reg+0x6488,false,0)==255);
    assert(access32(reg+0x6488,false,0)==255);
    access32(reg+0x6494,true,0);
    assert(access32(reg+0x6488,false,0)==0);
    for (unsigned port=0x648c;port<=0x6490;port+=4) {
        access32(reg+port,true,1);
        access32(reg+0x6488,true,12);
        access32(reg+port,true,2);
        access32(reg+port,true,3);
        assert(access32(reg+0x6488,false,0)==12);
        access32(reg+port,true,4);
        assert(access32(reg+0x6488,false,0)==13);
    }
    puts("PASS AVIVO color table index, component reset and wrap");
    static uint32_t pixels[X86_VIDEO_SIZE/4];
    unsigned count=XNU_FB_HEIGHT*XNU_FB_WIDTH;
    assert(count<sizeof pixels/sizeof pixels[0]);
    pixels[count]=0xdeadbeef;
    access32(fb+0x8000+4*(count-1),true,0xff987654);
    access32(fb+0x8000,true,0xff123456);
    assert(snow_scan(&g,(uint8_t *)pixels));
    assert((pixels[0]&0xffffff)==0x123456);
    assert((pixels[count-1]&0xffffff)==0x987654);
    assert(pixels[count]==0xdeadbeef);
    access32(reg+0x6400,true,0x301);
    access32(reg+0x6408,true,fb+0x900000);
    access32(reg+0x6410,true,0x10001);
    access32(reg+0x6414,true,((XNU_FB_WIDTH-1)<<16)|(XNU_FB_HEIGHT-1));
    access32(reg+0x6418,true,0);
    access32(fb+0x900000,true,0xff22cc44);
    access32(fb+0x900004,true,0xffffffff);
    assert(snow_scan(&g,(uint8_t *)pixels));
    assert((pixels[count-1]&0xffffff)==0x22cc44 && pixels[count]==0xdeadbeef);
    assert(access32(fb+0x8000+4*(count-1),false,0)==0xff987654);
    // Unpremultiplied cursor (mode 0x301): alpha=0 with nonzero RGB leaves the background intact.
    access32(reg+0x6414,true,0);
    access32(fb+0x900000,true,0x006088c1);
    access32(fb+0x900004,true,0x80ffffff);
    access32(fb+0x8000,true,0xff3f6aad);
    access32(fb+0x8004,true,0xff000000);
    assert(snow_scan(&g,(uint8_t *)pixels));
    assert((pixels[0]&0xffffff)==0x3f6aad && (pixels[1]&0xffffff)==0x808080);
    // Premultiplied cursor (mode 0x201): RGB is added directly to attenuated destination.
    access32(reg+0x6400,true,0x201);
    access32(fb+0x900000,true,0x80204060);
    access32(fb+0x8000,true,0xff808080);
    assert(snow_scan(&g,(uint8_t *)pixels));
    assert((pixels[0]&0xffffff)==0x6080a0);
    printf("PASS %ux%u scanout and cursor clipping\n", XNU_FB_WIDTH,XNU_FB_HEIGHT);
    access32(reg+0x6400,true,0);
    // Halo switches to 800x600 with 32 padding pixels on every line.
    access32(reg+0x6110,true,fb+0x8c8000);
    access32(reg+0x6134,true,800);
    access32(reg+0x6138,true,600);
    access32(reg+0x6120,true,792);
    assert(!snow_scan(&g,(uint8_t *)pixels));
    access32(reg+0x6120,true,832);
    access32(fb+0x8c8000+4*800,true,0xff123456);
    access32(fb+0x8c8000+4*832,true,0xff332211);
    access32(fb+0x8c8000+4*(599*832+799),true,0xff223344);
    pixels[800*600]=0xdeadbeef;
    assert(snow_scan(&g,(uint8_t *)pixels));
    assert(g.scan_width==800 && g.scan_height==600 && g.scan_pitch==832);
    assert(pixels[800]==0xff332211 && pixels[800*600-1]==0xff223344 && pixels[800*600]==0xdeadbeef);
    access32(reg+0x6110,true,fb+0x8000);
    access32(reg+0x6134,true,XNU_FB_WIDTH);
    access32(reg+0x6138,true,XNU_FB_HEIGHT);
    access32(reg+0x6120,true,XNU_FB_WIDTH);
    assert(snow_scan(&g,(uint8_t *)pixels));
    assert(pixels[count-1]==0xff987654 && g.scan_width==XNU_FB_WIDTH && g.scan_height==XNU_FB_HEIGHT);
    puts("PASS padded 800x600 fullscreen and return to desktop");
    access32(fb+0x8000,true,0);
    g.blank=true;
    access32(reg+0x6540,true,1);
    assert(bus.levels&(1u<<17));
    access32(reg+0x6534,true,16);
    assert(!g.blank && !(bus.levels&(1u<<17)));
#endif
    // Point the ring into a single guest RAM page via a VRAM-resident PTE.
    uint32_t tx[][2]={{0x10,33},{0x13,fb},{0x14,0x10000000},{0x16,0x10001000}};
    for (unsigned i=0;i<4;i++) {
        access32(reg+0x30,true,tx[i][0]);
        access32(reg+0x34,true,tx[i][1]);
    }
    uint32_t entry=0x18;
    assert(snow_page(&g,(uint8_t *)&entry,4,0x10000000,0,&off)==1 && off==4096);
    assert(snow_page(&g,(uint8_t *)&entry,4,0x10000000,1,&off)==-1);
    entry=0x38;
    assert(snow_page(&g,(uint8_t *)&entry,4,0x10000000,0,&off)==-1);
    size_t original_size=g.ram_size;
    g.ram_size=(size_t)6<<30;
    entry=(X86_VIDEO_BASE>>8)|8;
    assert(snow_page(&g,(uint8_t *)&entry,4,0x10000000,0,&off)==-1);
    entry=(X86_DEVICE_BASE>>8)|8;
    assert(snow_page(&g,(uint8_t *)&entry,4,0x10000000,0,&off)==-1);
    entry=(X86_DEVICE_END>>8)|8;
    assert(snow_page(&g,(uint8_t *)&entry,4,0x10000000,0,&off)==1 && off==X86_DEVICE_END);
    g.ram_size=original_size;
    access32(fb,true,0x18);
    assert(access32(fb,false,0)==0x18);
    // Replay the X1600 fixture through the actual board, including a
    // write-only fence page and adjacent source texture samples.
    assert(argc==2);
    FILE *file=fopen(argv[1],"rb");
    assert(file);
    size_t bytes=fread(ram+4096,1,4096,file);
    assert(bytes && bytes<4096 && !(bytes&3) && feof(file));
    fclose(file);
    access32(reg+0x70,true,4);
    access32(reg+0x74,true,0x03ff0000);
    access32(reg+0x30,true,0x13);
    access32(reg+0x34,true,0);
    access32(reg+0x30,true,0x16);
    access32(reg+0x34,true,0x10002000);
    access32(fb+4,true,4);
    access32(fb+0x920000,true,0x8000);
    access32(fb+0x920004,true,0x00123456);
    access32(fb+0x920008,true,0x00abcdef);
    // Exercise repeated texture reads through the GART and at VRAM byte
    // zero. Relocate the page table so it cannot alias either source.
    if (getenv("PT_TEST_GART") || getenv("PT_TEST_ZERO")) {
        bool guest=getenv("PT_TEST_GART")!=NULL;
        uint32_t source=guest ? 0x10002000 : 0;
        unsigned matches=0;
        for (size_t i=4096;i<4096+bytes;i+=4) {
            uint32_t word;
            memcpy(&word,ram+i,4);
            if (word!=0x920000) continue;
            memcpy(ram+i,&source,4);
            matches++;
        }
        assert(matches==1);
        access32(reg+0x30,true,0x13);
        access32(reg+0x34,true,0x2000);
        access32(reg+0x30,true,0x16);
        access32(reg+0x34,true,0x10003000);
        access32(fb+0x2000,true,0x18);
        access32(fb+0x2004,true,4);
        access32(fb+0x2008,true,0x28);
        for (unsigned i=0;i<16;i+=4) {
            uint32_t pixel=access32(fb+0x920000+i,false,0);
            if (guest) memcpy(ram+8192+i,&pixel,4);
            else access32(fb+i,true,pixel);
        }
        if (guest) {
            // Temporarily map the write-only fence slot as readable RAM.
            access32(fb+0x2004,true,0x18);
            uint8_t saved[32];
            memcpy(saved,ram+8192-16,sizeof saved);
            assert(optics_frontend_ram_matches(g.card,0x10001ff0,saved,sizeof saved));
            ram[8192+15]^=1;
            assert(!optics_frontend_ram_matches(g.card,0x10001ff0,saved,sizeof saved));
            ram[8192+15]^=1;
            access32(fb+0x2008,true,0);
            assert(!optics_frontend_ram_matches(g.card,0x10001ff0,saved,sizeof saved));
            access32(fb+0x2008,true,0x28);
            assert(optics_frontend_ram_matches(g.card,0x10001ff0,saved,sizeof saved));
            assert(!optics_frontend_ram_matches(g.card,0,saved,sizeof saved));
            access32(fb+0x2004,true,4);
        }
    }
    access32(reg+0x774,true,0x10001000);
    access32(reg+0x770,true,1);
    access32(reg+0x700,true,0x10000000);
    access32(reg+0x704,true,9);
    access32(reg+0x714,true,bytes/4);
    assert(access32(reg+0x710,false,0)==bytes/4);
    uint32_t fence;
    memcpy(&fence,ram,4);
    assert(fence==0x1234abcd);
    const uint32_t probes[][3]={
        {2,3,0xff1a334d},{21,21,0xffbf0040},{51,51,0xff123456},
        {5,51,0x40ffff00},{26,51,0x00abcdef}
    };
    unsigned failures=0;
    for (unsigned i=0;i<sizeof probes/sizeof *probes;i++) {
        uint64_t addr=fb+0x8000+4*(640*probes[i][1]+probes[i][0]);
        uint32_t actual=access32(addr,false,0);
        if (actual!=probes[i][2]) {
            fprintf(stderr,"pixel (%u,%u) got %08x expected %08x\n",probes[i][0],probes[i][1],actual,probes[i][2]);
            failures++;
        }
    }
    if (getenv("PT_TEST_FINDER_MAD")) {
        uint32_t actual=access32(fb+0x8000+4*(640*51+36),false,0);
        if (actual!=0x80091a2b) {
            fprintf(stderr,"Finder fade pixel got %08x expected 80091a2b\n",actual);
            failures++;
        }
    }
#ifdef PT_XNU_PRIMARY
    // A full-screen game flips its two buffers from the command stream; the
    // driver returns to the desktop's buffer with an ordinary write.
    uint32_t wptr=bytes/4;
    static const uint32_t flips[]={0x640000,0x8000,0x640000};
    for (unsigned i=0;i<3;i++) {
        uint32_t packet[]={0x6110/4,flips[i]};
        memcpy(ram+4096+4*wptr,packet,8);
        access32(reg+0x714,true,wptr+=2);
        assert(access32(reg+0x710,false,0)==wptr);
        assert(access32(reg+0x6110,false,0)==flips[i] && access32(reg+0x224,false,0)==flips[i]);
    }
    access32(reg+0x6110,true,0x8000);
    assert(access32(reg+0x224,false,0)==0x8000);
    puts("PASS page flips from the command stream and by register write");
#endif
    access32(reg+0x40,true,1);
    pt_radeon_service(g.card,17000000);
    assert(bus.levels==(1u<<17));
    v=0x406;
    assert(snow_gpu_config(&g,4,2,&v,true) && !bus.levels);
    v=6;
    assert(snow_gpu_config(&g,4,2,&v,true) && bus.levels==(1u<<17));
    access32(reg+0x44,true,1);
    assert(!bus.levels);
    uint64_t draws=0;
    pt_optics_report(g.card,&draws,1);
    assert(draws>0 && !failures);
    pt_radeon_close(g.card);
    puts("PASS Native Optics PCI, MMIO, VRAM, GART and guest RAM command ring");
}
