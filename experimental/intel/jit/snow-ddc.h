/* SPDX-License-Identifier: GPL-2.0-or-later */
// The panel's EDID on its display data channel, as Apple's Radeon driver reads
// it: two open-drain wires (SCL and SDA) it drives by hand through a GPIO
// port. The slave is the usual 24C02 memory at address 0x50. It changes SDA
// only while SCL is low.
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { DDC_IDLE, DDC_ADDRESS, DDC_OFFSET, DDC_ACK, DDC_SEND, DDC_SENT };
typedef struct {
    uint8_t state, next, count, byte, offset;
    bool low;            // the slave holds SDA low
    bool scl_low, sda_low; // what the driver did last (zeroed: both released)
} SnowDDC;

static inline void snow_ddc_bit(SnowDDC *d, const uint8_t edid[128])
{
    d->low=!(edid[d->offset&127]&(0x80u>>d->count));
}

// The driver's wires after a write to the port: true is released (high).
static inline void snow_ddc_drive(SnowDDC *d, const uint8_t edid[128], bool scl, bool sda)
{
    bool was_scl=!d->scl_low, was_sda=!d->sda_low;
    d->scl_low=!scl;
    d->sda_low=!sda;
    if (scl && was_scl) {
        if (sda==was_sda || d->low) return;
        // SDA moved while SCL is high: start or stop.
        d->state=sda ? DDC_IDLE : DDC_ADDRESS;
        d->count=d->byte=0;
        return;
    }
    if (scl==was_scl) return;
    if (scl) {
        if (d->state==DDC_ADDRESS || d->state==DDC_OFFSET) {
            d->byte=(uint8_t)(d->byte<<1 | sda);
            d->count++;
        } else if (d->state==DDC_SENT && sda) d->state=DDC_IDLE; // no acknowledge: the last byte
        return;
    }
    switch (d->state) {
    case DDC_ADDRESS:
    case DDC_OFFSET:
        if (d->count!=8) break;
        if (d->state==DDC_OFFSET) d->offset=d->byte;
        else if (d->byte>>1!=0x50) { d->state=DDC_IDLE; break; }
        d->next=d->state==DDC_ADDRESS && (d->byte&1) ? DDC_SEND : DDC_OFFSET;
        d->state=DDC_ACK;
        d->low=true;
        break;
    case DDC_ACK:
        d->low=false;
        d->count=d->byte=0;
        d->state=d->next;
        if (d->state==DDC_SEND) snow_ddc_bit(d,edid);
        break;
    case DDC_SEND:
        if (++d->count<8) { snow_ddc_bit(d,edid); break; }
        d->low=false;
        d->state=DDC_SENT;
        d->offset++;
        break;
    case DDC_SENT:
        d->count=0;
        d->state=DDC_SEND;
        snow_ddc_bit(d,edid);
        break;
    }
}
