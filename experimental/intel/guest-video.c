// SPDX-License-Identifier: GPL-2.0-or-later
// QuickTime 7 (i386). CPUID returns status and three words. The host
// reads the request synchronously and never retains guest addresses.
#include <stdint.h>
#include "snow-video-abi.h"
int ptagent_call(uint32_t op,uint32_t session,uint32_t frame,uint32_t ptr,uint32_t n,uint32_t reply[3])
{
    SnowVideoRequest req={session,frame,ptr,n};
    uint32_t status;
    __asm__ volatile("cpuid" : "=a"(status),"=b"(reply[0]),"=c"(reply[1]),"=d"(reply[2])
                    : "a"(SNOW_VIDEO_LEAF),"c"(op),"d"(&req) : "memory");
    return status;
}
