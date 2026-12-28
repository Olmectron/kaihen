// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) A host test of the stand-in module's add-on content: the module's code (source/standin.c, included) is given the
// requests a game's SDK sends (made with libounce's own CMIF/HIPC builders, with and without a domain), and the system calls
// it makes go to small servers here (sm, aoc:u, fsp-srv, RO, HEN, the SD card and a file on it). Each answer the game gets is
// read back with libounce's own parser. Run by tests/run.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define standinInit standinInit_unused
#include "../source/standin.c"
#undef standinInit

static int failures;
u64 test_tick = 5000;
#define CHECK(c)                                                                     \
    do {                                                                             \
        if (!(c)) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++;    \
    } while (0)

// ---- what hooks.s and the SDK would have -------------------------------------------------------
void standinEntry16(void) {}
void standinEntry12(void) {}
void standinEntry17(void) {}
void standinEntry18(void) {}
void standinEntry21(void) {}
void standinEntry22(void) {}
u32 standinTrampolines[64 * 4];

enum {
    H_SM_GAME = 0x1001, H_AOC = 0x1002, H_FSP = 0x1003, H_RO = 0x1004, H_HEN = 0x1005, H_ROOT = 0x1006, H_SD = 0x1007,
    H_FILE = 0x1008, H_AOC_COPY = 0x1009, H_OE = 0x100A, H_ACC = 0x100B, H_ACC_COPY = 0x100C,
};
Result nnSmInitialize(void) __asm__("_ZN2nn2sm10InitializeEv");
void nnSmFinalize(void) __asm__("_ZN2nn2sm8FinalizeEv");
Result nnSmGetServiceHandle(Handle* out, const char* name, size_t length) __asm__("_ZN2nn2sm16GetServiceHandleEPNS_3svc6HandleEPKcm");
Result nnSmInitialize(void) { return 0; }
void nnSmFinalize(void) {}
Result nnSmGetServiceHandle(Handle* out, const char* name, size_t length) {
    *out = (length == 6 && !memcmp(name, "ldr:ro", 6)) ? H_RO : 0;
    return *out ? 0 : 0x1015;
}

// (the SDK's own end of the startup logo, for a program whose applet session isn't seen)
static u32 sdk_ends;
static void* am_functions;  // (0: the applet manager isn't there yet)
void nnOeFinishStartupLogo(void) { sdk_ends++, memset(armGetTls(), 0xEE, 0x100); }
void** nnAmGetApplicationFunctions(void) { return &am_functions; }

static u8 tls_image[0x200] __attribute__((aligned(16)));
void* armGetTls(void) { return tls_image; }

// ---- the servers ---------------------------------------------------------------------------------
#define DLC_SIZE 4752
static u8 dlc[DLC_SIZE];
static char opened_path[0x301];
static u32 closed_handles[16], closed_count;
static u32 acc_requests, aoc_requests, fsp_requests;  // (what reached the real services)
static u32 oe_ends;                     // (times appletOE was asked for the logo's end)
static char oe_language[8] = "en-US";   // (the language appletOE says, and its result)
static u32 oe_language_says;
static u32 oe_saves;                    // (and for something about the saves)
static int fsp_denies_device;           // (the title lacks DeviceSaveData: a device save's open is refused for it)
static int aoc_domain;                  // (the real aoc:u made a domain: its manager is object 7)
static int sd_kept;                     // (what is asked of the card's file system is kept here, below)
static struct {
    u32 cmd;
    char path[0x301];
} sd_asked[16];
static u32 sd_count, sd_folder_there;   // (how many; and what a folder made is answered: 0, or 0x402, there already)
static u32 sd_name_there;               // (and whether a name is there: 0, or 0x202, it isn't)
static u32 am_cache_says;               // what the applet manager says to a cache storage to be made
static u8 am_cache_needs;               // (and the room it says is still needed)

/// An answer as the system's services make it: result, data, a copy handle and a move handle (or an object, in a domain).
static void serve(u8* m, int domain, u32 result, const void* raw, u32 raw_size, u32 copy, u32 move, u32 object) {
    memset(m, 0, 0x100);
    u32 o = 8;
    if (copy || move) {
        put32(m + 8, (copy ? 1u : 0) << 1 | (move ? 1u : 0) << 5);
        o = 12;
        if (copy) put32(m + o, copy), o += 4;
        if (move) put32(m + o, move), o += 4;
    }
    u8* start = m + ((o + 15) & ~15u);
    u8* d = start;
    if (domain) put32(d, object ? 1 : 0), d += 16;
    put32(d, SFCO), put32(d + 8, result), d += 16;
    memcpy(d, raw, raw_size), d += raw_size;
    if (domain && object) put32(d, object), d += 4;
    put32(m + 4, ((copy || move) ? 0x80000000u : 0) | (16 + (u32)(d - start)) / 4);
}

/// The request's command and its data (after "SFCI"); in a domain, its object.
static u32 asked(u8* m, const u8** raw, u32* object, int* domain) {
    const HipcParsedRequest req = hipcParseRequest(m);
    u8* d = (u8*)cmifGetAlignedDataStart(req.data.data_words, m);
    *domain = rd32(d) != SFCI;
    *object = *domain ? rd32(d + 4) : 0;
    if (*domain) d += 16;
    *raw = d + 16;
    return rd32(d + 8);
}

