// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// A disposable FAT16 disk on port 1. No host files are writable by the guest.
// 16,384 sectors, 1 reserved, two 64-sector FATs, 512 directory entries.
// One long-name entry (up to 13 UTF-16 units) and its short entry.
static void tools_entry(uint8_t *lfn,const char *name,const char *alias,uint8_t attr,uint16_t cluster,uint32_t length)
{
    static const uint8_t offsets[]={1,3,5,7,9,14,16,18,20,22,24,28,30};
    uint8_t *entry=lfn+32;
    memcpy(entry,alias,11);
    entry[11]=attr;
    lfn[0]=0x41; lfn[11]=15;
    for (unsigned i=0;i<11;i++)
        lfn[13]=((lfn[13]>>1)|(lfn[13]<<7))+entry[i];
    size_t n=strlen(name);
    for (unsigned i=0;i<13;i++) {
        if (i<n) lfn[offsets[i]]=name[i];
        else if (i>n) lfn[offsets[i]]=lfn[offsets[i]+1]=0xff;
    }
    memcpy(entry+26,&cluster,2);
    memcpy(entry+28,&length,4);
}
static uint8_t *probe_volume(const char *path,bool tools)
{
    uint8_t *d=calloc(16384,512);
    if (!d) return NULL;
    FILE *file=fopen(path,"rb");
    if (!file) { free(d); return NULL; }
    uint32_t size=fread(d+161*512,1,1<<20,file);
    bool ok=size && !ferror(file) && feof(file);
    fclose(file);
    if (!ok) { free(d); return NULL; }
    static const uint8_t boot[]={
        0xeb,0x3c,0x90,'P','T','O','L','E','M','Y',' ',
        0,2,1,1,0,2,0,2,0,64,0xf8,64,0,32,0,64,0,
        0,0,0,0,0,0,0,0,128,0,41,0x50,0x54,0x47,0x50
    };
    memcpy(d,boot,sizeof boot);
    memcpy(d+43,"PTGPU      FAT16   ",19);
    if (tools) memcpy(d+43,"PTTOOLS    ",11);
    d[510]=85; d[511]=170;
    uint16_t *fat=(uint16_t *)(d+512);
    fat[0]=0xfff8; fat[1]=0xffff;
    unsigned clusters=(size+511)/512;
    for (unsigned i=0;i<clusters;i++) fat[2+i]=i+1==clusters ? 0xffff : 3+i;
    uint8_t *dir=d+129*512;
    memcpy(dir,d+43,11);
    dir[11]=8;
    memcpy(dir+32,tools ? "SHARE      " : "TEST       ",11);
    dir[43]=32;
    dir[58]=2;
    memcpy(dir+60,&size,4);
    if (tools) {
        // Login.command installs this optional resource for the current
        // guest user only when no component is already present.
        const char *slash=strrchr(path,'/');
        char video[4096];
        uint32_t zip=0;
        if (snprintf(video,sizeof video,"%.*sptvideo.zip",slash ? (int)(slash-path+1) : 0,path)<(int)sizeof video) {
            FILE *v=fopen(video,"rb");
            if (v) {
                zip=fread(d+(161+clusters)*512,1,1<<20,v);
                if (ferror(v) || !feof(v)) zip=0;
                fclose(v);
            }
        }
        if (zip) {
            uint8_t *entry=dir+64+4*64;
            memcpy(entry,"PTVIDEO ZIP",11);
            entry[11]=34;
            uint16_t cluster=2+clusters;
            unsigned count=(zip+511)/512;
            for (unsigned i=0;i<count;i++) fat[cluster+i]=i+1==count ? 0xffff : cluster+i+1;
            memcpy(entry+26,&cluster,2);
            memcpy(entry+28,&zip,4);
            clusters+=count;
        }
        // Every name fits one VFAT entry (13 UTF-16 units).
        static const char *const scripts[]={
            "#!/bin/sh\n"
            "exec \"${0%/*}/SHARE\"\n",
            "#!/bin/sh\n"
            "set -eu\n"
            "umask 077\n"
            "base=\"$HOME/Library/Application Support/Ptolemy\"\n"
            "agents=\"$HOME/Library/LaunchAgents\"\n"
            "plist=\"$agents/org.ptolemy.SnowSharing.plist\"\n"
            "mkdir -p \"$base\" \"$agents\"\n"
            "tmp=$(mktemp \"$base/Share.XXXXXX\")\n"
            "trap 'rm -f \"$tmp\"' EXIT\n"
            "cp \"${0%/*}/SHARE\" \"$tmp\"\n"
            "chmod 700 \"$tmp\"\n"
            "if [ -f \"$plist\" ]; then\n"
            "    launchctl unload \"$plist\" 2>/dev/null || :\n"
            "fi\n"
            "mv -f \"$tmp\" \"$base/SnowSharing\"\n"
            "cat > \"$plist\" <<'PLIST'\n"
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>\n"
            "<key>Label</key><string>org.ptolemy.SnowSharing</string>\n"
            "<key>RunAtLoad</key><true/>\n"
            "<key>ProgramArguments</key><array>\n"
            "<string>/bin/sh</string><string>-c</string>\n"
            "<string>exec \"$HOME/Library/Application Support/Ptolemy/SnowSharing\"</string>\n"
            "</array></dict></plist>\n"
            "PLIST\n"
            "launchctl load \"$plist\"\n"
            "video=\"$HOME/Library/QuickTime/Ptolemy Video.component\"\n"
            "if [ -f \"${0%/*}/PTVIDEO.ZIP\" ] && [ ! -e \"$video\" ] && [ ! -L \"$video\" ]; then\n"
            "    /bin/sh \"${0%/*}/Video.command\" || echo 'Video setup failed. Run Video.command to retry.'\n"
            "fi\n"
            "echo 'Sharing enabled for this user at login. You can close this window.'\n",
            "#!/bin/sh\n"
            "set -eu\n"
            "umask 077\n"
            "base=\"$HOME/Library/Application Support/Ptolemy\"\n"
            "agents=\"$HOME/Library/LaunchAgents\"\n"
            "plist=\"$agents/org.ptolemy.SnowSharing.plist\"\n"
            "if [ -f \"$plist\" ]; then\n"
            "    launchctl unload \"$plist\" 2>/dev/null || :\n"
            "    rm -f \"$plist\"\n"
            "fi\n"
            "rm -f \"$base/SnowSharing\"\n"
            "echo 'Sharing at login removed. Close any Start.command session separately.'\n",
            "#!/bin/sh\n"
            "set -eu\n"
            "dest=\"$HOME/Library/QuickTime\"\n"
            "mkdir -p \"$dest\"\n"
            "if [ -e \"$dest/Ptolemy Video.component\" ]; then echo 'Already installed. Move the existing component out of ~/Library/QuickTime to replace it.'; exit 1; fi\n"
            "ditto -x -k \"${0%/*}/PTVIDEO.ZIP\" \"$dest\"\n"
            "echo 'Ptolemy Video installed. Quit and reopen QuickTime 7 applications.'\n"
        };
        static const char *const names[]={"Start.command","Login.command","Clear.command","Video.command"};
        static const char *const aliases[]={"START~1 COM","LOGIN~1 COM","CLEAR~1 COM","VIDEO~1 COM"};
        for (unsigned j=0;j<(zip ? 4u : 3u);j++) {
            uint16_t cluster=2+clusters;
            uint32_t length=(uint32_t)strlen(scripts[j]);
            unsigned count=(length+511)/512;
            for (unsigned i=0;i<count;i++) fat[cluster+i]=i+1==count ? 0xffff : cluster+i+1;
            tools_entry(dir+64+j*64,names[j],aliases[j],32,cluster,length);
            memcpy(d+(161+clusters)*512,scripts[j],length);
            clusters+=count;
        }
        // Install holds one item, so the viewer can open it from the
        // keyboard with Select All and Open (snow-type.h).
        static const char install[]=
            "#!/bin/sh\n"
            "exec /bin/sh \"${0%/*}/../Login.command\"\n";
        uint16_t folder=2+clusters, script=folder+1;
        fat[folder]=fat[script]=0xffff;
        // Directory entries end at the first empty one: follow the last used.
        tools_entry(dir+64+(zip ? 4*64+32 : 3*64),"Install","INSTALL    ",16,folder,0);
        uint8_t *sub=d+(161+clusters)*512;
        memcpy(sub,".          ",11); sub[11]=16; memcpy(sub+26,&folder,2);
        memcpy(sub+32,"..         ",11); sub[43]=16;
        tools_entry(sub+64,"Login.command","LOGIN~1 COM",32,script,sizeof install-1);
        memcpy(sub+512,install,sizeof install-1);
        clusters+=2;
        dir[43]|=2;
    }
    memcpy(d+65*512,fat,64*512);
    return d;
}
