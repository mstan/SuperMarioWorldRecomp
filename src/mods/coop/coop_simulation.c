#include "coop_simulation.h"
#include "coop_runtime.h"
#include "coop_presentation.h"
#include "coop_terrain.h"
#include "smw_renderer.h"
#include "common_rtl.h"
#include "common_cpu_infra.h"
#include "snes/snes.h"
#include "snes_overlay_draw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* These are scoped execution guards, never persistent game state. Snapshots
 * are taken at host frame boundaries, where no guest adapter is on the stack. */
static unsigned player_call_depth;
static unsigned sprite_call_depth;
static unsigned camera_call_depth;
static unsigned room_sprite_depth;
static unsigned room_load_depth;
static bool spawning_room_mount;
static unsigned carried_reward_depth;
static unsigned mount_draw_depth;
static unsigned contact_call_depth;
static unsigned chuck_contact_depth,cape_contact_depth;
static unsigned platform_contact_depth;
static unsigned fireball_spawn_depth,extended_call_depth;
static unsigned boss_fireball_depth;
static unsigned extended_contact_depth;
static bool extended_contact_query,extended_contact_found;
typedef struct MouthContact {
    CoopEntityId mount,object;
    CoopPlayerId actor;
    uint64_t distance;
    CpuState cpu;
    uint8_t scratch[16];
} MouthContact;
static MouthContact *mouth_contacts;
static size_t mouth_contact_count,mouth_contact_capacity;
static bool collecting_mouth_contacts;
typedef struct BerryContact {
    CoopEntityId mount;
    CoopPlayerId actor;
    unsigned tile,x,y;
    uint64_t distance;
    CpuState cpu;
    uint8_t scratch[16];
} BerryContact;
static BerryContact *berry_contacts;
static size_t berry_contact_count,berry_contact_capacity;
static bool owned_boss_bank;
static bool contact_query,contact_bounce_only,powerup_query;
typedef enum NativeContactKind {
    CONTACT_NONE,CONTACT_STAR,CONTACT_BOUNCE,CONTACT_SIDE,CONTACT_SLIDE,
    CONTACT_SPIN,CONTACT_STOMP,CONTACT_PICKUP,CONTACT_LOOSE,CONTACT_POWERUP
} NativeContactKind;
static NativeContactKind queried_contact;
static uint64_t contact_query_audits;
/* Normal sprite capacity is fixed by the ROM. Stable IDs distinguish a new
 * object reusing that slot; this ledger exists only during a host frame. */
static CoopEntityId damaged_entity[12];
static CoopActor *bound_actor;
static void trace_fire_contact(CoopMachine *m,uint32_t pc,unsigned slot,unsigned projectile,
                               CoopEntityId id,bool accepted) {
    static bool initialized;static FILE *file;
    if(!initialized) {
        initialized=true;const char *path=getenv("SMW_COOP_PROJECTILE_TRACE");
        if(path && *path) {
            file=fopen(path,"wb");
            if(file) {
                setvbuf(file,NULL,_IOFBF,1024*1024);
                fputs("frame,pc,actor,entity,sprite,projectile,status,type,hits,accepted\n",file);
            }
        }
    }
    if(file)fprintf(file,"%llu,%06x,%u,%u,%u,%u,%u,%u,%u,%u\n",
        (unsigned long long)m->session.frame,pc,bound_actor?bound_actor->player:COOP_NO_PLAYER,
        id,slot,projectile,g_ram[0x14c8+slot],g_ram[0x9e + slot],
        g_ram[(pc==0x01d3e9?0x1626:pc==0x01fd36?0x154c:0x1528)+slot],accepted);
}
static bool level_frame;
static bool timer_had_time;
static bool gameplay_stage_started;
static uint8_t end_timer_at_begin;
static CoopPlayerId scene_request=COOP_NO_PLAYER;
/* Room requests are collected and committed within one host frame. The
 * resolved destination lives in ordinary guest loader state at save boundaries. */
static CoopPlayerId room_request=COOP_NO_PLAYER;
static bool goal_query,goal_commit,goal_contact;
static bool keyhole_query;
static bool frozen_goal_bonus,settling_goal_bonus;
static unsigned frozen_goal_score=6;
static uint8_t goal_height,goal_stars;
static CoopPlayerId goal_actor=COOP_NO_PLAYER;
static CoopEntityId goal_entity=COOP_NO_ENTITY;
static unsigned read16(unsigned at) {return g_ram[at]|(g_ram[at+1]<<8);}
static void put16(unsigned at,unsigned value) {g_ram[at]=(uint8_t)value;g_ram[at+1]=(uint8_t)(value>>8);}

static void restore_registers(CpuState *cpu,const CpuState *caller) {
    /* Bus clocks and the last driven value belong to the shared machine. */
    uint64_t cycles=cpu->cycles,master=cpu->master_cycles;
    uint64_t coprocessor=cpu->coprocessor_master_cycles;
    uint8_t open_bus=cpu->open_bus;
    *cpu=*caller;
    cpu->cycles=cycles;cpu->master_cycles=master;
    cpu->coprocessor_master_cycles=coprocessor;cpu->open_bus=open_bus;
}

