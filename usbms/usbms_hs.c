/* SPDX-License-Identifier: GPL-2.0-only
 * (nx2 fork, experimental) usb:hs on Switch 2, for one USB mass-storage
 * drive. The service's shape on this system, as documented by USB Tool for
 * Switch 2 (github.com/ignotusbucius/usbtool-ns2), whose notes this follows;
 * the code here is written anew:
 *
 *   control  ConvertCurrentObjectToDomain on our own session
 *   root  0  OpenClientSession: in raw 0x28 = a 0x20-byte interface filter
 *            then a u64 0; copy of CUR_PROCESS_HANDLE; out: a client object
 *   client 0 GetStateChangeEvent (a handle): fires when an interface is
 *            offered to the client or released
 *   client 1 QueryAvailableInterface: out pointer buffer, 0x128-byte
 *            profile (+0 id, +0x18 device descriptor, +0x2a interface
 *            descriptor, +0x33 speed, +0x36 30 x {present, endpoint
 *            descriptor})
 *   client 2 AcquireInterface(u32 id): out an interface object
 *   iface  4 OpenEndpoint({u8 address, 3 pad, u32 max URBs}): an endpoint
 *   ep     0 BindBuffer({u32 data size, u32 report size, u64 data}) with a
 *            copy of a transfer memory over the report page. Once per
 *            endpoint object: never bound twice.
 *   ep     1 the completion event (a handle)
 *   ep     2 BatchBufferAsync({u32 offset, u32 0}, in pointer: u32 size per
 *            URB): URBs laid one after the other from offset; out u32 id
 *   ep     3 Cancel(u32 id)
 *
 * Each finished URB leaves a 0x18-byte report in the ring on the report
 * page: +0 a non-zero id (written last), +4 the result, +8 the URB's
 * buffer address, +0x10 the bytes moved. The reader zeroes +0 to free the
 * slot. Only the filter for SCSI bulk-only mass storage (class 8, subclass
 * 6, protocol 0x50) is ever sent, so no other device (a controller, a
 * keyboard) can be taken.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "usbms_hs.h"

#define PROFILE_SIZE 0x128
#define REPORT_SLOT 0x18
#define WAIT_STATE_NS 2000000000ull
/* (5 s: HEN reopens a drive that stopped answering and reads once more,
 * all within the 15 s FS waits for one read) */
#define WAIT_XFER_NS 5000000000ull
#define WAIT_CANCEL_NS 2000000000ull

typedef struct {
    u8 present, pad;
    u16 value;
} Filter16;
typedef struct {
    u8 present, value;
} Filter8;
typedef struct {
    Filter16 vid, pid, bcd_min, bcd_max;
    Filter8 dev_class, dev_subclass, dev_protocol;
    Filter8 if_class, if_subclass, if_protocol;
    u8 tail[4];
    u64 arg;
} OpenClientIn;
_Static_assert(sizeof(OpenClientIn) == 0x28, "usb:hs filter");

typedef struct {
    Service s;
    u8 addr;
    u8* data;
    u32 data_size;
    u8* ring;
    TransferMemory tm;
    bool tm_made, bound;
    Handle event;
    bool outstanding;
    u32 xfer_id;
} Endpoint;

static UsbmsLog g_log;
static Service g_root, g_client, g_iface;
static Handle g_state = INVALID_HANDLE;
static bool g_open, g_open_tried, g_attached, g_broken;
static Endpoint g_in, g_out;
static u8 g_profile[PROFILE_SIZE] __attribute__((aligned(16)));

void hs_set_log(UsbmsLog log) { g_log = log; }

void hs_logf(const char* format, ...) {
    if (!g_log) return;
    char line[256];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_log(line);
}

static u16 rd16(const u8* p) { u16 v; memcpy(&v, p, 2); return v; }
static u32 rd32(const u8* p) { u32 v; memcpy(&v, p, 4); return v; }
static u64 rd64(const u8* p) { u64 v; memcpy(&v, p, 8); return v; }

/* The one handle a reply carried (copy or move), read from the IPC buffer
 * right after the dispatch. */
static Handle reply_handle(void) {
    HipcResponse r = hipcParseResponse(armGetTls());
    if (r.num_copy_handles + r.num_move_handles != 1) return INVALID_HANDLE;
    return r.num_copy_handles ? r.copy_handles[0] : r.move_handles[0];
}

