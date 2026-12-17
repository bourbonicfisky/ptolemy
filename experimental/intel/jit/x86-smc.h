// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Guest-only SMC port protocol. No connection to the host controller.
// The caller owns the optional local test material for this boot.
typedef struct {
    const uint8_t *local;
    uint8_t name[4], response[6], command, status, error, notifications;
    unsigned received, position, length, requests;
    const uint8_t *data;
} X86SMC;

static inline void smc_request(X86SMC *s)
{
    static const uint8_t rev[] = {1,0x30,0x0f,0,0,3};
    static const uint8_t one[] = {1}, zero[] = {0}, count[] = {0,0,0,9};
    struct Item { const char *key, *type; const uint8_t *bytes; unsigned size; };
    const struct Item keys[] = {
        {"#KEY","ui32",count,4}, {"REV ","{rev",rev,6}, {"MSSP","flag",zero,1},
        {"NATJ","ui8 ",zero,1}, {"MSSD","ui8 ",one,1}, {"BEMB","flag",one,1},
        {"OSK0","ch8*",s->local,32}, {"OSK1","ch8*",s->local+32,32},
        {"NTOK","ui8 ",&s->notifications,1}
    };
    ++s->requests;
    s->position=0;
    s->data=NULL;
    for (unsigned i=0;i<sizeof(keys)/sizeof(*keys);i++) {
        const struct Item *item=keys+i;
        if (s->command==0x12) {
            if (s->name[0] || s->name[1] || s->name[2] || s->name[3]!=i) continue;
            s->data=(const uint8_t *)item->key;
            s->length=4;
        } else {
            if (memcmp(item->key,s->name,4)) continue;
            if (s->command==0x13) {
                s->response[0]=item->size;
                memcpy(s->response+1,item->type,4);
                s->response[5]=item->bytes==&s->notifications ? 0xc0 : 0x80;
                s->data=s->response;
                s->length=6;
            } else {
                s->data=item->bytes;
                if (s->length>item->size) s->length=item->size;
            }
        }
        break;
    }
    s->error=s->data ? 0 : 0x84;
    s->status=s->data && s->length ? 5 : 0;
}

static inline void smc_port(X86SMC *s, unsigned port, bool out, uint64_t *value)
{
    if (!out) {
        *value=0;
        if (port==0x304) *value=s->status;
        else if (port==0x31e) *value=s->error;
        else if (port==0x300 && s->status==5 && s->position<s->length) {
            *value=s->data[s->position++];
            s->status=s->position==s->length ? 0 : 5;
        }
    } else if (port==0x304) {
        s->command=*value;
        s->data=NULL;
        s->received=s->position=s->length=0;
        s->error=0;
        s->status=4;
    } else if (port==0x300 && (s->status==4 || s->status==12)) {
        if (s->received<4) {
            s->name[s->received++]=*value;
            s->status=12;
            if (s->received==4 && (s->command==0x12 || s->command==0x13)) smc_request(s);
        } else if (s->command==0x10) {
            s->length=*value;
            smc_request(s);
        } else if (s->command==0x11 && !memcmp(s->name,"NTOK",4) &&
                   (s->received==5 || *value==1)) {
            // The guest may enable controller notifications. There are
            // no external power or temperature changes on this board.
            if (s->received==4) {
                s->received=5;
                s->status=12;
            } else {
                ++s->requests;
                s->notifications=*value;
                s->status=0;
            }
        } else {
            s->status=0;
            s->error=0x85; // Unsupported or read-only key.
        }
    }
}