static CoopActor *primary_actor(CoopMachine *m) {
    return coop_machine_actor(m,m->session.primary);
}
static void capture(CoopMachine *m,CoopActor *a) {
    coop_guest_capture(&a->guest,g_ram);
    coop_guest_read_player(coop_player(&m->session,a->player),g_ram);
}
static CoopEntity *normal_entity(CoopMachine *m,unsigned slot,bool reset) {
    CoopEntity *e=reset?NULL:coop_machine_entity_slot(m,COOP_ENTITY_NORMAL,slot);
    if(!e)e=coop_machine_spawn_entity(m,COOP_ENTITY_NORMAL,slot,g_ram[0x9e + slot]);
    if(!e)Die("Native co-op could not allocate a sprite identity");
    e->type=g_ram[0x9e + slot];return e;
}
static CoopEntity *actor_mount(CoopMachine *m,const CoopActor *a) {
    return coop_machine_entity(m,coop_player(&m->session,a->player)->mount);
}
static void mount_owner(CoopMachine *m,CoopEntity *e,CoopActor *a) {
    CoopPlayer *p=coop_player(&m->session,a->player);
    if(e->type==0x35 && g_ram[0x14c8+e->slot]==8 && g_ram[0xc2+e->slot]==1 && g_ram[0x187a]) {
        if((e->owner!=COOP_NO_PLAYER && e->owner!=p->id) ||
           (p->mount!=COOP_NO_ENTITY && p->mount!=e->id))Die("Native co-op mount ownership conflict");
        e->owner=p->id;e->flags=COOP_ENTITY_RIDDEN;p->mount=e->id;
    } else if(e->flags==COOP_ENTITY_RIDDEN) {
        /* The castle/ghost-house entrance script dismounts its rider before
         * reloading the playable room. Keep this scripted association until
         * that loader parks the mount; it is not a player-released Yoshi.
         * Native C2/$187A still control the dismounted pose and movement. */
        if(g_ram[0x71]==0x0a)return;
        CoopPlayer *old=coop_player(&m->session,e->owner);
        if(old && old->mount==e->id)old->mount=COOP_NO_ENTITY;
        e->owner=COOP_NO_PLAYER;e->flags=0;
    }
}
static void restore_primary_mount(CoopMachine *m) {
    CoopActor *a=primary_actor(m);
    CoopEntity *e=actor_mount(m,a);
    coop_mount_bind(e,g_ram);
    if(!e && a->stored_mount) {
        g_ram[0xdc1]=1;g_ram[0x13c7]=(uint8_t)a->stored_mount_color;
    }
}
static void adopt_mounts(CoopMachine *m) {
    if(m->mounts_initialized)return;
    /* CNR2 predates the full room number. Recover it from the original
     * sprite-data pointer table, preferring the original primary entrance
     * conversion when it matches. Never silently give sources an invalid key. */
    if(m->level==UINT32_MAX) {
        unsigned trans=g_ram[0x13bf],submap=g_ram[0x1f11+(g_ram[0xdd6]>>2)];
        unsigned entrance=(trans>=0x25?trans-0x24:trans)+(submap?256:0);
        unsigned match=UINT32_MAX,matches=0;
        for(unsigned level=0;level<512;++level) {
            unsigned at=0x2ec00+level*2,pointer=g_rom[at]|(g_rom[at+1]<<8);
            if(g_ram[0xd0]!=7 || pointer!=read16(0xce))continue;
            match=level;++matches;
            if(!g_ram[0x141a] && level==entrance) {matches=1;break;}
        }
        if(matches==1)m->level=match;
    }
    /* Older states contain the stock singleton globals. A ridden Yoshi can
     * be imported only when one native riding actor identifies its owner. */
    unsigned legacy=g_ram[0x18e2]?g_ram[0x18e2]:g_ram[0x18df];
    for(unsigned slot=0;slot<12;++slot)if(g_ram[0x14c8+slot] && g_ram[0x9e + slot]==0x35) {
        CoopEntity *e=normal_entity(m,slot,false);
        if(!e->mount_valid) {
            if(legacy==slot+1)coop_mount_capture(e,g_ram);
            else {memset(e->mount,0,sizeof(e->mount));e->mount_valid=true;}
        }
        if(g_ram[0xc2+slot]!=1 || e->owner!=COOP_NO_PLAYER)continue;
        CoopActor *owner=NULL;
        for(size_t i=0;i<m->actor_count;++i) {
            uint8_t riding=0;coop_guest_peek(&m->actors[i].guest,0x187a,&riding);
            if(riding) {if(owner)Die("Legacy co-op state has ambiguous mount ownership");owner=&m->actors[i];}
        }
        if(owner) {
            e->owner=owner->player;e->flags=COOP_ENTITY_RIDDEN;
            coop_player(&m->session,owner->player)->mount=e->id;
        }
    }
    m->mounts_initialized=true;restore_primary_mount(m);
}
static unsigned mount_count(unsigned excluded) {
    unsigned n=0;
    for(unsigned slot=0;slot<12;++slot)if(slot!=excluded && g_ram[0x14c8+slot]) {
        unsigned type=g_ram[0x9e + slot],hatch=g_ram[0x151c+slot];
        n+=type==0x35 || type==0x2d || (type==0x2c && (hatch==0x35 || hatch==0x2d));
    }
    return n;
}
static void release_owner(CoopMachine *m,CoopEntity *e) {
    CoopPlayer *p=coop_player(&m->session,e->owner);
    if(p && p->held_object==e->id)p->held_object=COOP_NO_ENTITY;
    e->owner=COOP_NO_PLAYER;e->flags=0;
}
static void claim_carried(CoopMachine *m,CoopEntity *e,CoopActor *a) {
    if(e->owner!=COOP_NO_PLAYER && e->owner!=a->player)
        Die("Native co-op attempted to transfer an owned carried sprite");
    CoopPlayer *p=coop_player(&m->session,a->player);
    if(e->type==0x7d) {e->owner=p->id;e->flags=COOP_ENTITY_ATTACHED;return;}
    if(p->held_object!=COOP_NO_ENTITY && p->held_object!=e->id)
        Die("Native co-op actor attempted to carry two exclusive objects");
    e->owner=p->id;e->flags=COOP_ENTITY_HELD;p->held_object=e->id;
}
static void retire_released_objects(CoopMachine *m) {
    for(size_t i=0;i<m->entity_count;) {
        CoopEntity *e=&m->entities[i];
        if(e->kind==COOP_ENTITY_NORMAL) {
            if(!g_ram[0x14c8+e->slot]) {coop_machine_forget_entity(m,e->id);continue;}
            if(g_ram[0x14c8+e->slot]!=0x0b &&
               (e->flags&(COOP_ENTITY_HELD|COOP_ENTITY_ATTACHED)))release_owner(m,e);
        }
        ++i;
    }
}
extern void (*g_interp_bridge_pc_hook)(uint32_t pc,int m,int x);
static void native_coverage_failure(const char *reason,uint32_t pc,int m,int x) {
    char message[160];
    snprintf(message,sizeof(message),"Native co-op %s at $%06X (M%dX%d)",reason,pc,m,x);
    Die(message);
}
static void missing_native_body(uint32_t pc,int m,int x) {
    native_coverage_failure("requires compiled coverage",pc,m,x);
}
static RecompReturn native_dispatch(CpuState *cpu,uint32_t entry,uint8_t frame_size) {
    if(!cpu_dispatch_has_entry(cpu,entry))
        native_coverage_failure("has no compiled entry",entry,cpu->m_flag,cpu->x_flag);
    cpu->PB=(uint8_t)(entry>>16);
    void (*observer)(uint32_t,int,int)=g_interp_bridge_pc_hook;
    g_interp_bridge_pc_hook=missing_native_body;
    RecompReturn result=cpu_dispatch_pc_paired(cpu,entry,frame_size);
    g_interp_bridge_pc_hook=observer;
    return result;
}
static bool native_guest_call(CpuState *cpu,uint32_t entry,uint8_t frame_size) {
    if(native_dispatch(cpu,entry,frame_size)!=RECOMP_RETURN_NORMAL)
        native_coverage_failure("escaped its paired caller",entry,cpu->m_flag,cpu->x_flag);
    return true;
}
RecompReturn SmwCoopNativeTail(CpuState *cpu,uint32_t entry,uint16_t entry_s,uint8_t hrv) {
    cpu_tailcall_inherit_return_context(entry_s,hrv);
    return native_dispatch(cpu,entry,hrv);
}
static void guest_jsr(CpuState *cpu,uint32_t entry) {
    unsigned stack=cpu->S;
    cpu_push_jsr_return_frame(cpu);
    if(!native_guest_call(cpu,entry,2) || cpu->S!=stack)
        Die("Native co-op scoped guest routine failed its return contract");
}
static CoopPlacedEgg *placed_source_for(CoopMachine *m,CoopEntityId egg) {
    for(size_t i=0;i<m->placed_count;++i)
        if(m->placed_eggs[i].egg==egg)return &m->placed_eggs[i];
    return NULL;
}
static bool adopt_placed_egg(CoopMachine *m,CoopEntity *e) {
    unsigned slot=e->slot;
    if(e->type!=0x2c || placed_source_for(m,e->id))return true;
    /* Only a placed egg enters InitYoshiEgg (status 1) or waits with $187B.
     * Block eggs already have their separate source and hatch timer. */
    if(g_ram[0x14c8+slot]!=1 && !g_ram[0x187b+slot])return true;
    if(m->level>=512)Die("Native co-op placed egg has no room identity");
    unsigned x=g_ram[0xe4+slot]|(g_ram[0x14e0+slot]<<8);
    unsigned y=g_ram[0xd8+slot]|(g_ram[0x14d4+slot]<<8);
    CoopPlacedEgg *s=coop_placed_egg(m,m->level,x,y,g_ram[0x161a+slot]);
    if(!s)Die("Native co-op could not record a placed egg source");
    if(s->egg || s->uses>=m->actor_count) {
        /* A native loader revisit cannot create an additional grant. */
        g_ram[0x14c8+slot]=0;coop_machine_forget_entity(m,e->id);return false;
    }
    s->egg=e->id;return true;
}
static void replenish_placed_eggs(CpuState *cpu,CoopMachine *m) {
    if(!m->session.advancing || g_ram[0x9d] || m->session.outcome!=COOP_CONTINUE)return;
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    for(size_t i=0;i<m->placed_count;++i) {
        CoopPlacedEgg *s=&m->placed_eggs[i];
        if(s->level!=m->level || s->egg || s->uses>=m->actor_count)continue;
        int slot=11;while(slot>=0 && g_ram[0x14c8+slot])--slot;
        if(slot<0)break; /* retain the grant until a physical slot is free */
        g_ram[0x9e + slot]=0x2c;g_ram[0x14c8+slot]=1;
        g_ram[0xe4+slot]=(uint8_t)s->x;g_ram[0x14e0+slot]=(uint8_t)(s->x>>8);
        g_ram[0xd8+slot]=(uint8_t)s->y;g_ram[0x14d4+slot]=(uint8_t)(s->y>>8);
        g_ram[0x161a+slot]=0xff; /* children never release the original load flag */
        cpu->X=(uint16_t)slot;cpu_push_jsl_return_frame(cpu);
        if(!native_guest_call(cpu,0x07f722,3) || cpu->S!=caller.S)
            Die("Native co-op placed egg initialization failed its return contract");
        s->egg=normal_entity(m,(unsigned)slot,false)->id;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    }
}
static void adopt_fireball_banks(CoopMachine *m) {
    if(m->fireballs_initialized)return;
    /* CNR2..5 did not identify the owners of physical slots 8/9. Leave any
     * live legacy shot in the shared world; it temporarily reserves that
     * slot in every actor's allowance until it expires. Never guess an owner.
     * Import empty-slot residue, which the original spawn routine preserves. */
    for(size_t i=0;i<m->actor_count;++i)for(unsigned j=0;j<COOP_FIREBALL_SLOTS;++j)
        if(!g_ram[0x170b+8+j])coop_fireball_capture(&m->actors[i].fireballs[j],g_ram,8+j);
    m->fireballs_initialized=true;
}
static void spawn_owned_fireball(CpuState *cpu,CoopMachine *m) {
    CoopActor *a=bound_actor?bound_actor:primary_actor(m);
    CoopFireball shared[COOP_FIREBALL_SLOTS]={0};
    bool reserved[COOP_FIREBALL_SLOTS],empty[COOP_FIREBALL_SLOTS];
    for(unsigned j=0;j<COOP_FIREBALL_SLOTS;++j) {
        coop_fireball_capture(&shared[j],g_ram,8+j);
        reserved[j]=shared[j].guest[0]!=0;empty[j]=a->fireballs[j].guest[0]==0;
        if(!reserved[j])coop_fireball_bind(&a->fireballs[j],g_ram,8+j);
    }
    ++fireball_spawn_depth;guest_jsr(cpu,0x00fea8);--fireball_spawn_depth;
    for(unsigned j=0;j<COOP_FIREBALL_SLOTS;++j) {
        if(!reserved[j]) {
            CoopFireball *f=&a->fireballs[j];coop_fireball_capture(f,g_ram,8+j);
            if(empty[j] && f->guest[0]) {
                if(m->next_entity==COOP_NO_ENTITY)Die("Native co-op projectile identity exhausted");
                f->id=m->next_entity++;
            }
        }
        coop_fireball_bind(&shared[j],g_ram,8+j);
    }
}
static CoopActor *next_ordered_actor(CoopMachine *m,CoopPlayerId previous) {
    CoopActor *a=NULL;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *candidate=&m->actors[i];
        if(previous!=COOP_NO_PLAYER && !coop_player_precedes(&m->session,previous,candidate->player))continue;
        if(!a || coop_player_precedes(&m->session,candidate->player,a->player))a=candidate;
    }
    if(!a)Die("Native co-op projectile roster ordering failed");
    return a;
}
static void boss_fireball_contacts(CpuState *cpu,CoopMachine *m,uint32_t entry) {
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    CoopActor *original=bound_actor?bound_actor:primary_actor(m);
    capture(m,original);
    CoopFireball shared[COOP_FIREBALL_SLOTS]={0};
    for(unsigned j=0;j<COOP_FIREBALL_SLOTS;++j)coop_fireball_capture(&shared[j],g_ram,8+j);
    ++boss_fireball_depth;owned_boss_bank=true;
    CoopPlayerId previous=COOP_NO_PLAYER;
    for(size_t rank=0;rank<m->actor_count;++rank) {
        CoopActor *a=next_ordered_actor(m,previous);previous=a->player;
        coop_guest_bind(&a->guest,g_ram);bound_actor=a;
        memcpy(g_ram,scratch,sizeof(scratch));restore_registers(cpu,&caller);
        for(unsigned j=0;j<COOP_FIREBALL_SLOTS;++j)coop_fireball_bind(&a->fireballs[j],g_ram,8+j);
        guest_jsr(cpu,entry);
        for(unsigned j=0;j<COOP_FIREBALL_SLOTS;++j)coop_fireball_capture(&a->fireballs[j],g_ram,8+j);
        capture(m,a);
    }
    owned_boss_bank=false;
    for(unsigned j=0;j<COOP_FIREBALL_SLOTS;++j)coop_fireball_bind(&shared[j],g_ram,8+j);
    coop_guest_bind(&original->guest,g_ram);bound_actor=original;
    memcpy(g_ram,scratch,sizeof(scratch));restore_registers(cpu,&caller);
    guest_jsr(cpu,entry); /* retain native legacy-slot behavior exactly once */
    --boss_fireball_depth;
}
static void run_owned_fireballs(CpuState *cpu,CoopMachine *m) {
    CpuState caller=*cpu;uint8_t scratch[16],oam[0x2a0];
    memcpy(scratch,g_ram,sizeof(scratch));memcpy(oam,g_ram+0x200,sizeof(oam));
    uint8_t sprite=g_ram[0x15e9],track=g_ram[0x185e];
    CoopActor *saved_actor=bound_actor,*primary=primary_actor(m);capture(m,primary);
    /* Ascending primary/stable identity order is independent of roster layout.
     * Each owner's slot 9 precedes 8, matching the original world stage. */
    CoopPlayerId previous=COOP_NO_PLAYER;
    for(size_t rank=0;rank<m->actor_count;++rank) {
        CoopActor *a=next_ordered_actor(m,previous);
        previous=a->player;
        coop_guest_bind(&a->guest,g_ram);bound_actor=a;
        for(unsigned n=COOP_FIREBALL_SLOTS;n;--n) {
            unsigned j=n-1,slot=8+j;
            CoopFireball *f=&a->fireballs[j],shared={0};
            f->pending_count=0;
            if(!f->guest[0])continue;
            coop_fireball_capture(&shared,g_ram,slot);coop_fireball_bind(f,g_ram,slot);
            memcpy(g_ram,scratch,sizeof(scratch));
            for(unsigned piece=0;piece<128;++piece)g_ram[0x201+piece*4]=0xf0;
            restore_registers(cpu,&caller);cpu->X=(uint16_t)slot;g_ram[0x15e9]=(uint8_t)slot;
            guest_jsr(cpu,0x029b16);
            coop_fireball_capture(f,g_ram,slot);
            SmwCoopCaptureFireball(f,(unsigned)f->guest[2]+((unsigned)f->guest[4]<<8),
                                   (unsigned)f->guest[1]+((unsigned)f->guest[3]<<8));
            coop_fireball_bind(&shared,g_ram,slot);
        }
        capture(m,a);
    }
    bound_actor=saved_actor;restore_registers(cpu,&caller);
    memcpy(g_ram,scratch,sizeof(scratch));memcpy(g_ram+0x200,oam,sizeof(oam));
    g_ram[0x15e9]=sprite;g_ram[0x185e]=track;
    coop_guest_bind(&primary->guest,g_ram);
}
static void carry_through_room(CpuState *cpu,CoopMachine *m) {
    /* 02:ABF2 normally keeps one carried sprite and moves it to slot zero.
     * Preserve every owned carried sprite across that same cleanup, then
     * initialize each exactly as the native carried-sprite entrance does.
     * Twelve is the original normal-sprite capacity, not a roster limit. */
    struct Transport {CoopEntity entity;unsigned x,y;uint8_t palette;} carried[12];
    size_t count=0;
    for(unsigned slot=0;slot<12;++slot)if(g_ram[0x14c8+slot]==0x0b) {
        CoopEntity *e=coop_machine_entity_slot(m,COOP_ENTITY_NORMAL,slot);
        if(!e || e->owner==COOP_NO_PLAYER)
            Die("Native co-op room entrance has an unowned carried sprite");
        carried[count++]=(struct Transport){*e,
            g_ram[0xe4+slot]|(g_ram[0x14e0+slot]<<8),
            g_ram[0xd8+slot]|(g_ram[0x14d4+slot]<<8),g_ram[0x15f6+slot]};
        g_ram[0x14c8+slot]=0;
    }
    ++room_sprite_depth;guest_jsr(cpu,0x02abf2);
    CpuState completed=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    while(m->entity_count)coop_machine_forget_entity(m,m->entities[0].id);
    /* Capacity already held these records before cleanup. Stable identities
     * survive transport even though the native slot numbers change. */
    for(size_t i=0;i<count;++i) {
        struct Transport *t=&carried[i];unsigned slot=(unsigned)i;
        g_ram[0x14c8+slot]=0x0b;g_ram[0x9e + slot]=(uint8_t)t->entity.type;
        g_ram[0xe4+slot]=(uint8_t)t->x;g_ram[0x14e0+slot]=(uint8_t)(t->x>>8);
        g_ram[0xd8+slot]=(uint8_t)t->y;g_ram[0x14d4+slot]=(uint8_t)(t->y>>8);
        restore_registers(cpu,&completed);cpu->X=(uint16_t)slot;
        unsigned stack=cpu->S;cpu_push_jsl_return_frame(cpu);
        if(!native_guest_call(cpu,0x07f7d2,3) || cpu->S!=stack)
            Die("Native co-op carried entrance failed its return contract");
        g_ram[0x15f6+slot]=t->palette;
        t->entity.slot=slot;m->entities[m->entity_count++]=t->entity;
        CoopPlayer *p=coop_player(&m->session,t->entity.owner);
        if(t->entity.flags==COOP_ENTITY_HELD)p->held_object=t->entity.id;
    }
    --room_sprite_depth;restore_registers(cpu,&completed);memcpy(g_ram,scratch,sizeof(scratch));
}
static void load_room_sprites(CpuState *cpu,CoopMachine *m) {
    /* Native room entry reconstructs a ridden Yoshi from its carry flag and
     * color; its mouth is cleared. Preserve that rule and each stable identity
     * before the shared cleanup forgets the departed room's physical slots. */
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopEntity *e=actor_mount(m,a);
        if(!e)continue;
        if(a->stored_mount)Die("Native co-op actor has both a ridden and stored mount");
        a->stored_mount=e->id;
        a->stored_mount_color=e->mount_valid?e->mount[1]:g_ram[0x13c7];
        coop_machine_forget_entity(m,e->id);
    }
    CoopActor *primary=primary_actor(m);
    /* Legacy campaign SRAM identifies only the original primary's Yoshi.
     * Adopt that native carry flag when no explicit mount identity exists. */
    if(!primary->stored_mount && g_ram[0xdc1]) {
        if(m->next_entity==COOP_NO_ENTITY)Die("Native co-op mount identity space exhausted");
        primary->stored_mount=m->next_entity++;
        primary->stored_mount_color=g_ram[0x13c7];
    }
    ++room_load_depth;
    unsigned stack=cpu->S;cpu_push_jsl_return_frame(cpu);
    if(!native_guest_call(cpu,0x02a751,3) || cpu->S!=stack)
        Die("Native co-op room loader failed its return contract");
    CpuState completed=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    CoopGuestPlayer entry;coop_guest_capture(&entry,g_ram);
    bool allowed=!g_ram[0x1b9b];
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        coop_guest_bind(&entry,g_ram);coop_mount_bind(NULL,g_ram);
        g_ram[0x187a]=g_ram[0x188b]=0;
        if(m->room_initialized || a!=primary) {
            g_ram[0x19]=(uint8_t)p->power;g_ram[0xdc2]=(uint8_t)p->reserve;
        }
        if(g_ram[0x71]==0x0a)g_ram[0x88]=a->stored_mount?0x0f:0;
        if(a->stored_mount && allowed) {
            g_ram[0xdc1]=1;g_ram[0x13c7]=(uint8_t)a->stored_mount_color;
            restore_registers(cpu,&completed);memcpy(g_ram,scratch,sizeof(scratch));
            spawning_room_mount=true;cpu_push_jsl_return_frame(cpu);
            if(!native_guest_call(cpu,0x00fc7a,3) || cpu->S!=stack)
                Die("Native co-op mount entrance failed its return contract");
            spawning_room_mount=false;
            unsigned slot=g_ram[0x18e2]?g_ram[0x18e2]-1:12;
            if(slot>=12 || g_ram[0x9e + slot]!=0x35 || g_ram[0x14c8+slot]!=8)
                Die("Native co-op mount entrance did not create a Yoshi");
            CoopEntity *e=normal_entity(m,slot,true);
            e->id=a->stored_mount;e->owner=a->player;e->flags=COOP_ENTITY_RIDDEN;
            p->mount=e->id;a->stored_mount=0;a->stored_mount_color=0;
            coop_mount_capture(e,g_ram);
        }
        capture(m,a);a->pending.count=a->visible.count=0;
    }
    m->entrance_prepared=true;--room_load_depth;
    restore_registers(cpu,&completed);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&primary->guest,g_ram);restore_primary_mount(m);
}
static void convert_carried_reward(CpuState *cpu,CoopMachine *m) {
    unsigned slot=cpu->Y&0xff;
    CoopEntity *e=coop_machine_entity_slot(m,COOP_ENTITY_NORMAL,slot);
    if(!e || e->owner==COOP_NO_PLAYER ||
       !(e->flags&(COOP_ENTITY_HELD|COOP_ENTITY_ATTACHED)))
        Die("Native co-op goal conversion requires the object's carrier");
    CoopActor *owner=coop_machine_actor(m,e->owner);
    CoopActor *original=bound_actor?bound_actor:primary_actor(m);
    CoopActor *previous=bound_actor;capture(m,original);
    coop_guest_bind(&owner->guest,g_ram);bound_actor=owner;
    /* The native clear cancels star power before its gift table is read.
     * Equipment, reserve and riding state must come from this carrier. */
    g_ram[0x1490]=0;
    ++carried_reward_depth;guest_jsr(cpu,0x00fb00);--carried_reward_depth;
    g_ram[0x1470]=g_ram[0x148f]=0;capture(m,owner);
    bound_actor=previous;coop_guest_bind(&original->guest,g_ram);
    /* Preserve the completed native registers/scratch for TriggerGoalTape's
     * loop. Sprite initialization has already retired the carried identity;
     * its replacement is an ordinary unowned world reward. */
}
static void collect_goal(CpuState *cpu,CoopMachine *m,uint32_t query) {
    if(!m->session.advancing)return;
    CoopActor *original=bound_actor?bound_actor:primary_actor(m);
    CoopActor *previous=bound_actor;capture(m,original);
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    goal_query=true;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];
        if(coop_player(&m->session,a->player)->life!=COOP_PLAYING)continue;
        coop_guest_bind(&a->guest,g_ram);bound_actor=a;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
        /* Run the ROM's crossing/contact tests for every candidate. The
         * accepted-contact observer records before shared effects execute. */
        guest_jsr(cpu,query);
    }
    goal_query=false;bound_actor=previous;
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&original->guest,g_ram);
}
static void record_goal(CpuState *cpu,CoopMachine *m) {
    unsigned slot=cpu->X&0xff;
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    /* Goal tape's tweaker D has bit 7 set: this native interaction call is
     * the contact query, returning before default damage/stomp processing. */
    if(slot>=12 || !(g_ram[0x167a+slot]&0x80))
        Die("Native co-op goal query requires the stock custom-contact sprite");
    guest_jsr(cpu,0x01a7e4);
    uint8_t height=(uint8_t)(g_ram[0x1528+slot]-g_ram[0xd8+slot]);
    uint8_t stars=cpu->_flag_C?g_rom[0x3f1aa+(height>>2)]:0;
    if(cpu->_flag_C && (!goal_contact || stars>goal_stars ||
       (stars==goal_stars && coop_player_precedes(&m->session,bound_actor->player,goal_actor)))) {
        goal_contact=true;goal_height=height;goal_stars=stars;
        goal_actor=bound_actor->player;goal_entity=slot;
    }
    if(!coop_session_event(&m->session,(CoopEvent){COOP_EVENT_EXIT,bound_actor->player,
            slot,stars,(g_ram[0x187b+slot]&4)?COOP_EVENT_SECRET:0,0}))
        Die("Native co-op could not record a goal crossing");
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
}
static void collect_keyhole(CpuState *cpu,CoopMachine *m) {
    if(!m->session.advancing || g_ram[0x1434])return;
    CoopActor *original=bound_actor?bound_actor:primary_actor(m);
    CoopActor *previous=bound_actor;capture(m,original);
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    keyhole_query=true;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        CoopEntity *key=coop_machine_entity(m,p->held_object);
        CoopEntity *mount=actor_mount(m,a);
        bool held=key && key->kind==COOP_ENTITY_NORMAL && key->type==0x80 &&
            key->owner==p->id && key->flags==COOP_ENTITY_HELD &&
            g_ram[0x14c8+key->slot]==0x0b;
        bool ridden=mount && mount->type==0x35 && mount->owner==p->id &&
            mount->flags==COOP_ENTITY_RIDDEN && g_ram[0x14c8+mount->slot]==8;
        if(p->life!=COOP_PLAYING || (!held && !ridden))continue;
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(mount,g_ram);bound_actor=a;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
        cpu->Y=(uint16_t)(held?key->slot:0xff);
        /* Enter after the stock global first-key scan, before the ridden
         * mouth branch. Each mount's original update produces its $191C;
         * the ROM tests riding/key state and selects rider or held-key
         * clipping, then tests contact and the hole cooldown.
         * Query hooks stop before scene effects and duplicate graphics. */
        guest_jsr(cpu,0x01e1db);
    }
    keyhole_query=false;bound_actor=previous;
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&original->guest,g_ram);coop_mount_bind(actor_mount(m,original),g_ram);
}
static uint32_t follow_victory(CpuState *cpu,CoopMachine *m) {
    CoopActor *primary=primary_actor(m);
    if(!bound_actor || bound_actor==primary)return 0;
    /* C915 owns shared palette fading, score conversion, spotlight, music,
     * and scene changes. Followers use its actor-only motion/pose routines. */
    g_ram[0x15]=g_ram[0x16]=g_ram[0x17]=g_ram[0x18]=0;
    g_ram[0x18c2]=g_ram[0x13de]=g_ram[0x13ed]=0;
    uint8_t peace=0;coop_guest_peek(&primary->guest,0x1492,&peace);
    if(g_ram[0x1b99] && peace)return 0x00ca31;
    if((g_ram[0x5b]&1) || g_ram[0x13c6] || g_ram[0x13d2])return 0x00c96a;
    if(!g_ram[0x1b99]) {
        if(g_ram[0x1493]>=0x28) {g_ram[0x76]=g_ram[0x15]=1;g_ram[0x7b]=5;}
        if(g_ram[0x72])guest_jsr(cpu,0x00d76b);
    } else g_ram[0x15]=1;
    return 0x00cd24;
}
static void initialize_room(CoopMachine *m) {
    m->focus_initialized=m->focus_hold=false;m->focus_count=0;
    retire_released_objects(m);
    if(m->session.outcome==COOP_GAME_OVER) {
        for(size_t i=0;i<m->session.player_count;++i)m->session.players[i].reserve=0;
        coop_session_restart(&m->session);
    } else if(m->session.outcome==COOP_RETRY)coop_session_restart(&m->session);
    else if(m->session.outcome==COOP_CLEAR) {
        m->session.outcome=COOP_CONTINUE;m->session.camera.initialized=false;
        for(size_t i=0;i<m->session.player_count;++i) {
            CoopPlayer *p=&m->session.players[i];
            p->life=COOP_PLAYING;p->recovery_ticks=p->separation_ticks=0;
            p->checkpoint_upgrade=false;
        }
    }
    if(!g_ram[0x141a]) {
        m->source_count=m->placed_count=0;
        m->session.checkpoint=(g_ram[0x1ea2+g_ram[0x13bf]]&0x40)?g_ram[0x13bf]+1u:0;
    }
    CoopGuestPlayer entry;coop_guest_capture(&entry,g_ram);
    /* Mode 7 setup runs after the carried-mount loader. Iggy/Larry replace
     * the entrance with (80,-48); the earlier prepared actor image still
     * holds the previous room's position. Use the completed room entrance. */
    bool prepared=m->entrance_prepared && !(g_ram[0xd9b]&0x80);
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        coop_guest_bind(prepared?&a->guest:&entry,g_ram);
        /* Entry movement/pose belongs to the new room; equipment belongs to
         * the persistent actor. Everyone uses the original entrance point. */
        if(m->room_initialized || a->player!=m->session.primary) {
            g_ram[0x19]=(uint8_t)p->power;g_ram[0xdc2]=(uint8_t)p->reserve;
        }
        if(a->player!=m->session.primary && p->mount==COOP_NO_ENTITY)
            g_ram[0x187a]=g_ram[0x188b]=0;
        g_ram[0x1470]=g_ram[0x148f]=(uint8_t)(p->held_object!=COOP_NO_ENTITY);
        capture(m,a);
        a->pending.count=a->visible.count=0;
        memset(a->fireballs,0,sizeof(a->fireballs));
    }
    m->room=(uint32_t)g_ram[0xce]|((uint32_t)g_ram[0xcf]<<8)|((uint32_t)g_ram[0xd0]<<16);
    m->room_initialized=true;
    m->entrance_prepared=false;
    coop_guest_bind(&primary_actor(m)->guest,g_ram);
    m->mounts_initialized=false;
    m->fireballs_initialized=true;
}
void SmwCoopSimulationBegin(void) {
    memset(damaged_entity,0,sizeof(damaged_entity));
    level_frame=gameplay_stage_started=false;room_request=COOP_NO_PLAYER;
    goal_query=goal_commit=goal_contact=false;goal_height=goal_stars=0;
    keyhole_query=false;
    frozen_goal_bonus=settling_goal_bonus=false;frozen_goal_score=6;
    goal_actor=COOP_NO_PLAYER;goal_entity=COOP_NO_ENTITY;
    scene_request=COOP_NO_PLAYER;
    CoopMachine *m=SmwCoopMachine();if(!m)return;
    unsigned mode=g_ram[0x100];
    if(mode!=0x14) {m->previous_mode=mode;return;}
    if(!m->room_initialized || m->previous_mode!=0x14)initialize_room(m);
    adopt_mounts(m);
    adopt_fireball_banks(m);
    m->previous_mode=mode;level_frame=true;
    end_timer_at_begin=g_ram[0x1493];
    timer_had_time=(g_ram[0xf31]|g_ram[0xf32]|g_ram[0xf33])!=0;
    uint32_t shared_pressed=0;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        uint32_t actions=SNES_PAD_A|SNES_PAD_B|SNES_PAD_X|SNES_PAD_Y|SNES_PAD_SELECT;
        coop_player_input(p,RtlGetPadState((int)a->input_seat),actions);
        shared_pressed|=p->pressed_input;
    }
    if(g_ram[0x1426]) {
        uint32_t menu=shared_pressed&(SNES_PAD_A|SNES_PAD_B|SNES_PAD_X|SNES_PAD_Y|SNES_PAD_START|SNES_PAD_SELECT);
        uint16_t serial=SwapInputBits((uint16_t)menu);
        coop_guest_set_input(g_ram,serial,serial);
    } else if(shared_pressed&SNES_PAD_START)g_ram[0x16]|=0x10;
    /* The original pause handler runs next. Advance timers only when its
     * actual gameplay branch is reached, including the unpause frame. */
    if(!coop_session_begin_frame(&m->session,false))Die("Unable to begin native co-op frame");
    capture(m,primary_actor(m));
}

