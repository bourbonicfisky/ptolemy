// SPDX-License-Identifier: GPL-2.0-or-later
// The keyboard script typer: what it presses, in which order, and when.
#include "snow-type.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned log_usage[64], log_down[64], count;
void pt_hid_key(PtHid *h,unsigned usage,int pressed)
{
    (void)h;
    assert(count<64);
    log_usage[count]=usage; log_down[count++]=(unsigned)pressed;
}
int main(void)
{
    SnowType t={0};
    assert(!snow_type_valid("a\tb") && !snow_type_valid("^a") && !snow_type_valid("#") && snow_type_valid(SNOW_TOOLS_SCRIPT));
    assert(!snow_type_start(&t,"bad\x01"));
    assert(!snow_type_tick(&t,NULL,5) && !count && !snow_type_busy(&t));
    assert(snow_type_start(&t,"#U~a\"T^Q\n") && snow_type_busy(&t));
    assert(!snow_type_start(&t,"a")); // one script at a time
    uint64_t now=1000;
    assert(!snow_type_tick(&t,NULL,now)); // Command-Shift-U
    static const unsigned first[]={227,225,24,24,225,227}, down[]={1,1,1,0,0,0};
    assert(count==6 && !memcmp(log_usage,first,sizeof first) && !memcmp(log_down,down,sizeof down));
    assert(!snow_type_tick(&t,NULL,now+299999999) && count==6); // keys are spaced by guest time
    assert(!snow_type_tick(&t,NULL,now+=300000000) && count==6); // '~'
    assert(!snow_type_tick(&t,NULL,now+1999999999) && count==6);
    assert(!snow_type_tick(&t,NULL,now+=2000000000) && count==8 && log_usage[6]==4 && log_down[6]==1 && !log_down[7]);
    assert(!snow_type_tick(&t,NULL,now+=300000000) && count==12 && log_usage[8]==225 && log_usage[9]==52); // shifted quote
    assert(!snow_type_tick(&t,NULL,now+=300000000) && count==16 && log_usage[12]==225 && log_usage[13]==23); // capital T
    assert(!snow_type_tick(&t,NULL,now+=300000000) && count==20 && log_usage[16]==227 && log_usage[17]==20); // Command-Q
    assert(!snow_type_tick(&t,NULL,now+=300000000) && count==22 && log_usage[20]==40);
    assert(snow_type_tick(&t,NULL,now+=300000000) && count==22 && !snow_type_busy(&t)); // finished exactly once
    assert(!snow_type_tick(&t,NULL,now+=300000000));
    assert(snow_type_start(&t,"a"));
    // Command with a digit, and Escape.
    SnowType u={0};
    count=0;
    assert(!snow_type_valid("^-") && snow_type_start(&u,"\033^1"));
    assert(!snow_type_tick(&u,NULL,1) && count==2 && log_usage[0]==41 && log_down[0]==1 && !log_down[1]);
    assert(!snow_type_tick(&u,NULL,300000001) && count==6 && log_usage[2]==227 && log_usage[3]==30 && log_usage[5]==227);
    puts("PASS keyboard script: modifiers, shifted characters, guest-time spacing and one script at a time");
    return 0;
}
