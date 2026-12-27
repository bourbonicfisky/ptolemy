// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The sharing helper on the guest's startup volume, looked for and put
// there from the host before the guest starts, so that nothing has to be
// typed into the guest to install it.
//
// A helper a user installed (Login.command on PTTOOLS) is left as it is: it
// keeps itself current over the bridge. Otherwise the helper goes to
// /Library/Application Support/Ptolemy with a login agent in
// /Library/LaunchAgents, for every user of the machine, and is replaced
// here when the bundled one differs: a user's process cannot write there.
#include "snow-hfs-write.h"

enum {
    SNOW_TOOLS_ABSENT,  // not there, and the volume was left alone: *why says why
    SNOW_TOOLS_USER,    // a user's own login agent is there
    SNOW_TOOLS_CURRENT, // the machine's copy is there and is the bundled one
    SNOW_TOOLS_PLACED   // written now, new or in place of an older one
};

#define SNOW_TOOLS_AGENT "org.ptolemy.SnowSharing.plist"
#define SNOW_TOOLS_FOLDER "/Library/Application Support/Ptolemy"
static const char snow_tools_plist[]=
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\"><dict>\n"
    "<key>Label</key><string>org.ptolemy.SnowSharing</string>\n"
    "<key>RunAtLoad</key><true/>\n"
    "<key>LimitLoadToSessionType</key><string>Aqua</string>\n"
    "<key>ProgramArguments</key><array>\n"
    "<string>" SNOW_TOOLS_FOLDER "/SnowSharing</string>\n"
    "</array></dict></plist>\n";

typedef struct { SnowHfsEdit *e; bool found; } SnowToolsUsers;
static inline bool snow_tools_user(void *ctx, uint32_t id, const char *name)
{
    SnowToolsUsers *u=ctx;
    (void)name;
    uint32_t agents=snow_hfs_resolve(u->e,id,"Library/LaunchAgents"), bytes;
    uint8_t *r=agents ? snow_hfs_get(u->e,agents,SNOW_TOOLS_AGENT,sizeof SNOW_TOOLS_AGENT-1,&bytes,NULL) : NULL;
    if (r && bytes>=248 && snow_hfs16(r)==2) u->found=true;
    return !u->found;
}

// begin and end bracket the writes as one group (end's flag: keep them).
static inline int snow_tools_place(SnowHfs *h, const uint8_t *helper, size_t bytes, SnowHfsWrite write,
                                   bool (*begin)(void *), bool (*end)(void *, bool), void *ctx, const char **why)
{
    static SnowHfsEdit e; // large; one volume is prepared at a time
    *why="the startup volume cannot be read";
    if (!bytes || !snow_hfs_edit_open(&e,h)) { snow_hfs_edit_close(&e); return SNOW_TOOLS_ABSENT; }
    const char *closed=e.refusal;
    int result=SNOW_TOOLS_ABSENT;
    SnowToolsUsers users={&e,false};
    uint32_t home=snow_hfs_resolve(&e,2,"Users");
    if (home) snow_hfs_each_folder(&e,home,snow_tools_user,&users);
    uint32_t agents=snow_hfs_resolve(&e,2,"Library/LaunchAgents"), support=snow_hfs_resolve(&e,2,"Library/Application Support");
    if (users.found) result=SNOW_TOOLS_USER;
    else if (!agents || !support) *why="the volume has no /Library/LaunchAgents";
    else {
        size_t have=0, agent_bytes=0;
        int status;
        uint8_t *on_disk=snow_hfs_file(h,SNOW_TOOLS_FOLDER "/SnowSharing",1u<<20,&have,&status);
        uint8_t *agent=snow_hfs_file(h,"/Library/LaunchAgents/" SNOW_TOOLS_AGENT,65536,&agent_bytes,&status);
        bool same=on_disk && have==bytes && !memcmp(on_disk,helper,bytes);
        bool agent_same=agent && agent_bytes==sizeof snow_tools_plist-1 && !memcmp(agent,snow_tools_plist,agent_bytes);
        free(on_disk);
        free(agent);
        e.refusal=closed; // a file that is not there is no reason to leave the volume alone
        if (same && agent_same) result=SNOW_TOOLS_CURRENT;
        else if (e.refusal) *why=e.refusal;
        else {
            uint32_t folder=snow_hfs_make_folder(&e,support,"Ptolemy");
            bool ok=folder && (same || snow_hfs_put_file(&e,folder,"SnowSharing",helper,bytes,0755)) &&
                    (agent_same || snow_hfs_put_file(&e,agents,SNOW_TOOLS_AGENT,(const uint8_t *)snow_tools_plist,
                                                     sizeof snow_tools_plist-1,0644));
            if (ok && begin(ctx)) {
                ok=snow_hfs_edit_commit(&e,write,ctx);
                ok=end(ctx,ok) && ok;
                if (ok) result=SNOW_TOOLS_PLACED;
                else *why=e.refusal ? e.refusal : "the changes could not be saved";
            } else *why=e.refusal ? e.refusal : "the changes could not be started";
        }
    }
    snow_hfs_edit_close(&e);
    return result;
}