static void hold_transformations(CoopMachine *m) {
    for(size_t i=0;i<m->actor_count;++i) {
        const CoopActor *a=&m->actors[i];uint8_t animation=0;
        coop_guest_peek(&a->guest,0x71,&animation);
        if(animation>=1 && animation<=4 &&
           coop_player_const(&m->session,a->player)->life==COOP_PLAYING) {
            if(!g_ram[0x9d])g_ram[0x9d]=1;
            return;
        }
    }
}
static void begin_gameplay_stage(CoopMachine *m) {
    if(gameplay_stage_started)return;
    gameplay_stage_started=true;
    /* A completed actor animation may clear the singleton lock while another
     * actor is still transforming. Their own animation code owns its timer;
     * the once-per-world timer loop must remain frozen until all finish. */
    hold_transformations(m);
    bool scene=true;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        uint8_t animation=0;coop_guest_peek(&a->guest,0x71,&animation);
        if(p->life==COOP_PLAYING && animation<5)scene=false;
    }
    bool advances=!scene && !g_ram[0x1426] && !g_ram[0x9d] && !g_ram[0x13fb];
    if(!coop_session_begin_frame(&m->session,advances))Die("Unable to begin native co-op gameplay stage");
}

static void party_pause(CoopMachine *m) {
    if(!(g_ram[0x16]&0x10) || g_ram[0x1493] || g_ram[0x1434] ||
       m->session.outcome!=COOP_CONTINUE)return;
    bool eligible=false;
    for(size_t i=0;i<m->actor_count;++i) {
        uint8_t animation=0;CoopActor *a=&m->actors[i];
        coop_guest_peek(&a->guest,0x71,&animation);
        eligible|=coop_player(&m->session,a->player)->life==COOP_PLAYING && animation<9;
    }
    if(!eligible)return;
    g_ram[0x13d3]=0x3c;g_ram[0x13d4]^=1;
    g_ram[0x1df9]=g_ram[0x13d4]?0x11:0x12;
}

