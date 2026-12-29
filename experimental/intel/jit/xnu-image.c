// SPDX-License-Identifier: GPL-2.0-or-later
#include "xnu-image.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned xnu_smp_ncpus = 1;
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
bool xnu_probe_media;
#endif

static uint32_t u32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uint64_t u64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void put32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, sizeof(v));
}

// Minimal ACPI 2.0 table set inside the reserved firmware region.
// The larger platform adds a PCI root and clock to the kernel-only configuration.
enum { RSDP = 0xe0000, RSDT = 0xe0100, XSDT = 0xe0200, MADT = 0xe0300,
       FADT = 0xe0400, FACS = 0xe0500, DSDT = 0xe0600, HPET = 0xe0900 };

static void checksum(uint8_t *p, unsigned size, unsigned at)
{
    unsigned sum = 0;
    for (unsigned i = 0; i < size; i++) sum += p[i];
    p[at] = -sum;
}

static void table(uint8_t *p, const char *signature, uint32_t length, uint8_t revision)
{
    memcpy(p, signature, 4);
    put32(p+4, length);
    p[8] = revision;
    memcpy(p+10, "PTOL  PTOLEMY ", 14);
    put32(p+24, 1);
    memcpy(p+28, "PTOL", 4);
    put32(p+32, 1);
    checksum(p, length, 9);
}

// The smallest SMBIOS 2.4 description a Mac works with: the firmware, the
// system, its memory, the end. AppleSMBIOS starts from it, and it has to exist:
// AppleACPIPlatform waits up to five seconds for that driver before it
// publishes each PCI device, so three devices without it cost 15 seconds of
// every boot, the disk controller's among them. The model is the one that
// driver made of the ACPI table names before there was an SMBIOS: programs
// and the guest's driver caches know the machine by it. No serial number,
// as before, and no board identifier.
//
// The memory has to be there as well: that driver publishes a list of modules
// from these records, and loginwindow, which shows About This Mac, crashes
// when the list exists without them, and the whole session with it.
enum { SMBIOS = 0xf0000, SMBIOS_TABLE = 0xf0100 };
static void smbios(uint8_t *ram, size_t ram_size)
{
    static const char bios_text[]="Ptolemy\0001.0\00001/01/2008\0"; // a second zero ends the strings
    static const char system_text[]="Ptolemy\0PTOLEMY0,1\0001.0\0";
    uint8_t *t=ram+SMBIOS_TABLE, *p=t;
    p[0]=0; p[1]=24; p[2]=0;            // BIOS information, handle 0
    p[4]=1; p[5]=2; p[8]=3;             // vendor, version, release date
    p[7]=0xf0;                          // starting segment 0xf000
    p[10]=8;                            // PCI is supported
    p[20]=1; p[22]=p[23]=0xff;          // no embedded controller
    memcpy(p+24,bios_text,sizeof bios_text);
    p+=24+sizeof bios_text;
    p[0]=1; p[1]=27; p[2]=1;            // system information, handle 1
    p[4]=1; p[5]=2; p[6]=3;             // manufacturer, product, version
    p[24]=6;                            // woken by the power switch
    memcpy(p+27,system_text,sizeof system_text);
    p+=27+sizeof system_text;
    unsigned mib=ram_size>=xnu_ram_bytes(4) ? 4096 : ram_size>=xnu_ram_bytes(2) ? 2048 :
                 ram_size>=xnu_ram_bytes(1) ? 1024 : (unsigned)(ram_size>>20);
    p[0]=16; p[1]=15; p[2]=2;           // memory array, handle 2
    p[4]=p[5]=p[6]=3;                   // on the board, system memory, no error correction
    put32(p+7,4u<<20);                  // at most 4 GiB, in KiB
    p[11]=0xfe; p[12]=0xff;             // no error record
    p[13]=2;                            // slots
    p+=17;
    for (unsigned slot=0;slot<2;slot++) {
        static const char text[]="DIMM0\0BANK 0\0Ptolemy\0None\0";
        p[0]=17; p[1]=27; p[2]=(uint8_t)(3+slot); // memory device, handles 3 and 4
        p[4]=2;                         // in array 2
        p[6]=0xfe; p[7]=0xff;
        p[8]=p[10]=64;                  // bits, total and data
        p[12]=(uint8_t)(mib/2); p[13]=(uint8_t)(mib/2>>8);
        p[14]=13;                       // SO-DIMM
        p[16]=1; p[17]=2;               // slot, bank
        p[18]=19; p[19]=128;            // DDR2, synchronous
        p[21]=667&255; p[22]=667>>8;    // MHz
        p[23]=3; p[24]=p[25]=p[26]=4;   // maker; serial, asset and part number
        memcpy(p+27,text,sizeof text);
        p[27+4]=p[27+11]=(uint8_t)('0'+slot);
        p+=27+sizeof text;
    }
    p[0]=131; p[1]=6; p[2]=5;           // Apple: the processor's name, handle 5
    p[4]=1; p[5]=3;                     // Intel Core 2 Duo, as CPUID says
    p+=8;
    p[0]=127; p[1]=4; p[2]=6;           // end of table, handle 6
    p+=6;
    uint8_t *e=ram+SMBIOS;
    memcpy(e,"_SM_",4);
    e[5]=31; e[6]=2; e[7]=4;
    e[8]=64;                            // no record is larger
    memcpy(e+16,"_DMI_",5);
    e[22]=(uint8_t)(p-t); e[23]=(uint8_t)((p-t)>>8);
    put32(e+24,SMBIOS_TABLE);
    e[28]=7;                            // records
    e[30]=0x24;
    checksum(e+16,15,5);
    checksum(e,31,4);
}