static bool is_object(Service* s) {
    return serviceIsDomainSubservice(s) && s->session == g_root.session;
}

int hs_open(UsbmsOpenService open_service, u32 wait_ms) {
    if (g_open) return 0;
    if (g_open_tried || !open_service) return -1;
    g_open_tried = true;
    Result rc = open_service(&g_root);
    hs_logf("usb:hs open rc=0x%x", rc);
    if (R_FAILED(rc)) return -1;
    rc = serviceConvertToDomain(&g_root);
    if (R_FAILED(rc) || !g_root.object_id) {
        hs_logf("usb:hs domain rc=0x%x", rc);
        serviceClose(&g_root);
        return -1;
    }
    OpenClientIn in = {0};
    in.if_class.present = 1, in.if_class.value = 0x08;
    in.if_subclass.present = 1, in.if_subclass.value = 0x06;
    in.if_protocol.present = 1, in.if_protocol.value = 0x50;
    rc = serviceDispatchIn(&g_root, 0, in, .in_num_handles = 1,
                           .in_handles = {CUR_PROCESS_HANDLE},
                           .out_num_objects = 1, .out_objects = &g_client);
    if (R_FAILED(rc) || !is_object(&g_client)) {
        hs_logf("usb:hs client rc=0x%x", rc);
        serviceClose(&g_root);
        return -1;
    }
    rc = serviceDispatch(&g_client, 0);
    if (R_SUCCEEDED(rc)) g_state = reply_handle();
    hs_logf("usb:hs state event rc=0x%x handle=0x%x", rc, g_state);
    if (g_state != INVALID_HANDLE) {
        u64 wait = (u64)wait_ms * 1000000ull;
        if (wait < WAIT_STATE_NS) wait = WAIT_STATE_NS;
        if (R_SUCCEEDED(svcWaitSynchronizationSingle(g_state, wait)))
            svcResetSignal(g_state);
    }
    g_open = true;
    return 0;
}

/* Picks the one bulk IN and one bulk OUT endpoint of the offered interface. */
static bool parse_profile(HsDrive* d) {
    const u8* p = g_profile;
    memset(d, 0, sizeof(*d));
    d->id = rd32(p);
    d->vid = rd16(p + 0x18 + 8);
    d->pid = rd16(p + 0x18 + 10);
    d->speed = p[0x33];
    const u8* itf = p + 0x2a;
    if (itf[5] != 0x08 || itf[6] != 0x06 || itf[7] != 0x50) return false;
    for (int i = 0; i < 30; i++) {
        const u8* e = p + 0x36 + 8 * i;
        if (!e[0] || e[2] != 5 || (e[4] & 3) != 2) continue;  /* bulk */
        if (e[3] & 0x80) {
            if (!d->in_addr) d->in_addr = e[3], d->in_mps = rd16(e + 5);
        } else if (!d->out_addr) {
            d->out_addr = e[3], d->out_mps = rd16(e + 5);
        }
    }
    return d->id && d->in_addr && d->out_addr;
}

static int ep_setup(Endpoint* e, u8 addr, u32 data_size, u32 align) {
    memset(e, 0, sizeof(*e));
    e->event = INVALID_HANDLE;
    e->addr = addr;
    struct { u8 addr, pad[3]; u32 max_urb; } in = {addr, {0}, HS_MAX_URB};
    Result rc = serviceDispatchIn(&g_iface, 4, in, .out_num_objects = 1,
                                  .out_objects = &e->s);
    if (R_FAILED(rc) || !is_object(&e->s)) {
        hs_logf("usb:hs open endpoint 0x%02x rc=0x%x", addr, rc);
        return -1;
    }
    e->data_size = data_size;
    e->data = aligned_alloc(align, data_size);
    e->ring = aligned_alloc(HS_PAGE, HS_PAGE);
    if (!e->data || !e->ring) return -1;
    memset(e->data, 0, data_size);
    memset(e->ring, 0, HS_PAGE);
    rc = tmemCreateFromMemory(&e->tm, e->ring, HS_PAGE, Perm_Rw);
    if (R_FAILED(rc)) return -1;
    e->tm_made = true;
    struct { u32 data_size, report_size; u64 data; } bind = {
        data_size, HS_PAGE, (u64)(uintptr_t)e->data};
    /* Never retried, even after a failure: a second bind of one endpoint
     * object is not something the service survives. */
    rc = serviceDispatchIn(&e->s, 0, bind, .in_num_handles = 1,
                           .in_handles = {e->tm.handle});
    hs_logf("usb:hs bind 0x%02x size 0x%x rc=0x%x", addr, data_size, rc);
    if (R_FAILED(rc)) {
        g_broken = true;
        return -1;
    }
    e->bound = true;
    rc = serviceDispatch(&e->s, 1);
    if (R_SUCCEEDED(rc)) e->event = reply_handle();
    return e->event != INVALID_HANDLE ? 0 : -1;
}

