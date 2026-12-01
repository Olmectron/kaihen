// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) The stand-in module: a fallback for services the console
// refuses a game. A game started over another title's description (its
// main.npdm, as tools that run a game from SD card files do) may only open
// that title's services. When it asks SM for one it may not open, SM answers
// "not allowed" (0x1015) and the game's SDK ends the game. With this module,
// only then, the game is given a session of the module's own, which answers
// every request with "done, nothing" (or what such a service says when it
// has nothing). What the game does with that service doesn't work; the game
// goes on. Every other request goes to the kernel as before.
//
// The game's kernel capabilities give it no system call to make sessions or
// events of its own, so the module's sessions are handles the kernel never
// sees: rtld runs the module's initializer before the game's main, and it
// patches the system calls in the game's SDK that take a handle (send a
// request, close, wait, clear, reset) to branch to the module first. Each
// patched call goes through a trampoline in this module (hooks.s) and
// standinSvc below. Handles that aren't the module's go to the kernel.
//
// The patches are written through RO (kaihenWriteCode), on an ldr:ro session
// attached to the game (kaihenAttachProcess), and checked: a call is
// patched only where its instruction is the one expected. When anything is
// missing (no SDK SM client, no RO session, too many calls to patch), the
// module does nothing and the game runs as it would without it.
//
// Not stood in for: services without which nothing works (graphics, input,
// file system, applets, audio and other core ones). Their refusal stays as
// SM gives it.
#include <switch.h>
#include <kaihen.h>

/// rtld keeps its record of this module here; MOD0 points at it.
__attribute__((visibility("hidden"), aligned(16))) u8 kaihenModuleObject[0x400];

// The game SDK's SM client, as in the attach module.
extern Result nnSmInitialize(void) __asm__("_ZN2nn2sm10InitializeEv")
    __attribute__((weak));
extern void nnSmFinalize(void) __asm__("_ZN2nn2sm8FinalizeEv")
    __attribute__((weak));
extern Result nnSmGetServiceHandle(Handle* out, const char* name, size_t length)
    __asm__("_ZN2nn2sm16GetServiceHandleEPNS_3svc6HandleEPKcm") __attribute__((weak));

// hooks.s
extern void standinEntry16(void);
extern void standinEntry12(void);
extern void standinEntry17(void);
extern void standinEntry18(void);
extern void standinEntry21(void);
extern void standinEntry22(void);
extern u32 standinTrampolines[];
#define MAX_SITES 64

/// The services the game's description lets it open, written into this
/// module's file by the tool that installs it (its data segment is stored
/// uncompressed for that): names of up to 8 bytes, zero-padded. With a list,
/// a refused service is stood in for only when no other form of it (the
/// same name with another suffix: "nifm:u" for "nifm:a") is on it, since the
/// SDK then asks for that form next. Without one, the forms SDKs ask for
/// first (":a", ":s", ":sys", ":m", ":r") are left refused.
__attribute__((used, visibility("hidden"))) volatile struct {
    char magic[16];
    u32 count;
    u32 reserved;
    char names[192][8];
} standinAllowed = {"NX2STANDIN-SAC1", 0, 0, {{0}}};

static u32 rd32(const volatile u8* p) {
    return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}
static void put32(u8* p, u32 v) {
    p[0] = (u8)v, p[1] = (u8)(v >> 8), p[2] = (u8)(v >> 16), p[3] = (u8)(v >> 24);
}
static void zero(u8* p, u32 n) {
    for (u32 k = 0; k < n; k++) p[k] = 0;
}
static int starts(const char* n, const char* with) {
    for (; *with; n++, with++)
        if (*n != *with) return 0;
    return 1;
}
static int same8(const char* a, const volatile char* b) {
    for (u32 k = 0; k < 8; k++) {
        if (a[k] != b[k]) return 0;
        if (!a[k]) return 1;
    }
    return 1;
}

// ---- the module's sessions ------------------------------------------------

/// A handle of the module's: a bit set that no kernel handle has.
#define STOOD_HANDLE(h) (((u32)(h) & 0xF0000000u) == 0x40000000u)
#define STOOD 24
static struct {
    char name[9];
    u8 calls[256];  // answers to each command (its low byte), see standinAnswer
} stood[STOOD];
static u32 stood_count, stood_objects, stood_handles;
/// What each handle is: the service (its index) and the session's kind:
/// 'n' the session SM gave, 'd' that session made a domain, 's' one a
/// session handed back. Looked up by the handle's low bits.
static struct {
    u8 kind;
    u8 index;
} stood_of[1024];