static void acpi(uint8_t *ram, bool desktop)
{
    uint8_t *p = ram + RSDP;
    memcpy(p, "RSD PTR ", 8);
    memcpy(p+9, "PTOL  ", 6);
    p[15] = 2;
    put32(p+16, RSDT);
    put32(p+20, 36);
    put32(p+24, XSDT);
    checksum(p, 20, 8);
    checksum(p, 36, 32);
    put32(ram+RSDT+36, FADT);
    put32(ram+RSDT+40, MADT);
    put32(ram+RSDT+44, HPET);
    table(ram+RSDT, "RSDT", 48, 1);
    put32(ram+XSDT+36, FADT);
    put32(ram+XSDT+44, MADT);
    put32(ram+XSDT+52, HPET);
    table(ram+XSDT, "XSDT", 60, 1);

    p = ram + HPET;
    put32(p+36, PT_HPET_ID);
    p[41] = 64;
    put32(p+44, 0xfed00000);
    p[53] = 128;
    table(p, "HPET", 56, 1);

    p = ram + MADT;
    put32(p+36, 0xfee00000);
    put32(p+40, 1);
    unsigned mpos = 44;
    unsigned ncpu = xnu_smp_ncpus > 1 ? (xnu_smp_ncpus > X86_MAX_VCPUS ? X86_MAX_VCPUS : xnu_smp_ncpus) : 1;
    for (unsigned c = 0; c < ncpu; c++) {
        const uint8_t lapic[8] = { 0, 8, (uint8_t)c, (uint8_t)c, 1, 0, 0, 0 };
        memcpy(p + mpos, lapic, sizeof lapic);
        mpos += sizeof lapic;
    }
    const uint8_t controllers[] = {
        1,12,1,0,0,0,0xc0,0xfe,0,0,0,0, // IOAPIC 1, GSI base 0
        2,10,0,0,2,0,0,0,0,0 // ISA IRQ 0 is wired to IOAPIC pin 2
    };
    memcpy(p + mpos, controllers, sizeof(controllers));
    mpos += sizeof(controllers);
    table(p, "APIC", mpos, 1);

    p = ram + FADT;
    put32(p+36, FACS);
    put32(p+40, DSDT);
    p[46] = 9; // SCI
    put32(p+56, 0x400); // PM1a event
    put32(p+64, 0x404); // PM1a control
    put32(p+76, 0x408); // PM timer
    p[88] = 4;
    p[89] = 2;
    p[91] = 4;
    // ACPI 2.0 layout so the guest can restart: its platform driver only
    // resets through the FADT reset register (I/O port 0xcf9, value 6).
    // Without one PEHaltRestart returns and the kernel spins forever.
    put32(p+112, 1u << 10); // RESET_REG_SUP
    static const uint8_t reset_reg[12] = { 1, 8, 0, 0, 0xf9, 0x0c };
    memcpy(p+116, reset_reg, sizeof reset_reg);
    p[128] = 6;
    put32(p+140, DSDT); // X_DSDT
    static const uint8_t pm1_event[12] = { 1, 32, 0, 0, 0x00, 0x04 };
    static const uint8_t pm1_control[12] = { 1, 16, 0, 0, 0x04, 0x04 };
    static const uint8_t pm_timer[12] = { 1, 32, 0, 0, 0x08, 0x04 };
    memcpy(p+148, pm1_event, sizeof pm1_event);
    memcpy(p+172, pm1_control, sizeof pm1_control);
    memcpy(p+208, pm_timer, sizeof pm_timer);
    table(p, "FACP", 244, 3);
    memcpy(ram+FACS, "FACS", 4);
    put32(ram+FACS+4, 64);
    _Static_assert(FACS == X86_FACS, "the CPU lets the OS write the FACS at this address");
    // One scope per processor keeps both AML package lengths single-byte.
    // Name (_CST, Package () { 1, Package () { Register (FFixedHW,0,0,0),
    // 1, 1, 0 } }). Only C1 (HLT) is implemented. No MWAIT or C2/C3 ports.
    static const uint8_t cst[] = {
        0x08,'_','C','S','T',0x12,30,2,1,0x12,26,4,
        0x11,20,0x0a,17,0x82,12,0,0x7f,0,0,0,0,0,0,0,0,0,0,0,0x79,0,
        1,1,0
    };
    _Static_assert(sizeof cst == 36, "check _CST AML package lengths");
    uint8_t pr_aml[(20 + sizeof cst) * X86_MAX_VCPUS];
    unsigned pr_len = 0;
    for (unsigned c = 0; c < ncpu; c++) {
        const uint8_t proc[] = {
            0x10, 19 + sizeof cst, '\\','_','P','R','_',
            0x5b, 0x83, 11 + sizeof cst, 'C', 'P', 'U', (uint8_t)('0' + c), (uint8_t)c, 0, 0, 0, 0, 0
        };
        memcpy(pr_aml + pr_len, proc, sizeof proc);
        pr_len += sizeof proc;
        memcpy(pr_aml + pr_len, cst, sizeof cst);
        pr_len += sizeof cst;
    }
    const uint8_t hpet_aml[] = {
        // Scope (_SB) { Device (HPET) { _HID = PNP0103, _CRS = ... } }
        0x10,55,0x5c,'_','S','B','_',0x5b,0x82,47,'H','P','E','T',
        0x08,'_','H','I','D',0x0c,0x41,0xd0,0x01,0x03,
        0x08,'_','C','R','S',0x11,26,0x0a,23,
        0x22,1,0, 0x22,0,1, 0x22,0,8, // Separate IRQ resources 0, 8, 11
        0x86,9,0,1,0,0,0xd0,0xfe,0,4,0,0,0x79,0
    };
    unsigned aml_len = pr_len + sizeof(hpet_aml);
    memcpy(ram+DSDT+36, pr_aml, pr_len);
    memcpy(ram+DSDT+36+pr_len, hpet_aml, sizeof(hpet_aml));
    // Scope (_SB) { Device (PCI0) { _HID = PNP0A03, bus 0,
    // IO 1000..ffff, PCI memory through febfffff, SATA at 05.0,
    // _PRT maps USB on slot 4 to GSI 18 and SATA on slot 5 to GSI 19. } }
    static const uint8_t pci[] = {
#ifdef PT_XNU_OPTICS
        // One additional 12-byte _PRT entry for slot 3, INTA to GSI 17.
        0x10,0x4f,0x0c,0x5c,0x5f,0x53,0x42,0x5f,0x5b,0x82,0x46,0x0c,
#else
        0x10,0x43,0x0c,0x5c,0x5f,0x53,0x42,0x5f,0x5b,0x82,0x4a,0x0b,
#endif
        0x50,0x43,0x49,0x30,0x08,0x5f,0x48,0x49,0x44,0x0c,0x41,0xd0,
        0x0a,0x03,0x08,0x5f,0x41,0x44,0x52,0x00,0x08,0x5f,0x42,0x42,
        0x4e,0x00,0x08,0x5f,0x55,0x49,0x44,0x00,0x08,0x5f,0x43,0x52,
        0x53,0x11,0x3f,0x0a,0x3c,0x88,0x0d,0x00,0x02,0x0c,0x00,0x00,
        0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x88,0x0d,0x00,
        0x01,0x0c,0x03,0x00,0x00,0x00,0x10,0xff,0xff,0x00,0x00,0x00,
        0xf0,0x87,0x17,0x00,0x00,0x0c,0x01,0x00,0x00,0x00,0x00,0x00,
#ifdef PT_XNU_PRIMARY
        // The Radeon lives in the PCI window. Do not advertise the RAM
        // between 1 and 2 GiB as available for PCI BAR assignments.
        0x00,0x00,0x80,0xff,0xff,0xbf,0xfe,0x00,0x00,0x00,0x00,0x00,0x00,0xc0,0x7e,
#else
        // The diagnostic firmware display at 02.0 has a BAR at 1 GiB.
        0x00,0x00,0x40,0xff,0xff,0xbf,0xfe,0x00,0x00,0x00,0x00,0x00,0x00,0xc0,0xbe,
#endif
        0x79,0x00,0x08,0x5f,0x50,0x52,0x54,0x12,
#ifdef PT_XNU_OPTICS
        0x26,0x03,0x12,0x0b,0x04,0x0c,0xff,0xff,0x03,0x00,0x00,0x00,0x0a,0x11,
#else
        0x1a,0x02,
#endif
        0x12,0x0b,0x04,0x0c,0xff,0xff,0x04,0x00,0x00,0x00,0x0a,0x12,
        0x12,0x0b,0x04,0x0c,0xff,0xff,0x05,0x00,0x00,0x00,0x0a,
        0x13,0x5b,0x82,0x0f,0x53,0x41,0x54,0x41,0x08,0x5f,0x41,0x44,
        0x52,0x0c,0x00,0x00,0x05,0x00,
        0x5b,0x82,15,'U','S','B','0',0x08,'_','A','D','R',0x0c,0,0,4,0,
        0x5b,0x82,15,'G','F','X','0',0x08,'_','A','D','R',0x0c,0,0,
#ifdef PT_XNU_PRIMARY
        3,0,
#else
        2,0,
#endif
    };
    // Name (_S5, Package () { 5, 5, 0, 0 }). PM1a sleep type 5 powers off.
    // Name (_S3, Package () { 1, 1, 0, 0 }). Sleep type 1 is suspend to RAM:
    // XNU sleeps on Energy Saver's timer whether or not the state exists,
    // and stores its waking vector only when it does.
    static const uint8_t poweroff[] = {
        0x08,'_','S','5','_',0x12,8,4,0x0a,5,0x0a,5,0,0,
        0x08,'_','S','3','_',0x12,8,4,0x0a,1,0x0a,1,0,0
    };
    // RTC0 supplies the calendar service required by IOKitInitializeTime.
    static const uint8_t rtc[] = {
        0x10,45,0x5c,'_','S','B','_',0x5b,0x82,37,'R','T','C','0',
        0x08,'_','H','I','D',0x0c,0x41,0xd0,0x0b,0x00,
        0x08,'_','C','R','S',0x11,16,0x0a,13,
        0x47,1,0x70,0,0x70,0,1,4, 0x22,0,1, 0x79,0
    };
    _Static_assert(36 + sizeof pr_aml + sizeof hpet_aml + sizeof pci + sizeof rtc +
                   sizeof poweroff <= HPET-DSDT, "DSDT overlaps HPET");
    if (desktop) {
        memcpy(ram+DSDT+36+aml_len, pci, sizeof(pci));
        memcpy(ram+DSDT+36+aml_len+sizeof(pci), rtc, sizeof(rtc));
        memcpy(ram+DSDT+36+aml_len+sizeof(pci)+sizeof(rtc),poweroff,sizeof(poweroff));
    }
    table(ram+DSDT, "DSDT", 36+aml_len+(desktop ? sizeof(pci)+sizeof(rtc)+sizeof(poweroff) : 0), 2);
}