/* Reads every filled report slot; returns how many, with their totals. */
static int reap(Endpoint* e, u32* bad, u64* moved) {
    volatile u8* ring = e->ring;
    int found = 0;
    for (u32 i = 0; i < HS_MAX_URB; i++) {
        volatile u32* word = (volatile u32*)(ring + i * REPORT_SLOT);
        if (!*word) continue;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        u8 raw[REPORT_SLOT];
        for (u32 k = 0; k < REPORT_SLOT; k++) raw[k] = ring[i * REPORT_SLOT + k];
        if (rd32(raw + 4)) *bad = rd32(raw + 4);
        *moved += rd64(raw + 0x10);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        *word = 0;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        found++;
    }
    return found;
}

/* urbs URBs of size bytes each from offset; waits for all of their reports. */
static int transfer(Endpoint* e, u32 offset, u32 size, u32 urbs, u32* got) {
    *got = 0;
    if (!g_attached || g_broken || !e->bound || e->outstanding || !urbs ||
        urbs > HS_MAX_URB || offset + size * urbs > e->data_size)
        return -1;
    u32 bad = 0;
    u64 moved = 0;
    if (reap(e, &bad, &moved)) {
        hs_logf("usb:hs a stale report on 0x%02x", e->addr);
        g_broken = true;
        return -1;
    }
    if (e == &g_in) armDCacheFlush(e->data + offset, size * urbs);
    else armDCacheFlush(e->data + offset, size);
    svcResetSignal(e->event);
    u32 sizes[HS_MAX_URB];
    for (u32 i = 0; i < urbs; i++) sizes[i] = size;
    struct { u32 offset, zero; } in = {offset, 0};
    u32 id = 0;
    Result rc = serviceDispatchInOut(
        &e->s, 2, in, id,
        .buffer_attrs = {SfBufferAttr_In | SfBufferAttr_HipcPointer},
        .buffers = {{sizes, sizeof(u32) * urbs}});
    if (R_FAILED(rc)) {
        hs_logf("usb:hs batch 0x%02x %ux%u rc=0x%x", e->addr, urbs, size, rc);
        return -1;
    }
    e->outstanding = true;
    e->xfer_id = id;
    int reports = 0;
    while (reports < (int)urbs) {
        rc = svcWaitSynchronizationSingle(e->event, WAIT_XFER_NS);
        if (R_FAILED(rc)) {
            hs_logf("usb:hs 0x%02x: %d of %u URBs came back (wait 0x%x)",
                    e->addr, reports, urbs, rc);
            g_broken = true;   /* left outstanding: detach cancels it */
            return -1;
        }
        svcResetSignal(e->event);
        reports += reap(e, &bad, &moved);
    }
    e->outstanding = false;
    if (e == &g_in) armDCacheFlush(e->data + offset, size * urbs);
    if (reports != (int)urbs || bad || moved > (u64)size * urbs) {
        hs_logf("usb:hs 0x%02x: reports=%d result=0x%x moved=%llu", e->addr,
                reports, bad, (unsigned long long)moved);
        g_broken = true;
        return -1;
    }
    *got = (u32)moved;
    return 0;
}