static Result server(u8* m, u32 h) {
    const u8* raw;
    u32 object;
    int domain;
    const u32 type = rd32(m) & 0xFFFF;
    if (getenv("AOC_TEST_TRACE")) printf("  request on %x, type %u\n", h, type);
    if (type == 2) return 0;  // (a session closed)
    const u32 cmd = asked(m, &raw, &object, &domain);
    if (h == H_SM_GAME && type == 17) {  // (TIPC: the name right after the header, the answer's result after its handle)
        const u32 handle = !memcmp(m + 8, "aoc:u", 6) ? H_AOC : H_FSP;
        memset(m, 0, 0x100);
        put32(m + 4, 0x80000000u | 3), put32(m + 8, 1u << 5), put32(m + 12, handle);
        return 0;
    }
    if (type == 5 && cmd == 3) {  // QueryPointerBufferSize (serviceCreate asks it)
        const u16 size = 0x800;
        serve(m, 0, 0, &size, 2, 0, 0, 0);
        return 0;
    }
    switch (h) {
    case H_SM_GAME: {  // GetServiceHandle(name): aoc:u, fsp-srv
        char name[9] = {0};
        memcpy(name, raw, 8);
        serve(m, 0, 0, NULL, 0, 0, !strcmp(name, "aoc:u") ? H_AOC : !strcmp(name, "appletOE") ? H_OE : !strncmp(name, "acc:", 4) ? H_ACC : H_FSP, 0);
        return 0;
    }
    case H_RO:
        serve(m, 0, 0, NULL, 0, cmd == KaihenRoCommand_GetHomebrewSession ? H_HEN : 0, 0, 0);
        return 0;
    case H_HEN:
        serve(m, 0, 0, NULL, 0, H_ROOT, 0, 0);
        return 0;
    case H_ROOT:
        CHECK(cmd == 18);
        serve(m, 0, 0, NULL, 0, 0, H_SD, 0);
        return 0;
    case H_SD: {
        if (sd_kept) {
            const HipcParsedRequest req = hipcParseRequest(m);
            CHECK(req.meta.num_send_statics == 1 && !domain && sd_count < 16);
            if (sd_count < 16) {
                sd_asked[sd_count].cmd = cmd;
                snprintf(sd_asked[sd_count++].path, 0x301, "%s", (const char*)hipcGetStaticAddress(&req.data.send_statics[0]));
            }
            static const u8 kind[4] = {0};
            serve(m, 0, cmd == 2 ? sd_folder_there : cmd == 7 || cmd == 4 ? sd_name_there : 0, kind, cmd == 7 ? 4 : 0, 0, cmd == 8 ? H_FILE : 0, 0);
            return 0;
        }
        CHECK(cmd == 8);
        const HipcParsedRequest req = hipcParseRequest(m);
        CHECK(req.meta.num_send_statics == 1);
        snprintf(opened_path, sizeof opened_path, "%s", (const char*)hipcGetStaticAddress(&req.data.send_statics[0]));
        CHECK(rd32(raw) == FsOpenMode_Read);
        serve(m, 0, 0, NULL, 0, 0, H_FILE, 0);
        return 0;
    }
    case H_FILE: {
        if (cmd == 4) {
            const u64 size = DLC_SIZE;
            serve(m, 0, 0, &size, 8, 0, 0, 0);
            return 0;
        }
        CHECK(cmd == 0);
        CHECK(type == 4 && !domain);
        const HipcParsedRequest req = hipcParseRequest(m);
        CHECK(req.meta.num_recv_buffers == 1 && req.meta.num_send_buffers == 0);
        u8* to = hipcGetBufferAddress(&req.data.recv_buffers[0]);
        const u64 room = hipcGetBufferSize(&req.data.recv_buffers[0]);
        const s64 offset = (s64)rd64(raw + 8), size = (s64)rd64(raw + 16);
        CHECK(rd32(raw) == 0);
        CHECK((u64)size <= room && offset >= 0 && offset + size <= DLC_SIZE);
        memcpy(to, dlc + offset, (size_t)size);
        const u64 got = (u64)size;
        serve(m, 0, 0, &got, 8, 0, 0, 0);
        return 0;
    }
    case H_AOC:
    case H_AOC_COPY:
        aoc_requests++;
        if (type == 5 && cmd == 0) {  // ConvertCurrentObjectToDomain
            const u32 id = 7;
            aoc_domain = 1;
            serve(m, 0, 0, &id, 4, 0, 0, 0);
            return 0;
        }
        if (type == 5 && cmd == 2) {  // CloneCurrentObject
            serve(m, 0, 0, NULL, 0, 0, H_AOC_COPY, 0);
            return 0;
        }
        serve(m, aoc_domain && type != 5, 0x7777, NULL, 0, 0, 0, 0);
        return 0;
    case H_ACC:
    case H_ACC_COPY:
        acc_requests++;
        if (type == 5 && cmd == 2) {  // CloneCurrentObject
            serve(m, 0, 0, NULL, 0, 0, H_ACC_COPY, 0);
            return 0;
        }
        serve(m, domain, 0x6666, NULL, 0, 0, 0, 0);
        return 0;
    case H_OE:  // (a domain: 3 its own object, 4 the application's proxy, 5 its IApplicationFunctions)
        if (((cmd >= 25 && cmd <= 28) || cmd == 35) && (object == 5 || !domain)) {  // (about saves: by the title's control data)
            static u8 title_says[16] = {0, 0, 0x10};
            title_says[8] = cmd == 27 ? am_cache_needs : 0;
            oe_saves++;
            serve(m, domain, cmd == 27 ? am_cache_says : 0, title_says, sizeof title_says, 0, 0, 0);
            return 0;
        }
        CHECK(domain);
        if (object == 5 && cmd == 21) {  // (GetDesiredLanguage: by the title's control data)
            serve(m, 1, oe_language_says, oe_language, 8, 0, 0, 0);
            return 0;
        }
        if (object == 5 && cmd == 40) oe_ends++;
        if (object == 5 && cmd == 40) serve(m, 1, oe_ends > 1 ? 0x9999 : 0, "\1\0\0\0", 4, 0, 0, 0);
        else serve(m, 1, 0, NULL, 0, 0, 0, object == 3 && cmd == 0 ? 4 : object == 4 && cmd == 20 ? 5 : object == 4 ? 6 : 0);
        return 0;
    case H_FSP:
        fsp_requests++;
        if ((cmd == 34 || cmd == 33) && fsp_denies_device) {  // (the title declares no cache storage)
            serve(m, domain, 0x7D402, NULL, 0, 0, 0, 0);
            return 0;
        }
        if (cmd == 51 && raw[8 + 0x20] == 3 && fsp_denies_device) {
            serve(m, domain, 0x87B20002, NULL, 0, 0, 0, 0);  // (2002-6400, as 23.0.1 gives it)
            return 0;
        }
        serve(m, domain, 0x8888, NULL, 0, 0, 0, 0);
        return 0;
    }
    printf("FAIL: a request on handle %x, which no server here has\n", h);
    failures++;
    return 0xE401;
}

Result svcSendSyncRequest(Handle h) { return server(tls_image, h); }
Result svcSendSyncRequestWithUserBuffer(void* m, u64 size, Handle h) {
    CHECK(size >= 0x100);
    return server(m, h);
}
Result svcCloseHandle(Handle h) {
    if (closed_count < 16) closed_handles[closed_count++] = h;
    return 0;
}
Result svcGetInfo(u64* out, u32 id0, Handle handle, u64 id1) {
    (void)id1;
    CHECK(id0 == InfoType_ProgramId && handle == CUR_PROCESS_HANDLE);
    *out = 0x0400abc000020000ull;  // (the title the game runs in place of)
    return 0;
}
void svcSleepThread(s64 ns) { (void)ns; }
Result svcQueryMemory(MemoryInfo* info, u32* page, u64 addr) {
    if (addr == (u64)(uintptr_t)info) {  // (a thread's stack)
        info->addr = addr - 0x8000, info->size = 0x10000;
        return 0;
    }
    (void)page;
    return 0xE401;
}
void NX_NORETURN svcExitProcess(void) { abort(); }
Result svcClearEvent(Handle h) { return h ? 0 : 0xE401; }
Result svcResetSignal(Handle h) { return h ? 0 : 0xE401; }
Result svcWaitSynchronization(s32* index, const Handle* handles, s32 count, u64 timeout) {
    (void)handles, (void)count, (void)timeout;
    *index = -1;
    return 0xEA01;
}

// ---- the game's side -----------------------------------------------------------------------------
static u8 user_buffer[0x400] __attribute__((aligned(16)));

/// The request in the message buffer sent as the game's SDK sends it (through the module's patched call); what the call says.
static u32 send(u8* m, u32 h) {
    u64 r[8] = {0};
    if (m == tls_image) {
        r[0] = h;
        standinSvc(r, 0x21);
    } else {
        r[0] = (u64)(uintptr_t)m, r[1] = sizeof user_buffer, r[2] = h;
        standinSvc(r, 0x22);
    }
    return (u32)r[0];
}
static void closeHandle(u32 h) {
    u64 r[8] = {h};
    standinSvc(r, 0x16);
    CHECK(r[0] == 0);
}