static void tick_secondary_timers(void) {
    /* The world routine immediately preceding C569 already advanced the
     * primary actor and the shared timers. Only audited actor timer fields
     * are advanced here. Mount/global timers are not included. */
    if(g_ram[0x9d])return;
    for(unsigned a=0x1496;a<=0x14a2;++a)
        if(g_ram[a] && !(a==0x1496 && g_ram[0x71]==9))--g_ram[a];
    for(unsigned a=0x14a4;a<=0x14a6;++a)if(g_ram[a])--g_ram[a];
    if(!(g_ram[0x14]&3)) {
        if(g_ram[0x14a9])--g_ram[0x14a9];
        if(g_ram[0x14aa])--g_ram[0x14aa];
    }
}
static CoopActor *mount_target(CoopMachine *m,const CoopEntity *e) {
    if(e->owner!=COOP_NO_PLAYER)return coop_machine_actor(m,e->owner);
    int x=g_ram[0xe4+e->slot]|(g_ram[0x14e0+e->slot]<<8);
    int y=g_ram[0xd8+e->slot]|(g_ram[0x14d4+e->slot]<<8);
    CoopActor *best=NULL;int64_t distance=INT64_MAX;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];const CoopPlayer *p=coop_player_const(&m->session,a->player);
        if(p->life!=COOP_PLAYING || p->mount!=COOP_NO_ENTITY)continue;
        int64_t dx=p->x-x,dy=p->y-y,d=dx*dx+dy*dy;
        if(d<distance || (d==distance && (!best || coop_player_precedes(&m->session,a->player,best->player))))
            best=a,distance=d;
    }
    return best?best:primary_actor(m);
}
static bool mouth_candidate_available(CoopMachine *m,unsigned mouth,unsigned slot) {
    CoopPlayerId rider=normal_entity(m,mouth,false)->owner;
    CoopEntity *object=normal_entity(m,slot,false);
    /* The single-mount ROM can treat another egg/baby as edible. A shared
     * co-op mount or unhatched source reward is never somebody else's food. */
    if(object->type==0x2c || object->type==0x2d || object->type==0x35)return false;
    if((object->flags&(COOP_ENTITY_HELD|COOP_ENTITY_ATTACHED)) && object->owner!=rider)
        return false;
    for(unsigned other=0;other<12;++other)
        if(other!=mouth && coop_mount_mouth_active(g_ram,other) &&
           g_ram[0x160e + other]==slot)return false;
    return true;
}
static bool berry_reserved(CoopMachine *m,unsigned mouth,unsigned x,unsigned y) {
    /* Body bites keep the tile until the native gulp animation. Their private
     * type/coordinates and native timer already survive snapshots. Do not let
     * another mouth claim that same pending tile. */
    for(size_t i=0;i<m->entity_count;++i) {
        const CoopEntity *e=&m->entities[i];
        unsigned bx,by;
        if(e->slot!=mouth && coop_mount_pending_berry(e,g_ram,&bx,&by) &&
           bx==(x&~15u) && by==(y&~15u))return true;
    }
    return false;
}
static void record_body_berry(CpuState *cpu,CoopMachine *m) {
    unsigned slot=cpu->X&255;
    if(slot>=12 || !bound_actor || g_ram[0x9e + slot]!=0x35)
        Die("Native co-op berry contact has no mount context");
    unsigned x=read16(0x18b0),y=read16(0x18b2);
    if(berry_reserved(m,slot,x,y))return;
    if(berry_contact_count==berry_contact_capacity) {
        size_t n=berry_contact_capacity?berry_contact_capacity*2:8;
        if(n<berry_contact_capacity || n>SIZE_MAX/sizeof(*berry_contacts))
            Die("Native co-op berry candidate capacity overflow");
        BerryContact *p=realloc(berry_contacts,n*sizeof(*p));
        if(!p)Die("Native co-op could not collect berry candidates");
        berry_contacts=p;berry_contact_capacity=n;
    }
    BerryContact *c=&berry_contacts[berry_contact_count++];
    *c=(BerryContact){.mount=normal_entity(m,slot,false)->id,.actor=bound_actor->player,
                     .tile=read16(5),.x=x,.y=y,.cpu=*cpu};
    memcpy(c->scratch,g_ram,sizeof(c->scratch));
    const CoopPlayer *p=coop_player_const(&m->session,c->actor);
    int64_t dx=(int64_t)p->x-((x&~15u)+8),dy=(int64_t)p->y-((y&~15u)+8);
    c->distance=(uint64_t)(dx*dx+dy*dy);
}
static void resolve_body_berries(CpuState *cpu,CoopMachine *m,const CpuState *caller) {
    uint8_t sprite=g_ram[0x15e9];
    for(size_t i=0;i<berry_contact_count;++i) {
        BerryContact *c=&berry_contacts[i],*winner=c;
        for(size_t j=0;j<berry_contact_count;++j) {
            BerryContact *other=&berry_contacts[j];
            if(other->tile!=c->tile)continue;
            if(other->distance<winner->distance || (other->distance==winner->distance &&
               (coop_player_precedes(&m->session,other->actor,winner->actor) ||
                (other->actor==winner->actor && other->mount<winner->mount))))winner=other;
        }
        if(winner!=c)continue;
        CoopEntity *mount=coop_machine_entity(m,c->mount);
        if(!mount || mount->type!=0x35 || g_ram[0x14c8+mount->slot]!=8 ||
           g_ram[0x1564+mount->slot] || g_ram[0x160e + mount->slot]<0x80 ||
           berry_reserved(m,mount->slot,c->x,c->y))continue;
        /* A tongue may already have removed this world tile. Never begin a
         * delayed bite against the replacement or an unrelated tile. */
        if(c->tile<0xc800 || c->tile>0xffff || g_ram[c->tile+0x10000] ||
           g_ram[c->tile]!=(c->cpu.A&255))continue;
        CoopActor *a=coop_machine_actor(m,c->actor);
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(mount,g_ram);bound_actor=a;
        memcpy(g_ram,c->scratch,sizeof(c->scratch));restore_registers(cpu,&c->cpu);
        cpu->S=caller->S;g_ram[0x15e9]=(uint8_t)mount->slot;
        put16(0x18b0,c->x);put16(0x18b2,c->y);
        /* Original type, animation and rider alignment; the later original
         * gulp still removes the tile and performs its one shared reward. */
        guest_jsr(cpu,0x02d1ca);
        coop_mount_capture(mount,g_ram);capture(m,a);
    }
    g_ram[0x15e9]=sprite;
}
static void trace_mouth_contact(CoopMachine *m,const MouthContact *c,unsigned phase) {
    static bool initialized;static FILE *file;
    if(!initialized) {
        initialized=true;const char *path=getenv("SMW_COOP_MOUTH_TRACE");
        if(path && *path)file=fopen(path,"wb");
        if(file) {
            setvbuf(file,NULL,_IOFBF,1024*1024);
            fputs("frame,actor,mount,object,mount_slot,object_slot,distance,phase,mouth,status\n",file);
        }
    }
    if(file)fprintf(file,"%llu,%u,%u,%u,%u,%u,%llu,%u,%u,%u\n",
        (unsigned long long)m->session.frame,c->actor,c->mount,c->object,c->cpu.X&255,c->cpu.Y&255,
        (unsigned long long)c->distance,phase,g_ram[0x160e + (c->cpu.X&255)],
        g_ram[0x14c8+(c->cpu.Y&255)]);
}
static void record_mouth_contact(CpuState *cpu,CoopMachine *m) {
    unsigned mouth=cpu->X&255,slot=cpu->Y&255;
    if(mouth>=12 || slot>=12 || !bound_actor)Die("Native co-op mouth contact has no owner context");
    CoopEntityId mount=normal_entity(m,mouth,false)->id;
    CoopEntityId object=normal_entity(m,slot,false)->id;
    for(size_t i=0;i<mouth_contact_count;++i)
        if(mouth_contacts[i].mount==mount && mouth_contacts[i].object==object)return;
    if(mouth_contact_count==mouth_contact_capacity) {
        size_t n=mouth_contact_capacity?mouth_contact_capacity*2:16;
        if(n<mouth_contact_capacity || n>SIZE_MAX/sizeof(*mouth_contacts))
            Die("Native co-op tongue candidate capacity overflow");
        MouthContact *p=realloc(mouth_contacts,n*sizeof(*p));
        if(!p)Die("Native co-op could not collect tongue candidates");
        mouth_contacts=p;mouth_contact_capacity=n;
    }
    MouthContact *c=&mouth_contacts[mouth_contact_count++];
    *c=(MouthContact){.mount=mount,.object=object,.actor=bound_actor->player,.cpu=*cpu};
    memcpy(c->scratch,g_ram,sizeof(c->scratch));
    const CoopPlayer *p=coop_player_const(&m->session,c->actor);
    int x=(g_ram[4]|(g_ram[10]<<8))+g_ram[6]/2;
    int y=(g_ram[5]|(g_ram[11]<<8))+g_ram[7]/2;
    int64_t dx=(int64_t)p->x-x,dy=(int64_t)p->y-y;
    c->distance=(uint64_t)(dx*dx+dy*dy);
    trace_mouth_contact(m,c,0);
}
static void resolve_mouth_contacts(CpuState *cpu,CoopMachine *m,const CpuState *caller) {
    uint8_t sprite=g_ram[0x15e9],track=g_ram[0x185e];
    /* Preserve the ROM's descending object scan. A mouth that wins an object
     * is unavailable for subsequent objects; eligible contenders for each
     * object use distance, primary/stable player, then stable mount identity. */
    for(unsigned n=12;n;--n) {
        unsigned slot=n-1;MouthContact *winner=NULL;
        for(size_t i=0;i<mouth_contact_count;++i) {
            MouthContact *c=&mouth_contacts[i];
            if((c->cpu.Y&255)!=slot)continue;
            CoopEntity *mount=coop_machine_entity(m,c->mount),*object=coop_machine_entity(m,c->object);
            if(!mount || !object || object->slot!=slot || mount->type!=0x35 ||
               g_ram[0x14c8+mount->slot]!=8 || g_ram[0x160e + mount->slot]<0x80 ||
               g_ram[0x14c8+slot]<8 || !mouth_candidate_available(m,mount->slot,slot))continue;
            if(!winner || c->distance<winner->distance || (c->distance==winner->distance &&
               (coop_player_precedes(&m->session,c->actor,winner->actor) ||
                (c->actor==winner->actor && c->mount<winner->mount))))winner=c;
        }
        if(!winner)continue;
        CoopActor *a=coop_machine_actor(m,winner->actor);
        CoopEntity *mount=coop_machine_entity(m,winner->mount);
        bool unrelated=mount->owner==COOP_NO_PLAYER && actor_mount(m,a)!=NULL;
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(mount,g_ram);bound_actor=a;
        if(unrelated)g_ram[0x187a]=g_ram[0x72]=0;
        memcpy(g_ram,winner->scratch,sizeof(winner->scratch));
        restore_registers(cpu,&winner->cpu);
        cpu->S=caller->S; /* the query's enclosing draw calls already returned */
        g_ram[0x15e9]=(uint8_t)mount->slot;
        trace_mouth_contact(m,winner,1);
        guest_jsr(cpu,0x01f59b);
        mount=coop_machine_entity(m,winner->mount); /* Pokey may allocate a sprite */
        if(!mount)Die("Native co-op winning tongue lost its mount");
        coop_mount_capture(mount,g_ram);
        if(!unrelated)capture(m,a);
        trace_mouth_contact(m,winner,2);
    }
    g_ram[0x15e9]=sprite;g_ram[0x185e]=track;
}
static void draw_mounts(CpuState *cpu,CoopMachine *m) {
    CpuState caller=*cpu;uint8_t scratch[16],oam[0x2a0];
    memcpy(scratch,g_ram,sizeof(scratch));memcpy(oam,g_ram+0x200,sizeof(oam));
    CoopActor *primary=primary_actor(m);capture(m,primary);
    ++mount_draw_depth;mouth_contact_count=berry_contact_count=0;collecting_mouth_contacts=true;
    for(unsigned slot=0;slot<12;++slot) {
        CoopEntity *e=coop_machine_entity_slot(m,COOP_ENTITY_NORMAL,slot);
        if(!e || e->type!=0x35 || !g_ram[0x14c8+slot])continue;
        e->pending.count=0;
        CoopActor *a=mount_target(m,e);
        CoopPlayer *p=coop_player(&m->session,a->player);
        if(e->owner!=COOP_NO_PLAYER && p->life!=COOP_PLAYING)continue;
        bool unrelated=e->owner==COOP_NO_PLAYER && p->mount!=COOP_NO_ENTITY;
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(e,g_ram);
        /* The ROM draws/updates mouths before C569's actor motion. Primary
         * input has already been decoded, but a secondary image otherwise
         * still holds last frame's buttons at this earlier native stage. */
        coop_guest_set_input(g_ram,SwapInputBits((uint16_t)p->held_input),
                             SwapInputBits((uint16_t)p->pressed_input));
        if(unrelated)g_ram[0x187a]=g_ram[0x72]=0;
        memcpy(g_ram,scratch,sizeof(scratch));
        for(unsigned i=0;i<128;++i)g_ram[0x201+i*4]=0xf0;
        restore_registers(cpu,&caller);bound_actor=a;
        cpu_push_jsl_return_frame(cpu);
        if(!native_guest_call(cpu,0x01ea70,3) || cpu->S!=caller.S)
            Die("Native co-op mount graphics failed its return contract");
        /* The native draw prepares private dynamic head/body tiles. Capture
         * before another Yoshi chooses different tiles for those DMA slots. */
        e=coop_machine_entity_slot(m,COOP_ENTITY_NORMAL,slot);
        if(!e)Die("Native co-op mount disappeared while drawing");
        g_ram[0xd84]=10;
        SmwCoopCaptureMount(&e->pending,g_ram[0xe4+slot]|(g_ram[0x14e0+slot]<<8),
                           g_ram[0xd8+slot]|(g_ram[0x14d4+slot]<<8));
        coop_mount_capture(e,g_ram);
        if(!unrelated) {mount_owner(m,e,a);capture(m,a);}
    }
    collecting_mouth_contacts=false;
    resolve_body_berries(cpu,m,&caller);
    resolve_mouth_contacts(cpu,m,&caller);
    --mount_draw_depth;bound_actor=NULL;
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));memcpy(g_ram+0x200,oam,sizeof(oam));
    coop_guest_bind(&primary->guest,g_ram);restore_primary_mount(m);
    if(!g_ram[0x187a]) {g_ram[0x188b]=0;capture(m,primary);}
}
static void draw_secondary_players(CpuState *cpu,CoopMachine *m) {
    CpuState caller=*cpu;
    uint8_t scratch[16],oam[0x2a0];
    memcpy(scratch,g_ram,sizeof(scratch));memcpy(oam,g_ram+0x200,sizeof(oam));
    uint8_t turn=g_ram[0xdb3];
    CoopActor *primary=primary_actor(m);capture(m,primary);
    ++player_call_depth;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        if(a==primary)continue;
        a->pending.count=0;
        if(p->life!=COOP_PLAYING && p->life!=COOP_DYING)continue;
        coop_guest_bind(&a->guest,g_ram);
        /* The secondary body entry skips 01:EA70, which clears this Yoshi
         * saddle offset before stock drawing. An on-foot actor must not keep
         * the mounted anchor's offset after recovery (including old states). */
        if(!g_ram[0x187a])g_ram[0x188b]=0;
        memcpy(g_ram,scratch,sizeof(scratch));
        for(unsigned slot=0;slot<128;++slot)g_ram[0x201+slot*4]=0xf0;
        g_ram[0xdb3]=(uint8_t)(p->character==1);
        restore_registers(cpu,&caller);
        /* Enter the body/cape stage after Yoshi and shared star music work.
         * Its bank-save/RTL epilogue requires the original one-byte DB frame. */
        cpu_push_jsl_return_frame(cpu);
        cpu_write8(cpu,0,cpu->S,cpu->DB);--cpu->S;cpu->DB=0;cpu->PB=0;
        unsigned star=g_ram[0x1490];
        uint32_t entry=0x00e314;
        if(g_ram[0x149b])entry=0x00e308;
        else if(star) {
            if(g_ram[0x78]!=0xff && !(g_ram[0x14]&3))--g_ram[0x1490];
            entry=star>0x1e?0x00e30c:0x00e308;
            cpu->A=(cpu->A&0xff00)|g_ram[0x13];
        }
        /* The body inherits PlayerDraw before its saved DB byte. This is
         * the engine's native tail-call frame, not a four-byte return ABI. */
        cpu_tailcall_inherit_return_context((uint16_t)(caller.S-3),3);
        if(!native_guest_call(cpu,entry,3) || cpu->S!=caller.S)
            Die("Native co-op player draw failed its guest return contract");
        SmwCoopCaptureVisual(&a->pending);capture(m,a);
    }
    --player_call_depth;
    restore_registers(cpu,&caller);
    memcpy(g_ram,scratch,sizeof(scratch));memcpy(g_ram+0x200,oam,sizeof(oam));
    g_ram[0xdb3]=turn;coop_guest_bind(&primary->guest,g_ram);
}
static void redraw_secondary_actor(CpuState *cpu,CoopMachine *m) {
    /* A solid's native contact may redraw its bound rider. This is not the
     * frame's roster-wide draw: capturing that image as primary would copy
     * the secondary rider's position/equipment into the primary actor. */
    CoopActor *a=bound_actor;CpuState caller=*cpu;
    uint8_t scratch[16],oam[0x2a0],turn=g_ram[0xdb3];
    memcpy(scratch,g_ram,sizeof(scratch));memcpy(oam,g_ram+0x200,sizeof(oam));
    for(unsigned slot=0;slot<128;++slot)g_ram[0x201+slot*4]=0xf0;
    g_ram[0xdb3]=(uint8_t)(coop_player(&m->session,a->player)->character==1);
    ++player_call_depth;cpu_push_jsl_return_frame(cpu);
    if(!native_guest_call(cpu,0x00e2bd,3) || cpu->S!=caller.S)
        Die("Native co-op rider redraw failed its guest return contract");
    --player_call_depth;SmwCoopCaptureVisual(&a->pending);capture(m,a);
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    memcpy(g_ram+0x200,oam,sizeof(oam));g_ram[0xdb3]=turn;
}
static void run_player_routines(CpuState *cpu,CoopMachine *m) {
    CpuState caller=*cpu;
    uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    uint8_t turn=g_ram[0xdb3];
    CoopActor *primary=primary_actor(m);
    CoopEntity *primary_mount=actor_mount(m,primary);
    if(primary_mount)coop_mount_capture(primary_mount,g_ram); /* native world timer tick */
    /* Primary timers and animation graphics changed since frame begin. */
    if(coop_player(&m->session,primary->player)->life==COOP_DYING) {
        /* C47E normally cannot tick this timer during death, because stock
         * death freezes the world. The co-op death stage owns its cadence. */
        uint8_t timer=0;coop_guest_peek(&primary->guest,0x1496,&timer);
        g_ram[0x1496]=timer;
    }
    capture(m,primary);
    ++player_call_depth;
    for(size_t i=0;i<=m->actor_count;++i) {
        CoopActor *a=i?&m->actors[i-1]:primary;
        if(i && a==primary)continue;
        CoopPlayer *p=coop_player(&m->session,a->player);
        if(p->life!=COOP_PLAYING && p->life!=COOP_DYING)continue;
        coop_guest_bind(&a->guest,g_ram);
        CoopEntity *mount=actor_mount(m,a);coop_mount_bind(mount,g_ram);
        if(a!=primary) {
            memcpy(g_ram+0xd1,g_ram+0x94,4); /* AdvancePlayerPosition */
            /* C47E clears this per-frame clipping mask for the primary.
             * A platform hides the earlier draw after redrawing its rider;
             * carrying that mask into the next actor step hides them forever. */
            g_ram[0x78]=0;
            tick_secondary_timers();
            if(mount && !g_ram[0x9d] && g_ram[0x14a3])--g_ram[0x14a3];
        }
        /* This selector also indexes score/progression. Character identity
         * is only bound for graphics; gameplay uses the shared party slot. */
        g_ram[0xdb3]=0;
        coop_guest_set_input(g_ram,SwapInputBits((uint16_t)p->held_input),
                             SwapInputBits((uint16_t)p->pressed_input));
        restore_registers(cpu,&caller);
        memcpy(g_ram,scratch,sizeof(scratch));
        cpu_push_jsr_return_frame(cpu);
        bound_actor=a;
        uint8_t end_timer=g_ram[0x1493];
        if(!native_guest_call(cpu,0x00c569,2))Die("Native co-op player routine failed to return");
        if(!end_timer && g_ram[0x1493])scene_request=a->player;
        bound_actor=NULL;
        if(cpu->S!=caller.S)Die("Native co-op player routine unbalanced the guest stack");
        capture(m,a);
        hold_transformations(m);
        mount=actor_mount(m,a);if(mount)coop_mount_capture(mount,g_ram);
        if(g_ram[0x100]!=0x14)break;
    }
    --player_call_depth;
    restore_registers(cpu,&caller);
    memcpy(g_ram,scratch,sizeof(scratch));g_ram[0xdb3]=turn;
    coop_guest_bind(&primary->guest,g_ram);
    restore_primary_mount(m);
}
static void trace_normal_contact(const CoopMachine *m,const CoopActor *actor,unsigned slot,unsigned phase) {
    const char *path=getenv("SMW_COOP_CONTACT_TRACE");
    static FILE *trace;
    if(path && *path && !trace) {
        trace=fopen(path,"w");
        if(trace)fputs("frame,world_frame,phase,player,slot,type,status,sprite_x,sprite_y,sprite_vx,sprite_vy,offscreen_x,offscreen_y,camera_x,camera_y,player_x,player_y,previous_y,player_vx,player_vy,power,animation,in_air,contact_timer,carrying,input,behind_net,sprite_behind,lock,tweaker_a,tweaker_d\n",trace);
    }
    if(!trace)return;
    fprintf(trace,"%llu,%u,%u,%u,%u,%u,%u,%u,%u,%d,%d,%u,%u,%u,%u,%u,%u,%u,%d,%d,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
        (unsigned long long)m->session.frame,g_ram[0x14],phase,actor->player,slot,
        g_ram[0x9e + slot],g_ram[0x14c8+slot],g_ram[0xe4+slot]|(g_ram[0x14e0+slot]<<8),
        g_ram[0xd8+slot]|(g_ram[0x14d4+slot]<<8),(int8_t)g_ram[0xb6+slot],(int8_t)g_ram[0xaa+slot],
        g_ram[0x15a0+slot],g_ram[0x186c+slot],read16(0x1a),read16(0x1c),
        read16(0x94),read16(0x96),read16(0xd3),(int8_t)g_ram[0x7b],(int8_t)g_ram[0x7d],
        g_ram[0x19],g_ram[0x71],g_ram[0x72],g_ram[0x154c+slot],g_ram[0x148f],g_ram[0x15],
        g_ram[0x13f9],g_ram[0x1632+slot],g_ram[0x9d],g_ram[0x1656+slot],g_ram[0x167a+slot]);
    fflush(trace);
}
typedef struct NativeContact {
    CoopActor *actor;
    NativeContactKind kind;
    uint64_t distance;
    uint8_t scratch[16];
} NativeContact;

static uint8_t *contact_audit_buffer(void) {
    static bool initialized;static uint8_t *image;
    if(!initialized) {
        initialized=true;const char *on=getenv("SMW_COOP_QUERY_AUDIT");
        if(on && *on && strcmp(on,"0")) {
            image=malloc(0x20000);
            if(!image)Die("Native co-op could not allocate its contact query audit");
        }
    }
    return image;
}
static void audit_contact_query(const uint8_t *before,unsigned slot) {
    if(!before)return;
    for(unsigned at=0;at<0x20000;++at) {
        /* Native scratch, the observed call-stack area, and the two audited
         * prefix writes. GameMode ($0100) is deliberately NOT excluded. */
        if(at<16 || (at>=0x1c0 && at<0x200) || at==0x154c+slot || at==0x18d2)continue;
        if(before[at]!=g_ram[at]) {
            char error[96];
            snprintf(error,sizeof(error),"Native co-op contact query changed non-query WRAM at $%05X",at);
            Die(error);
        }
    }
    ++contact_query_audits;
}

static void trace_arbitration(CoopMachine *m,unsigned slot,const NativeContact *c,
                              unsigned phase,bool winner) {
    static bool initialized;static FILE *trace;
    if(!initialized) {
        initialized=true;const char *path=getenv("SMW_COOP_ARBITRATION_TRACE");
        if(path && *path)trace=fopen(path,"w");
        if(trace) {
            setvbuf(trace,NULL,_IOFBF,1024*1024);
            fputs("frame,slot,player,kind,phase,winner,status,type,x,y,vy,animation,carry,chain,score,lives,cooldown,distance,power,reserve,star,rewards,coins,query_audits\n",trace);
        }
    }
    if(!trace)return;
    unsigned score=g_ram[0xf34]|(g_ram[0xf35]<<8)|(g_ram[0xf36]<<16);
    unsigned rewards=0;for(unsigned i=0;i<6;++i)rewards+=g_ram[0x16e1+i]!=0;
    fprintf(trace,"%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%u,%u,%u,%u,%u,%u,%llu,%u,%u,%u,%u,%u,%llu\n",
        (unsigned long long)m->session.frame,slot,c->actor->player,c->kind,phase,winner,
        g_ram[0x14c8+slot],g_ram[0x9e + slot],read16(0x94),read16(0x96),
        (int8_t)g_ram[0x7d],g_ram[0x71],g_ram[0x148f],g_ram[0x1697],
        score,g_ram[0xdbe],g_ram[0x154c+slot],(unsigned long long)c->distance,
        g_ram[0x19],g_ram[0xdc2],g_ram[0x1490],rewards,g_ram[0xdbf],
        (unsigned long long)contact_query_audits);
}

static uint32_t contact_response_hook(uint32_t pc,unsigned slot) {
    if(contact_bounce_only && (pc==0x01a935 || pc==0x01a95d)) {
        /* CODE_01AB46 increments this actor's chain before giving the shared
         * reward. Every stomper retains its chain, but only the winner awards. */
        ++g_ram[0x1697];return 0x01a91b;
    }
    if(!contact_query)return 0;
    if(powerup_query) {
        if(pc!=0x01c4c6)return 0;
        queried_contact=CONTACT_POWERUP;return 0x01c4fa;
    }
    switch(pc) {
    case 0x01a847:queried_contact=CONTACT_STAR;break;
    case 0x01a8d8:queried_contact=CONTACT_BOUNCE;break;
    case 0x01a8e6:
        queried_contact=g_ram[0x13ed] && !(g_ram[0x190f+slot]&4)?
            CONTACT_SLIDE:CONTACT_SIDE;break;
    case 0x01a924:queried_contact=CONTACT_SPIN;break;
    case 0x01a947:queried_contact=CONTACT_STOMP;break;
    case 0x01aa66:queried_contact=CONTACT_PICKUP;break;
    case 0x01aa74:queried_contact=CONTACT_LOOSE;break;
    default:return 0;
    }
    return 0x01a91b; /* balanced RTS, before this response has any effects */
}

static void commit_contact(CpuState *cpu,CoopMachine *m,unsigned slot,
                           const CpuState *caller,NativeContact *c,
                           uint32_t entry,bool winner,bool bounce_only) {
    restore_registers(cpu,caller);
    memcpy(g_ram,c->scratch,sizeof(c->scratch));
    coop_guest_bind(&c->actor->guest,g_ram);
    coop_mount_bind(actor_mount(m,c->actor),g_ram);bound_actor=c->actor;
    if(entry!=0x01a7e4 && entry!=0x01c4ac)g_ram[0x18d2]=0; /* non-star prefix */
    trace_arbitration(m,slot,c,0,winner);
    if(winner && (c->kind==CONTACT_STAR || c->kind==CONTACT_SLIDE ||
                  c->kind==CONTACT_SPIN || c->kind==CONTACT_STOMP))
        damaged_entity[slot]=normal_entity(m,slot,false)->id;
    contact_bounce_only=bounce_only;
    guest_jsr(cpu,entry);
    contact_bounce_only=false;
    trace_arbitration(m,slot,c,1,winner);
    capture(m,c->actor);
    CoopEntity *mount=actor_mount(m,c->actor);if(mount)coop_mount_capture(mount,g_ram);
    if(g_ram[0x14c8+slot]==0x0b)
        claim_carried(m,normal_entity(m,slot,false),c->actor);
}

