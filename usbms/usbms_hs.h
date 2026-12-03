/* SPDX-License-Identifier: GPL-2.0-only
 * (nx2 fork, experimental) usbms's usb:hs transport (usbms_hs.c). Internal. */
#pragma once

#include <switch.h>
#include "usbms.h"

#define HS_PAGE 0x1000u
#define HS_MAX_URB 4u
#define HS_CBW_LEN 31u
#define HS_CSW_LEN 13u

typedef struct {
    u32 id;
    u16 vid, pid;
    u8 speed;
    u8 in_addr, out_addr;
    u16 in_mps, out_mps;
} HsDrive;

void hs_set_log(UsbmsLog log);
void hs_logf(const char* format, ...) __attribute__((format(printf, 1, 2)));

/* The session and its client object; waits up to wait_ms for a drive. */
int hs_open(UsbmsOpenService open_service, u32 wait_ms);
/* Takes the offered drive's interface; the IN buffer holds in_data bytes of
 * data then a page for the CSW. */
int hs_attach(u32 in_data, HsDrive* drive);
/* Sends size bytes (at most a page) on the OUT endpoint. */
int hs_send(const void* data, u32 size);
/* Receives urbs URBs of urb_size bytes into the IN buffer from offset 0;
 * *got is the bytes moved. The data stays in hs_in_data(). */
int hs_receive(u32 urb_size, u32 urbs, u32* got);
/* Receives the 13-byte CSW into csw. */
int hs_receive_csw(u8* csw);
const u8* hs_in_data(void);
void hs_detach(void);
void hs_close(void);