/// A request to object (0: no domain), command cmd, with raw data and, when out is given, a buffer to receive into.
static CmifRequest make(u8* m, u32 object, u32 cmd, const void* raw, u32 raw_size, void* out, u32 out_size, int pid) {
    memset(m, 0, 0x100);
    CmifRequestFormat fmt = {.object_id = object, .request_id = cmd, .data_size = raw_size, .num_out_buffers = out ? 1 : 0,
                             .send_pid = pid};
    CmifRequest req = cmifMakeRequest(m, fmt);
    if (raw_size) memcpy(req.data, raw, raw_size);
    if (out) cmifRequestOutBuffer(&req, out, out_size, HipcBufferMode_Normal);
    return req;
}
static Result answered(u8* m, int domain, u32 raw_size, CmifResponse* res) { return cmifParseResponse(res, m, domain, raw_size); }

static u32 getService(u8* m, const char* name) {
    u64 n = 0;
    memcpy(&n, name, strlen(name));
    make(m, 0, 1, &n, 8, NULL, 0, 0);
    CHECK(send(m, H_SM_GAME) == 0);
    CmifResponse res;
    CHECK(answered(m, 0, 0, &res) == 0);
    return res.move_handles ? res.move_handles[0] : 0;
}

static void testManager(u8* m, u32 h, u32 object, const char* how) {
    printf("aoc:u %s\n", how);
    const int domain = object != 0;
    CmifResponse res;
    const u32 before = aoc_requests;
    const u64 pid = 0;
    make(m, object, 2, &pid, 8, NULL, 0, 1);  // CountAddOnContent
    CHECK(send(m, h) == 0 && answered(m, domain, 4, &res) == 0 && rd32(res.data) == 1);
    s32 list[16];
    memset(list, 0xEE, sizeof list);
    const struct {
        s32 offset, count;
        u64 pid;
    } want = {0, 16, 0};
    make(m, object, 3, &want, sizeof want, list, sizeof list, 1);  // ListAddOnContent
    CHECK(send(m, h) == 0 && answered(m, domain, 4, &res) == 0 && rd32(res.data) == 1 && list[0] == 1 && list[1] == (s32)0xEEEEEEEE);
    const struct {
        s32 offset, count;
        u64 pid;
    } past = {1, 16, 0};
    make(m, object, 3, &past, sizeof past, list, sizeof list, 1);
    CHECK(send(m, h) == 0 && answered(m, domain, 4, &res) == 0 && rd32(res.data) == 0);
    make(m, object, 5, &pid, 8, NULL, 0, 1);  // GetAddOnContentBaseId
    CHECK(send(m, h) == 0 && answered(m, domain, 8, &res) == 0 && rd64(res.data) == 0x0100123000011000ull);
    const u64 game = 0x0100123000010000ull, other = 0x0100000000001000ull;
    make(m, object, 4, &game, 8, NULL, 0, 0);  // GetAddOnContentBaseIdByApplicationId, the game's
    CHECK(send(m, h) == 0 && answered(m, domain, 8, &res) == 0 && rd64(res.data) == 0x0100123000011000ull);
    const struct {
        s32 index, pad;
        u64 pid;
    } prepare = {1, 0, 0};
    make(m, object, 7, &prepare, sizeof prepare, NULL, 0, 1);  // PrepareAddOnContent
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == 0);
    make(m, object, 8, NULL, 0, NULL, 0, 0);  // GetAddOnContentListChangedEvent
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == 0 && res.copy_handles && STOOD_HANDLE(res.copy_handles[0]));
    const u32 event = res.copy_handles[0];
    make(m, object, 10, &pid, 8, NULL, 0, 1);  // GetAddOnContentListChangedEventWithProcessId
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == 0 && res.copy_handles && STOOD_HANDLE(res.copy_handles[0]));
    make(m, object, 50, NULL, 0, NULL, 0, 0);  // CheckAddOnContentMountStatus
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == 0);
    CHECK(aoc_requests == before);  // (none of those reached the service)
    // the event never signals: a wait on it alone runs out; clear and close are done
    u64 r[8] = {0, (u64)(uintptr_t)&event, 1, 1000};
    standinSvc(r, 0x18);
    CHECK((u32)r[0] == 0xEA01);
    u64 c[8] = {event};
    standinSvc(c, 0x12);
    CHECK(c[0] == 0);
    closeHandle(event);
    // the service's own: another program's id, and a command the module doesn't answer
    make(m, object, 4, &other, 8, NULL, 0, 0);
    CHECK(send(m, h) == 0 && answered(m, domain, 8, &res) == 0x7777);
    make(m, object, 9, NULL, 0, NULL, 0, 0);  // GetAddOnContentLostErrorCode
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == 0x7777);
    CHECK(aoc_requests == before + 2);
}

/// The storage of an add-on: its size, reads of it whole and in part, past its end, and flush.
static void testStorage(u8* m, u32 h, u32 object, const char* how) {
    printf("storage %s\n", how);
    const int domain = object != 0;
    CmifResponse res;
    make(m, object, 4, NULL, 0, NULL, 0, 0);  // GetSize
    CHECK(send(m, h) == 0 && answered(m, domain, 8, &res) == 0 && rd64(res.data) == DLC_SIZE);
    static u8 got[DLC_SIZE + 64];
    const struct {
        s64 offset, size;
    } whole = {0, DLC_SIZE}, part = {1000, 77}, past = {DLC_SIZE - 10, 20}, none = {DLC_SIZE, 0};
    memset(got, 0, sizeof got);
    make(m, object, 0, &whole, sizeof whole, got, sizeof got, 0);
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == 0 && !memcmp(got, dlc, DLC_SIZE));
    memset(got, 0, sizeof got);
    make(m, object, 0, &part, sizeof part, got, 77, 0);
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == 0 && !memcmp(got, dlc + 1000, 77) && !got[77]);
    make(m, object, 0, &part, sizeof part, got, 76, 0);  // (a buffer too small)
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == AOC_RANGE);
    make(m, object, 0, &past, sizeof past, got, sizeof got, 0);
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == AOC_RANGE);
    make(m, object, 0, &none, sizeof none, got, sizeof got, 0);
    CHECK(send(m, h) == 0 && answered(m, domain, 0, &res) == 0);
    make(m, object, 2, NULL, 0, NULL, 0, 0);  // Flush
    CHECK(send(m, h) == 0 && answered(m, domain, 0x40, &res) == 0);
}

static u32 openData(u8* m, u32 object, u64 id, u32* result) {
    const struct {
        u8 storage, pad[7];
        u64 id;
    } in = {0, {0}, id};
    make(m, object, 202, &in, sizeof in, NULL, 0, 0);
    CHECK(send(m, H_FSP) == 0);
    CmifResponse res;
    *result = answered(m, object != 0, 0, &res);
    if (*result) return 0;
    return object ? res.objects[0] : res.move_handles ? res.move_handles[0] : 0;
}

/// fsp-srv 51 (open a save) for a kind (1 an account's, 3 the device's), a program and a user; its result.
static u32 openSave(u8* m, u32 object, u8 kind, u64 program, u64 user) {
    u8 in[0x48] = {0};
    in[0] = 1;  // (the user's space)
    memcpy(in + 8, &program, 8), memcpy(in + 16, &user, 8);
    in[8 + 0x20] = kind;
    make(m, object, 51, in, sizeof in, NULL, 0, 0);
    CHECK(send(m, H_FSP) == 0);
    CmifResponse res;
    return answered(m, object != 0, 0, &res);
}