bool xnu_attach_smc(X86Memory *mem, X86System *cpu, X86SMC *smc)
{
    static const uint8_t device[] = {
        0x10,49,0x5c,'_','S','B','_',0x5b,0x82,41,'S','M','C','_',
        0x08,'_','H','I','D',0x0d,'A','P','P','0','0','0','1',0,
        0x08,'_','C','R','S',0x11,16,0x0a,13,
        0x47,1,0,3,0,3,1,32, 0x22,0x40,0, 0x79,0
    };
    if (!mem || !mem->ram || mem->size<XNU_DESKTOP_RAM || !cpu || cpu->smc ||
        !smc || !smc->local) return false;
    uint8_t *p=mem->ram+DSDT;
    uint32_t length=u32(p+4);
    if (length<36 || length>HPET-DSDT-sizeof(device)) return false;
    memcpy(p+length,device,sizeof(device));
    put32(p+4,length+sizeof(device));
    p[9]=0;
    checksum(p,length+sizeof(device),9);
    cpu->smc=smc;
    return true;
}

#ifdef PT_XNU_OPTICS
#ifdef PT_XNU_PRIMARY
const PtPanelMode *xnu_panel=pt_panels;
bool xnu_select_panel(const char *mode)
{
    if (!mode || !*mode) mode="1600x900";
    for (unsigned i=0;i<sizeof pt_panels/sizeof *pt_panels;i++) {
        char label[32];
        snprintf(label,sizeof label,"%ux%u",pt_panels[i].width,pt_panels[i].height);
        if (!strcmp(mode,label)) {
            xnu_panel=&pt_panels[i];
            return true;
        }
    }
    return false;
}
#define PT_RV_BOOT
#define PT_WIDTH XNU_FB_WIDTH
#define PT_HEIGHT XNU_FB_HEIGHT
#include "../optics/rv-panel.h"
const uint8_t *xnu_panel_edid(void)
{
    selectPanel();
    return panel;
}
#endif
#include "../optics/rv-properties.h"
#endif