static bool collect_native_contacts(CpuState *cpu,CoopMachine *m,bool powerup) {
    unsigned slot=cpu->X&255;
    /* Custom-contact callers consume carry and run their own response.
     * Their individual adapters must retain that caller continuation. */
    if(slot>=12 || (!powerup && (g_ram[0x167a+slot]&0x80)) || !bound_actor)return false;
    CoopActor *original=bound_actor;capture(m,original);
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    uint8_t cooldown=g_ram[0x154c+slot];
    uint8_t knockback=g_ram[0x187b+slot];
    NativeContact *contacts=calloc(m->actor_count,sizeof(*contacts));
    if(!contacts)Die("Native co-op could not collect sprite contacts");
    size_t count=0;NativeContact *winner=NULL;
    int x=(g_ram[0xe4+slot]|(g_ram[0x14e0+slot]<<8))+8;
    int y=(g_ram[0xd8+slot]|(g_ram[0x14d4+slot]<<8))+8;
    uint32_t entry=powerup?0x01c4ac:0x01a7e4;
    uint8_t *audit=contact_audit_buffer();
    ++contact_call_depth;contact_query=true;powerup_query=powerup;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];const CoopPlayer *p=coop_player_const(&m->session,a->player);
        if(p->life!=COOP_PLAYING)continue;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(actor_mount(m,a),g_ram);
        bound_actor=a;queried_contact=CONTACT_NONE;
        if(audit)memcpy(audit,g_ram,0x20000);
        guest_jsr(cpu,entry);
        audit_contact_query(audit,slot);
        /* The audited query writes only scratch/stack, the actor's star-chain
         * reset and this shared contact timer. No response is allowed to run. */
        g_ram[0x154c+slot]=cooldown;
        capture(m,a); /* retain the native actor-local star-chain reset */
        if(queried_contact==CONTACT_NONE)continue;
        NativeContact *c=&contacts[count++];
        c->actor=a;c->kind=queried_contact;
        int64_t dx=(int64_t)p->x-x,dy=(int64_t)p->y-y;
        c->distance=(uint64_t)(dx*dx+dy*dy);memcpy(c->scratch,g_ram,sizeof(c->scratch));
        if(c->kind==CONTACT_SIDE || c->kind==CONTACT_BOUNCE)continue;
        /* A real eligible grab beats a non-grabbing loose-object contact.
         * Among eligible grabs/attacks, distance then primary/stable ID wins. */
        if(!winner || (c->kind==CONTACT_PICKUP && winner->kind!=CONTACT_PICKUP) ||
           ((c->kind==CONTACT_PICKUP)==(winner->kind==CONTACT_PICKUP) &&
            (c->distance<winner->distance || (c->distance==winner->distance &&
             coop_player_precedes(&m->session,a->player,winner->actor->player)))))winner=c;
    }
    contact_query=powerup_query=false;
    for(size_t i=0;i<count;++i) {
        coop_guest_bind(&contacts[i].actor->guest,g_ram);
        trace_arbitration(m,slot,&contacts[i],2,&contacts[i]==winner);
    }
    /* Side damage is per actor. Resolve against the still-original enemy,
     * before a winning stomp/star changes its type or status. */
    for(size_t i=0;i<count;++i)if(contacts[i].kind==CONTACT_SIDE)
        commit_contact(cpu,m,slot,&caller,&contacts[i],0x01a8e6,false,false);
    if(winner)commit_contact(cpu,m,slot,&caller,winner,entry,true,false);
    if(count && !cooldown && !winner)
        g_ram[0x154c+slot]=8;
    for(size_t i=0;i<count;++i) {
        NativeContact *c=&contacts[i];if(c==winner)continue;
        uint32_t entry=c->kind==CONTACT_STOMP?0x01a947:
            c->kind==CONTACT_SPIN?0x01a924:c->kind==CONTACT_BOUNCE?0x01a8d8:0;
        if(!entry)continue;
        uint8_t after=g_ram[0x187b+slot];g_ram[0x187b+slot]=knockback;
        commit_contact(cpu,m,slot,&caller,c,entry,false,true);
        g_ram[0x187b+slot]=after;
    }
    free(contacts);--contact_call_depth;
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&original->guest,g_ram);coop_mount_bind(actor_mount(m,original),g_ram);
    bound_actor=original;
    return true;
}

/* Chuck uses the custom carry-return contact API, followed by its own stomp
 * counter and side damage. Run the original clipping for every actor before
 * any response; replaying the whole sprite would also advance its AI/motion. */
static void collect_chuck_contacts(CpuState *cpu,CoopMachine *m) {
    unsigned slot=cpu->X&255;
    if(slot>=12 || !bound_actor)Die("Native co-op Chuck contact has no sprite context");
    if(g_ram[0x1564+slot])return;
    CoopActor *original=bound_actor;capture(m,original);
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    NativeContact *contacts=calloc(m->actor_count,sizeof(*contacts)),*winner=NULL;
    if(!contacts)Die("Native co-op could not collect Chuck contacts");
    size_t count=0;uint8_t *audit=contact_audit_buffer();
    int x=(g_ram[0xe4+slot]|(g_ram[0x14e0+slot]<<8))+8;
    int y=(g_ram[0xd8+slot]|(g_ram[0x14d4+slot]<<8))+16;
    ++chuck_contact_depth;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];const CoopPlayer *p=coop_player_const(&m->session,a->player);
        if(p->life!=COOP_PLAYING)continue;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(actor_mount(m,a),g_ram);bound_actor=a;
        if(audit)memcpy(audit,g_ram,0x20000);
        guest_jsr(cpu,0x01a7e4); /* custom clipping returns carry, no response */
        audit_contact_query(audit,slot);
        if(!cpu->_flag_C)continue;
        NativeContact *c=&contacts[count++];c->actor=a;
        if(g_ram[0x1490])c->kind=CONTACT_STAR;
        else {
            guest_jsr(cpu,0x02d50c); /* Chuck's original vertical-position query */
            c->kind=((uint8_t)(g_ram[14]-0xec)&0x80)?CONTACT_STOMP:CONTACT_SIDE;
        }
        memcpy(c->scratch,g_ram,sizeof(c->scratch));
        int64_t dx=(int64_t)p->x-x,dy=(int64_t)p->y-y;
        c->distance=(uint64_t)(dx*dx+dy*dy);
        if(c->kind!=CONTACT_SIDE && (!winner || c->distance<winner->distance ||
           (c->distance==winner->distance && coop_player_precedes(&m->session,a->player,winner->actor->player))))winner=c;
        trace_arbitration(m,slot,c,2,false);
    }
    /* A side hit belongs to each touching actor. Winning attacks mutate the
     * shared enemy once; all valid stompers retain the native jump response. */
    for(unsigned pass=0;pass<3;++pass)for(size_t i=0;i<count;++i) {
        NativeContact *c=&contacts[i];
        bool side=c->kind==CONTACT_SIDE,win=c==winner;
        if((pass==0 && !side) || (pass==1 && !win) ||
           (pass==2 && (side || win || c->kind!=CONTACT_STOMP)))continue;
        CoopEntityId id=normal_entity(m,slot,false)->id;
        bool duplicate=!side && (!win || damaged_entity[slot]==id);
        if(duplicate && c->kind==CONTACT_STAR)continue;
        restore_registers(cpu,&caller);memcpy(g_ram,c->scratch,sizeof(c->scratch));
        coop_guest_bind(&c->actor->guest,g_ram);coop_mount_bind(actor_mount(m,c->actor),g_ram);
        bound_actor=c->actor;
        uint8_t state=g_ram[0xc2+slot],cooldown=g_ram[0x1564+slot];
        if(duplicate) {
            /* The native hurt-state guard is after DisplayContactGfx and
             * BoostMarioSpeed, before its counter/reward. Scope it to this
             * extra bounce, including a simultaneous final killing stomp. */
            g_ram[0xc2+slot]=3;g_ram[0x1564+slot]=0;
        }
        trace_normal_contact(m,c->actor,slot,0);
        trace_arbitration(m,slot,c,0,win);
        guest_jsr(cpu,side?0x02c810:0x02c79d);
        if(duplicate) {g_ram[0xc2+slot]=state;g_ram[0x1564+slot]=cooldown;}
        else if(!side)damaged_entity[slot]=id;
        trace_arbitration(m,slot,c,1,win);
        trace_normal_contact(m,c->actor,slot,1);
        capture(m,c->actor);
        CoopEntity *mount=actor_mount(m,c->actor);if(mount)coop_mount_capture(mount,g_ram);
    }
    free(contacts);--chuck_contact_depth;
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&original->guest,g_ram);coop_mount_bind(actor_mount(m,original),g_ram);
    bound_actor=original;
}

static void run_cape_contacts(CpuState *cpu,CoopMachine *m) {
    CoopActor *saved_actor=bound_actor;
    CoopActor *original=bound_actor?bound_actor:primary_actor(m);capture(m,original);
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    ++cape_contact_depth;
    CoopPlayerId previous=COOP_NO_PLAYER;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=next_ordered_actor(m,previous);previous=a->player;
        if(coop_player_const(&m->session,a->player)->life!=COOP_PLAYING)continue;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(actor_mount(m,a),g_ram);bound_actor=a;
        guest_jsr(cpu,0x0294f5); /* original enemy, extended-object and block work */
        capture(m,a);
        CoopEntity *mount=actor_mount(m,a);if(mount)coop_mount_capture(mount,g_ram);
    }
    --cape_contact_depth;restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&original->guest,g_ram);coop_mount_bind(actor_mount(m,original),g_ram);
    bound_actor=saved_actor;
}

static bool run_platform_contacts(CpuState *cpu,CoopMachine *m,uint32_t entry) {
    CoopActor *original=bound_actor;capture(m,original);
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    bool occupied=false;++platform_contact_depth;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];
        if(coop_player_const(&m->session,a->player)->life!=COOP_PLAYING)continue;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(actor_mount(m,a),g_ram);bound_actor=a;
        guest_jsr(cpu,entry); /* native placement and platform-motion delta */
        occupied|=cpu->_flag_C!=0;capture(m,a);
        CoopEntity *mount=actor_mount(m,a);if(mount)coop_mount_capture(mount,g_ram);
    }
    --platform_contact_depth;restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&original->guest,g_ram);coop_mount_bind(actor_mount(m,original),g_ram);
    bound_actor=original;cpu->_flag_C=occupied;
    cpu->P=(uint8_t)((cpu->P&~1u)|(occupied?1u:0u));
    return occupied;
}
static void run_rotating_platform_contacts(CpuState *cpu,CoopMachine *m) {
    CoopActor *original=bound_actor;capture(m,original);
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    unsigned slot=cpu->X&255;
    uint8_t speed=g_ram[0x1504+slot],contact=g_ram[0x160e + slot],standing=g_ram[0x1602+slot];
    uint8_t next_speed=speed,next_contact=0,next_standing=0;
    ++platform_contact_depth;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];
        if(coop_player_const(&m->session,a->player)->life!=COOP_PLAYING)continue;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(actor_mount(m,a),g_ram);bound_actor=a;
        /* Every rider observes the same world step. The ROM's contact tail
         * places/carries that actor and may accelerate the shared platform;
         * it must not charge the same acceleration once per rider. */
        g_ram[0x1504+slot]=speed;g_ram[0x160e + slot]=contact;g_ram[0x1602+slot]=standing;
        guest_jsr(cpu,0x01c9ec);
        next_contact|=g_ram[0x160e + slot];next_standing|=g_ram[0x1602+slot];
        if(g_ram[0x1504+slot]!=speed)next_speed=g_ram[0x1504+slot];
        capture(m,a);
        CoopEntity *mount=actor_mount(m,a);if(mount)coop_mount_capture(mount,g_ram);
    }
    g_ram[0x1504+slot]=next_speed;g_ram[0x160e + slot]=next_contact;g_ram[0x1602+slot]=next_standing;
    --platform_contact_depth;restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&original->guest,g_ram);coop_mount_bind(actor_mount(m,original),g_ram);
    bound_actor=original;
}
typedef struct ExtendedContact {
    CoopActor *actor;
    uint64_t distance;
    uint8_t scratch[16];
    bool star;
} ExtendedContact;

static void trace_extended_contact(CoopMachine *m,unsigned slot,const ExtendedContact *c,
                                   unsigned phase,bool committed) {
    static bool initialized;static FILE *file;
    if(!initialized) {
        initialized=true;const char *path=getenv("SMW_COOP_EXTENDED_TRACE");
        if(path && *path)file=fopen(path,"wb");
        if(file) {
            setvbuf(file,NULL,_IOFBF,1024*1024);
            fputs("frame,slot,player,phase,committed,type,power,animation,star,riding,coins,cloud_coins,query_audits\n",file);
        }
    }
    if(file)fprintf(file,"%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu\n",
        (unsigned long long)m->session.frame,slot,c->actor->player,phase,committed,
        g_ram[0x170b+slot],g_ram[0x19],g_ram[0x71],g_ram[0x1490],g_ram[0x187a],
        g_ram[0xdbf],g_ram[0x18e3],(unsigned long long)contact_query_audits);
}