static void testDevice(void) {
    u8* m = tls_image;
    u64 rr[8];
    const u32 before = fsp_requests;
    // the title may open it: its own answer
    fsp_denies_device = 0;
    CHECK(openSave(m, 0, 3, 0, 0) == 0x8888);
    // the title may not: "not there", in and out of a domain, from either system call
    fsp_denies_device = 1;
    CHECK(openSave(m, 0, 3, 0, 0) == 0x7D402);
    CHECK(openSave(m, 5, 3, 0, 0) == 0x7D402);
    CHECK(openSave(m, 0, 3, 0x0100123000010000ull, 0) == 0x7D402);
    {
        u8 in[0x48] = {0};
        in[0] = 1, in[8 + 0x20] = 3;
        make(user_buffer, 0, 51, in, sizeof in, NULL, 0, 0);
    }
    rr[0] = (u64)(uintptr_t)user_buffer, rr[1] = 0x100, rr[2] = H_FSP;
    standinSvc(rr, 0x22);
    {
        CmifResponse res;
        CHECK(rr[0] == 0 && answered(user_buffer, 0, 0, &res) == 0x7D402);
    }
    // not the game's device save: left as the system answers
    CHECK(openSave(m, 0, 3, 0x0100999000010000ull, 0) == 0x87B20002);
    CHECK(openSave(m, 0, 3, 0, 1) == 0x87B20002);
    CHECK(openSave(m, 0, 1, 0, 1) == 0x8888);
    CHECK(fsp_requests == before + 8);
    fsp_denies_device = 0;
    printf("the device's save, refused for the title\n");
}

/// The save's thumbnail: answered as done with the saves on the card, the service's otherwise; the service's other commands are its own.
static void testThumbnail(void) {
    const int had = save_state;
    static u8 picture[0x40];
    const u64 uid[2] = {0x1122, 0x3344};
    CmifResponse res;
    u8* const buffers[2] = {tls_image, user_buffer};
    u8* m = tls_image;
    // the title's own saves: its picture is theirs too
    save_state = 0;
    CHECK(getService(m, "acc:u0") == H_ACC && !accSession(H_ACC));
    make(m, 0, 111, uid, 16, NULL, 0, 0);
    CHECK(send(m, H_ACC) == 0 && answered(m, 0, 0, &res) == 0x6666 && acc_requests == 1);
    // the game's on the card
    save_state = 1;
    CHECK(getService(m, "acc:u0") == H_ACC && accSession(H_ACC));
    acc_requests = 0;
    for (int b = 0; b < 2; b++)
        for (u32 object = 0; object <= 1; object++)
            for (u32 cmd = 108; cmd <= 113; cmd++) {
                m = buffers[b];
                memset(m, 0, 0x100);
                CmifRequestFormat fmt = {.object_id = object, .request_id = cmd, .data_size = 16, .num_in_buffers = cmd == 110, .send_pid = cmd == 109};
                CmifRequest req = cmifMakeRequest(m, fmt);
                memcpy(req.data, uid, 16);
                if (cmd == 110) cmifRequestInBuffer(&req, picture, sizeof picture, HipcBufferMode_Normal);
                const u32 before = acc_requests;
                const int mine = cmd == 110 || cmd == 111;
                CHECK(send(m, H_ACC) == 0 && answered(m, object, 0, &res) == (mine ? 0u : 0x6666u));
                CHECK(acc_requests == before + !mine);
            }
    // another service's same command goes to it
    m = tls_image;
    const u32 fsp = fsp_requests;
    make(m, 0, 110, uid, 16, NULL, 0, 0);
    CHECK(send(m, H_FSP) == 0 && answered(m, 0, 0, &res) == 0x8888 && fsp_requests == fsp + 1);
    // a copy of the session, and both closed
    cmifMakeControlRequest(m, 2, 0);
    CHECK(send(m, H_ACC) == 0 && accSession(H_ACC_COPY) && accSession(H_ACC));
    closeHandle(H_ACC), closeHandle(H_ACC_COPY);
    CHECK(!accSession(H_ACC) && !accSession(H_ACC_COPY));
    make(m, 0, 111, uid, 16, NULL, 0, 0);
    CHECK(send(m, H_ACC) == 0 && answered(m, 0, 0, &res) == 0x6666);
    save_state = had;
    printf("the save's thumbnail\n");
}