// A flattened Apple device tree. Fixed properties fit in one reserved page.
static uint8_t *property(uint8_t *at, const char *name, const void *value, unsigned len)
{
    memcpy(at, name, strlen(name));
    put32(at + 32, len);
    memcpy(at + 36, value, len);
    return at + 36 + ((len + 3) & ~3u);
}

static uint8_t *node(uint8_t *p, const char *name, unsigned extra, unsigned children)
{
    put32(p, extra + 1);
    put32(p + 4, children);
    return property(p + 8, "name", name, strlen(name) + 1);
}

const char *xnu_root_match;

#ifdef PT_SNOW_EFI
#include "snow-efi-layout.h"
#include "snow-efi.inc"
_Static_assert(X86_EFI_BASE==XNU_BASE && sizeof efi_code<=4096 && sizeof efi_code>0,
               "EFI runtime layout");
_Static_assert(offset_efi_reset<sizeof efi_code && offset_efi_unsupported<sizeof efi_code &&
               offset_efi_get<sizeof efi_code && offset_efi_next<sizeof efi_code &&
               offset_efi_set<sizeof efi_code, "EFI service entry outside text");

// EFI 1.10. XNU checks both header CRCs with the checksum field zeroed.
static void efi_header(uint8_t *p, const char *signature, unsigned length)
{
    memcpy(p,signature,8);
    put32(p+8,0x1000a);
    put32(p+12,length);
    uint32_t crc=UINT32_MAX;
    for (unsigned i=0; i<length; i++) {
        crc ^= p[i];
        for (unsigned j=0; j<8; j++) crc=(crc>>1)^((crc&1)?0xedb88320:0);
    }
    put32(p+16,~crc);
}