int hs_attach(u32 in_data, HsDrive* drive) {
    if (!g_open || g_attached || g_broken) return -1;
    if (!in_data || in_data % HS_PAGE) return -1;
    memset(g_profile, 0, sizeof(g_profile));
    Result rc = serviceDispatch(
        &g_client, 1,
        .buffer_attrs = {SfBufferAttr_Out | SfBufferAttr_HipcPointer |
                         SfBufferAttr_FixedSize},
        .buffers = {{g_profile, sizeof(g_profile)}});
    if (R_FAILED(rc)) {
        hs_logf("usb:hs no drive (query rc=0x%x)", rc);
        return -1;
    }
    if (!parse_profile(drive)) {
        hs_logf("usb:hs the offered interface is not one bulk-only drive");
        return -1;
    }
    hs_logf("usb:hs drive id=%u vid=%04x pid=%04x speed=%u in=0x%02x/%u out=0x%02x/%u",
            drive->id, drive->vid, drive->pid, drive->speed, drive->in_addr,
            drive->in_mps, drive->out_addr, drive->out_mps);
    rc = serviceDispatchIn(&g_client, 2, drive->id, .out_num_objects = 1,
                           .out_objects = &g_iface);
    if (R_FAILED(rc) || !is_object(&g_iface)) {
        hs_logf("usb:hs acquire rc=0x%x", rc);
        return -1;
    }
    g_attached = true;
    /* The IN buffer is 64 KiB aligned so that no URB of up to 64 KiB at a
     * multiple of its size crosses a 64 KiB boundary. */
    if (ep_setup(&g_out, drive->out_addr, HS_PAGE, HS_PAGE) ||
        ep_setup(&g_in, drive->in_addr, in_data + HS_PAGE, 0x10000)) {
        hs_logf("usb:hs endpoint setup failed");
        hs_detach();
        return -1;
    }
    return 0;
}

int hs_send(const void* data, u32 size) {
    if (!size || size > HS_PAGE || !g_out.data) return -1;
    memcpy(g_out.data, data, size);
    u32 got = 0;
    return transfer(&g_out, 0, size, 1, &got) || got != size ? -1 : 0;
}

int hs_receive(u32 urb_size, u32 urbs, u32* got) {
    if (!g_in.data || (u64)urb_size * urbs + HS_PAGE > g_in.data_size) return -1;
    return transfer(&g_in, 0, urb_size, urbs, got);
}

int hs_receive_csw(u8* csw) {
    if (!g_in.data) return -1;
    const u32 at = g_in.data_size - HS_PAGE;
    u32 got = 0;
    if (transfer(&g_in, at, HS_CSW_LEN, 1, &got) || got != HS_CSW_LEN) return -1;
    memcpy(csw, g_in.data + at, HS_CSW_LEN);
    return 0;
}

const u8* hs_in_data(void) { return g_in.data; }

static void ep_release(Endpoint* e) {
    if (e->outstanding && serviceIsActive(&e->s)) {
        u32 id = e->xfer_id;
        if (R_SUCCEEDED(serviceDispatchIn(&e->s, 3, id)) &&
            R_SUCCEEDED(svcWaitSynchronizationSingle(e->event, WAIT_CANCEL_NS))) {
            u32 bad = 0;
            u64 moved = 0;
            if (reap(e, &bad, &moved)) e->outstanding = false;
        }
    }
    if (serviceIsActive(&e->s)) serviceClose(&e->s);
    if (e->tm_made) tmemClose(&e->tm);
    e->tm_made = false;
    if (e->event != INVALID_HANDLE) svcCloseHandle(e->event);
    e->event = INVALID_HANDLE;
    /* A transfer that may still be running keeps its buffers forever. */
    if (!e->outstanding) {
        free(e->data);
        free(e->ring);
    }
    e->data = e->ring = NULL;
    e->bound = false;
}

void hs_detach(void) {
    if (!g_attached) return;
    ep_release(&g_out);
    ep_release(&g_in);
    if (serviceIsActive(&g_iface)) serviceClose(&g_iface);
    g_attached = false;
}

void hs_close(void) {
    hs_detach();
    g_open_tried = false;  /* (an open that failed may be tried again after a close) */
    if (!g_open) return;
    if (g_state != INVALID_HANDLE) svcCloseHandle(g_state);
    g_state = INVALID_HANDLE;
    if (serviceIsActive(&g_client)) serviceClose(&g_client);
    serviceClose(&g_root);
    g_open = false;
    g_open_tried = false;  /* (closed after it worked: it may be opened again) */
}