/// The game's own saves on the card: its cache storages and its temporary storage, made and mounted, and how large its save is.
static u32 openKind(u8* m, u32 object, u8 space, u8 kind, u16 index, u64 user, u32* result) {
    u8 in[0x48];
    memset(in, 0, sizeof in);
    in[0] = space, in[8 + 0x20] = kind, in[8 + 0x22] = (u8)index, in[8 + 0x23] = (u8)(index >> 8);
    memcpy(in + 16, &user, 8);
    make(m, object, 51, in, sizeof in, NULL, 0, 0);
    CHECK(send(m, H_FSP) == 0);
    CmifResponse res;
    *result = answered(m, object != 0, 0, &res);
    if (*result) return 0;
    return object ? res.objects[0] : res.move_handles ? res.move_handles[0] : 0;
}
static u32 askAm(u8* m, u32 object, u32 cmd, const void* raw, u32 size, u64* first, u64* second) {
    make(m, object, cmd, raw, size, NULL, 0, 0);
    CHECK(send(m, H_OE) == 0);
    CmifResponse res;
    const u32 rc = answered(m, object != 0, cmd == 25 ? 8 : 16, &res);
    *first = rc ? 0 : rd64(res.data), *second = rc || cmd == 25 ? 0 : rd64((const u8*)res.data + 8);
    return rc;
}
static u32 askFs(u8* m, u32 object, u32 cmd, u16 index, u64* first, u64* second) {  // (a bare index, as the SDK sends it)
    make(m, object, cmd, &index, sizeof index, NULL, 0, 0);
    CHECK(send(m, H_FSP) == 0);
    CmifResponse res;
    const u32 rc = answered(m, object != 0, cmd == 34 ? 16 : 0, &res);
    *first = rc || cmd != 34 ? 0 : rd64(res.data), *second = rc || cmd != 34 ? 0 : rd64((const u8*)res.data + 8);
    return rc;
}
static void forget(void) {  // (as the module starts, with the saves on the card)
    save_state = 1, save_user_count = 0, sd_count = 0, am_handle = am_object = 0;
    cache_going = -1, cache_first_gone = 0;
    memset(fs_sessions, 0, sizeof fs_sessions);
    memset(am_data, 0, sizeof am_data), memset(am_journal, 0, sizeof am_journal);
    memset(save_users, 0, sizeof save_users), memset(save_slots, 0, sizeof save_slots), memset(cache_made, 0, sizeof cache_made);
}
static int cardAsked(u32 k, u32 cmd, const char* path) { return k < sd_count && sd_asked[k].cmd == cmd && !strcmp(sd_asked[k].path, path); }
#define SAVES "/nx2-flow/0100123000010000/lfs-save"
static void testStorages(void) {
    static const char dir[] = SAVES, temp[] = SAVES "/temp";
    const int had = save_state;
    u8* const buffers[2] = {tls_image, user_buffer};
    u32 result;
    u64 one, two;
    memcpy((char*)standinSaves.dir, dir, sizeof dir);
    CHECK(!memcmp((const char*)standinStorages, "NX2STANDIN-STO1", 16));
    sd_kept = 1;
    for (int b = 0; b < 2; b++)
        for (u32 object = 0; object <= 5; object += 5) {
            u8* m = buffers[b];
            printf("cache and temporary storage, save sizes: %s, %s\n", object ? "a domain" : "no domain", b ? "the SDK's buffer" : "the thread's");
            sd_name_there = 0x202, sd_count = 0;
            // the saves not on the card: all of it is the system's. The card not reached: the storages still are, a user's save isn't
            for (int state = 0; state <= 2; state += 2) {
                save_state = state;
                CHECK(!openKind(m, object, 3, 4, 0, 0, &result) && result == 0x8888);
                CHECK(!openKind(m, object, 1, 5, 0, 0, &result) && result == 0x8888);
                CHECK(!openKind(m, object, 1, 1, 0, 7, &result) && result == (state ? 0x7D402u : 0x8888u));
                CHECK(askFs(m, object, 33, 0, &one, &two) == 0x8888 && !sd_count);
            }
            // temporary storage: its folder made; there already, emptied; and only once
            forget();
            sd_folder_there = 0;
            u32 at = openKind(m, object, 3, 4, 0, 0, &result);
            CHECK(!result && (object ? SAVE_OBJECT(at) : SAVE_HANDLE(at)));
            CHECK(sd_count == 1 && cardAsked(0, 2, temp));
            forget();
            sd_folder_there = 0x402;
            at = openKind(m, object, 3, 4, 0, 0, &result);
            CHECK(!result && sd_count == 2 && cardAsked(0, 2, temp) && cardAsked(1, 13, temp));
            openKind(m, object, 3, 4, 0, 0, &result);
            CHECK(!result && sd_count == 2);
            {  // a file of it opened
                static const char name[0x301] = "/work/a.bin";
                memset(m, 0, 0x100);
                CmifRequest req = cmifMakeRequest(m, (CmifRequestFormat){.object_id = object ? at : 0, .request_id = 8, .data_size = 4, .num_in_pointers = 1,
                                                                         .server_pointer_size = 0x800});
                put32(req.data, 1);
                cmifRequestInPointer(&req, name, sizeof name);
                CHECK(send(m, object ? H_FSP : at) == 0 && sd_count == 3 && cardAsked(2, 8, SAVES "/temp/work/a.bin"));
            }
            // (kind 4 anywhere but in its own space, with an index or a user: not the module's)
            CHECK(!openKind(m, object, 1, 4, 0, 0, &result) && result == 0x8888);
            CHECK(!openKind(m, object, 3, 4, 1, 0, &result) && result == 0x8888);
            CHECK(!openKind(m, object, 3, 1, 0, 7, &result) && result == 0x8888);
            // cache storage 0 is always there; another isn't until the game makes it, or its folder is there from an earlier start.
            // (While no request of the applet manager's was seen, any is)
            forget();
            openKind(m, object, 1, 5, 3, 0, &result);
            CHECK(!result && sd_count == 2 && cardAsked(0, 2, SAVES "/cache") && cardAsked(1, 2, SAVES "/cache/0003"));
            forget();
            am_handle = 0x99;
            openKind(m, object, 1, 5, 0, 0, &result);
            CHECK(!result && sd_count == 2 && cardAsked(0, 2, SAVES "/cache") && cardAsked(1, 2, SAVES "/cache/0000"));
            openKind(m, object, 4, 5, 0x1a2, 0, &result);
            CHECK(result == 0x7D402 && sd_count == 3 && cardAsked(2, 7, SAVES "/cache/01a2"));
            sd_name_there = 0;
            openKind(m, object, 4, 5, 0x1a2, 0, &result);
            CHECK(!result && sd_count == 6 && cardAsked(3, 7, SAVES "/cache/01a2") && cardAsked(5, 2, SAVES "/cache/01a2"));
            // (many of them: the places of the users' saves are left)
            for (u16 k = 1; k < 40; k++) {
                sd_count = 0;
                openKind(m, object, 1, 5, k, 0, &result);
                CHECK(result == (k < CACHE_MOST - 1 ? 0u : 0x7D402u));
            }
            sd_count = 0;
            openKind(m, object, 1, 1, 0, 7, &result);
            CHECK(!result && sd_count == 1 && cardAsked(0, 2, SAVES "/00000000000000000000000000000007"));
            openKind(m, object, 1, 3, 0, 0, &result);
            CHECK(!result && sd_count == 2 && cardAsked(1, 2, SAVES "/device"));
            openKind(m, object, 3, 4, 0, 0, &result);
            CHECK(!result);
            // a cache storage made (the bytes between its numbers aren't clear), on a session not known yet: the system's asked first
            forget();
            sd_name_there = 0x202;
            const struct {
                u16 index, pad[3];
                s64 size, journal;
            } make_it = {2, {0xEEEE, 0xEEEE, 0xEEEE}, 0x1234000, 0x56000};
            u32 before = oe_saves;
            am_cache_says = 0x1015, am_cache_needs = 0;  // (another service's refusal)
            CHECK(askAm(m, object, 27, &make_it, sizeof make_it, &one, &two) == 0x1015 && !sd_count && !cache_made[0].used);
            am_cache_says = 0;  // (the title has one: the system's answer. The game's own is there from then on, known or not)
            CHECK(askAm(m, object, 27, &make_it, sizeof make_it, &one, &two) == 0 && one == 0x100000 && oe_saves == before + 2 && !sd_count);
            am_handle = 0x99;
            openKind(m, object, 1, 5, 2, 0, &result);
            CHECK(!result && sd_count == 2 && cardAsked(1, 2, SAVES "/cache/0002"));
            for (int k = 0; k < 2; k++) {  // (2002-6069: the title declares none. Or done, with more room needed)
                forget();
                am_cache_says = k ? 0 : 0x2F6A02, am_cache_needs = k ? 0x40 : 0;
                CHECK(askAm(m, object, 27, &make_it, sizeof make_it, &one, &two) == 0 && (u32)one == 1 && two == 0);
                CHECK(sd_count == 2 && cardAsked(0, 2, SAVES "/cache") && cardAsked(1, 2, SAVES "/cache/0002"));
            }
            CHECK(oe_saves == before + 4);
            am_handle = 0x99;
            // (its size and its end, on a session not known: the size over a refusal of the file system's alone, the end never)
            CHECK(askFs(m, object, 34, 2, &one, &two) == 0x8888 && askFs(m, object, 33, 2, &one, &two) == 0x8888 && sd_count == 2);
            fsp_denies_device = 1;
            CHECK(askFs(m, object, 34, 2, &one, &two) == 0 && one == 0x1234000 && two == 0x56000);
            CHECK(askFs(m, object, 34, 3, &one, &two) == 0x7D402);  // (never made)
            sd_count = 0;
            CHECK(askFs(m, object, 33, 2, &one, &two) == 0x7D402 && !sd_count && cache_made[0].used);  // (the system's own refusal)
            fsp_denies_device = 0;
            at = openKind(m, object, 1, 5, 2, 0, &result);
            CHECK(!result && fsSession(H_FSP));
            // (on one known: here, and nothing sent)
            u32 fsp = fsp_requests;
            CHECK(askFs(m, object, 34, 2, &one, &two) == 0 && one == 0x1234000 && two == 0x56000);
            CHECK(askFs(m, object, 34, 3, &one, &two) == 0x7D402 && askFs(m, object, 34, 0xFFFF, &one, &two) == 0x7D402);
            sd_name_there = 0;
            CHECK(askFs(m, object, 34, 3, &one, &two) == 0 && one == 0x80000000ull && two == 0x80000000ull);  // (made in an earlier start)
            sd_count = 0;
            CHECK(askFs(m, object, 33, 2, &one, &two) == 0xE02 && !sd_count);  // (open)
            memset(save_slots, 0, sizeof save_slots);
            CHECK(askFs(m, object, 33, 2, &one, &two) == 0 && sd_count == 1 && cardAsked(0, 4, SAVES "/cache/0002"));
            sd_name_there = 0x202;
            CHECK(askFs(m, object, 33, 2, &one, &two) == 0x7D402 && fsp_requests == fsp);
            openKind(m, object, 1, 5, 2, 0, &result);  // (gone)
            CHECK(result == 0x7D402);
            // the first, told to be there and never opened: deleted all the same, and then not there until it is opened or made
            CHECK(askFs(m, object, 34, 0, &one, &two) == 0 && one == 0x80000000ull);
            sd_count = 0;
            CHECK(askFs(m, object, 33, 0, &one, &two) == 0 && sd_count == 1 && cardAsked(0, 4, SAVES "/cache/0000"));
            CHECK(askFs(m, object, 34, 0, &one, &two) == 0x7D402 && askFs(m, object, 33, 0, &one, &two) == 0x7D402);
            openKind(m, object, 1, 5, 0, 0, &result);
            CHECK(!result);
            memset(save_slots, 0, sizeof save_slots);
            // with nothing seen of the applet manager's, one never made is opened (above), and isn't said to be there before that
            am_handle = 0;
            CHECK(askFs(m, object, 34, 9, &one, &two) == 0x7D402 && askFs(m, object, 33, 9, &one, &two) == 0x7D402);
            sd_name_there = 0x3C02;  // (a card's own error is told as it is)
            CHECK(askFs(m, object, 33, 9, &one, &two) == 0x3C02);
            sd_name_there = 0x202;
            // while its folder is being deleted a storage isn't there
            cache_made[0].used = 1, cache_made[0].index = 6, cache_going = 6;
            CHECK(askFs(m, object, 34, 6, &one, &two) == 0x7D402);
            forget();
            fsSessionAdd(H_FSP);
            // one at a time, made and deleted again and again: its place is given back
            am_handle = H_OE, am_object = object;
            for (u16 k = 1; k < 40; k++) {
                struct {
                    u16 index, pad[3];
                    s64 size, journal;
                } next = {k, {0}, 0x1000, 0x1000};
                sd_name_there = 0x202;
                CHECK(askAm(m, object, 27, &next, sizeof next, &one, &two) == 0 && (u32)one == 1);
                openKind(m, object, 1, 5, k, 0, &result);
                CHECK(!result);
                memset(save_slots, 0, sizeof save_slots);
                sd_name_there = 0, sd_count = 0;
                CHECK(askFs(m, object, 33, k, &one, &two) == 0);
            }
            CHECK(save_user_count == 1);
            // the card refuses the folder: the game is told there is no room, and has no storage
            sd_name_there = 0x202, sd_folder_there = 0x3C02, sd_count = 0;
            CHECK(askAm(m, object, 27, &make_it, sizeof make_it, &one, &two) == 0x3C02 && !cache_made[0].used);
            openKind(m, object, 1, 5, 2, 0, &result);
            CHECK(result == 0x7D402);
            sd_folder_there = 0x402;
            // how large the user's save is, may be, and is made; and the console's, apart
            const struct {
                u8 type, pad[7];
                u64 user[2];
            } mine = {1, {0xEE, 0xEE, 0xEE, 0, 0, 0, 0}, {0, 7}}, nobody = {1, {0}, {0, 0}}, device = {3, {0}, {0, 0}}, wrong = {3, {0}, {0, 7}};
            struct {
                u8 type, pad[7];
                u64 user[2];
                s64 size, journal;
            } grow = {1, {0xEE}, {0, 7}, 0x90000000ll, 0x100000};
            am_handle = am_object = 0;
            before = oe_saves;
            CHECK(askAm(m, object, 28, NULL, 0, &one, &two) == 0 && one == 0x100000 && oe_saves == before + 1);  // (not known yet: the title's)
            CHECK(askAm(m, object, 26, &mine, sizeof mine, &one, &two) == 0 && one == 0x40000000 && two == 0x40000000);
            CHECK(askAm(m, object, 28, NULL, 0, &one, &two) == 0 && one == 0x100000000ull && two == 0x100000000ull);
            CHECK(askAm(m, object, 25, &grow, sizeof grow, &one, &two) == 0 && one == 0);
            CHECK(askAm(m, object, 26, &mine, sizeof mine, &one, &two) == 0 && one == 0x90000000 && two == 0x40000000);
            CHECK(askAm(m, object, 26, &device, sizeof device, &one, &two) == 0 && one == 0x40000000 && two == 0x40000000);
            grow.type = 3, grow.user[1] = 0, grow.size = 0x123400000ll;
            CHECK(askAm(m, object, 25, &grow, sizeof grow, &one, &two) == 0 && one == 0);
            CHECK(askAm(m, object, 26, &device, sizeof device, &one, &two) == 0 && one == 0x123400000ull);
            CHECK(askAm(m, object, 26, &mine, sizeof mine, &one, &two) == 0 && one == 0x90000000);
            CHECK(askAm(m, object, 35, NULL, 0, &one, &two) == 0 && one == 0x123400000ull && two == 0x100000000ull);
            CHECK(askAm(m, object, 28, NULL, 0, &one, &two) == 0 && one == 0x100000000ull);
            sd_count = 0, am_cache_says = 0x2F6A02;  // (a cache storage made on the session known: nothing sent)
            CHECK(askAm(m, object, 27, &make_it, sizeof make_it, &one, &two) == 0 && (u32)one == 1 && two == 0 && sd_count == 2);
            CHECK(oe_saves == before + 1);
            CHECK(askAm(m, object, 26, &nobody, sizeof nobody, &one, &two) == 0 && one == 0x100000);
            CHECK(askAm(m, object, 26, &wrong, sizeof wrong, &one, &two) == 0 && one == 0x100000);
            CHECK(askAm(m, object, 26, &grow, sizeof grow, &one, &two) == 0 && one == 0x100000);  // (more than it brings: another request)
            CHECK(oe_saves == before + 4);
            if (object) {  // (the first of a run, on the object the logo's part saw given)
                forget();
                logo_session = H_OE, logo_functions = object, logo_done = 1;
                CHECK(askAm(m, object, 28, NULL, 0, &one, &two) == 0 && one == 0x100000000ull && oe_saves == before + 4);
                logo_session = logo_functions = 0, logo_done = 0;
            }
            // the sessions closed: no longer known
            am_handle = H_OE, am_object = object;
            fsSessionAdd(H_FSP);
            closeHandle(H_OE), closeHandle(H_FSP);
            CHECK(!am_handle && !fsSession(H_FSP));
        }
    sd_kept = 0, sd_folder_there = sd_name_there = 0, am_cache_says = 0, am_cache_needs = 0;
    forget();
    save_state = had;
    standinSaves.dir[0] = 0;
}