static void put64(uint8_t *p, uint64_t v) { memcpy(p,&v,8); }

static void efi_runtime(uint8_t *ram, uint8_t *args, uint8_t *map)
{
    // Split the reserved range between boot_args and 1 MiB. XNU maps
    // runtime data RW and code RX through separate EFI descriptors.
    put32(map+104,(X86_EFI_DATA-XNU_ARGS)>>12);
    for (unsigned i=0;i<2;i++) {
        uint8_t *e=map+120+40*i;
        unsigned addr=i ? X86_EFI_CODE : X86_EFI_DATA;
        put32(e,i ? 5 : 6);
        put32(e+8,addr);
        put64(e+16,XNU_BASE+addr);
        put32(e+24,i ? 1 : (X86_EFI_CODE-X86_EFI_DATA)>>12);
        put64(e+32,UINT64_C(0x8000000000000008));
    }
    put32(map+200,8);
    put32(map+208,X86_EFI_END);
    put32(map+224,(0x100000-X86_EFI_END)>>12);
    put32(args+0x43c,X86_EFI_DATA>>12);
    put32(args+0x440,(X86_EFI_END-X86_EFI_DATA)>>12);
    put32(args+0x444,X86_EFI_DATA);
    args[0x448]=64;
    put64(args+0x458,(XNU_BASE+X86_EFI_DATA)>>12);

    uint8_t *st=ram+X86_EFI_DATA,*rt=st+128;
    put64(st+88,XNU_BASE+X86_EFI_DATA+128);
    efi_header(st,"IBI SYST",120);
    memcpy(ram+X86_EFI_CODE,efi_code,sizeof efi_code);
    const unsigned entries[11]={
        offset_efi_unsupported,offset_efi_unsupported,offset_efi_unsupported,
        offset_efi_unsupported,offset_efi_unsupported,offset_efi_unsupported,
        offset_efi_get,offset_efi_next,offset_efi_set,offset_efi_unsupported,offset_efi_reset
    };
    for (unsigned i=0;i<11;i++) put64(rt+24+i*8,XNU_BASE+X86_EFI_CODE+entries[i]);
    efi_header(rt,"RUNTSERV",112);
}
#endif

