/* Optional fixes to the game itself, off unless the player turns them on.
 *
 * Fool's Tablet (config.ini [Game] FoolsTablet=1). The accessory poisons its
 * wearer: on the Xbox 360 as ordinary poison, on the PS3 fast enough to empty
 * the HP bar in under two seconds. The PS3 code (0x0023C3B0, every frame)
 * starts the poison and sets its 30 seconds, but not the time between hits,
 * which the game's own path for poison from an enemy (0x00239AF4) sets to one
 * second. It stays at 0, so the 3 HP are taken every frame. The fix sets it.
 *
 * Simon's fireball (SimonFireball=1). Down, down-forward, forward + attack
 * takes his MP and nothing comes out: the shot's module, dllshotfcvkshot, was
 * left in dynamic/shot, and the game only registers the shots it finds in a
 * DLC's dll/dllshot folder (0x006AC748). The skill (type 4, number 25, from
 * his DLC's weaponskillset) then finds no shot. The fix has the game register
 * that module too, after all the others, so their numbers don't change.
 *
 * Maria's MP (MariaMpRegen=1). Each character's module holds the MP it gets
 * back per second: 2 for Shanoa, Charlotte and Yoko, 1 for the others. Maria
 * has 1 on the PS3 and, players report, 2 on the Xbox 360. The fix puts 2 in
 * her module when the game loads it (port_fix_module, called by port_prx.c).
 *
 * tools/install.py puts the calls to port_fix_tablet and port_fix_simon in
 * the translated code (patch_translated_code).
 *
 * Off in online rooms, where the other players may not have them. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ps3emu/ps3types.h"
#include "ppu_context.h"
#include "ppu_memory.h"

void port_fixes_start(void);
void port_fix_tablet(ppu_context* ctx);
void port_fix_simon(ppu_context* ctx);
void port_fix_module(const char* path, uint32_t base);

#define PLAYER_POISON_INTERVAL 0xB08u          /* float, seconds between hits */
#define ONE_SECOND             0x3F800000u     /* 1.0f */

static int s_tablet, s_simon, s_maria;
static volatile int s_online;

void port_fix_tablet(ppu_context* ctx)         /* r31 = the player */
{
    if (!s_tablet || s_online) return;
    vm_write32((uint32_t)ctx->gpr[31] + PLAYER_POISON_INTERVAL, ONE_SECOND);
}

extern int ppu_guest_call_ct_checked(uint32_t code, uint32_t toc,
    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
    uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t* result);

/* The game's shot list: a vector of 0x1A8-byte entries, each starting with
 * the shot's type and number. */
#define SHOT_MANAGER   (0x00C93C30u + 0x6Cu)   /* pointer to it */
#define SHOT_LIST      0x40u                   /* the vector: begin +4, end +8 */
#define SHOT_SIZE      0x1A8u
#define SHOT_DLC       0x198u                  /* which DLC it came from */
#define SHOT_WEAPON    4u
#define SHOT_HIDDEN    0x7FFFFFF4u             /* a type nothing asks for */
#define SIMON_FIREBALL 25u

#define DLC_NUMBER     0x1Cu                   /* in the game's record of a DLC folder */
#define SIMON_DLC      15u

/* Offline the fireball is there; in an online room no skill finds it. */
static void simon_show(int show)
{
    if (!s_simon) return;
    const u32 mgr = vm_read32(SHOT_MANAGER);
    if (!mgr) return;
    const u32 begin = vm_read32(mgr + SHOT_LIST + 4), end = vm_read32(mgr + SHOT_LIST + 8);
    if (!begin || end < begin + SHOT_SIZE) return;
    const u32 e = end - SHOT_SIZE, type = vm_read32(e);
    if (vm_read32(e + 4) == SIMON_FIREBALL && (type == SHOT_WEAPON || type == SHOT_HIDDEN))
        vm_write32(e, show ? SHOT_WEAPON : SHOT_HIDDEN);
}

/* At the end of the game's own registration loop: r15 = the shot manager,
 * r22 = its list. Does what the loop does for one more file. */
void port_fix_simon(ppu_context* ctx)
{
    static const char path[] = "/dev_bdvd/PS3_GAME/USRDIR/dynamic/shot/dllshotfcvkshot/dllshotfcvkshot.ppu.sprx";
    if (!s_simon) return;
    const u32 toc = (u32)ctx->gpr[2], mgr = (u32)ctx->gpr[15], list = (u32)ctx->gpr[22];
    const uint64_t sp = ctx->gpr[1];
    uint64_t r = 0, count = 0;
    u32 dlc = 0, i;

    ppu_guest_call_ct_checked(0x002AA0C8u, toc, 0, 0, 0, 0, 0, 0, 0, 0, &count);
    for (i = 0; i < (u32)count; ++i) {
        ppu_guest_call_ct_checked(0x002AA0E8u, toc, i, 0, 0, 0, 0, 0, 0, 0, &r);
        dlc = (u32)r;
        if (dlc && vm_read32(dlc + DLC_NUMBER) == SIMON_DLC) break;
    }
    if (i >= (u32)count) { fprintf(stderr, "[fixes] Simon's fireball: his DLC folder is not in the game%c", 10); return; }

    /* The entry, the file name and a std::string of it, below the caller's frame. */
    const u32 entry = (u32)sp - 0x400u, text = entry + 0x1C0u, str = entry + 0x240u;
    ctx->gpr[1] = sp - 0x480u;
    memset(vm_base + entry, 0, 0x280);
    memcpy(vm_base + text, path, sizeof path);
    vm_write32(str + 0x04, text);
    vm_write32(str + 0x14, (u32)sizeof path - 1);
    vm_write32(str + 0x18, (u32)sizeof path - 1);
    r = 0;
    ppu_guest_call_ct_checked(0x005B934Cu, toc, mgr, entry, str, dlc, 0, 0, 0, 0, &r);
    if ((uint8_t)r) {
        vm_write32(entry + SHOT_DLC, i);
        uint64_t unused = 0;
        ppu_guest_call_ct_checked(0x00920728u, toc, list, entry, 0, 0, 0, 0, 0, 0, &unused);
        simon_show(!s_online);
    }
    ctx->gpr[1] = sp;
    fprintf(stderr, "[fixes] Simon's fireball: %s%c", (uint8_t)r ? "registered" : "the module did not load", 10);
}