static u32 usedStorages(void) {
    u32 n = 0;
    for (u32 k = 0; k < AOC_STORAGES; k++) n += aoc_storages[k].used;
    return n;
}

/// The startup logo: its end asked for a second after the first frame, or after ten with none, or by the game alone.
static void testLogo(int frame, int game_first) {
    printf("the startup logo: %s, %s\n", frame ? "frames seen" : "no frame seen", game_first ? "the game ends it first" : "the game ends it later");
    u8* m = tls_image;
    CmifResponse res;
    logo_session = logo_proxy = logo_functions = 0, logo_since = logo_frame = 0, logo_done = logo_mine = 0, oe_ends = 0;
    CHECK(getService(m, "appletOE") == H_OE && logo_session == H_OE);
    make(m, 3, 0, NULL, 0, NULL, 0, 0);
    CHECK(send(m, H_OE) == 0 && logo_proxy == 4);
    make(m, 4, 1, NULL, 0, NULL, 0, 0);  // (another of the proxy's objects)
    CHECK(send(m, H_OE) == 0 && !logo_functions);
    make(m, 4, 20, NULL, 0, NULL, 0, 0);
    CHECK(send(m, H_OE) == 0 && logo_functions == 5);
    if (game_first) {
        make(m, 5, 40, NULL, 0, NULL, 0, 0);
        CHECK(send(m, H_OE) == 0 && answered(m, 1, 4, &res) == 0 && oe_ends == 1);
    }
    test_tick += 5000;
    if (frame) {
        static u8 parcel[0x40];
        const s32 queue[3] = {1, 7, 0};
        make(m, 0, 3, queue, sizeof queue, parcel, sizeof parcel, 0);  // (the display's binder: a frame queued)
        CHECK(send(m, H_FSP) == 0);
        test_tick += 900;
        make(m, 5, 141, NULL, 0, NULL, 0, 0);
        CHECK(send(m, H_OE) == 0 && oe_ends == (u32)game_first);
        test_tick += 200;
    } else {
        make(m, 5, 141, NULL, 0, NULL, 0, 0);
        CHECK(send(m, H_OE) == 0 && oe_ends == (u32)game_first);
        test_tick += 5100;
    }
    // (any request of the SDK's: its answer is still what its service said)
    make(m, 0, 18, NULL, 0, NULL, 0, 0);
    CHECK(send(m, H_FSP) == 0 && answered(m, 0, 0, &res) == 0x8888 && oe_ends == 1);
    if (!game_first) {
        make(m, 5, 40, NULL, 0, NULL, 0, 0);
        CHECK(send(m, H_OE) == 0 && answered(m, 1, 4, &res) == 0 && oe_ends == 1);
    }
}

