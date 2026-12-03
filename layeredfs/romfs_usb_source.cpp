// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) The resident's reader for a RomFS image on a USB
// drive: requests through the mailbox in FS's heap that HEN answers
// (usb_mailbox.hpp). It runs on an FS worker inside a Read of the game's
// RomFS storage, makes no IPC and calls nothing of FS's.
#include <stdint.h>

#include "usb_mailbox.hpp"

extern "C" {
// The mailbox's address in FS's heap; zero until HEN fills the slot.
extern uintptr_t layeredfsUsbMailbox __attribute__((visibility("hidden")));
}

namespace {

constexpr uint32_t UsbUnavailable = 0x2ee202;  // FS's "read failed" family
constexpr uint32_t UsbTimedOut = 0x2ee402;

inline void sleepNs(uint64_t ns) {
    register uint64_t x0 __asm__("x0") = ns;
    __asm__ volatile("svc #0xb" : "+r"(x0) : : "x1", "memory");
}

inline uint64_t ticks() {
    uint64_t value;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value));
    return value;
}

// The system counter runs at 19.2 MHz on Switch.
constexpr uint64_t TicksPerSecond = 19200000;
inline uint64_t nsToTicks(uint64_t ns) { return ns / 1000 * TicksPerSecond / 1000000; }

inline uint64_t load(const uint64_t* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
inline void store(uint64_t* p, uint64_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

void copy(uint8_t* to, const volatile uint8_t* from, uint64_t size) {
    for (uint64_t i = 0; i < size; i++) to[i] = from[i];
}

} // namespace

extern "C" uint32_t layeredfsReadUsbSource(uint64_t image_offset,
                                           void* destination, uint64_t size) {
    using namespace LayeredFs;
    auto* box = reinterpret_cast<UsbMailbox*>(layeredfsUsbMailbox);
    if (!box || load(&box->magic) != UsbMailboxMagic || load(&box->dead))
        return UsbUnavailable;
    auto* out = static_cast<uint8_t*>(destination);
    const auto* window =
        reinterpret_cast<const volatile uint8_t*>(box) + UsbMailboxSize;

    // The lock: one request at a time.
    const uint64_t lock_start = ticks();
    for (;;) {
        uint64_t free_value = 0;
        if (__atomic_compare_exchange_n(&box->lock, &free_value, 1, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            break;
        if (load(&box->dead)) return UsbUnavailable;
        if (ticks() - lock_start > nsToTicks(UsbLockTimeoutNs))
            return UsbTimedOut;
        sleepNs(UsbPollSleepNs);
    }

    uint32_t result = 0;
    uint64_t completed = 0;
    while (completed < size) {
        const uint64_t piece = size - completed < UsbWindowSize
                                   ? size - completed : UsbWindowSize;
        box->offset = image_offset + completed;
        box->size = piece;
        box->result = ~0ull;
        const uint64_t sequence = box->request + 1;
        store(&box->request, sequence);
        const uint64_t start = ticks();
        while (load(&box->done) != sequence) {
            if (ticks() - start > nsToTicks(UsbRequestTimeoutNs)) {
                // HEN may still write into the window: nothing reads it again.
                store(&box->dead, 1);
                __atomic_fetch_add(&box->timeouts, 1, __ATOMIC_RELAXED);
                return UsbTimedOut;  // the lock stays held: the mailbox is dead
            }
            sleepNs(UsbPollSleepNs);
        }
        if (load(&box->result)) {
            result = static_cast<uint32_t>(box->result);
            break;
        }
        copy(out + completed, window, piece);
        completed += piece;
    }
    __atomic_fetch_add(&box->reads, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&box->bytes, completed, __ATOMIC_RELAXED);
    store(&box->lock, 0);
    return result;
}