static u32 stoodHandle(void) {
    return 0x40000000u | (1 + (__atomic_fetch_add(&stood_handles, 1, __ATOMIC_RELAXED) & 0x0FFFFFFFu));
}
static void stoodSet(u32 h, char kind, u32 index) {
    stood_of[h & 1023].kind = (u8)kind;
    stood_of[h & 1023].index = (u8)index;
}

static u8* tls(void) {
    u8* p;
    __asm__("mrs %0, tpidrro_el0" : "=r"(p));
    return p;
}

/// The data of a message: after "SFCI" (a request) or "SFCO" (an answer).
static const u8* payload(const u8* m, const char* magic) {
    for (u32 o = 8; o < 0xF0; o += 4)
        if (m[o] == magic[0] && m[o + 1] == magic[1] && m[o + 2] == magic[2] && m[o + 3] == magic[3]) return m + o;
    return 0;
}
/// The result of an answer in the shorter (TIPC) form: the first word after
/// the header and its handles.
static u32 shortResult(const u8* m) {
    u32 at = 8;
    if (rd32(m + 4) >> 31) {
        const u32 d = rd32(m + 8);
        at = 12 + ((d & 1) ? 8 : 0) + 4 * ((d >> 1 & 15) + (d >> 5 & 15));
    }
    return at + 4 <= 0x100 ? rd32(m + at) : 0;
}

/// The services no stand-in is of use for: with nothing behind them there is
/// no picture, no pad, no file.
static int neverStood(const char* n) {
    static const char* const core[] = {"nv", "vi:", "dispdrv", "gsv", "hid", "fsp", "applet", "aud",
                                       "ldr", "sm:", "lm", "apm", "set", "time", "pl:", "ro:", "pm:"};
    for (u32 k = 0; k < sizeof core / sizeof *core; k++)
        if (starts(n, core[k])) return 1;
    return 0;
}

static int allowed(const char* name) {
    const u32 count = standinAllowed.count < 192 ? standinAllowed.count : 192;
    for (u32 k = 0; k < count; k++)
        if (same8(name, standinAllowed.names[k])) return 1;
    return 0;
}

/// Whether the SDK may still be given the service in another form, so that
/// the refusal is left as SM gave it.
static int otherFormLikely(const char* name) {
    u32 stem = 0;
    while (stem < 8 && name[stem] && name[stem] != ':') stem++;
    if (standinAllowed.count) {
        static const char* const ends[] = {"", ":u", ":user", ":a", ":s", ":r", ":m", ":su", ":sc",
                                           ":c", ":e", ":app", ":u0", ":u1", ":sys", ":t", ":d", ":p"};
        for (u32 e = 0; e < sizeof ends / sizeof *ends; e++) {
            char other[9] = {0};
            u32 n = 0;
            for (; n < stem; n++) other[n] = name[n];
            const char* end = ends[e];
            for (; *end && n < 9; end++) other[n++] = *end;
            if (n > 8) continue;
            u32 same = 1;
            for (u32 k = 0; k < 9 && same; k++) same = other[k] == name[k];
            if (!same && allowed(other)) return 1;
        }
        return 0;
    }
    const char* suffix = name + stem;
    return !__builtin_strcmp(suffix, ":a") || !__builtin_strcmp(suffix, ":s") ||
           !__builtin_strcmp(suffix, ":sys") || !__builtin_strcmp(suffix, ":m") ||
           !__builtin_strcmp(suffix, ":r");
}

/// What such a service says when it has nothing, where "done" is wrong:
/// bcat's file or folder isn't there.
static u32 stoodResult(const char* service, int first, u32 in_bytes, int reads) {
    if (starts(service, "bcat") && !first && in_bytes >= 0x40 && !reads) return 0x147a;
    return 0;
}
/// Services that answer numbers and never objects: sockets (the network is
/// down, except what needs none), name lookups (no such host), nsd.
static int stoodPlain(const char* service, u32 cmd, u32* out0, u32* out1) {
    *out0 = *out1 = 0;
    if (starts(service, "bsd")) {
        static u32 events;
        switch (cmd) {
        case 0: case 1: case 28: case 32: case 33: case 36:
        case 19: case 20: case 21: case 22: case 23: case 26:
            break;
        case 31: *out0 = 100 + (__atomic_fetch_add(&events, 1, __ATOMIC_RELAXED) & 0xFFF); break;
        case 24: *out0 = 8; break;
        case 25: *out0 = 0xFFFFFFFFu, *out1 = 35; break;
        case 5: case 6: svcSleepThread(20000000); break;
        default: *out0 = 0xFFFFFFFFu, *out1 = 50;
        }
        return 1;
    }
    if (starts(service, "sfdnsres")) {
        *out0 = 1;
        return 1;
    }
    return starts(service, "nsd");
}

