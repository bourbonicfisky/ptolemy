// SPDX-License-Identifier: GPL-2.0-or-later
// 32-bit Snow Leopard QuickTime 7 smoke test. Use with a 1920x1080 red/blue
// sequence (avcC and length-prefixed slice data in the current directory).
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(expr) do { if (!(expr)) {printf("FAIL %d: %s\n",__LINE__,#expr);return 1;} } while(0)
static unsigned char cfg[4096], sample[65536];
static size_t load(const char *path,unsigned char *buf,size_t n)
{
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    size_t len=fread(buf,1,n,f);
    fclose(f);
    return len;
}
int main(void)
{
    CHECK(!EnterMovies());
    ComponentDescription desc={'imdc','avc1','Ptol',0,0};
    Component codec=FindNextComponent(NULL,&desc);
    CHECK(codec);
    DecompressorComponent ordinary=NULL;
    if (!FindCodec('avc1',NULL,NULL,&ordinary))
        printf("QuickTime default is Ptolemy: %s\n",ordinary==codec ? "yes" : "no");
    long a=load("avcc",cfg,sizeof cfg), n=load("sample0",sample,sizeof sample);
    CHECK(a>6 && n>4);
    Handle extension;
    CHECK(!PtrToHand(cfg,&extension,a));
    ImageDescriptionHandle id=(ImageDescriptionHandle)NewHandleClear(sizeof(ImageDescription));
    (*id)->idSize=sizeof(ImageDescription);
    (*id)->cType='avc1'; (*id)->width=1920; (*id)->height=1080;
    (*id)->depth=24; (*id)->clutID=-1; (*id)->frameCount=1; (*id)->dataSize=n;
    CHECK(!AddImageDescriptionExtension(id,extension,'avcC'));
    GWorldPtr world=NULL;
    Rect rect={0,0,1080,1920};
    CHECK(!QTNewGWorld(&world,k422YpCbCr8PixelFormat,&rect,NULL,NULL,0));
    PixMapHandle pixels=GetGWorldPixMap(world);
    CHECK(LockPixels(pixels));
    ImageSequence seq;
    OSErr e=DecompressSequenceBeginS(&seq,id,(Ptr)sample,n,world,NULL,NULL,NULL,srcCopy,NULL,0,codecNormalQuality,codec);
    printf("begin %d\n",e);
    CHECK(!e);
    for (int frame=0;frame<60;frame++) {
        char name[32];
        snprintf(name,sizeof name,"sample%d",frame);
        n=load(name,sample,sizeof sample);
        CHECK(n>4);
        CodecFlags flags=0;
        CHECK(!DecompressSequenceFrameS(seq,(Ptr)sample,n,0,&flags,NULL));
        unsigned char *p=(unsigned char *)GetPixBaseAddr(pixels)+540*GetPixRowBytes(pixels)+1920;
        if (!frame) printf("Cb Y Cr Y = %u %u %u %u\n",p[0],p[1],p[2],p[3]);
        if ((frame/15)&1) {
            CHECK(p[0]>210 && p[1]>25 && p[1]<60 && p[2]>90 && p[2]<130 && p[3]==p[1]);
        } else {
            CHECK(p[0]>70 && p[0]<110 && p[1]>65 && p[1]<100 && p[2]>210 && p[3]==p[1]);
        }
    }
    CDSequenceEnd(seq);
    UnlockPixels(pixels);
    DisposeGWorld(world);
    ExitMovies();
    puts("PASS QuickTime H.264 60 frames at 1080p");
    return 0;
}
