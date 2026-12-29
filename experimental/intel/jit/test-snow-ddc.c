/* SPDX-License-Identifier: GPL-2.0-or-later */
// The panel's EDID over a bit-banged I2C bus (snow-ddc.h).
#include "snow-ddc.h"
#include <assert.h>
#include <stdio.h>

static uint8_t edid[128];
static SnowDDC bus;
static bool clock_high=true, data_high=true;

static void wires(bool scl, bool sda) { clock_high=scl; data_high=sda; snow_ddc_drive(&bus,edid,scl,sda); }
static bool line(void) { return data_high && !bus.low; }
static void start(void) { wires(false,data_high); wires(false,true); wires(true,true); wires(true,false); wires(false,false); }
static void stop(void) { wires(false,false); wires(true,false); wires(true,true); }
static bool put(uint8_t v) // true: acknowledged
{
    for (int i=7;i>=0;i--) { wires(false,v>>i&1); wires(true,v>>i&1); wires(false,v>>i&1); }
    wires(false,true); wires(true,true);
    bool ack=!line();
    wires(false,true);
    return ack;
}
static uint8_t get(bool more)
{
    uint8_t v=0;
    wires(false,true);
    for (int i=0;i<8;i++) { wires(true,true); v=(uint8_t)(v<<1 | line()); wires(false,true); }
    wires(false,!more); wires(true,!more); wires(false,!more); wires(false,true);
    return v;
}

int main(void)
{
    for (unsigned i=0;i<128;i++) edid[i]=(uint8_t)(i*37+11);
    assert(line()); // nobody pulls an idle bus down
    start(); assert(!put(0x6e)); stop(); assert(line()); // another address
    for (unsigned from=0;from<128;from+=61) {
        start(); assert(put(0xa0)); assert(put((uint8_t)from));
        start(); assert(put(0xa1)); // repeated start, then read to the end
        for (unsigned i=from;i<128;i++) assert(get(i!=127)==edid[i]);
        stop(); assert(line());
    }
    // A transfer given up in the middle of a byte leaves the bus usable.
    start(); assert(put(0xa0)); assert(put(0)); start(); assert(put(0xa1));
    wires(true,true); wires(false,true); wires(true,true); wires(false,true);
    for (int i=0;i<9;i++) { wires(true,true); wires(false,true); }
    stop();
    start(); assert(put(0xa0)); assert(put(5)); start(); assert(put(0xa1)); assert(get(false)==edid[5]); stop();
    puts("PASS panel EDID over I2C: addresses, offset, repeated start, whole read, abandoned transfer");
    return 0;
}