static void collect_extended_contacts(CpuState *cpu,CoopMachine *m) {
    /* 02:A3F6 is only the shared extended-object contact stage. Motion,
     * gravity, timers and graphics remain in the original once-per-world
     * callers. All candidates are queried before any response changes the
     * projectile (a star turns it into smoke) or starts a transformation. */
    unsigned slot=cpu->X&255;
    if(slot>=10)Die("Native co-op extended contact slot is out of range");
    CoopActor *saved_actor=bound_actor,*original=saved_actor?saved_actor:primary_actor(m);
    capture(m,original);
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    ExtendedContact *contacts=calloc(m->actor_count,sizeof(*contacts)),*winner=NULL;
    if(!contacts)Die("Native co-op could not collect extended contacts");
    size_t count=0;bool coin=g_ram[0x170b+slot]==0x0a;
    uint8_t *audit=contact_audit_buffer();
    ++extended_contact_depth;extended_contact_query=true;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];const CoopPlayer *p=coop_player_const(&m->session,a->player);
        if(p->life!=COOP_PLAYING)continue;
        restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
        coop_guest_bind(&a->guest,g_ram);coop_mount_bind(actor_mount(m,a),g_ram);
        bound_actor=a;extended_contact_found=false;
        if(audit)memcpy(audit,g_ram,0x20000);
        guest_jsr(cpu,0x02a3f6);
        if(audit) {
            for(unsigned at=16;at<0x20000;++at) {
                if(at>=0x1c0 && at<0x200)continue;
                if(audit[at]!=g_ram[at])Die("Native co-op extended query changed non-query WRAM");
            }
            ++contact_query_audits;
        }
        if(!extended_contact_found)continue;
        ExtendedContact *c=&contacts[count++];c->actor=a;c->star=g_ram[0x1490]!=0;
        /* Use the native queried projectile clipping rectangle's center,
         * including its full high bytes, for pickup/attack tie resolution. */
        int x=(g_ram[4]|(g_ram[10]<<8))+g_ram[6]/2;
        int y=(g_ram[5]|(g_ram[11]<<8))+g_ram[7]/2;
        int64_t dx=(int64_t)p->x-x,dy=(int64_t)p->y-y;
        c->distance=(uint64_t)(dx*dx+dy*dy);memcpy(c->scratch,g_ram,sizeof(c->scratch));
        if((coin || c->star) && (!winner || c->distance<winner->distance ||
           (c->distance==winner->distance && coop_player_precedes(&m->session,a->player,winner->actor->player))))
            winner=c;
    }
    extended_contact_query=false;
    /* Every vulnerable actor receives the original response against the
     * unmodified hazard. Then one star actor destroys it, or one collector
     * receives the cloud coin. Stable primary ordering governs exact ties. */
    for(size_t pass=0;pass<2;++pass)for(size_t i=0;i<count;++i) {
        ExtendedContact *c=&contacts[i];
        bool selected=coin?c==winner:pass==0?!c->star:c==winner;
        if(coin && pass==0)continue;
        if(!selected)continue;
        restore_registers(cpu,&caller);memcpy(g_ram,c->scratch,sizeof(c->scratch));
        coop_guest_bind(&c->actor->guest,g_ram);bound_actor=c->actor;
        CoopEntity *mount=actor_mount(m,c->actor);
        CoopEntityId mount_id=mount?mount->id:COOP_NO_ENTITY;
        coop_mount_bind(mount,g_ram);
        trace_extended_contact(m,slot,c,0,true);
        guest_jsr(cpu,0x02a40b);
        capture(m,c->actor);
        /* Damage can allocate a reserve sprite. Resolve by stable identity
         * again rather than holding a pointer across that allocation. */
        mount=coop_machine_entity(m,mount_id);
        if(mount) {coop_mount_capture(mount,g_ram);mount_owner(m,mount,c->actor);}
        trace_extended_contact(m,slot,c,1,true);
    }
    for(size_t i=0;i<count;++i) {
        coop_guest_bind(&contacts[i].actor->guest,g_ram);
        trace_extended_contact(m,slot,&contacts[i],2,
            coin?&contacts[i]==winner:!contacts[i].star || &contacts[i]==winner);
    }
    free(contacts);--extended_contact_depth;
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&original->guest,g_ram);coop_mount_bind(actor_mount(m,original),g_ram);
    bound_actor=saved_actor;
}
static bool committed_enemy_attack(unsigned slot) {
    if(g_ram[0x14c8+slot]!=8)return false;
    unsigned type=g_ram[0x9e + slot],state=g_ram[0xc2+slot];
    /* Stock Thwomp fall/return and charging Chuck windup/run states. Other
     * aimed producers remain separately qualified, rather than locking every
     * nonzero state of enemies whose states are permanent behavior modes. */
    return type==0x26?state!=0:
        (type==0x91 || type==0x96) && (state==1 || state==2);
}
static bool run_normal_sprite(CpuState *cpu,CoopMachine *m) {
    unsigned slot=cpu->X&0xff;if(slot>=12)return false;
    CoopEntity *e=coop_machine_entity_slot(m,COOP_ENTITY_NORMAL,slot);
    if(!g_ram[0x14c8+slot]) {
        if(e)coop_machine_forget_entity(m,e->id);
        return false;
    }
    e=normal_entity(m,slot,false);
    if(!adopt_placed_egg(m,e))return true;
    bool yoshi=e->type==0x35,baby=e->type==0x2d;
    if(yoshi && e->owner!=COOP_NO_PLAYER) {
        const CoopPlayer *rider=coop_player_const(&m->session,e->owner);
        if(rider && rider->life!=COOP_PLAYING) {e->pending.count=0;return true;}
    }
    CoopActor *primary=primary_actor(m);capture(m,primary);
    int x=(g_ram[0xe4+slot]|(g_ram[0x14e0+slot]<<8))+8;
    int y=(g_ram[0xd8+slot]|(g_ram[0x14d4+slot]<<8))+8;
    const CoopPlayer *committed=coop_player_const(&m->session,e->target);
    CoopPlayerId target=e->owner!=COOP_NO_PLAYER?e->owner:
        committed_enemy_attack(slot) && committed && committed->life==COOP_PLAYING?e->target:
        coop_nearest_player(&m->session,x,y,false,false);
    CoopActor *a=coop_machine_actor(m,target);
    if(yoshi)a=mount_target(m,e);
    if(!a)a=primary;
    unsigned previous_status=g_ram[0x14c8+slot];
    if(previous_status==0x0b && e->owner==COOP_NO_PLAYER)
        Die("Native co-op encountered a carried sprite without an owner");
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    coop_guest_bind(&a->guest,g_ram);
    CoopGuestPlayer saved_actor=a->guest;
    bool unrelated_mount=yoshi && e->owner==COOP_NO_PLAYER && actor_mount(m,a)!=NULL;
    coop_mount_bind(yoshi?e:actor_mount(m,a),g_ram);
    if(unrelated_mount)g_ram[0x187a]=g_ram[0x72]=0; /* no second mount for this rider */
    if(yoshi && e->owner==COOP_NO_PLAYER && !g_ram[0x9d] && g_ram[0x14a3])--g_ram[0x14a3];
    bound_actor=a;
    trace_normal_contact(m,a,slot,0);
    ++sprite_call_depth;cpu_push_jsr_return_frame(cpu);
    if(!native_guest_call(cpu,0x018127,2) || cpu->S!=caller.S)
        Die("Native co-op sprite routine failed its guest return contract");
    --sprite_call_depth;bound_actor=NULL;
    trace_normal_contact(m,a,slot,1);
    e=normal_entity(m,slot,false);
    e->target=e->owner==COOP_NO_PLAYER && committed_enemy_attack(slot)?target:COOP_NO_PLAYER;
    if(e->type==0x35 && g_ram[0x14c8+slot]) {
        coop_mount_capture(e,g_ram);
        if(!unrelated_mount)mount_owner(m,e,a);
        /* Growth initializes the new adult's globals. Mount binding also
         * covers actor wing bytes; retain the actual rider's own abilities. */
        if(baby)coop_mount_bind(actor_mount(m,a),g_ram);
    } else {
        CoopEntity *mount=actor_mount(m,a);if(mount)coop_mount_capture(mount,g_ram);
    }
    if(unrelated_mount)coop_guest_bind(&saved_actor,g_ram);
    capture(m,a);
    if(!g_ram[0x14c8+slot])coop_machine_forget_entity(m,e->id);
    else if(g_ram[0x14c8+slot]==0x0b) {
        if(e->owner==COOP_NO_PLAYER)claim_carried(m,e,a);
    }
    else if(e->flags&(COOP_ENTITY_HELD|COOP_ENTITY_ATTACHED))release_owner(m,e);
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&primary->guest,g_ram);
    restore_primary_mount(m);
    return true;
}
static void prepare_world_contacts(CoopMachine *m) {
    CoopActor *primary=primary_actor(m);capture(m,primary);
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];if(a==primary)continue;
        coop_guest_bind(&a->guest,g_ram);
        /* Per-actor occupancy bookkeeping at CODE_01808C. World Yoshi-slot
         * bookkeeping is separate and requires the mount ownership adapter. */
        g_ram[0x1470]=g_ram[0x148f];g_ram[0x148f]=0;
        g_ram[0x1471]=0;g_ram[0x18c2]=0;
        capture(m,a);
    }
    coop_guest_bind(&primary->guest,g_ram);
}
static void queue_event(CoopMachine *m,CoopEventKind kind,CoopPlayerId player) {
    if(!coop_session_event(&m->session,(CoopEvent){kind,player,COOP_NO_ENTITY,0,0,0}))
        Die("Native co-op could not record a gameplay event");
}
static uint32_t death_hook(CpuState *cpu,CoopMachine *m,uint32_t pc) {
    CoopActor *a=bound_actor?bound_actor:primary_actor(m);
    CoopPlayer *p=coop_player(&m->session,a->player);
    if(pc==0x00f606 || pc==0x00f60a) {
        if(timer_had_time && !(g_ram[0xf31]|g_ram[0xf32]|g_ram[0xf33]) && m->session.advancing) {
            queue_event(m,COOP_EVENT_TIMEOUT,COOP_NO_PLAYER);
        }
        if(p->life==COOP_PLAYING && g_ram[0x71]!=9 && m->session.advancing) {
            queue_event(m,COOP_EVENT_DEATH,a->player);
            /* Keep the ROM death pose/velocity, but music and SpriteLock are
             * team state. F606 supplies the enemy-death Y velocity;
             * direct F60A callers (pits) intentionally retain fall velocity. */
            if(pc==0x00f606)g_ram[0x7d]=0x90;
            g_ram[0x71]=9;g_ram[0x1496]=0x30;g_ram[0x19]=0;
            g_ram[0x140d]=g_ram[0x1407]=g_ram[0x188a]=0;
            g_ram[0x1490]=g_ram[0x1497]=0;
        }
        return 0x00f628;
    }
    if(pc==0x00d0b6) {
        g_ram[0x19]=0;g_ram[0x13e0]=0x3e;
        bool team_death=m->session.outcome==COOP_RETRY || m->session.outcome==COOP_GAME_OVER;
        if(!m->session.advancing && !(team_death && gameplay_stage_started &&
           !m->session.input_blocked))return 0x00d11c;
        if(!(g_ram[0x13]&3) && g_ram[0x1496])--g_ram[0x1496];
        if(!g_ram[0x1496]) {
            if(team_death)p->life=COOP_DEATH_BUBBLE;
            else queue_event(m,COOP_EVENT_DEATH_FINISHED,a->player);
            return 0x00d11c; /* death-animation RTS, before team effects */
        }
        cpu->A=(cpu->A&0xff00)|g_ram[0x1496];
        return 0x00d108; /* original falling motion and pose direction */
    }
    return 0;
}
static void run_team_camera(CpuState *cpu,CoopMachine *m) {
    CoopActor *primary=primary_actor(m);capture(m,primary);
    CoopActor *focus=NULL;
    int64_t left=INT32_MAX,right=INT32_MIN,top=INT32_MAX,bottom=INT32_MIN;
    bool grounded=false;uint32_t active=0;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        uint8_t animation=0;coop_guest_peek(&a->guest,0x71,&animation);
        if(p->life!=COOP_PLAYING || animation==9)continue;
        ++active;
        if(!focus)focus=a;
        if(p->x-p->half_width<left)left=p->x-p->half_width;
        if(p->x+p->half_width>right)right=p->x+p->half_width;
        if(p->y-p->height/2<top)top=p->y-p->height/2;
        if(p->y+p->height/2>bottom)bottom=p->y+p->height/2;
        grounded|=p->grounded;
    }
    /* The original camera also calculates streaming deltas. Keep those zero
     * while the whole team dies; never point it at a falling death pose. */
    if(!focus) {
        memset(g_ram+0x17bd,0,4);return;
    }
    if(focus) {
        const CoopPlayer *leader=coop_player_const(&m->session,m->session.camera.leader);
        if(leader && leader->life==COOP_PLAYING) {
            left=right=leader->x;top=bottom=leader->y;
            focus=coop_machine_actor(m,leader->id);
        }
        coop_guest_bind(&focus->guest,g_ram);
        CoopPlayer proxy=*coop_player(&m->session,focus->player);
        coop_machine_focus(m,(int32_t)((left+right)/2),(int32_t)((top+bottom)/2),active);
        proxy.x=m->focus_x;proxy.y=m->focus_y;
        proxy.grounded=grounded;
        coop_guest_place_player(&proxy,g_ram);
    }
    CpuState caller=*cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    ++camera_call_depth;cpu_push_jsl_return_frame(cpu);
    if(!native_guest_call(cpu,0x00f6db,3) || cpu->S!=caller.S)
        Die("Native co-op camera failed its guest return contract");
    --camera_call_depth;
    restore_registers(cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    coop_guest_bind(&primary->guest,g_ram);
}
uint32_t SmwCoopSimulationHook(CpuState *cpu,uint32_t pc) {
    CoopMachine *m=SmwCoopMachine();if(!m)return 0;
    pc&=0x7fffff;
    if(pc==0x05d83e && m->session.outcome==COOP_RETRY) {
        /* $7E:D000 is the overworld's translevel map, then level Map16 RAM.
         * A direct retry cannot reread it as overworld data. The current
         * translevel and party submap still identify the primary entrance. */
        put16(0x1a,0);put16(0x1e,0);g_ram[0x0f]=0;
        cpu->A=(cpu->A&0xff00)|g_ram[0x13bf];cpu->Y=(uint16_t)(g_ram[0xdd6]>>2);
        return 0x05d8a2;
    }
    if(pc==0x05d8b7) {m->level=read16(0x0e);return 0;}
    if(pc==0x02a751 && !room_load_depth) {
        load_room_sprites(cpu,m);return 0x02a772; /* original RTL */
    }
    if(pc==0x00fc7a && room_load_depth && !spawning_room_mount)return 0x00fceb;
    if(pc==0x00fc98 && spawning_room_mount) {
        unsigned slot=cpu->X&255;
        if(slot>=12 || g_ram[0x14c8+slot]) {
            /* Keep the original preferred slot when available. Extra riders
             * must not overwrite another rider or a carried world object. */
            for(slot=12;slot && g_ram[0x14c8+slot-1];--slot) {}
            if(!slot)Die("Native co-op room has no free slot for a transported mount");
            cpu->X=(uint16_t)(slot-1);
        }
    }
    if(pc==0x02abf2 && !room_sprite_depth) {
        carry_through_room(cpu,m);return 0x02ac5b;
    }
    if(!level_frame)return 0;
    if(pc==0x01c9ec && !platform_contact_depth && bound_actor) {
        unsigned slot=cpu->X&255;
        if(slot<12 && g_ram[0x9e + slot]==0x5f) {
            run_rotating_platform_contacts(cpu,m);return 0x01ca9b; /* native RTS */
        }
    }
    if(pc==0x01b457 && !platform_contact_depth && bound_actor) {
        unsigned slot=cpu->X&255;
        /* Every caller of the same solid-contact body needs every rider.
         * Falling, floating and line-guided platforms still move once in
         * their own sprite routine; only their contact is repeated. */
        if(slot<12) {
            return run_platform_contacts(cpu,m,pc)?0x01b4b0:0x01b4b2; /* native carry-return exits */
        }
    }
    if(pc==0x01b852 && !platform_contact_depth && bound_actor) {
        unsigned slot=cpu->X&255;
        if(slot<12 && (g_ram[0x9e + slot]==0x59 || g_ram[0x9e + slot]==0x5a)) {
            run_platform_contacts(cpu,m,pc);return 0x01b8b1; /* native RTS */
        }
    }
    if(pc==0x02d49c && !platform_contact_depth && bound_actor) {
        unsigned slot=cpu->X&255;
        if(slot<12 && g_ram[0x9e + slot]==0x89) {
            /* Repeat the actor-only collision tail. Crusher movement, phase
             * changes, shaking and sound remain in its once-per-world body. */
            run_platform_contacts(cpu,m,pc);return 0x02d4ef; /* native RTS */
        }
    }
    if(pc==0x02c79d && !chuck_contact_depth) {
        collect_chuck_contacts(cpu,m);return 0x02c80f;
    }
    if(pc==0x0294f5 && !cape_contact_depth) {
        run_cape_contacts(cpu,m);return 0x02950a;
    }
    if(pc==0x029404 && cape_contact_depth) {
        unsigned slot=cpu->X&255;
        if(slot<12) {
            CoopEntityId id=normal_entity(m,slot,false)->id;
            if(damaged_entity[slot]==id)return 0x02950a; /* native RTS */
            damaged_entity[slot]=id;
        }
    }
    if(pc==0x02d1ca && collecting_mouth_contacts) {
        record_body_berry(cpu,m);return 0x02d1f0;
    }
    if(pc==0x02baaf && berry_reserved(m,cpu->X&255,
            g_ram[0]|(g_ram[8]<<8),g_ram[1]|(g_ram[9]<<8)))return 0x02babf;
    if(pc==0x01f78a) {
        unsigned slot=cpu->X&255;
        if(slot>=12)Die("Native co-op placed egg has no native slot");
        CoopEntity *egg=normal_entity(m,slot,false);
        CoopPlacedEgg *source=placed_source_for(m,egg->id);
        if(!source || source->uses>=m->actor_count)
            Die("Native co-op placed egg has no remaining source grant");
        ++source->uses;
        if(source->load_index<128)g_ram[0x1938+source->load_index]=1;
        g_ram[0x161a+slot]=0xff;
        cpu->A=(cpu->A&0xff00)|(mount_count(slot)<m->actor_count?0x2d:0x78);
    }
    if(pc==0x02ea8a) {
        unsigned mouth=cpu->X&255,slot=cpu->Y&255;
        if(mouth>=12 || slot>=12 ||
           (g_ram[0x9e + mouth]!=0x2d &&
            !(g_ram[0x9e + mouth]==0x35 && g_ram[0x18e8])))
            Die("Native co-op baby food query has no native mouth");
        /* Finishing an earlier meal can grow the baby inside this descending
         * scan. Remaining candidates cannot create a baby food reservation on
         * that adult: its own mouth update takes over on the following frame. */
        if(g_ram[0x9e + mouth]==0x35)return 0x02eacd;
        if(!mouth_candidate_available(m,mouth,slot))return 0x02eacd;
    }
    if(pc==0x01f58e) {
        unsigned mouth=cpu->X&255,slot=cpu->Y&255;
        if(mouth>=12 || slot>=12 || g_ram[0x9e + mouth]!=0x35)
            Die("Native co-op tongue candidate has no native mount");
        /* A loose mount has no player entitled to somebody else's carried
         * object. Once released, the object's ordinary native eligibility
         * applies again; no global inedible bit or cooldown is introduced. */
        /* Native mouth indices remain authoritative while a tongue retracts
         * and while swallowed status-7 objects wait for spit/swallow. */
        if(!mouth_candidate_available(m,mouth,slot))return 0x01f609;
    }
    if(pc==0x01f59b && collecting_mouth_contacts && !(g_ram[0x1686+(cpu->Y&255)]&1)) {
        /* Native clipping has accepted an edible candidate. Defer only its
         * claim/response until every mouth has completed its one update.
         * Inedible contacts retain the original bonk-and-continue behavior. */
        record_mouth_contact(cpu,m);return 0x01f609;
    }
    if(pc==0x02a3f6 && !extended_contact_depth) {
        collect_extended_contacts(cpu,m);return 0x02a468;
    }
    if(pc==0x02a40b && extended_contact_query) {
        extended_contact_found=true;return 0x02a468;
    }
    if((pc==0x01d3b1 || pc==0x01fd0a) && !boss_fireball_depth) {
        boss_fireball_contacts(cpu,m,pc);
        return pc==0x01d3b1?0x01d40a:0x01fd4f;
    }
    if(owned_boss_bank && (pc==0x01d3ba || pc==0x01fd0c) && cpu->Y==10)
        cpu->Y=9; /* each owned bank contains exactly original slots 9 and 8 */
    if(pc==0x01d3e9 || pc==0x01fd36) {
        unsigned slot=cpu->X&255,projectile=cpu->Y&255;
        if(slot<12 && projectile<10) {
            CoopEntityId id=normal_entity(m,slot,false)->id;
            trace_fire_contact(m,pc,slot,projectile,id,damaged_entity[slot]!=id);
            if(damaged_entity[slot]==id) {
                /* Keep the valid hit's native puff and bonk; suppress only
                 * its duplicate shared boss response. These are the three
                 * writes preceding D3F8's hit counter / FD47's knockback. */
                g_ram[0x170b+projectile]=1;g_ram[0x176f+projectile]=15;g_ram[0x1df9]=1;
                return pc==0x01d3e9?0x01d405:0x01fd4a;
            }
            damaged_entity[slot]=id;
        }
    }
    if(pc==0x02a0f5) {
        /* Original fire contact has already consumed an ordinary projectile
         * and rejected fire-immune enemies. Admit one shared enemy response,
         * including Chuck's otherwise unguarded hit counter. Yoshi fire uses
         * this same native boundary without consuming the flame. */
        unsigned slot=cpu->X&255;
        if(slot<12) {
            CoopEntityId id=normal_entity(m,slot,false)->id;
            trace_fire_contact(m,pc,slot,g_ram[0x185e],id,damaged_entity[slot]!=id);
            if(damaged_entity[slot]==id)return 0x02a143;
            damaged_entity[slot]=id;
        }
    }
    if(pc==0x00fea8 && !fireball_spawn_depth) {
        spawn_owned_fireball(cpu,m);return 0x00feb4;
    }
    if(pc==0x029b0a && !extended_call_depth) {
        ++extended_call_depth;
        run_owned_fireballs(cpu,m);
        guest_jsr(cpu,0x029b0a); /* enemy/legacy pool advances exactly once */
        --extended_call_depth;
        return 0x029b15;
    }
    /* Masking L/R inputs alone is insufficient: CODE_00CDDD stores the
     * singleton manual-camera flag to SpriteLock even with no buttons held.
     * An idle partner therefore cancelled a transforming player's freeze. */
    if(pc==0x00cddd)return 0x00cddc;
    if(pc==0x01c5ae && (g_ram[0x81]|g_ram[0x7f])) {
        /* GiveMarioCape locks the world even when this helper's original
         * viewport guard rejects animation setup. Every co-op collector must
         * run the native 24-frame transformation. Keep the guard for its
         * separate smoke effect, whose coordinates have no high bytes. */
        g_ram[0x71]=3;g_ram[0x1496]=0x18;
        return 0x01c5eb;
    }
    uint32_t contact_return=contact_response_hook(pc,cpu->X&255);
    if(contact_return)return contact_return;
    if(pc==0x01a7e4 && !contact_call_depth && collect_native_contacts(cpu,m,false))
        return 0x01a87c; /* default interaction returns carry clear */
    if(pc==0x01c4ac && !contact_call_depth && collect_native_contacts(cpu,m,true))
        return 0x01c4fa; /* power-up contact's balanced RTS */
    if(pc==0x01ea70 && !mount_draw_depth)return 0x01ea8e; /* each mount was drawn at E2BD */
    if(pc==0x0289e1) {
        unsigned slot=cpu->X&255,layer=read16(0x1933),x=read16(0x9a)&~15u,y=read16(0x98)&~15u;
        CoopTerrain terrain={.ram=g_ram,.rom=g_rom,.rom_size=0x80000,.session=&m->session};
        uint16_t tile;
        if(m->level>=512 || slot>=12 || !coop_terrain_block(&terrain,layer,x,y,&tile))
            Die("Native co-op Yoshi source has no terrain identity");
        CoopYoshiSource *source=coop_yoshi_source(m,m->level,layer,x,y,tile);
        if(!source)Die("Native co-op could not record a Yoshi source");
        bool grant=source->uses<m->actor_count && mount_count(slot)<m->actor_count;
        if(source->uses<m->actor_count)++source->uses;
        cpu->Y=grant?0:1;
        return 0x0289fb; /* native table: adult Yoshi or normal 1-up */
    }
    if((pc==0x00c0c1 || pc==0x00c0fb) && (g_ram[0x9c]==0x0d || g_ram[0x9c]==0x16)) {
        unsigned x=read16(0x0c)&~15u,y=read16(0x0e)&~15u,layer=read16(0x1933);
        for(size_t i=0;i<m->source_count;++i) {
            const CoopYoshiSource *s=&m->sources[i];
            if(s->level!=m->level || s->layer!=layer || s->x!=x || s->y!=y || s->uses>=m->actor_count)continue;
            if(pc==0x00c0c1)return 0x00c0c4; /* keep source usable across a room visit */
            /* Native GenerateTile has already resolved the Map16 pointers
             * (including vertical rooms). Keep its graphics/VRAM update. */
            unsigned index=(read16(0x98)&0x1f0)|((read16(0x9a)>>4)&15);
            unsigned lo=read16(0x6b)+index,hi=read16(0x6e)+index;
            if(lo>=0x10000 || hi>=0x10000)Die("Native co-op Yoshi block pointer overflow");
            g_ram[lo]=(uint8_t)s->tile;g_ram[hi+0x10000]=(uint8_t)(s->tile>>8);
            cpu->Y=(uint16_t)(s->tile*2);break;
        }
    }
    if(pc==0x07f722 && !room_sprite_depth) {
        unsigned slot=cpu->X&0xff;
        if(slot<12) {
            const CoopEntity *old=coop_machine_entity_slot(m,COOP_ENTITY_NORMAL,slot);
            /* Both native baby growth paths enter InitSpriteTables after
             * changing $2D to $35. Start the new adult's singleton state here;
             * the surrounding actor-contact queries can bind a nearby rider's
             * mount earlier in the baby's update. Original growth then sets
             * its own empty mouth, pose and growth timer after initialization. */
            if(old && old->type==0x2d && g_ram[0x9e + slot]==0x35)
                coop_mount_bind(NULL,g_ram);
            CoopEntity *e=normal_entity(m,slot,true);
            if(g_ram[0x14c8+slot]==0x0b && bound_actor && !carried_reward_depth)
                claim_carried(m,e,bound_actor);
        }
    }
    if(pc==0x00fb00 && goal_commit && !carried_reward_depth) {
        convert_carried_reward(cpu,m);return 0x00fb8c;
    }
    if(pc==0x01c0c2 && !goal_query) {collect_goal(cpu,m,pc);return 0x01c12c;}
    if(pc==0x01c0e7 && goal_query) {record_goal(cpu,m);return 0x01c12c;}
    if(pc==0x018773 && !goal_query) {collect_goal(cpu,m,pc);return 0x018788;}
    if(pc==0x018778 && goal_query) {
        if(!coop_session_event(&m->session,(CoopEvent){COOP_EVENT_EXIT,
                bound_actor->player,cpu->X&0xff,0,0,0}))
            Die("Native co-op could not record a goal sphere contact");
        return 0x018788;
    }
    if(pc==0x01e1c8) {collect_keyhole(cpu,m);return 0x01e23a;}
    if(pc==0x01e210 && keyhole_query) {
        if(!coop_session_event(&m->session,(CoopEvent){COOP_EVENT_EXIT,
                bound_actor->player,cpu->X&0xff,0,COOP_EVENT_SECRET,0}))
            Die("Native co-op could not record a keyhole contact");
        return 0x01e269;
    }
    if(pc==0x01e23a && (keyhole_query || goal_commit))return 0x01e269;
    if(pc==0x01c107 && goal_commit) {
        cpu->_flag_C=goal_contact;cpu->P=(uint8_t)((cpu->P&~1u)|(goal_contact?1u:0u));
    }
    if(pc==0x07f252 && goal_commit)g_ram[0x1594+(cpu->X&0xff)]=goal_height;
    if(pc==0x02ad22 && frozen_goal_bonus && goal_stars==0x50 && frozen_goal_score==6) {
        unsigned slot=cpu->Y&0xff;
        if(slot<6 && g_ram[0x16e1+slot]==0x0f)frozen_goal_score=slot;
    }
    if(pc==0x02ae38 && settling_goal_bonus)return 0x02adc8;
    if(pc==0x05cf36 && settling_goal_bonus)return 0x05cfe9;
    if(pc==0x00c9fe && m->session.outcome==COOP_CLEAR &&
       g_ram[0x1434] && g_ram[0x1435]==2 && g_ram[0x1425]) {
        /* Keyhole completion normally bypasses the tape's bonus-room gate.
         * Use that same entrance when a simultaneous tape earned it. A is
         * still the original secret-exit value; the bonus keeps that route. */
        g_ram[0x1425]=0xff;g_ram[0xdb0]=0xf0;
        g_ram[0x1493]=g_ram[0xdda]=g_ram[0xdae]=g_ram[0xdaf]=0;
        cpu->Y=0x10;
    }
    if(pc==0x00c915)return follow_victory(cpu,m);
    if(pc==0x00a21b) {party_pause(m);return 0x00a242;}
    if(pc==0x00a28a)begin_gameplay_stage(m);
    if(pc==0x00f2cd && m->session.advancing) {
        CoopActor *a=bound_actor?bound_actor:primary_actor(m);
        if(coop_player(&m->session,a->player)->life==COOP_PLAYING &&
           !coop_session_event(&m->session,(CoopEvent){COOP_EVENT_CHECKPOINT,
               a->player,COOP_NO_ENTITY,g_ram[0x13cd]?g_ram[0x13bf]+1u:0,0,0}))
            Die("Native co-op could not record checkpoint contact");
    }
    if(pc==0x00d273) {
        CoopActor *a=bound_actor?bound_actor:primary_actor(m);
        if(coop_player(&m->session,a->player)->life==COOP_PLAYING &&
           (room_request==COOP_NO_PLAYER || coop_player_precedes(&m->session,a->player,room_request)))
            room_request=a->player;
        return 0x00c592; /* defer the original SublevelCount/GameMode commit */
    }
    if(pc==0x00f606 || pc==0x00f60a || pc==0x00d0b6)return death_hook(cpu,m,pc);
    if(pc==0x00e9a1 && g_ram[0x1411]) {
        /* The original E9A1 edge clamp prevents separation grace. Keep real
         * terrain crushing at E9FB and retain the stock autoscroll path. */
        int x=(int16_t)read16(0x94);
        int max=(g_ram[0x5b]&1)?496:(int)g_ram[0x5d]*256-16;
        if(x<0)put16(0x94,0);
        else if(x>max)put16(0x94,(unsigned)max);
        return 0x00e9fb;
    }
    if(player_call_depth)return 0;
    if(pc==0x00f6db && !camera_call_depth) {
        run_team_camera(cpu,m);return 0x00f628; /* original RTL */
    }
    if((pc&0x7fffff)==0x01808c) {
        prepare_world_contacts(m);replenish_placed_eggs(cpu,m);
    }
    if((pc&0x7fffff)==0x018127 && !sprite_call_depth && run_normal_sprite(cpu,m))
        return 0x018126; /* original bank-1 RTS; world sprite runs once */
    if((pc&0x7fffff)==0x00e2bd) {
        if(bound_actor) {
            if(bound_actor!=primary_actor(m)) {
                redraw_secondary_actor(cpu,m);return 0x00e384; /* native RTL, before PHB */
            }
        } else {draw_mounts(cpu,m);draw_secondary_players(cpu,m);}
        /* An overworld selection by Luigi must not recolor the primary
         * roster member. Bind its identity just as the secondary draw does. */
        g_ram[0xdb3]=(uint8_t)(coop_player(&m->session,primary_actor(m)->player)->character==1);
    }
    if((pc&0x7fffff)==0x00c569) {
        run_player_routines(cpu,m);
        return 0x00c592; /* original RTS, with the original return frame */
    }
    return 0;
}
static bool safe_recovery(const CoopPlayer *p,const CoopPlayer *anchor,int32_t *x,int32_t *y,void *context) {
    return coop_terrain_safe(context,p,anchor,x,y);
}
static void apply_object_drops(CoopMachine *m) {
    CpuState caller=g_cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    uint8_t sprite=g_ram[0x15e9];
    for(size_t i=0;i<m->session.action_count;++i) {
        const CoopAction *action=&m->session.actions[i];
        if(action->kind==COOP_ACTION_DETACH_MOUNT) {
            CoopEntity *e=coop_machine_entity(m,action->entity);
            CoopActor *a=coop_machine_actor(m,action->player);
            if(e && e->flags==COOP_ENTITY_RIDDEN && e->owner==action->player && a) {
                e->owner=COOP_NO_PLAYER;e->flags=0;g_ram[0xc2+e->slot]=0;
                coop_guest_bind(&a->guest,g_ram);g_ram[0x187a]=g_ram[0x188b]=0;capture(m,a);
            }
        }
        if(action->kind!=COOP_ACTION_DROP_OBJECT)continue;
        CoopEntity *e=coop_machine_entity(m,action->entity);
        if(!e || e->owner!=action->player || e->flags!=COOP_ENTITY_HELD)continue;
        unsigned slot=e->slot;CoopActor *a=coop_machine_actor(m,action->player);
        coop_guest_bind(&a->guest,g_ram);bound_actor=a;
        if(g_ram[0x14c8+slot]==0x0b) {
            uint8_t input[4];memcpy(input,g_ram+0x15,sizeof(input));
            g_ram[0x15]=4;g_ram[0x16]=g_ram[0x17]=g_ram[0x18]=0;
            g_ram[0x15e9]=(uint8_t)slot;
            restore_registers(&g_cpu,&caller);g_cpu.P|=0x30;g_cpu.P&=(uint8_t)~8u;
            cpu_p_to_mirrors(&g_cpu);g_cpu.D=0;g_cpu.DB=g_cpu.PB=1;
            g_cpu.X=(uint16_t)slot;g_cpu.Y&=0xff;
            /* Native release with Down held: drop rather than throw/kick. */
            guest_jsr(&g_cpu,0x01a015);
            memcpy(g_ram+0x15,input,sizeof(input));
        }
        g_ram[0x1470]=g_ram[0x148f]=0;capture(m,a);
        e=coop_machine_entity(m,action->entity);if(e)release_owner(m,e);
    }
    bound_actor=NULL;restore_registers(&g_cpu,&caller);
    memcpy(g_ram,scratch,sizeof(scratch));g_ram[0x15e9]=sprite;
    coop_guest_bind(&primary_actor(m)->guest,g_ram);
}
static void apply_checkpoint(CoopMachine *m) {
    bool activated=false;
    for(size_t i=0;i<m->session.action_count;++i)
        activated|=m->session.actions[i].kind==COOP_ACTION_CHECKPOINT;
    if(!activated)return;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        coop_guest_bind(&a->guest,g_ram);
        /* Death keeps its small pose; checkpoint_upgrade survives in core
         * state and supplies the big form when that actor safely recovers. */
        g_ram[0x19]=(uint8_t)(p->life==COOP_DYING?COOP_SMALL:p->power);
        capture(m,a);
    }
    coop_guest_bind(&primary_actor(m)->guest,g_ram);
}
static void settle_keyhole_bonus(void) {
    /* A keyhole has no score-tally scene and freezes score-sprite timers.
     * Settle the accepted tape's reward through the ROM's counter writers,
     * stopping before their presentation/world-state tails. No game tick or
     * countdown is advanced. Everything is durable in ordinary guest RAM. */
    settling_goal_bonus=true;
    if(goal_stars==0x50) {
        if(frozen_goal_score>=6)Die("Native co-op lost the accepted goal life reward");
        g_cpu.P|=0x30;g_cpu.P&=(uint8_t)~8u;cpu_p_to_mirrors(&g_cpu);
        g_cpu.DB=g_cpu.PB=2;g_cpu.X=(uint16_t)frozen_goal_score;g_cpu.Y=0x0f;
        guest_jsr(&g_cpu,0x02ae03);
        /* The 3-up popup remains visual. Its original credit threshold has
         * been consumed, so a later unfreeze cannot award the lives again. */
        g_ram[0x16ff+frozen_goal_score]=0x29;
    }
    uint8_t frame=g_ram[0x13];g_ram[0x13]&=0xfc;
    for(unsigned i=0;i<50 && g_ram[0x1900];++i) {
        g_cpu.P=(uint8_t)((g_cpu.P|0x10)&~0x28u);cpu_p_to_mirrors(&g_cpu);
        g_cpu.DB=g_cpu.PB=5;g_cpu.X&=0xff;g_cpu.Y&=0xff;
        guest_jsr(&g_cpu,0x05cf05);
    }
    g_ram[0x13]=frame;settling_goal_bonus=false;
    if(g_ram[0x1900])Die("Native co-op goal star credit did not finish");
}
static void apply_clear(CoopMachine *m) {
    const CoopAction *exit=NULL;
    for(size_t i=0;i<m->session.action_count;++i)
        if(m->session.actions[i].kind==COOP_ACTION_EXIT)exit=&m->session.actions[i];
    if(!exit)return;
    if(exit->entity!=COOP_NO_ENTITY && exit->entity>=12)
        Die("Native co-op clear has no valid goal sprite");
    CoopActor *winner=coop_machine_actor(m,exit->player);
    CpuState caller=g_cpu;uint8_t scratch[16];memcpy(scratch,g_ram,sizeof(scratch));
    uint8_t sprite=g_ram[0x15e9];
    coop_guest_bind(&winner->guest,g_ram);bound_actor=winner;goal_commit=true;
    g_cpu.P|=0x30;g_cpu.P&=(uint8_t)~8u;cpu_p_to_mirrors(&g_cpu);
    g_cpu.Y&=0xff;g_cpu.D=0;g_cpu.DB=g_cpu.PB=1;
    uint8_t type=0;
    if(exit->entity!=COOP_NO_ENTITY) {
        g_cpu.X=exit->entity;g_ram[0x15e9]=(uint8_t)exit->entity;
        type=g_ram[0x9e + exit->entity];
        if(type!=0x7b && type!=0x4a && type!=0x0e)
            Die("Native co-op clear has an unsupported source");
        guest_jsr(&g_cpu,type==0x7b?0x01c0e7:type==0x4a?0x018778:0x01e210);
    }
    capture(m,winner);
    if(type!=0x7b && goal_contact) {
        /* Exit ownership and a valid tape reward are independent. If a
         * sphere wins the normal-exit tie, execute the tape's accepted-bonus
         * tail once, without replacing the chosen exit's music/type. */
        CoopActor *bonus=coop_machine_actor(m,goal_actor);
        coop_guest_bind(&bonus->guest,g_ram);bound_actor=bonus;
        frozen_goal_bonus=type==0x0e;frozen_goal_score=6;
        g_cpu.X=goal_entity;g_cpu.DB=g_cpu.PB=1;
        g_ram[0x15e9]=(uint8_t)goal_entity;++g_ram[0x1602+goal_entity];
        guest_jsr(&g_cpu,0x01c109);capture(m,bonus);
        if(frozen_goal_bonus)settle_keyhole_bonus();
        frozen_goal_bonus=false;
    }
    goal_commit=false;bound_actor=NULL;
    restore_registers(&g_cpu,&caller);memcpy(g_ram,scratch,sizeof(scratch));
    g_ram[0x15e9]=sprite;
    CoopActor *anchor=winner;
    if(coop_player(&m->session,winner->player)->life!=COOP_PLAYING) {
        CoopActor *survivor=NULL;
        for(size_t i=0;i<m->actor_count;++i) {
            CoopActor *a=&m->actors[i];
            if(coop_player(&m->session,a->player)->life==COOP_PLAYING &&
               (!survivor || coop_player_precedes(&m->session,a->player,survivor->player)))
                survivor=a;
        }
        if(survivor)anchor=survivor;
    }
    CoopGuestPlayer entry=anchor->guest;
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
        CoopPower power=p->power;uint32_t reserve=p->reserve;
        bool returning=p->life!=COOP_PLAYING;
        if(p->life==COOP_DYING || p->life==COOP_DEATH_BUBBLE)power=COOP_SMALL;
        coop_guest_bind(returning?&entry:&a->guest,g_ram);
        g_ram[0x19]=(uint8_t)power;g_ram[0xdc2]=(uint8_t)reserve;
        g_ram[0x71]=g_ram[0x78]=g_ram[0x1490]=g_ram[0x1496]=g_ram[0x1497]=0;
        if(returning) {
            g_ram[0x187a]=g_ram[0x1470]=g_ram[0x1471]=g_ram[0x148f]=0;
            p->mount=p->held_object=COOP_NO_ENTITY;
        }
        p->life=COOP_PLAYING;p->recovery_ticks=p->separation_ticks=0;
        p->checkpoint_upgrade=false;capture(m,a);
    }
    coop_guest_bind(&primary_actor(m)->guest,g_ram);
}
static void recover_and_frame(CoopMachine *m) {
    CoopSession *s=&m->session;
    bool resized=s->camera.width!=g_smw_viewport.width || s->camera.height!=224;
    bool vertical=(g_ram[0x5b]&1)!=0;
    int width=vertical?512:(int)g_ram[0x5d]*256;
    int height=vertical?(int)g_ram[0x5d]*256:432;
    if(!coop_camera_frame(s,g_smw_viewport.width,224,width,height,!g_ram[0x1411]))
        Die("Native co-op camera framing failed");
    s->camera.x=(int)read16(0x1a)-SmwLevelViewOffset(g_smw_viewport,(int)read16(0x1a),g_ram[0x5b],g_ram[0x5e]);
    /* Iggy/Larry's native camera is $FF90 (-112). Treating that word as
     * 65424 declares both visible actors offscreen and bubbles the primary. */
    s->camera.y=(int16_t)read16(0x1c);
    if(resized)coop_machine_refit_view(m);
    if(!coop_camera_check_separation(s,resized))Die("Native co-op separation check failed");
    /* Drop before recovery binds a new position: objects stay at departure. */
    apply_object_drops(m);
    CoopTerrain terrain={.ram=g_ram,.rom=g_rom,.rom_size=0x80000,.session=s,
                         .entities=m->entities,.entity_count=m->entity_count};
    if(!coop_session_recover(s,safe_recovery,&terrain))Die("Native co-op recovery failed");
    for(size_t i=0;i<s->action_count;++i) {
        const CoopAction *action=&s->actions[i];
        if(action->kind!=COOP_ACTION_RECOVER)continue;
        CoopActor *a=coop_machine_actor(m,action->player);
        CoopPlayer *p=coop_player(s,action->player);
        CoopActor *anchor=coop_machine_actor(m,action->value);
        uint8_t star=0;coop_guest_peek(&a->guest,0x1490,&star);
        /* Use a clean pose/movement image from the safe anchor. The returning
         * actor's equipment, reserve and protection remain its own. */
        coop_guest_bind(&anchor->guest,g_ram);
        CoopEntity *mount=actor_mount(m,a);
        coop_mount_bind(mount,g_ram);
        g_ram[0x187a]=mount?1:0;g_ram[0x188b]=0;g_ram[0x78]=0;g_ram[0x1490]=star;
        g_ram[0x1470]=g_ram[0x1471]=g_ram[0x148f]=0;
        const CoopPlayer *anchor_player=coop_player(s,anchor->player);
        p->grounded=anchor_player->grounded;p->swimming=anchor_player->swimming;
        p->behind_fence=anchor_player->behind_fence;
        coop_guest_place_player(p,g_ram);capture(m,a);
        if(mount) {
            unsigned slot=mount->slot,x=read16(0x94),y=read16(0x96)+16;
            g_ram[0xe4+slot]=(uint8_t)x;g_ram[0x14e0+slot]=(uint8_t)(x>>8);
            g_ram[0xd8+slot]=(uint8_t)y;g_ram[0x14d4+slot]=(uint8_t)(y>>8);
        }
    }
    CoopActor *primary=primary_actor(m);
    for(size_t i=0;i<m->actor_count;++i) {
        CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(s,a->player);
        if(p->life!=COOP_DEATH_BUBBLE && p->life!=COOP_CATCHUP_BUBBLE)continue;
        coop_guest_bind(&a->guest,g_ram);
        if(s->advancing) {
            if(a!=primary)tick_secondary_timers();
            if(!(g_ram[0x14]&3) && g_ram[0x1490])--g_ram[0x1490];
        }
        g_ram[0x78]=0xff;g_ram[0x71]=0;
        capture(m,a);
    }
    coop_guest_bind(&primary->guest,g_ram);
}
void SmwCoopSimulationEnd(void) {
    CoopMachine *m=SmwCoopMachine();if(!m || !level_frame)return;
    capture(m,primary_actor(m));
    if(m->session.outcome==COOP_CONTINUE || m->session.outcome==COOP_CLEAR)
        m->session.lives=g_ram[0xdbe]+1u;
    m->session.coins=g_ram[0xdbf];
    if(!end_timer_at_begin && g_ram[0x1493] && m->session.outcome==COOP_CONTINUE) {
        /* Original boss/switch scripts have already produced their shared
         * scene. Register that transition even when their gameplay is frozen;
         * no script is replayed and no gameplay clocks advance here. */
        CoopPlayerId owner=scene_request==COOP_NO_PLAYER?m->session.primary:scene_request;
        unsigned secret=g_ram[0x141c] || (g_ram[0x13c6] && g_ram[0x13bf]==0x13);
        if(!coop_session_event(&m->session,(CoopEvent){COOP_EVENT_EXIT,owner,
                COOP_NO_ENTITY,0,secret?COOP_EVENT_SECRET:0,0}))
            Die("Native co-op could not record a scripted level clear");
    }
    CoopOutcome previous_outcome=m->session.outcome;
    if(!coop_session_resolve(&m->session))Die("Native co-op event resolution failed");
    apply_object_drops(m);
    apply_checkpoint(m);
    apply_clear(m);
    if(m->session.outcome==COOP_CONTINUE && room_request!=COOP_NO_PLAYER) {
        CoopActor *entrant=coop_machine_actor(m,room_request);
        /* 05:D796 selects ExitTableLow by the entrant's horizontal/vertical
         * screen. Publish only these loader inputs; each actor keeps its own
         * canonical image and equipment through the fade. */
        for(unsigned at=0x94;at<0x98;++at) {
            uint8_t value=0;coop_guest_peek(&entrant->guest,(uint16_t)at,&value);
            g_ram[at]=value;
        }
        ++g_ram[0x141a];g_ram[0x100]=0x0f;
    } else if(m->session.outcome==COOP_CONTINUE) {
        recover_and_frame(m);
    }
    bool team_death=m->session.outcome==COOP_RETRY || m->session.outcome==COOP_GAME_OVER;
    if(team_death && previous_outcome==COOP_CONTINUE) {
        /* A timeout kills remaining actors too. The committed outcome charges
         * one life immediately; original actor death timers delay the loader. */
        for(size_t i=0;i<m->actor_count;++i) {
            CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
            if(p->life!=COOP_PLAYING)continue;
            coop_guest_bind(&a->guest,g_ram);
            p->life=COOP_DYING;g_ram[0x71]=9;g_ram[0x1496]=0x30;g_ram[0x7d]=0x90;
            g_ram[0x19]=g_ram[0x140d]=g_ram[0x1407]=g_ram[0x1490]=g_ram[0x1497]=0;
            capture(m,a);
        }
        coop_guest_bind(&primary_actor(m)->guest,g_ram);
        g_ram[0x1dfb]=9;g_ram[0xdda]=0xff;
    } else if(m->session.outcome==COOP_CONTINUE) {
        for(size_t i=0;i<m->session.action_count;++i)
            if(m->session.actions[i].kind==COOP_ACTION_DEATH)g_ram[0x1df9]=0x23; /* short native fall cue */
    }
    bool death_animating=false;
    if(team_death) {
        g_ram[0xdbe]=(uint8_t)(m->session.lives-1u);
        for(size_t i=0;i<m->session.player_count;++i)
            death_animating|=m->session.players[i].life==COOP_DYING;
        if(death_animating)g_ram[0x9d]=1;
    }
    if(team_death && !death_animating) {
        /* Timeout can end the attempt while a survivor is still carrying.
         * No owned entity from that attempt may enter the native room loader. */
        for(size_t i=0;i<m->entity_count;) {
            CoopEntity *e=&m->entities[i];
            if(e->owner==COOP_NO_PLAYER) {++i;continue;}
            if(e->kind==COOP_ENTITY_NORMAL)g_ram[0x14c8+e->slot]=0;
            else g_ram[0x170b+e->slot]=0;
            coop_machine_forget_entity(m,e->id);
        }
        for(size_t i=0;i<m->actor_count;++i) {
            CoopActor *a=&m->actors[i];coop_guest_bind(&a->guest,g_ram);
            a->stored_mount=a->stored_mount_color=0;
            g_ram[0x1470]=g_ram[0x148f]=g_ram[0x187a]=0;
            g_ram[0x13f3]=g_ram[0x1891]=0;capture(m,a);
        }
        coop_guest_bind(&primary_actor(m)->guest,g_ram);
        g_ram[0xdbe]=(uint8_t)(m->session.lives-1u);
        g_ram[0xdc1]=0; /* no mount carried out of the failed attempt */
        g_ram[0x9d]=0;g_ram[0x0daf]=1;
        if(m->session.outcome==COOP_RETRY) {
            /* The primary entrance loader (05:D796) reads the shared
             * overworld checkpoint flag when SublevelCount is zero. The
             * stock overworld return (04:8F35) normally publishes this bit;
             * immediate team retry does not visit that overworld stage. */
            if(g_ram[0x13ce])g_ram[0x1ea2+g_ram[0x13bf]]|=0x40;
            g_ram[0x141a]=g_ram[0x141d]=g_ram[0x1b93]=0;
            /* Direct retry bypasses the overworld's MusicBackup reset.
             * Leaving death's $FF here makes the level loader preserve bit 7
             * and skip publishing the level song to the SPC music port. */
            g_ram[0xdda]=0;
            g_ram[0x100]=0x0f;
        } else {
            g_ram[0x1dfb]=10;g_ram[0x143b]=0x14;
            g_ram[0x143c]=0xc0;g_ram[0x143d]=0xff;g_ram[0x100]=0x15;
        }
    }
    retire_released_objects(m);
    /* Read-only running trace for proving per-actor motion and world cadence. */
    const char *path=getenv("SMW_COOP_TRACE");
    static FILE *trace;
    if(path && *path && !trace) {
        trace=fopen(path,"w");
        if(trace)fputs("frame,world_frame,player,x,y,power,animation,input,stack,life,recovery,lives,lock,camera_x,camera_y,protection,separation,reserve,mode,sublevel,level_data,room_request,checkpoint,checkpoint_upgrade,outcome,end_timer,peace,spotlight,goal_stars,exit_player,exit_flags,held_object,held_slot,held_status,held_x,held_y,level,drop_entity,drop_x,drop_y,keyhole_timer,keyhole_direction,ow_exit,pause,keyhole_x,keyhole_y,time,exit_candidates,bonus_stars,bonus_pending,pending_lives,death_timer,sfx,music,focus_x,focus_y,focus_count,riding,draw_offset,mount,mount_slot,mount_x,mount_y,mouth,tongue_timer,mount_count,source_uses\n",trace);
    }
    if(trace) {
        for(size_t i=0;i<m->actor_count;++i) {
            CoopActor *a=&m->actors[i];CoopPlayer *p=coop_player(&m->session,a->player);
            /* Actor animation is reported by reading its own image without
             * binding it into the running game's WRAM. */
            uint8_t animation=0,death_timer=0;
            coop_guest_peek(&a->guest,0x71,&animation);
            coop_guest_peek(&a->guest,0x1496,&death_timer);
            CoopPlayerId exit_player=COOP_NO_PLAYER;unsigned exit_flags=0;
            for(size_t j=0;j<m->session.action_count;++j)
                if(m->session.actions[j].kind==COOP_ACTION_EXIT) {
                    exit_player=m->session.actions[j].player;exit_flags=m->session.actions[j].value;
                }
            const CoopEntity *held=coop_machine_entity(m,p->held_object);
            const CoopEntity *dropped=NULL;
            for(size_t j=0;j<m->session.action_count;++j) {
                const CoopAction *action=&m->session.actions[j];
                if(action->kind==COOP_ACTION_DROP_OBJECT && action->player==p->id)
                    dropped=coop_machine_entity(m,action->entity);
            }
            unsigned exit_candidates=0;
            for(size_t j=0;j<m->session.event_count;++j)
                exit_candidates+=m->session.events[j].kind==COOP_EVENT_EXIT;
            unsigned slot=held?held->slot:12;
            fprintf(trace,"%llu,%u,%u,%d,%d,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",
                (unsigned long long)m->session.frame,g_ram[0x14],p->id,p->x,p->y,
                (unsigned)p->power,animation,p->held_input,g_cpu.S,(unsigned)p->life,
                p->recovery_ticks,m->session.lives,g_ram[0x9d],
                g_ram[0x1a]|(g_ram[0x1b]<<8),g_ram[0x1c]|(g_ram[0x1d]<<8),
                p->protection_ticks,p->separation_ticks,p->reserve,g_ram[0x100],
                g_ram[0x141a],(unsigned)(g_ram[0xce]|(g_ram[0xcf]<<8)|(g_ram[0xd0]<<16)),room_request,
                m->session.checkpoint,p->checkpoint_upgrade?1u:0u,(unsigned)m->session.outcome,
                g_ram[0x1493],g_ram[0x1b99],g_ram[0x1433],g_ram[0x1900],exit_player,exit_flags,
                p->held_object,slot,held?g_ram[0x14c8+slot]:0,
                held?(g_ram[0xe4+slot]|(g_ram[0x14e0+slot]<<8)):0,
                held?(g_ram[0xd8+slot]|(g_ram[0x14d4+slot]<<8)):0,m->level,
                dropped?dropped->id:COOP_NO_ENTITY,
                dropped?(g_ram[0xe4+dropped->slot]|(g_ram[0x14e0+dropped->slot]<<8)):0,
                dropped?(g_ram[0xd8+dropped->slot]|(g_ram[0x14d4+dropped->slot]<<8)):0,
                g_ram[0x1434],g_ram[0x1435],g_ram[0xdd5],g_ram[0x13d4],
                read16(0x1436),read16(0x1438),g_ram[0xf31]*100u+g_ram[0xf32]*10u+g_ram[0xf33],exit_candidates,
                g_ram[0xf48],g_ram[0x1425],g_ram[0x18e4]);
            fprintf(trace,",%u,%u,%u,%d,%d,%u",death_timer,g_ram[0x1df9],g_ram[0x1dfb],
                m->focus_x,m->focus_y,m->focus_count);
            uint8_t riding=0,draw_offset=0;coop_guest_peek(&a->guest,0x187a,&riding);
            coop_guest_peek(&a->guest,0x188b,&draw_offset);
            const CoopEntity *mount=actor_mount(m,a);unsigned ms=mount?mount->slot:12;
            unsigned uses=0;for(size_t j=0;j<m->source_count;++j)uses+=m->sources[j].uses;
            fprintf(trace,",%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",riding,draw_offset,p->mount,ms,
                mount?(g_ram[0xe4+ms]|(g_ram[0x14e0+ms]<<8)):0,
                mount?(g_ram[0xd8+ms]|(g_ram[0x14d4+ms]<<8)):0,
                mount?g_ram[0x160e + ms]:255,mount?mount->mount[4]:0,mount_count(12),uses);
        }
        fflush(trace);
    }
    level_frame=false;
}