/// The same with no applet session seen (a Switch game's): the SDK's function, once its applet manager is there.
static void testLogoBySdk(void) {
    printf("the startup logo: ended through the SDK\n");
    u8* m = tls_image;
    CmifResponse res;
    logo_session = logo_proxy = logo_functions = 0, logo_since = logo_frame = 0, logo_done = logo_mine = 0;
    logo_start = test_tick;
    static const int at[] = {5900, 200, 500, 600, 5000};     // (each step's wait)
    static const u32 ends[] = {0, 0, 0, 1, 1};               // (the manager comes after the second)
    for (int k = 0; k < 5; k++) {
        test_tick += (u64)at[k];
        if (k == 2) am_functions = &am_functions;
        make(m, 0, 18, NULL, 0, NULL, 0, 0);
        CHECK(send(m, H_FSP) == 0 && answered(m, 0, 0, &res) == 0x8888 && sdk_ends == ends[k]);
    }
    logo_start = 0;
}

/// The language the game is told: `had` its languages, `asked` one chosen by the user, `says` the system's answer.
static void askLanguage(u32 had, const char* asked, const char* says, u32 object, const char* told) {
    for (int buffer = 0; buffer < 2; buffer++) {
        u8* m = buffer ? user_buffer : tls_image;
        standinLanguage.supported = had;
        for (u32 k = 0; k < 8; k++) standinLanguage.asked[k] = k < strlen(asked) ? asked[k] : 0;
        memset(oe_language, 0, 8), memcpy(oe_language, says, strlen(says));
        make(m, object, 21, NULL, 0, NULL, 0, 0);
        CmifResponse res;
        CHECK(send(m, H_OE) == 0 && answered(m, 1, 8, &res) == oe_language_says);
        if (oe_language_says) continue;
        char want[8] = {0};
        memcpy(want, told, strlen(told));
        if (memcmp(res.data, want, 8)) printf("FAIL: languages %x, \"%s\" chosen, the system says %s: told %.8s, not %s\n", had, asked, says, (char*)res.data, told), failures++;
    }
}
static void testLanguage(void) {
    printf("the game's language\n");
    enum { US = 1, GB = 2, JA = 4, FR = 8, ES419 = 32, ES = 64 };
    logo_session = H_OE, logo_functions = 5, logo_done = 1;
    askLanguage(GB, "", "en-US", 5, "en-GB");             // (the report's: British English alone)
    askLanguage(GB | JA, "", "en-US", 5, "en-GB");
    askLanguage(US | GB, "", "en-US", 5, "en-US");        // (it has it: as it came)
    askLanguage(ES, "", "es-419", 5, "es");
    askLanguage(JA, "", "es-419", 5, "ja");
    askLanguage(0, "", "en-US", 5, "en-US");              // (not known: as it came)
    askLanguage(GB, "", "xx-YY", 5, "xx-YY");             // (a language not known here)
    askLanguage(0, "zh-Hant", "en-US", 5, "zh-Hant");     // (the game's own option: as it is)
    askLanguage(ES419, "es", "en-US", 5, "es-419");       // (Settings': the nearest)
    askLanguage(GB, "", "en-US", 5, "en-GB");
    oe_language_says = 0x2222;                            // (refused: as it came)
    askLanguage(GB, "", "en-US", 5, "");
    oe_language_says = 0;
    // another object's command 21, and the game's before its functions are known: not looked at
    u8* m = tls_image;
    make(m, 4, 21, NULL, 0, NULL, 0, 0);
    CHECK(!languageAsked(m, H_OE) && !languageAsked(m, H_FSP));
    make(m, 5, 21, NULL, 0, NULL, 0, 0);
    CHECK(languageAsked(m, H_OE) && !languageAsked(m, H_FSP));
    make(m, 5, 22, NULL, 0, NULL, 0, 0);
    CHECK(!languageAsked(m, H_OE));
    make(m, 5, 21, NULL, 0, NULL, 0, 0);
    logo_functions = 0;
    CHECK(!languageAsked(m, H_OE));
    logo_session = 0, logo_done = 0;
    standinLanguage.supported = 0, standinLanguage.asked[0] = 0;
}