static void boot_tables(uint8_t *ram, uint8_t *args, uint32_t archive, uint32_t length, size_t ram_size, const uint8_t *root_guid)
{
    enum { MAP = XNU_ARGS + 4096, TREE = MAP + 4096 };
    // XNU reclaims its first usable region as low memory. Describe
    // conventional low RAM separately, reserving page zero, boot_args,
    // the tree, the map, and the legacy video/firmware hole.
    uint8_t *map = ram + MAP;
    put32(map + 24, 1);
    put32(map + 40, 7);
    put32(map + 48, 0x1000);
    put32(map + 64, (XNU_ARGS >> 12) - 1);
    put32(map + 72, 8);
    put32(map + 88, XNU_ARGS);
    put32(map + 104, (0x100000 - XNU_ARGS) >> 12);
    put32(map + 120, 7);
    put32(map + 128, 0x100000);
    bool display = ram_size >= XNU_DESKTOP_RAM;
    put32(map + 144, ((display ? X86_VIDEO_BASE : ram_size) >> 12) - 256);
    unsigned entries = 4;
    if (display) {
        // EFI memory-mapped IO. The guest page allocator must never reclaim scanout.
        put32(map + 160, 11);
#ifdef PT_XNU_PRIMARY
        const uint32_t screen=0x80008000;
#else
        const uint32_t screen=X86_VIDEO_BASE;
#endif
        put32(map + 168, screen);
        put32(map + 184, X86_VIDEO_SIZE >> 12);
        put32(map + 192, 1);
        entries = 5;
        // More than 1 GiB: conventional memory continues after the display
        // copy up to the device window, and again from 4 GiB.
        uint64_t low = ram_size < X86_DEVICE_BASE ? ram_size : X86_DEVICE_BASE;
        uint64_t more[2][2] = { { XNU_DESKTOP_RAM, low }, { X86_DEVICE_END, ram_size } };
        for (unsigned i = 0; i < 2; i++) {
            if (more[i][1] <= more[i][0]) continue;
            uint8_t *e = map + 40 * entries++;
            put32(e, 7);
            put32(e + 8, (uint32_t)more[i][0]);
            put32(e + 12, (uint32_t)(more[i][0] >> 32));
            put32(e + 24, (uint32_t)((more[i][1] - more[i][0]) >> 12));
            put32(e + 32, 8);
        }
        put32(args + 0x414, screen);
        put32(args + 0x418, 0); // Verbose text console until a graphics driver takes over.
        put32(args + 0x41c, XNU_FB_WIDTH*4);
        put32(args + 0x420, XNU_FB_WIDTH);
        put32(args + 0x424, XNU_FB_HEIGHT);
        put32(args + 0x428, 32);
    }
    put32(map + 152, 8);
    bool runtime=false;
#ifdef PT_SNOW_EFI
    // The installed system's GPT partition UUID is stable across restarts
    // and CPU/display changes. Keep legacy boots on the original path.
    runtime=display && root_guid;
    if (runtime) {
        memmove(map+240,map+120,(entries-3)*40);
        memset(map+120,0,120);
        entries+=3;
        efi_runtime(ram,args,map);
    }
#endif
    put32(args + 0x404, MAP);
    put32(args + 0x408, 40 * entries);
    put32(args + 0x40c, 40);
    put32(args + 0x410, 1);
    uint8_t *tree = ram + TREE;
    uint8_t *p = node(tree, "ACPI", 2, runtime ? 2 : 3);
    p = property(p, "model", "MacPro3,1", sizeof("MacPro3,1"));
    p = property(p, "compatible", "MacPro3,1\0ACPI", sizeof("MacPro3,1\0ACPI"));
    p = node(p, "chosen", root_guid || xnu_root_match ? 2 : 1, 1);
    if (xnu_root_match) {
        p=property(p,"root-matching",xnu_root_match,strlen(xnu_root_match)+1);
    } else if (root_guid) {
        // A second AHCI port can win or lose the enumeration race. XNU
        // accepts an IOMedia match dictionary from the EFI chosen node.
        char uuid[37],matching[224];
        static const char hex[]="0123456789ABCDEF";
        unsigned n=0;
        for (unsigned i=0;i<16;i++) {
            if (i==4 || i==6 || i==8 || i==10) uuid[n++]='-';
            uuid[n++]=hex[root_guid[i]>>4];
            uuid[n++]=hex[root_guid[i]&15];
        }
        uuid[n]=0;
        snprintf(matching,sizeof matching,
            "<dict><key>IOProviderClass</key><string>IOMedia</string>"
            "<key>IOPropertyMatch</key><dict><key>UUID</key><string>%s</string></dict></dict>",uuid);
        p=property(p,"root-matching",matching,strlen(matching)+1);
    }
    p = property(p, "boot-args", args + 4, strlen((char *)args + 4) + 1);
    p = node(p, "memory-map", length != 0, 0);
    if (length) {
        uint32_t range[2] = { archive, length };
        p = property(p, "DriversPackage-0", range, sizeof(range));
    }
#ifdef PT_XNU_OPTICS
    unsigned char props[1536];
    p = node(p, "efi", 2, 2);
    p = property(p, "device-properties", props, rv_properties(props));
#else
    p = node(p, "efi", 1, 2);
#endif
    p = property(p, "firmware-abi", "EFI64", sizeof("EFI64"));
    p = node(p, "platform", runtime ? 2 : 1, 0);
    if (runtime) p = property(p,"system-id",root_guid,16);
    uint64_t fsb = 100000000;
    p = property(p, "FSBFrequency", &fsb, sizeof(fsb));
    p = node(p, "configuration-table", 0, 2);
    p = node(p, "8868E871-E4F1-11D3-BC22-0080C73C8881", 1, 0);
    uint64_t rsdp = RSDP;
    p = property(p, "table", &rsdp, sizeof(rsdp));
    p = node(p, "EB9D2D31-2D88-11D3-9A16-0090273FC14D", 1, 0);
    uint64_t eps = SMBIOS;
    p = property(p, "table", &eps, sizeof(eps));
    // AppleEFINVRAM must create /options itself to register and publish
    // the hardware UUID. With no runtime, create it here for IODTNVRAM.
    // Both stores last one session. The Installer ends by naming the new
    // system as the startup disk here and reports "Install Failed" when it
    // cannot, although every file is in place.
    if (!runtime) p = node(p, "options", 0, 0);
    acpi(ram, ram_size >= XNU_DESKTOP_RAM);
    smbios(ram,ram_size);
    put32(args + 0x42c, TREE);
    put32(args + 0x430, p - tree);
}