/// A request on one of the module's sessions, answered in place. As in
/// nx2-relink: the first four answers to each command carry a handle of
/// either kind (a command that hands back a session or an event is asked
/// once or a few times; an SDK that expects none leaves them be), a domain
/// is given a new object's number, and a request that reads is answered
/// with nothing read.
static u32 standinAnswer(u8* m, u32 h) {
    const u32 kind = stood_of[h & 1023].kind, index = stood_of[h & 1023].index % STOOD;
    const char* service = stood[index].name;
    const u32 type = rd32(m) & 0xFFFF;
    const u8* q = payload(m, "SFCI");
    const int tipc = !q && type >= 16;
    const int domain = !tipc && kind == 'd', control = !tipc && (type == 5 || type == 7);
    const u32 cmd = q ? rd32(q + 8) : tipc ? type - 16 : ~0u;
    if (type == 2 || type == 15) return 0xF601;  // closed
    u32 copy = 0, move = 0, word = 0, object = 0, result = 0, out0 = 0, out1 = 0;
    const int plain = !control && stoodPlain(service, cmd, &out0, &out1);
    if (control) {
        if (cmd == 0) word = 0x100, stoodSet(h, 'd', index);
        else if (cmd == 1 || cmd == 2 || cmd == 4) move = stoodHandle();
        else if (cmd == 3) word = 0xFFFF;
    } else {
        u8* calls = &stood[index].calls[cmd & 255];
        const u32 w0 = rd32(m), w1 = rd32(m + 4);
        const int reads = (w0 >> 24 & 15) || (w0 >> 28 & 15) || (w1 >> 10 & 15);
        const u8* dom = domain && q && q - m >= 16 ? q - 16 : 0;
        const int first = dom ? rd32(dom + 4) == 0x100 : kind == 'n';
        const u32 in_bytes = dom ? (u32)dom[2] | (u32)dom[3] << 8
                           : q ? (w1 & 0x3FF) * 4 - (u32)(q - m - 8)
                           : tipc ? (w1 & 0x3FF) * 4 : 0;
        result = stoodResult(service, first, in_bytes, reads);
        if (domain && !reads && !result && !plain)
            object = 0x100 * (2 + (__atomic_fetch_add(&stood_objects, 1, __ATOMIC_RELAXED) & 0x3FFF));
        if (*calls < 4 && !reads && !result && !plain) {
            (*calls)++;
            copy = stoodHandle();
            if (!domain) move = stoodHandle();
        }
    }
    if (copy) stoodSet(copy, 's', index);
    if (move) stoodSet(move, control ? (domain ? 'd' : 'n') : 's', index);
    zero(m, 0x100);
    u32 o = 8;
    if (copy || move) {
        put32(m + 8, (copy ? 1u : 0) << 1 | (move ? 1u : 0) << 5);
        o = 12;
        if (copy) put32(m + o, copy), o += 4;
        if (move) put32(m + o, move), o += 4;
    }
    if (tipc) {
        put32(m + o, result);
        if (plain) put32(m + o + 4, out0), put32(m + o + 8, out1);
    } else {
        u8* d = m + ((o + 15) & ~15u);
        if (domain && !control) put32(d, object ? 1 : 0), d += 16;
        put32(d, 0x4F434653), put32(d + 8, result), put32(d + 16, control ? word : plain ? out0 : object);
        if (plain) put32(d + 20, out1);
    }
    put32(m + 4, ((copy || move) ? 0x80000000u : 0) | (0xF0 - o) / 4);
    return 0;
}