/* The start of a character module's constants: 90.0, 580.0, MP per second. The
 * game copies the last one when it creates the character. */
#define MODULE_CONSTANTS 0x144u
#define MARIA_MODULE     "/dllmaria.ppu.prx"
#define TWO_PER_SECOND   0x40000000u           /* 2.0f */

static volatile uint32_t s_maria_regen;        /* where hers is, once loaded */

static void maria_regen(int fixed)
{
    if (s_maria_regen) vm_write32(s_maria_regen, fixed ? TWO_PER_SECOND : ONE_SECOND);
}

/* A module's image was just copied to base; nothing in it has run yet. */
void port_fix_module(const char* path, uint32_t base)
{
    const size_t n = strlen(path), m = sizeof MARIA_MODULE - 1;
    if (!s_maria || n < m || strcmp(path + n - m, MARIA_MODULE) != 0) return;
    const u32 c = base + MODULE_CONSTANTS;
    if (vm_read32(c) != 0x42B40000u || vm_read32(c + 4) != 0x44110000u || vm_read32(c + 8) != ONE_SECOND) {
        fprintf(stderr, "[fixes] Maria's MP: her module is not the one expected, left as it is%c", 10);
        return;
    }
    s_maria_regen = c + 8;
    maria_regen(!s_online);
    fprintf(stderr, "[fixes] Maria's MP: %s%c", s_online ? "1 a second (online room)" : "2 a second", 10);
}

static void set_online(int online)
{
    s_online = online;
    simon_show(!online);
    maria_regen(!online);
}

#ifdef _WIN32
#include <windows.h>

extern void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*));

/* ps3recomp's implementations (libs/network/sceNpMatching2.c). */
extern s32 sceNpMatching2CreateJoinRoom(u16 ctxId, u32 req, u32 opt, u32 reqId);
extern s32 sceNpMatching2JoinRoom(u16 ctxId, u32 req, u32 opt, u32 reqId);
extern s32 sceNpMatching2LeaveRoom(u16 ctxId, u32 req, u32 opt, u32 reqId);
extern s32 sceNpMatching2ContextStop(u16 ctxId);
extern s32 sceNpMatching2DestroyContext(u16 ctxId);

#define ROOM_ARGS (u16)ctx->gpr[3], (u32)ctx->gpr[4], (u32)ctx->gpr[5], (u32)ctx->gpr[6]

/* Online from the moment a room is asked for: one that fails to open leaves
 * the fixes off until the game drops its connection, the safe side. */
static void create_join_room(ppu_context* ctx) { set_online(1); ctx->gpr[3] = (int64_t)sceNpMatching2CreateJoinRoom(ROOM_ARGS); }
static void join_room(ppu_context* ctx)        { set_online(1); ctx->gpr[3] = (int64_t)sceNpMatching2JoinRoom(ROOM_ARGS); }
static void leave_room(ppu_context* ctx)       { ctx->gpr[3] = (int64_t)sceNpMatching2LeaveRoom(ROOM_ARGS); set_online(0); }
static void context_stop(ppu_context* ctx)     { ctx->gpr[3] = (int64_t)sceNpMatching2ContextStop((u16)ctx->gpr[3]); set_online(0); }
static void destroy_context(ppu_context* ctx)  { ctx->gpr[3] = (int64_t)sceNpMatching2DestroyContext((u16)ctx->gpr[3]); set_online(0); }

void port_fixes_start(void)
{
    s_tablet = GetPrivateProfileIntA("Game", "FoolsTablet", 0, ".\\config.ini") != 0;
    s_simon = GetPrivateProfileIntA("Game", "SimonFireball", 0, ".\\config.ini") != 0;
    s_maria = GetPrivateProfileIntA("Game", "MariaMpRegen", 0, ".\\config.ini") != 0;
    if (!s_tablet && !s_simon && !s_maria) return;         /* nothing is touched */
    ps3_hle_register_ctx(0xE7A3BC7Au, "sceNpMatching2CreateJoinRoom", create_join_room);
    ps3_hle_register_ctx(0x5721E711u, "sceNpMatching2JoinRoom", join_room);
    ps3_hle_register_ctx(0x1F372697u, "sceNpMatching2LeaveRoom", leave_room);
    ps3_hle_register_ctx(0xF43C647Au, "sceNpMatching2ContextStop", context_stop);
    ps3_hle_register_ctx(0x01379FD7u, "sceNpMatching2DestroyContext", destroy_context);
    if (s_tablet) fprintf(stderr, "[fixes] Fool's Tablet: ordinary poison (offline)%c", 10);
}
#else
void port_fixes_start(void) {}
#endif