enum { CPU_X64 = 0x01000007, MAX_SEGMENTS = 64 };
typedef struct {
    uint64_t address, size, offset, bytes;
    bool executable;
} Segment;

static bool select_slice(const uint8_t **data, size_t *bytes)
{
    const uint8_t *image = *data;
    size_t length = *bytes;
    if (!image || length < 8) return false;
    if (u32(image) == 0xbebafeca) {
        uint32_t count = __builtin_bswap32(u32(image + 4));
        if (count > (length - 8) / 20) return false;
        const uint8_t *slice = NULL;
        for (unsigned i = 0; i < count; i++) {
            const uint8_t *p = image + 8 + 20ull * i;
            if (__builtin_bswap32(u32(p)) == CPU_X64) {
                if (slice) return false;
                slice = p;
            }
        }
        if (!slice) return false;
        uint32_t off = __builtin_bswap32(u32(slice + 8));
        uint32_t len = __builtin_bswap32(u32(slice + 12));
        if (off < 8 + 20ull * count || off > length || len > length - off) return false;
        *data = image + off;
        *bytes = len;
    }
    return true;
}

void xnu_clear_ram(X86Memory *mem)
{
    memset(mem->ram,0,mem->size<X86_DEVICE_BASE ? mem->size : X86_DEVICE_BASE);
    if (mem->size>X86_DEVICE_END)
        memset(mem->ram+X86_DEVICE_END,0,mem->size-X86_DEVICE_END);
}