/// A request sent to the kernel. When it asked SM for a service (in either
/// form) and SM refused it, the answer is made over into a session of the
/// module's, if the service is one to stand in for.
static u32 sendReal(u8* m, u64 size, u32 h, int user_buffer) {
    const u32 type = rd32(m) & 0xFFFF;
    const u8* q = payload(m, "SFCI");
    char name[9] = {0};
    int asks = 0;
    if (!q && type == 17) {  // TIPC: sm's GetServiceHandle, the name at the eighth byte
        asks = 1;
        for (u32 k = 0; k < 8; k++) name[k] = (char)m[8 + k];
    } else if (q && (type == 4 || type == 6) && rd32(q + 8) == 1 && q + 24 <= m + 0x100) {
        asks = 1;
        for (u32 k = 0; k < 8; k++) name[k] = (char)q[16 + k];
    }
    const u32 rc = user_buffer ? svcSendSyncRequestWithUserBuffer(m, size, h) : svcSendSyncRequest(h);
    if (rc || !asks) return rc;
    const u8* answer = payload(m, "SFCO");
    const u32 said = q ? (answer ? rd32(answer + 8) : 0) : shortResult(m);
    if (said != 0x1015) return rc;
    for (u32 k = 0; k < 8; k++)
        if (name[k] && (name[k] < 0x20 || name[k] >= 0x7F)) return rc;
    if (!name[0] || neverStood(name) || otherFormLikely(name)) return rc;

    u32 index = __atomic_load_n(&stood_count, __ATOMIC_RELAXED);
    int claimed = 0;
    while (index < STOOD) {
        if (__atomic_compare_exchange_n(&stood_count, &index, index + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            claimed = 1;
            break;
        }
    }
    if (!claimed) return rc;
    for (u32 k = 0; k < 9; k++) stood[index].name[k] = name[k];
    const u32 mine = stoodHandle();
    stoodSet(mine, 'n', index);
    // SM's answer as the SDK asked: a handle, and "done".
    zero(m, 0x100);
    put32(m + 8, 1u << 5), put32(m + 12, mine);
    if (q) put32(m + 4, 0x80000000u | 8), put32(m + 16, 0x4F434653);
    else put32(m + 4, 0x80000000u | 1);
    return rc;
}

/// A patched system call: r holds x0-x7 in, and x0-x7 out.
__attribute__((visibility("hidden"))) void standinSvc(u64* r, u32 n) {
    switch (n) {
    case 0x21: {
        const u32 h = (u32)r[0];
        r[0] = STOOD_HANDLE(h) ? standinAnswer(tls(), h) : sendReal(tls(), 0x100, h, 0);
        return;
    }
    case 0x22: {
        const u32 h = (u32)r[2];
        u8* m = (u8*)r[0];
        r[0] = STOOD_HANDLE(h) ? standinAnswer(m, h) : sendReal(m, r[1], h, 1);
        return;
    }
    case 0x16:
        r[0] = STOOD_HANDLE(r[0]) ? 0 : svcCloseHandle((Handle)r[0]);
        return;
    case 0x12:
        r[0] = STOOD_HANDLE(r[0]) ? 0 : svcClearEvent((Handle)r[0]);
        return;
    case 0x17:
        r[0] = STOOD_HANDLE(r[0]) ? 0 : svcResetSignal((Handle)r[0]);
        return;
    case 0x18: {  // in: x1 handles, w2 count, x3 timeout; out: w0 result, w1 index
        const u32* all = (const u32*)r[1];
        const s32 count = (s32)r[2];
        u32 real[64], place[64], used = 0, mine = 0;
        if (all && count > 0 && count <= 64) {
            for (s32 k = 0; k < count; k++) {
                if (STOOD_HANDLE(all[k])) mine++;
                else real[used] = all[k], place[used++] = (u32)k;
            }
        }
        s32 index = -1;
        if (!mine) {
            r[0] = svcWaitSynchronization(&index, (const Handle*)all, count, r[3]);
            r[1] = (u64)(s64)index;
            return;
        }
        // The module's handles never signal: the wait goes on for the
        // kernel's alone (with none, until its time is up).
        const u32 rc = svcWaitSynchronization(&index, (const Handle*)real, (s32)used, r[3]);
        r[0] = rc;
        r[1] = !rc && index >= 0 && (u32)index < used ? place[index] : (u64)(s64)index;
        return;
    }
    }
}

// ---- installing -----------------------------------------------------------

static u32 svcWord(u32 n) { return 0xD4000001u | n << 5; }
static int branchFits(u64 from, u64 to) {
    const s64 offset = (s64)(to - from);
    return offset >= -0x8000000LL && offset < 0x8000000LL && !(offset & 3);
}
static u32 branch(u64 from, u64 to, int link) {
    return (link ? 0x94000000u : 0x14000000u) | ((u32)((s64)(to - from) >> 2) & 0x3FFFFFFu);
}

static Result openRo(Service* ro) {
    if (!nnSmInitialize || !nnSmFinalize || !nnSmGetServiceHandle)
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    Result rc = nnSmInitialize();
    if (R_FAILED(rc)) return rc;
    static const char Name[] = "ldr:ro";
    Handle session = INVALID_HANDLE;
    rc = nnSmGetServiceHandle(&session, Name, sizeof(Name) - 1);
    nnSmFinalize();
    if (R_SUCCEEDED(rc)) serviceCreate(ro, session);
    return rc;
}

static struct {
    KaihenCodeWrite writes[MAX_SITES];
    u32 tramp_payload[2 * 4 * MAX_SITES];
    u32 site_payload[2 * MAX_SITES];
    u64 sites[MAX_SITES];
    u32 numbers[MAX_SITES];
} work;

static void install(void) {
    // The SDK's code: the region that holds its SM client.
    MemoryInfo info = {0};
    u32 page = 0;
    if (!nnSmGetServiceHandle ||
        R_FAILED(svcQueryMemory(&info, &page, (u64)(uintptr_t)nnSmGetServiceHandle)) ||
        info.perm != Perm_Rx || !info.size)
        return;
    static const u32 numbers[] = {0x21, 0x22, 0x16, 0x12, 0x17, 0x18};
    void (*const entries[])(void) = {standinEntry21, standinEntry22, standinEntry16,
                                     standinEntry12, standinEntry17, standinEntry18};
    const u32* code = (const u32*)(uintptr_t)info.addr;
    const u64 words = info.size / 4;
    u32 found = 0;
    for (u64 k = 0; k < words; k++) {
        const u32 word = code[k];
        if ((word & 0xFFE0001Fu) != 0xD4000001u) continue;
        const u32 n = (word >> 5) & 0xFFFF;
        u32 which = 0;
        while (which < 6 && numbers[which] != n) which++;
        if (which == 6) continue;
        if (found == MAX_SITES) return;  // more than expected: leave the game as it is
        work.sites[found] = info.addr + k * 4;
        work.numbers[found++] = which;
    }
    if (!found) return;

    const u64 tramp = (u64)(uintptr_t)standinTrampolines;
    for (u32 k = 0; k < found; k++) {
        const u64 t = tramp + 16 * k;
        const u64 entry = (u64)(uintptr_t)entries[work.numbers[k]];
        if (!branchFits(work.sites[k], t) || !branchFits(t + 12, work.sites[k] + 4) ||
            !branchFits(t + 4, entry))
            return;
    }

    Service ro;
    if (R_FAILED(openRo(&ro))) return;
    if (R_FAILED(kaihenAttachProcess(&ro))) {
        serviceClose(&ro);
        return;
    }
    // The trampolines first, in one range: brk until now.
    u32* tp = work.tramp_payload;
    for (u32 k = 0; k < 4 * found; k++) *tp++ = 0xD4200000u;
    for (u32 k = 0; k < found; k++) {
        const u64 t = tramp + 16 * k;
        *tp++ = 0xA9BF7BFDu;  // stp x29, x30, [sp, #-16]!
        *tp++ = branch(t + 4, (u64)(uintptr_t)entries[work.numbers[k]], 1);
        *tp++ = 0xA8C17BFDu;  // ldp x29, x30, [sp], #16
        *tp++ = branch(t + 12, work.sites[k] + 4, 0);
    }
    work.writes[0] = (KaihenCodeWrite){tramp, 16 * found, KaihenCodeWriteFlag_CheckExpected};
    Result rc = kaihenWriteCode(&ro, work.writes, 1, work.tramp_payload, 2 * 16 * found, 0);
    if (R_SUCCEEDED(rc)) {
        // Then each call: its own instruction expected, a branch to its
        // trampoline written.
        for (u32 k = 0; k < found; k++) {
            work.writes[k] = (KaihenCodeWrite){work.sites[k], 4, KaihenCodeWriteFlag_CheckExpected};
            work.site_payload[2 * k] = svcWord(numbers[work.numbers[k]]);
            work.site_payload[2 * k + 1] = branch(work.sites[k], tramp + 16 * k, 0);
        }
        kaihenWriteCode(&ro, work.writes, found, work.site_payload, 8 * found, 0);
    }
    serviceClose(&ro);
}

#ifdef STANDIN_SDPROBE
// ---- a test build: does a game's module reach the SD card through HEN? ------
// (make SDPROBE=1.) A game's description has no SD card permission, but RO
// gives a module a HEN session (kaihenOpenHomebrewSession on an attached
// ldr:ro session), and HEN a clone of its file system root, with full access
// (henGetFilesystemRoot). This asks for each in turn and opens the SD card
// with it (fsp-srv OpenSdCardFileSystem, 18). What each step answered is
// written to sdmc:/nx2/standin-sd-probe.txt, which is the proof it got
// there: saves and add-on content could then be served from the card
// (SAVES.md, ADDONS.md). When the card isn't reached nothing can be written,
// so the game's start is held 6 seconds times the number of the step that
// failed (1 ldr:ro, 2 attach, 3 HEN session, 4 file system root, 5 SD card,
// 6 the file), to be told by the clock. Nothing else is touched.
static char probe_text[1024];
static u32 probe_used;
static void probeSay(const char* s) {
    for (; *s && probe_used < sizeof probe_text - 1; s++) probe_text[probe_used++] = *s;
}
static void probeHex(const char* what, u32 v) {
    probeSay(what);
    probeSay("0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        const char digit[2] = {"0123456789abcdef"[(v >> shift) & 15], 0};
        probeSay(digit);
    }
    probeSay("\n");
}
static void sdProbe(void) {
    u32 step = 0;
    Service ro = {0}, hen = {0}, root = {0}, sd = {0}, file = {0};
    Result rc = openRo(&ro);
    probeSay("standin SD probe: a game's module reaching the SD card through HEN\n");
    probeHex("ldr:ro through the SDK's sm: ", rc);
    if (R_FAILED(rc)) goto held;
    step = 1;
    rc = kaihenAttachProcess(&ro);
    probeHex("ldr:ro AttachProcess: ", rc);
    if (R_FAILED(rc)) {
        serviceClose(&ro);
        goto held;
    }
    step = 2;
    rc = kaihenOpenHomebrewSession(&ro, &hen);
    probeHex("ldr:ro GetHomebrewSession (a HEN session): ", rc);
    serviceClose(&ro);
    if (R_FAILED(rc)) goto held;
    step = 3;
    Handle root_handle = INVALID_HANDLE;
    rc = henGetFilesystemRoot(&hen, &root_handle);
    probeHex("HEN GetFilesystemRoot: ", rc);
    serviceClose(&hen);
    if (R_FAILED(rc)) goto held;
    serviceCreate(&root, root_handle);
    step = 4;
    rc = serviceDispatch(&root, 18, .out_num_objects = 1, .out_objects = &sd);
    probeHex("fsp-srv OpenSdCardFileSystem: ", rc);
    serviceClose(&root);
    if (R_FAILED(rc)) goto held;
    step = 5;
    probeSay("the SD card is open from inside the game: saves and add-on content can be served from it\n");
    static char path[0x301] = "/nx2/standin-sd-probe.txt";
    const struct {
        u32 option;
        u64 size;
    } make = {0, 0};
    serviceDispatch(&sd, 1, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                    .buffers = {{path, sizeof path}});  // DeleteFile (an earlier report)
    serviceDispatchIn(&sd, 0, make, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                      .buffers = {{path, sizeof path}});  // CreateFile
    const u32 mode = FsOpenMode_Write | FsOpenMode_Append;
    rc = serviceDispatchIn(&sd, 8, mode, .buffer_attrs = {SfBufferAttr_HipcPointer | SfBufferAttr_In},
                           .buffers = {{path, sizeof path}}, .out_num_objects = 1, .out_objects = &file);  // OpenFile
    if (R_SUCCEEDED(rc)) {
        const struct {
            u32 option;
            u32 pad;
            s64 offset;
            u64 size;
        } write = {FsWriteOption_Flush, 0, 0, probe_used};
        rc = serviceDispatchIn(&file, 1, write, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In | SfBufferAttr_HipcMapTransferAllowsNonSecure},
                               .buffers = {{probe_text, probe_used}});  // Write
        serviceClose(&file);
        if (R_SUCCEEDED(rc)) step = 6;
    }
    serviceClose(&sd);
held:
    if (step < 6) svcSleepThread(6000000000ull * (step + 1));
}
#endif

/// rtld runs this (DT_INIT) after it relocated the game's modules, before the
/// game's main.
__attribute__((visibility("hidden"))) void standinInit(void) {
    install();
#ifdef STANDIN_SDPROBE
    sdProbe();
#endif
}
