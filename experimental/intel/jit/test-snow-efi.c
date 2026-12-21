// SPDX-License-Identifier: GPL-2.0-or-later
#define PT_EFI_TEST
#include "snow-efi.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    Char key[]={'a','b',0},name[8]={0};
    Guid a={1,2},b={1,3},id={0};
    uint8_t data[]={1,2,3},out[3]={0};
    size_t size=0;
    uint32_t attr=0;
    assert(efi_get(key,&a,NULL,&size,NULL)==MISSING);
    assert(efi_set(key,&a,7,sizeof data,data)==0);
    assert(efi_set(key,&b,6,1,data)==0);
    assert(efi_get(key,&a,&attr,&size,NULL)==TOO_SMALL && size==3 && attr==7);
    assert(efi_get(key,&a,NULL,&size,out)==0 && !memcmp(out,data,3));
    assert(efi_get(key,&b,&attr,&size,out)==0 && size==1 && attr==6);
    size=2;
    assert(efi_next(&size,name,&id)==TOO_SMALL && size==sizeof key && !name[0]);
    assert(!efi_next(&size,name,&id) && id.hi==2 && !memcmp(name,key,sizeof key));
    assert(!efi_next(&size,name,&id) && id.hi==3);
    assert(efi_next(&size,name,&id)==MISSING);
    assert(!efi_set(key,&a,7,1,data+1));
    assert(!efi_get(key,&a,NULL,&size,out) && size==1 && out[0]==2);
    assert(!efi_set(key,&a,0,0,NULL) && efi_get(key,&a,NULL,&size,out)==MISSING);
    assert(efi_set(key,&a,7,4097,data)==FULL);
    for (unsigned i=1;i<SLOTS;i++) {
        a.lo=i;
        assert(!efi_set(key,&a,7,1,data));
    }
    a.lo=SLOTS;
    assert(efi_set(key,&a,7,1,data)==FULL);
    assert(!efi_set(key,&b,0,0,NULL) && !efi_set(key,&a,7,1,data));
    puts("PASS EFI session variables: enumeration, size negotiation, GUIDs, update, deletion and limits");
}