bool xnu_load_root(const uint8_t *image, size_t length, const uint8_t *drivers,
              size_t driver_bytes, X86Memory *mem, X86System *cpu,
              XnuSymbol *symbols, const uint8_t *root_guid)
{
    if (!image || !mem || !mem->ram || (mem->size != XNU_RAM && !xnu_ram_valid(mem->size)) || !cpu || length < 8)
        return false;
    if (!select_slice(&image, &length)) return false;
    if (length < 32 || u32(image) != 0xfeedfacf || u32(image + 4) != CPU_X64 ||
        u32(image + 12) != 2 || u32(image + 20) > length - 32) return false;
    unsigned commands = u32(image + 16), count = 0;
    size_t pos = 32, end = 32ull + u32(image + 20);
    const uint8_t *sym = NULL;
    Segment segments[MAX_SEGMENTS];
    uint64_t entry = 0, low = XNU_RAM, high = 0;
    for (unsigned i = 0; i < commands; i++) {
        if (end - pos < 8) return false;
        const uint8_t *p = image + pos;
        unsigned cmd = u32(p), size = u32(p + 4);
        if (size < 8 || size > end - pos || (size & 7)) return false;
        pos += size;
        if (cmd == 2) { // LC_SYMTAB
            if (sym || size != 24) return false;
            sym = p;
            uint32_t so = u32(p + 8), st = u32(p + 16);
            if (so > length || u32(p + 12) > (length - so) / 16 ||
                st > length || u32(p + 20) > length - st) return false;
        } else if (cmd == 5) { // LC_UNIXTHREAD, x86_THREAD_STATE64
            if (entry || size != 184 || u32(p + 8) != 4 || u32(p + 12) != 42)
                return false;
            entry = u64(p + 16 + 16 * 8);
            if (entry < XNU_BASE) return false;
        } else if (cmd == 0x19) { // LC_SEGMENT_64
            if (size < 72 || u32(p + 64) > (size - 72) / 80) return false;
            Segment s = { u64(p + 24) - XNU_BASE, u64(p + 32),
                          u64(p + 40), u64(p + 48), (u32(p + 60) & 4) != 0 };
            if (s.offset > length || s.bytes > length - s.offset) return false;
            // __CTF has file data but occupies no virtual memory.
            if (!s.size && (!s.bytes || !memcmp(p + 8, "__CTF", 6))) continue;
            if (count == MAX_SEGMENTS || s.address < 0x100000 || s.address >= XNU_RAM ||
                s.size > XNU_RAM - s.address || s.bytes > s.size) return false;
            for (unsigned j = 0; j < count; j++)
                if (s.address < segments[j].address + segments[j].size &&
                    segments[j].address < s.address + s.size) return false;
            if (s.address < low) low = s.address;
            if (s.address + s.size > high) high = s.address + s.size;
            segments[count++] = s;
        }
    }
    if (pos != end || !entry) return false;
    entry -= XNU_BASE;
    bool valid = false;
    for (unsigned i = 0; i < count; i++)
        valid |= segments[i].executable && entry >= segments[i].address &&
                 entry - segments[i].address < segments[i].bytes;
    if (!valid) return false;

    uint64_t archive = (high + 4095) & ~UINT64_C(4095);
    if (drivers || driver_bytes) {
        if (!select_slice(&drivers, &driver_bytes) || driver_bytes < 44 ||
            driver_bytes > XNU_RAM - archive || memcmp(drivers, "MKXTMOSX", 8) ||
            __builtin_bswap32(u32(drivers + 8)) != driver_bytes ||
            __builtin_bswap32(u32(drivers + 24)) != CPU_X64) return false;
        high = (archive + driver_bytes + 4095) & ~UINT64_C(4095);
    }
    for (XnuSymbol *q = symbols; q && q->name; q++) q->address = 0;
    if (symbols && sym) {
        const uint8_t *item = image + u32(sym + 8);
        const uint8_t *names = image + u32(sym + 16);
        size_t bytes = u32(sym + 20);
        for (unsigned i = 0; i < u32(sym + 12); ++i, item += 16) {
            uint32_t index = u32(item);
            if (index >= bytes || (item[4] & 0xee) != 0x0e) continue;
            for (XnuSymbol *q = symbols; q->name; q++) {
                size_t len = strlen(q->name) + 1;
                if (len <= bytes - index && !memcmp(names + index, q->name, len))
                    q->address = u64(item + 8);
            }
        }
    }

    xnu_clear_ram(mem);
    for (unsigned i = 0; i < count; i++)
        memcpy(mem->ram + segments[i].address, image + segments[i].offset, segments[i].bytes);
    uint8_t *args = mem->ram + XNU_ARGS;
    // Minimal v1 boot_args for a kernel-only handoff.
    put32(args, 0x00010006);
    const char *options = mem->size >= XNU_DESKTOP_RAM ? "-v rd=disk0s2" : "-v";
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
    // Legacy fallback when there is no usable GPT partition identifier.
    if (xnu_probe_media) options="-v rd=disk1s2";
#endif
    if (root_guid || xnu_root_match) options="-v";
#ifdef PT_SNOW_BRIDGE
    // Retail desktop boots use XNU's graphics console. Leave the root
    // device argument intact when there is no GPT UUID to select it.
    const char *verbose=getenv("PT_XNU_VERBOSE");
    bool graphical=mem->size>=XNU_DESKTOP_RAM && verbose && !strcmp(verbose,"0");
    if (graphical) options+=options[2]==' ' ? 3 : 2;
#endif
    memcpy(args + 4, options, strlen(options)+1);
    put32(args + 0x434, low);
    put32(args + 0x438, high - low);
    if (driver_bytes) memcpy(mem->ram + archive, drivers, driver_bytes);
    boot_tables(mem->ram, args, archive, driver_bytes, mem->size, root_guid);
#ifdef PT_SNOW_BRIDGE
    if (graphical) put32(args+0x418,1);
#endif
    mem->cr3 = 0;
    *cpu = (X86System){ .frame = { .rip = entry, .gpr = {XNU_ARGS}, .rflags = 2 },
                        .cr0 = 0x11, .mxcsr = 0x1f80, .dfr = UINT32_MAX, .svr = 0xff };
    for (unsigned i = 0; i < 3; i++) cpu->hpet_match[i] = UINT64_MAX;
    cpu->io_id = 1u << 24;
    for (unsigned i = 0; i < 48; i += 2) cpu->routes[i] = 1u << 16;
    for (unsigned i = 0; i < 6; ++i)
        cpu->lvt[i] = 1u << 16;
    return true;
}