// ---- the prepared game's RomFS (romfs.inc): its AES and its LZ4, as the module runs them ------------
static void rom_test(void) {
    // FIPS-197's example (appendix C.1): AES-128
    u8 key[16], plain[16], round[176];
    for (int k = 0; k < 16; k++) key[k] = (u8)k, plain[k] = (u8)(k * 0x11);
    static const u8 want[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    romKeyExpand(key, round);
    RomV rk[11];
    for (int r = 0; r < 11; r++) rk[r] = romLoad(round + 16 * r);
    u8 got[16];
    romStore(got, romEncrypt(rk, romLoad(plain)));
    CHECK(!memcmp(got, want, 16));
    // AES-CTR: a stretch decrypted at once, or from a place inside a block, gives the same bytes
    memcpy(rom_round[1], round, 176);
    static const u8 upper[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    static u8 whole[1000], part[1000];
    for (int k = 0; k < 1000; k++) whole[k] = part[k] = (u8)(k * 13);
    romCtr(1, upper, 0x4000, whole, 1000);
    romCtr(1, upper, 0x4000, part, 7);
    romCtr(1, upper, 0x4007, part + 7, 500);
    romCtr(1, upper, 0x4000 + 507, part + 507, 493);
    CHECK(!memcmp(whole, part, 1000));
    romCtr(1, upper, 0x4000, whole, 1000);  // (twice: the bytes as they were)
    int same = 1;
    for (int k = 0; k < 1000; k++) same &= whole[k] == (u8)(k * 13);
    CHECK(same);
    // LZ4: literals, then a match that overlaps itself, then the last literals
    static const u8 block[] = {0x34, 'a', 'b', 'c', 0x03, 0x00, 0x50, 'x', 'y', 'z', 'w', '!'};
    u8 out[32];
    CHECK(romLz4(block, sizeof block, out, 16) == 16 && !memcmp(out, "abcabcabcabxyzw!", 16));
    CHECK(romLz4(block, sizeof block, out, 10) == -1);  // (more than the room it's given)
    // the storages of a domain go with its session; a storage given as a session of its own stays; another handle closed
    // changes nothing
    rom_state = 1;
    const int a = romStorageNew(0x1234), b = romStorageNew(0x1234), c = romStorageNew(0);
    CHECK(a >= 0 && b >= 0 && c >= 0 && a != b && b != c);
    romSessionDrop(0x9999);
    CHECK(rom_storage_used[a] && rom_storage_used[b] && rom_storage_used[c]);
    romSessionDrop(0x1234);
    CHECK(!rom_storage_used[a] && !rom_storage_used[b] && rom_storage_used[c]);
    romStorageFree((u32)c);
    int all = 0;  // (and every place can be taken again)
    while (romStorageNew(0x77) >= 0) all++;
    CHECK(all == ROM_STORAGES);
    romSessionDrop(0x77);
    CHECK(romStorageNew(0) == 0);
    romStorageFree(0);
    rom_state = 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    rom_test();
    for (u32 k = 0; k < DLC_SIZE; k++) dlc[k] = (u8)(k * 7 + (k >> 8));
    // what the menu writes into the module
    static const char dir[] = "/nx2-flow/games/Some Game/aoc";
    memcpy((char*)standinAoc.dir, dir, sizeof dir);
    standinAoc.title = 0x0100123000010000ull;
    standinAoc.count = 1;
    standinAoc.indexes[0] = 1;

    // with no list, nothing is the module's
    u8* m = tls_image;
    CHECK(!aoc_state);
    u32 r = 0;
    make(m, 0, 2, NULL, 0, NULL, 0, 0);
    CHECK(!aocTry(m, 0x100, H_AOC, 0, &r));

    aocOpen();
    CHECK(aoc_state == 1 && save_sd == H_SD && aoc_count == 1);
    CHECK(aoc_donor_base == 0x0400abc000021000ull && aoc_base == 0x0100123000011000ull);

    // the SDK gets aoc:u from sm (CMIF), and its requests are answered
    const u32 aoc = getService(m, "aoc:u");
    CHECK(aoc == H_AOC && aocSessionFind(H_AOC, &r) >= 0);
    testManager(m, aoc, 0, "with no domain, in the thread's buffer");
    testManager(user_buffer, aoc, 0, "with no domain, in a buffer of the SDK's");

    // fsp-srv: the add-on's storage (no domain), then by the title's base
    u32 result;
    const u32 storage = openData(m, 0, 0x0100123000011001ull, &result);
    CHECK(!result && AOC_HANDLE(storage));
    CHECK(!strcmp(opened_path, "/nx2-flow/games/Some Game/aoc/0100123000011001/romfs.bin"));
    testStorage(m, storage, 0, "as a session, in the thread's buffer");
    testStorage(user_buffer, storage, 0, "as a session, in a buffer of the SDK's");
    const u32 by_title = openData(m, 0, 0x0400abc000021001ull, &result);
    CHECK(!result && AOC_HANDLE(by_title) && by_title != storage);
    CHECK(usedStorages() == 2);
    closeHandle(storage), closeHandle(by_title);
    CHECK(usedStorages() == 0);
    // (the file is opened once)
    opened_path[0] = 0;
    const u32 again = openData(m, 0, 0x0100123000011001ull, &result);
    CHECK(!result && AOC_HANDLE(again) && !opened_path[0]);
    closeHandle(again);

    // others are fsp-srv's: the system's data, another index, another game's
    const u32 fsp_before = fsp_requests;
    openData(m, 0, 0x0100000000000806ull, &result);
    CHECK(result == 0x8888);
    openData(m, 0, 0x0100123000011002ull, &result);
    CHECK(result == 0x8888);
    openData(m, 0, 0x0100123000012001ull, &result);
    CHECK(result == 0x8888);
    openData(m, 5, 0x0100000000000806ull, &result);
    CHECK(result == 0x8888);
    CHECK(fsp_requests == fsp_before + 4);

    // fsp-srv as a domain (the SDK's own fsp-srv object is 5): the storage is an object of the module's
    const u32 object = openData(m, 5, 0x0100123000011001ull, &result);
    CHECK(!result && AOC_OBJECT(object));
    testStorage(m, H_FSP, object, "in a domain");
    testStorage(user_buffer, H_FSP, object, "in a domain, in a buffer of the SDK's");
    cmifMakeCloseRequest(m, object);
    CHECK(send(m, H_FSP) == 0 && usedStorages() == 0);
    CHECK(fsp_requests == fsp_before + 4);

    // aoc:u made a domain (its manager is object 7), copied, and closed
    cmifMakeControlRequest(m, 0, 0);  // ConvertCurrentObjectToDomain
    CHECK(send(m, aoc) == 0 && aocSessionFind(H_AOC, &r) >= 0 && r == 7);
    testManager(m, aoc, 7, "as a domain");
    const u32 before = aoc_requests;
    u64 pid = 0;
    make(m, 8, 2, &pid, 8, NULL, 0, 1);  // (another object of that domain: the service's)
    CmifResponse res;
    CHECK(send(m, aoc) == 0 && answered(m, 1, 0, &res) == 0x7777 && aoc_requests == before + 1);
    cmifMakeControlRequest(m, 2, 0);  // CloneCurrentObject
    CHECK(send(m, aoc) == 0 && aocSessionFind(H_AOC_COPY, &r) >= 0 && r == 7);
    testManager(m, H_AOC_COPY, 7, "as a copy of the domain");
    closeHandle(H_AOC_COPY);
    CHECK(aocSessionFind(H_AOC_COPY, &r) < 0);
    closeHandle(aoc);
    CHECK(aocSessionFind(H_AOC, &r) < 0);
    make(m, 7, 2, &pid, 8, NULL, 0, 1);  // (closed: a later session of the same number isn't the module's)
    CHECK(send(m, aoc) == 0 && answered(m, 1, 0, &res) == 0x7777);

    // sm in its shorter form (TIPC, as newer SDKs ask it): the session is seen too
    memset(m, 0, 0x100);
    put32(m, 17), put32(m + 4, 2);
    memcpy(m + 8, "aoc:u\0\0\0", 8);
    {
        u64 rr[8] = {H_SM_GAME};
        standinSvc(rr, 0x21);
    }
    CHECK(aocSessionFind(H_AOC, &r) >= 0 && r == 0);

    testDevice();
    testThumbnail();
    testLanguage();
    testStorages();

    testLogo(1, 0), testLogo(0, 0), testLogo(1, 1), testLogo(0, 1);
    testLogoBySdk();

    printf(failures ? "aoc test: %d FAILED\n" : "aoc test: PASS\n", failures);
    return failures != 0;
}
