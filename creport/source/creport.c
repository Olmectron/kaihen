/*
 * Copyright (c) ouncebrew
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

// kaiHEN's creport handles crashes in place of creport's own code. LayeredFS
// adds sdmc:/kaihen/bin/creport/rtld to creport's code as its rtld. Loader
// starts creport here, and creport's own main never runs. It:
//   1. reads the crashed process's ID from creport's launch arguments. Loader
//      maps a 0x9000-byte argument region right after this module's data and
//      BSS: u32 allocated size, u32 argument size, then the command line at
//      0x20, such as "216 1 1 1". The region's first bytes are recorded either
//      way
//   2. attaches to that process with creport's debug calls and records: the
//      debug events (the process, its threads, the exception), the crash's
//      details and error code, the dying message, every thread's name, PC, LR
//      and frame-pointer backtrace, the process's memory map, and the faulting
//      thread's registers, stack, IPC buffer and register-pointed memory
//   3. closes the debug handle; when the third argument starts with '1' and the
//      process is a game, takes a screenshot
//   4. sends what it recorded as crash-report.txt, with the screenshot, on a
//      report with creport's error code and ErrorInfo fields: invisible for
//      games, visible for other programs
//   5. when the fourth argument starts with '1', ends the crashed process
//      through pgl: a game after the report, other programs before it. Closing
//      the debug handle alone leaves the game hung. Errors the system handles
//      itself (leftToSystem) are left alone.
// The faulting thread comes first in the record.
// If the region has no ID, it records creport's memory map and files that
// instead: the crashed process then stays as it is until it's closed from HOME.
//
// Nothing here uses libnx's runtime: no heap, no mutexes, no TLS variables. IPC
// goes through libnx's inline CMIF helpers on handles this file opens and
// closes itself.
//
// erpt:c (23.0.1):
//   15  SubmitAttachment: in u32 flags (0x10000), name and data as In|MapAlias
//       buffers (the name's size counts its NUL); out the 0x14-byte attachment
//       ID
//   10  CreateReport: in u32 report type, u32 result, u32 flags (1);
//       In|MapAlias buffers: the 0x160-byte context, the context's string data,
//       the attachment IDs
// A context: u32 version (0), u32 field count, u32 category, then up to 20
// fields of 0x10 bytes from 0x10 (u32 field ID, u32 type, u32 offset into the
// data, u32 size for strings), the data pointer at 0x150, free and size at
// 0x158.
// ErrorCode is field 10 (type 4, a string) in category 1 (ErrorInfo); a bool
// (type 10) keeps its value in the offset.
// caps2:s 101 (23.0.1): in u32 0x20200, an Out|MapAlias buffer (0x46) for a
// JPEG of the screen; out u64 its size.
#include <switch/types.h>
#include <switch/result.h>
#include <switch/kernel/svc.h>
#include <switch/arm/thread_context.h>
#include <switch/sf/service.h>
#include <switch/sf/tipc.h>

// ---- relocation -------------------------------------------------------------

typedef struct {
    u64 offset, info;
    s64 addend;
} Rela;

// Applies the module's own relative relocations. Nothing else in this module
// relocates it: it is the rtld.
static void relocate(u8 *base, const u64 *dynamic) {
    const Rela *rela = 0;
    u64 rela_size = 0;
    const u64 *relr = 0;
    u64 relr_size = 0;
    for (const u64 *d = dynamic; d[0]; d += 2) {
        switch (d[0]) {
        case 7: rela = (const Rela *)(base + d[1]); break;  // DT_RELA
        case 8: rela_size = d[1]; break;                     // DT_RELASZ
        case 36: relr = (const u64 *)(base + d[1]); break;   // DT_RELR
        case 35: relr_size = d[1]; break;                    // DT_RELRSZ
        }
    }
    for (u64 i = 0; rela && i < rela_size / sizeof(Rela); i++)
        if ((u32)rela[i].info == 0x403)  // R_AARCH64_RELATIVE
            *(u64 *)(base + rela[i].offset) = (u64)base + rela[i].addend;
    u64 *where = 0;
    for (u64 i = 0; relr && i < relr_size / 8; i++) {
        const u64 entry = relr[i];
        if (!(entry & 1)) {
            where = (u64 *)(base + entry);
            *where++ += (u64)base;
        } else {
            for (u64 bits = entry >> 1, k = 0; bits; bits >>= 1, k++)
                if (bits & 1) where[k] += (u64)base;
            where += 63;
        }
    }
}

// ---- text -------------------------------------------------------------------

static char g_text[0x40000];
static u32 g_length;

static void put(const char *s) {
    while (*s && g_length < sizeof g_text) g_text[g_length++] = *s++;
}

static void hex(u64 value, int digits) {
    char out[17];
    for (int i = digits - 1; i >= 0; i--, value >>= 4)
        out[i] = "0123456789abcdef"[value & 15];
    out[digits] = 0;
    put(out);
}

// Hex with no leading zeros.
static void hexShort(u64 value) {
    int digits = 1;
    while (digits < 16 && value >> (4 * digits)) digits++;
    hex(value, digits);
}

static void dec(u64 value) {
    char out[21];
    int i = 20;
    out[i] = 0;
    do out[--i] = '0' + value % 10; while (value /= 10);
    put(out + i);
}

static bool isPrintable(u8 c) { return c >= 0x20 && c < 0x7f; }

static bool allZero(const u8 *p, u32 n) {
    for (u32 i = 0; i < n; i++)
        if (p[i]) return false;
    return true;
}

// One dump line: hex padded to 32 bytes, then the bytes as text.
static void row(const u8 *p, u32 n) {
    char text[33];
    for (u32 i = 0; i < 32; i++) {
        if (i < n) hex(p[i], 2);
        else put("  ");
    }
    for (u32 i = 0; i < n; i++) text[i] = isPrintable(p[i]) ? (char)p[i] : '.';
    text[n] = 0;
    put("  ");
    put(text);
}

// The length of the all-zero lines at p, or 0 if there are fewer than two.
static u32 zeroLines(const u8 *p, u32 n) {
    u32 run = 0;
    while (run + 32 <= n && allZero(p + run, 32)) run += 32;
    return run >= 64 ? run : 0;
}

static void zeroNote(u32 run) {
    put("(0x");
    hexShort(run);
    put(" zero bytes)");
}

// The caller indents the first line. Two or more zero lines in a row print as
// one.
static void bytes(const u8 *p, u32 n) {
    for (u32 i = 0; i < n;) {
        if (i) put("\n    ");
        const u32 run = zeroLines(p + i, n - i);
        if (run) {
            zeroNote(run);
            i += run;
        } else {
            row(p + i, n - i < 32 ? n - i : 32);
            i += 32;
        }
    }
    put("\n");
}

static void result(const char *what, Result rc) {
    put(what);
    put(" ");
    hex(rc, 8);
    put("\n");
}

// ---- creport's own memory and arguments -------------------------------------

#define MAX_REGIONS 96

static MemoryInfo g_regions[MAX_REGIONS];
static u32 g_region_count;

static void readOwnMap(void) {
    u64 address = 0;
    for (g_region_count = 0; g_region_count < MAX_REGIONS;) {
        MemoryInfo info = {0};
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&info, &page, address))) break;
        if (info.type) g_regions[g_region_count++] = info;
        const u64 next = info.addr + info.size;
        if (next <= address) break;
        address = next;
    }
}

static bool isDigit(char c) { return c >= '0' && c <= '9'; }

static bool g_terminate;   // the fourth argument starts with '1'
static bool g_screenshot;  // the third argument starts with '1'

// A launch command line: at least four space-separated words, the first one to
// twenty digits. Returns the first word's value, or 0.
static u64 parseArguments(const char *s, u32 n) {
    u32 words = 0, digits = 0;
    bool terminate = false, screenshot = false;
    u64 id = 0;
    bool in_word = false, first_numeric = true;
    for (u32 i = 0; i < n; i++) {
        const char c = s[i];
        if (c == ' ') {
            in_word = false;
            continue;
        }
        if (c == '"') continue;
        if (!in_word) {
            in_word = true;
            words++;
            if (words == 3) screenshot = c == '1';
            if (words == 4) terminate = c == '1';
        }
        if (words == 1) {
            if (!isDigit(c) || ++digits > 20) first_numeric = false;
            else id = id * 10 + (c - '0');
        }
    }
    if (words < 4 || !first_numeric || !digits) return 0;
    g_terminate = terminate;
    g_screenshot = screenshot;
    return id;
}

extern const u8 __bss_end__[];

// The crashed process's ID from the argument region after this module's BSS, or
// 0.
static u64 findCrashedProcess(u64 self_end) {
    const u64 region = ((u64)__bss_end__ + 0xfff) & ~0xfffull;
    put("\nargument region at ");
    hex(region, 16);
    if (region + 0x40 > self_end) {
        put(": not mapped\n");
        return 0;
    }
    put(", first bytes:\n    ");
    bytes((const u8 *)region, 0x40);
    const u32 allocated = *(const u32 *)region,
              size = *(const u32 *)(region + 4);
    if (allocated > self_end - region || size == 0 || size > allocated - 0x20 ||
        size > 0x1000)
        return 0;
    const char *line = (const char *)(region + 0x20);
    u32 n = 0;
    while (n < size && line[n]) n++;
    put("  command line: \"");
    for (u32 k = 0; k < n; k++) {
        const char one[2] = {line[k] >= 0x20 && line[k] < 0x7f ? line[k] : '?',
                             0};
        put(one);
    }
    put("\"\n");
    return parseArguments(line, n);
}

// ---- the crashed process ----------------------------------------------------

#define MAX_THREADS 64
#define MAX_MODULES 32

static u64 g_threads[MAX_THREADS];
static u64 g_tls[MAX_THREADS];
static u32 g_thread_count;
static u64 g_fault_thread;

static struct {
    u64 program;
    u32 flags;
    u64 local_region;
} g_process;

static struct {
    bool found;
    u32 type;
    u64 address;
    u64 pc;  // the faulting thread's PC
    u8 specific[0x20];
} g_exception;

static Result g_result;

static bool isGame(void) { return g_process.flags & 0x40; }
static u64 g_module_start[MAX_MODULES], g_module_end[MAX_MODULES],
    g_module_code_end[MAX_MODULES];
static u64 g_module_rodata_end[MAX_MODULES];
// Where the module itself starts. That's its code region's start, unless a
// loader that maps a game's modules put a header page in front of it in the
// same region. The header page holds an NRO header and the loader's own code (a
// jump to its handler and svc thunks), and its word at 4 points one page past
// the module's MOD0 offset.
static u64 g_module_base[MAX_MODULES];
static u32 g_module_count;

static void addThread(u64 id, u64 tls) {
    for (u32 i = 0; i < g_thread_count; i++) {
        if (g_threads[i] != id) continue;
        if (tls) g_tls[i] = tls;
        return;
    }
    if (g_thread_count == MAX_THREADS) return;
    g_tls[g_thread_count] = tls;
    g_threads[g_thread_count++] = id;
}

static u64 tlsOf(u64 thread) {
    for (u32 i = 0; i < g_thread_count; i++)
        if (g_threads[i] == thread) return g_tls[i];
    return 0;
}

// Strips pointer-authentication bits (39-bit address space).
static u64 strip(u64 address) { return address & 0x7fffffffffull; }

// Prints an address as "m<index>+<offset>", or as is when it's in no module.
static void location(u64 address) {
    address = strip(address);
    for (u32 i = 0; i < g_module_count; i++) {
        if (address >= g_module_start[i] && address < g_module_end[i]) {
            put("m");
            dec(i);
            if (address < g_module_base[i]) {
                put(".header+");
                hexShort(address - g_module_start[i]);
            } else {
                put("+");
                hexShort(address - g_module_base[i]);
            }
            return;
        }
    }
    hex(address, 16);
}

// Finds each module's own start (g_module_base): a page into its code region
// when that page is a header page, whose word at 4 is 0x1000 more than the word
// at 4 of the module behind it, and points at a MOD0.
static void findModuleBases(Handle debug) {
    for (u32 i = 0; i < g_module_count; i++) {
        const u64 start = g_module_start[i];
        g_module_base[i] = start;
        u32 outer[2], inner[2], magic = 0;
        if (g_module_code_end[i] - start <= 0x1000 ||
            R_FAILED(svcReadDebugProcessMemory(outer, debug, start, 8)) ||
            R_FAILED(
                svcReadDebugProcessMemory(inner, debug, start + 0x1000, 8)))
            continue;
        if (outer[1] != 0x1000 + inner[1] ||
            start + outer[1] + 4 > g_module_end[i] ||
            R_FAILED(svcReadDebugProcessMemory(&magic, debug, start + outer[1],
                                               4)) ||
            magic != 0x30444F4D)
            continue;
        g_module_base[i] = start + 0x1000;
    }
}

static const char *exceptionName(u32 type) {
    static const char *const names[] = {
        "undefined instruction", "instruction abort", "data abort",
        "alignment fault", "debugger attached", "breakpoint", "user break",
        "debugger break", "undefined system call", "memory system error"};
    return type < sizeof names / sizeof *names ? names[type] : NULL;
}

static void putExceptionName(u32 type) {
    if (!exceptionName(type)) return;
    put(" (");
    put(exceptionName(type));
    put(")");
}

static void readEvents(Handle debug) {
    put("\nevents (thread creations left out):\n");
    for (u32 n = 0; n < 512; n++) {
        static u8 raw[0x80];
        for (u32 i = 0; i < sizeof raw; i++) raw[i] = 0;
        if (R_FAILED(svcGetDebugEvent((DebugEventInfo *)raw, debug))) break;
        const DebugEventInfo *e = (const DebugEventInfo *)raw;
        if (e->type == DebugEventType_CreateThread) {
            addThread(e->info.create_thread.thread_id,
                      (u64)e->info.create_thread.tls_address);
            continue;
        }
        put("  type ");
        dec(e->type);
        put(" flags ");
        hex(e->flags, 8);
        put(" thread ");
        hex(e->thread_id, 16);
        switch (e->type) {
        case DebugEventType_CreateProcess:
            g_process.program = e->info.create_process.program_id;
            g_process.flags = e->info.create_process.flags;
            g_process.local_region =
                (u64)e->info.create_process.user_exception_context_address;
            put(" program ");
            hex(e->info.create_process.program_id, 16);
            put(" process ");
            dec(e->info.create_process.process_id);
            put(" name \"");
            for (int i = 0; i < 12 && e->info.create_process.name[i]; i++) {
                const char one[2] = {e->info.create_process.name[i], 0};
                put(one);
            }
            put("\"");
            break;
        case DebugEventType_Exception:
            // The first exception on a real thread is the crash; attaching adds
            // a debugger break (type 4, thread 0).
            if (!g_fault_thread && e->thread_id &&
                e->info.exception.type != DebugException_DebuggerBreak) {
                g_fault_thread = e->thread_id;
                g_exception.found = true;
                g_exception.type = e->info.exception.type;
                g_exception.address = (u64)e->info.exception.address;
                for (u32 i = 0; i < sizeof g_exception.specific; i++)
                    g_exception.specific[i] = raw[0x20 + i];
            }
            if (e->thread_id) addThread(e->thread_id, 0);
            put(" exception ");
            dec(e->info.exception.type);
            putExceptionName(e->info.exception.type);
            put(" at ");
            hex((u64)e->info.exception.address, 16);
            if (e->info.exception.type == DebugException_UndefinedSystemCall) {
                // A system call the process isn't allowed: the detail is its
                // number.
                put(" svc 0x");
                hexShort((u32)e->info.exception.specific.raw);
            } else {
                put(" detail ");
                hex(e->info.exception.specific.raw, 16);
            }
            break;
        }
        put("\n    ");
        bytes(raw, 0x40);
    }
}

// One line of the printed map: a run of regions next to each other with the
// same type and permissions (a game's heap is hundreds of regions that differ
// only in attributes), their attributes ORed, and how many there were.
static struct {
    u64 start, end;
    u32 type, attr, perm, count;
} g_run;

static void flushRun(void) {
    if (!g_run.count) return;
    hex(g_run.start, 16);
    put(" ");
    hex(g_run.end - g_run.start, 10);
    put(" ");
    hex(g_run.type, 2);
    put(" ");
    hex(g_run.attr, 2);
    put(" ");
    hex(g_run.perm, 2);
    if (g_run.count > 1) {
        put(" x");
        dec(g_run.count);
    }
    put("\n");
    g_run.count = 0;
}

static void printRegion(const MemoryInfo *m) {
    if (g_run.count && m->addr == g_run.end && m->type == g_run.type &&
        m->perm == g_run.perm) {
        g_run.end = m->addr + m->size;
        g_run.attr |= m->attr;
        g_run.count++;
        return;
    }
    flushRun();
    g_run.start = m->addr;
    g_run.end = m->addr + m->size;
    g_run.type = m->type;
    g_run.attr = m->attr;
    g_run.perm = m->perm;
    g_run.count = 1;
}

// Walks the crashed process's memory: finds its modules and, with `print`,
// records the whole map. The walk goes to the end of the address space: a
// game's code can come after hundreds of heap regions.
static void readMemory(Handle debug, bool print) {
    if (print)
        put("\nmemory (address size type attr perm, xN for joined regions):\n");
    u64 address = 0;
    for (u32 n = 0; n < 0x40000; n++) {
        MemoryInfo m = {0};
        u32 page = 0;
        if (R_FAILED(svcQueryDebugProcessMemory(&m, &page, debug, address)))
            break;
        if (m.type) {
            // A module is an executable code region (type 3 for system code, 8
            // for the game's); it ends where the code and data regions that
            // follow it end.
            const bool code = m.type == 3 || m.type == 8,
                       data = m.type == 4 || m.type == 9;
            if (!print && code && (m.perm & Perm_X) &&
                g_module_count < MAX_MODULES) {
                g_module_start[g_module_count] = m.addr;
                g_module_code_end[g_module_count] = m.addr + m.size;
                g_module_end[g_module_count++] = m.addr + m.size;
            } else if (!print && g_module_count &&
                       m.addr == g_module_end[g_module_count - 1] &&
                       (code || data)) {
                if (m.addr == g_module_code_end[g_module_count - 1] &&
                    m.perm == Perm_R)
                    g_module_rodata_end[g_module_count - 1] = m.addr + m.size;
                g_module_end[g_module_count - 1] = m.addr + m.size;
            }
            if (print) printRegion(&m);
        }
        const u64 next = m.addr + m.size;
        if (next <= address) break;
        address = next;
    }
    if (print) flushRun();
}

static void putPrintable(const u8 *p, u32 n) {
    for (u32 k = 0; k < n && p[k]; k++) {
        const char one[2] = {p[k] >= 0x20 && p[k] < 0x7f ? (char)p[k] : '?', 0};
        put(one);
    }
}

// Whether this looks like a module name: printable with no spaces,
// NUL-terminated, ending in .nss, .nso or .so.
static bool plausibleName(const u8 *p, u32 n) {
    u32 k = 0;
    while (k < n && p[k] > 0x20 && p[k] < 0x7f) k++;
    if (k < 4 || k >= n || p[k] != 0) return false;
    const u8 *e = p + k;
    return (e[-4] == '.' && e[-3] == 'n' && e[-2] == 's' &&
            (e[-1] == 's' || e[-1] == 'o')) ||
           (e[-3] == '.' && e[-2] == 's' && e[-1] == 'o');
}

// The first value of a dynamic tag in a module's dynamic section, or `missing`.
// The code's second word locates MOD0, MOD0 the dynamic section; the entries
// the tags point at are offsets from the module's start.
static u64 dynamicValue(Handle debug, u32 module, u64 tag, u64 missing) {
    static u64 entries[2 * 64];
    static s32 loaded = -1;
    if (loaded != (s32)module) {
        loaded = -1;
        const u64 start = g_module_base[module], end = g_module_end[module];
        u32 head[2], mod0_words[2];
        if (R_FAILED(
                svcReadDebugProcessMemory(head, debug, start, sizeof head)))
            return missing;
        const u64 mod0 = start + head[1];
        if (head[1] < 8 || mod0 + 8 > end ||
            R_FAILED(svcReadDebugProcessMemory(mod0_words, debug, mod0, 8)) ||
            mod0_words[0] != 0x30444F4D)  // "MOD0"
            return missing;
        const u64 dynamic = mod0 + (s32)mod0_words[1];
        if (dynamic < start || dynamic + sizeof entries > end ||
            R_FAILED(svcReadDebugProcessMemory(entries, debug, dynamic,
                                               sizeof entries)))
            return missing;
        loaded = module;
    }
    for (u32 i = 0; i < 64 && entries[2 * i]; i++)
        if (entries[2 * i] == tag) return entries[2 * i + 1];
    return missing;
}

// Prints a module's SONAME if it has one that looks like a module name.
static bool putSoname(Handle debug, u32 module) {
    const u64 strtab = dynamicValue(debug, module, 5, 0),
              soname = dynamicValue(debug, module, 14, ~0ull);
    if (!strtab || soname == ~0ull) return false;
    const u64 at = g_module_base[module] + strtab + soname;
    static u8 name[0x40];
    if (at + sizeof name > g_module_end[module] ||
        R_FAILED(svcReadDebugProcessMemory(name, debug, at, sizeof name)) ||
        !plausibleName(name, sizeof name))
        return false;
    put(" ");
    putPrintable(name, sizeof name);
    return true;
}

// Prints the build path that Nintendo's system modules and homebrew keep at the
// start of their read-only data: u32 0, u32 length, then the path.
static bool putBuildPath(Handle debug, u64 rodata, u64 end) {
    static u8 head[0x108];
    if (rodata >= end ||
        R_FAILED(svcReadDebugProcessMemory(head, debug, rodata, sizeof head)))
        return false;
    const u32 zero = *(const u32 *)head, length = *(const u32 *)(head + 4);
    if (zero || !length || length > 0x100) return false;
    put(" ");
    putPrintable(head + 8, length);
    return true;
}

// Looks for a GNU build ID note (name size 4, description size 0x10 to 0x20,
// type 3, "GNU") in [from, to).
static bool findBuildId(Handle debug, u64 from, u64 to) {
    static u8 page[0x1000 + 0x40];
    for (u64 at = from; at < to; at += 0x1000) {
        const u64 size = to - at < sizeof page ? to - at : sizeof page;
        if (size < 0x24 ||
            R_FAILED(svcReadDebugProcessMemory(page, debug, at, size)))
            return false;
        for (u32 i = 0; i + 0x10 <= (u32)size && i < 0x1000; i += 4) {
            const u32 *w = (const u32 *)(page + i);
            if (w[0] != 4 || w[1] < 0x10 || w[1] > 0x20 || w[2] != 3 ||
                w[3] != 0x00554E47)
                continue;  // "GNU\0"
            if (i + 0x10 + w[1] > size) continue;
            put(" build ");
            for (u32 k = 0; k < w[1]; k++) hex(page[i + 0x10 + k], 2);
            return true;
        }
    }
    return false;
}

// A module's GNU build ID. The note usually ends the read-only data, so the
// last 8 KiB are searched first, then the first 4 MiB.
static void putBuildId(Handle debug, u64 rodata, u64 rodata_end, u64 end) {
    if (rodata_end > rodata) {
        const u64 from =
            rodata_end - rodata > 0x2000 ? rodata_end - 0x2000 : rodata;
        if (findBuildId(debug, from, rodata_end)) return;
    }
    const u64 limit = end - rodata < 0x400000 ? end : rodata + 0x400000;
    findBuildId(debug, rodata, limit);
}

static bool exportsNnMain(Handle debug, u32 module);

// Prints each module's range, name, build ID and header page. The name is its
// SONAME, else its build path, else "main" for the module that exports nnMain
// (a game's main has no SONAME).
static void printModules(Handle debug) {
    put("\nmodules:\n");
    for (u32 i = 0; i < g_module_count; i++) {
        put("  m");
        dec(i);
        put(" ");
        hex(g_module_base[i], 16);
        put("-");
        hex(g_module_end[i], 16);
        if (g_module_base[i] != g_module_start[i]) {
            put(" [header page ");
            hex(g_module_start[i], 16);
            put("]");
        }
        if (!putSoname(debug, i) &&
            !putBuildPath(debug, g_module_code_end[i], g_module_end[i]) &&
            exportsNnMain(debug, i))
            put(" main");
        putBuildId(debug, g_module_code_end[i], g_module_rodata_end[i],
                   g_module_end[i]);
        put("\n");
    }
}

// ---- symbol names -----------------------------------------------------------
// Every address the threads print (PC, LR, backtrace frames) is named from its
// module's dynamic symbol table: the function symbol with the highest start at
// or below it. A frame in a function that isn't exported gets the export before
// it, marked "(past its end)", when it's within 0x1000 bytes of that export's
// end; further than that the export says nothing about where the frame is, and
// the frame gets no name. Names are left mangled.
// Addresses are gathered first so each module's table is read only once.

#define MAX_NAMED 1024

typedef struct {
    u64 offset;  // from the module's own start
    u64 value, size;
    u32 name;
    u32 module;
    bool found;
} Named;

static Named g_named[MAX_NAMED];
static u32 g_named_count;

static s32 moduleOf(u64 address) {
    for (u32 i = 0; i < g_module_count; i++)
        if (address >= g_module_base[i] && address < g_module_end[i]) return i;
    return -1;
}

static Named *named(u64 address) {
    address = strip(address);
    const s32 module = moduleOf(address);
    if (module < 0) return NULL;
    const u64 offset = address - g_module_base[module];
    for (u32 i = 0; i < g_named_count; i++)
        if (g_named[i].module == (u32)module && g_named[i].offset == offset)
            return &g_named[i];
    return NULL;
}

static void want(u64 address) {
    address = strip(address);
    const s32 module = moduleOf(address);
    if (module < 0 || named(address) || g_named_count == MAX_NAMED) return;
    g_named[g_named_count++] =
        (Named){.offset = address - g_module_base[module], .module = module};
}

// The number of symbols in a module's table: DT_HASH's chain count, or for
// DT_GNU_HASH, past the highest bucket's chain to the entry that ends it (sdk
// has only DT_GNU_HASH). 0 if neither reads.
static u32 symbolCount(Handle debug, u32 module) {
    const u64 base = g_module_base[module];
    const u64 hash = dynamicValue(debug, module, 4, 0);  // DT_HASH
    u32 words[4];
    if (hash &&
        R_SUCCEEDED(svcReadDebugProcessMemory(words, debug, base + hash, 8)))
        return words[1];
    const u64 gnu = dynamicValue(debug, module, 0x6ffffef5, 0);  // DT_GNU_HASH
    if (!gnu || R_FAILED(svcReadDebugProcessMemory(words, debug, base + gnu,
                                                   sizeof words)))
        return 0;
    const u32 buckets = words[0], first = words[1];
    const u64 bucket_at = base + gnu + 16 + 8ull * words[2];
    static u32 chunk[256];
    u32 highest = 0;
    for (u32 b = 0; b < buckets; b += 256) {
        const u32 n = buckets - b < 256 ? buckets - b : 256;
        if (R_FAILED(svcReadDebugProcessMemory(chunk, debug,
                                               bucket_at + 4ull * b, 4 * n)))
            return 0;
        for (u32 k = 0; k < n; k++)
            if (chunk[k] > highest) highest = chunk[k];
    }
    if (highest < first) return first;
    const u64 chain_at = bucket_at + 4ull * buckets;
    for (u32 guard = 0; guard < 0x10000; guard++, highest++) {
        u32 link;
        if (R_FAILED(svcReadDebugProcessMemory(
                &link, debug, chain_at + 4ull * (highest - first), 4)))
            return 0;
        if (link & 1) return highest + 1;
    }
    return 0;
}

// Whether a module's symbol table has a defined function named nnMain, the
// game's entry point, which only main exports.
static bool exportsNnMain(Handle debug, u32 module) {
    const u64 symtab = dynamicValue(debug, module, 6, 0),
              strtab = dynamicValue(debug, module, 5, 0);
    u32 count = symtab && strtab ? symbolCount(debug, module) : 0;
    const u64 base = g_module_base[module], at = base + symtab;
    if (!count || at >= g_module_end[module]) return false;
    if (count > (g_module_end[module] - at) / 24)
        count = (g_module_end[module] - at) / 24;
    static u8 chunk[24 * 512];
    for (u32 s = 0; s < count; s += 512) {
        const u32 n = count - s < 512 ? count - s : 512;
        if (R_FAILED(svcReadDebugProcessMemory(chunk, debug, at + 24ull * s,
                                               24 * n)))
            return false;
        for (u32 k = 0; k < n; k++) {
            const u8 *sym = chunk + 24 * k;
            if ((sym[4] & 0xf) != 2 || !*(const u16 *)(sym + 6) ||
                !*(const u64 *)(sym + 8))
                continue;
            char name[7];
            if (R_SUCCEEDED(svcReadDebugProcessMemory(
                    name, debug, base + strtab + *(const u32 *)sym,
                    sizeof name)) &&
                name[0] == 'n' && name[1] == 'n' && name[2] == 'M' &&
                name[3] == 'a' && name[4] == 'i' && name[5] == 'n' &&
                name[6] == 0)
                return true;
        }
    }
    return false;
}

// Finds the function symbol at or below each wanted address.
static void resolveNames(Handle debug) {
    for (u32 m = 0; m < g_module_count; m++) {
        bool any = false;
        for (u32 i = 0; i < g_named_count && !any; i++)
            any = g_named[i].module == m;
        if (!any) continue;
        const u64 symtab = dynamicValue(debug, m, 6, 0);  // DT_SYMTAB
        u32 count = symtab ? symbolCount(debug, m) : 0;
        const u64 at = g_module_base[m] + symtab;
        if (!count || at >= g_module_end[m]) continue;
        if (count > (g_module_end[m] - at) / 24)
            count = (g_module_end[m] - at) / 24;
        static u8 chunk[24 * 512];
        for (u32 s = 0; s < count; s += 512) {
            const u32 n = count - s < 512 ? count - s : 512;
            if (R_FAILED(svcReadDebugProcessMemory(chunk, debug, at + 24ull * s,
                                                   24 * n)))
                break;
            for (u32 k = 0; k < n; k++) {
                const u8 *sym = chunk + 24 * k;
                const u64 value = *(const u64 *)(sym + 8);
                if ((sym[4] & 0xf) != 2 || !*(const u16 *)(sym + 6) || !value)
                    continue;  // a defined function
                for (u32 i = 0; i < g_named_count; i++) {
                    Named *x = &g_named[i];
                    if (x->module != m || value > x->offset ||
                        (x->found && value <= x->value))
                        continue;
                    x->found = true;
                    x->value = value;
                    x->size = *(const u64 *)(sym + 16);
                    x->name = *(const u32 *)sym;
                }
            }
        }
    }
}

// The name an address was given, after a space: "name+0x58", or with " (past
// its end)" when the address is past the symbol's size.
static void putName(Handle debug, u64 address) {
    const Named *x = named(address);
    if (!x || !x->found ||
        (x->size && x->offset - x->value >= x->size + 0x1000))
        return;
    const u64 strtab = dynamicValue(debug, x->module, 5, 0);
    static u8 name[0x100];
    const u64 at = g_module_base[x->module] + strtab + x->name;
    if (!strtab || at >= g_module_end[x->module]) return;
    const u64 room = g_module_end[x->module] - at;
    const u32 n = room < sizeof name ? (u32)room : sizeof name;
    if (R_FAILED(svcReadDebugProcessMemory(name, debug, at, n))) return;
    u32 length = 0;
    while (length < n && name[length]) length++;
    put(" ");
    putPrintable(name, length);
    if (length == n) put("...");
    put("+0x");
    hexShort(x->offset - x->value);
    if (x->size && x->offset >= x->value + x->size) put(" (past its end)");
}

// A PC: its module and offset, then the system call when the PC is on an `svc`
// instruction (a thread waiting in the kernel, or a refused call), or its name.
// sdk's system call wrappers aren't exported, so a name there would be the
// export before them.
static void pcNamed(Handle debug, u64 pc) {
    u32 insn;
    location(pc);
    if (R_SUCCEEDED(
            svcReadDebugProcessMemory(&insn, debug, strip(pc) & ~3ull, 4)) &&
        (insn & 0xFFE0001Fu) == 0xD4000001u) {
        put(" svc 0x");
        hexShort((insn >> 5) & 0xFFFF);
    } else {
        putName(debug, pc);
    }
}

// Prints an address's module, offset and name.
static void locationNamed(Handle debug, u64 address) {
    location(address);
    putName(debug, address);
}

// The instructions around an address: 16 before it and 8 from it, the one at
// the address marked.
static void putInstructions(Handle debug, u64 address) {
    address = strip(address) & ~3ull;
    static u32 code[24];
    if (R_FAILED(svcReadDebugProcessMemory(code, debug, address - 16 * 4,
                                           sizeof code))) {
        put("  instructions: unreadable\n");
        return;
    }
    put("  instructions from ");
    location(address - 16 * 4);
    put(":\n   ");
    for (int i = 0; i < 24; i++) {
        put(i == 16 ? " >" : " ");
        hex(code[i], 8);
        if (i % 8 == 7) put(i == 23 ? "\n" : "\n   ");
    }
}

// A frame-pointer backtrace, a frame a line, under `label`. With no label, only
// notes each return address for naming.
static void backtrace(Handle debug, u64 frame, const char *label) {
    const bool gather = !label;
    if (!gather) put(label);
    frame = strip(frame);
    for (int depth = 0; depth < 48 && frame && !(frame & 7); depth++) {
        u64 pair[2];
        if (R_FAILED(
                svcReadDebugProcessMemory(pair, debug, frame, sizeof pair)))
            break;
        if (!strip(pair[1])) break;  // a thread's outermost frame
        if (gather) {
            want(pair[1]);
        } else {
            put("    ");
            locationNamed(debug, pair[1]);
            put("\n");
        }
        const u64 next = strip(pair[0]);
        if (next <= frame) break;
        frame = next;
    }
}

// ---- the crash --------------------------------------------------------------

// Formats a Result as an error code like "2168-0002".
static void errorCode(Result rc, char out[10]) {
    u32 module = 2000 + (rc & 0x1ff), description = (rc >> 9) & 0x1fff;
    for (int i = 3; i >= 0; i--, module /= 10) out[i] = '0' + module % 10;
    out[4] = '-';
    for (int i = 8; i >= 5; i--, description /= 10)
        out[i] = '0' + description % 10;
    out[9] = 0;
}

static void putErrorCode(Result rc) {
    char code[10];
    errorCode(rc, code);
    put(code);
}

// Whether [address, address + size) is in one mapped region that is read-only
// or read-write.
static bool readable(Handle debug, u64 address, u64 size) {
    MemoryInfo m = {0};
    u32 page;
    return R_SUCCEEDED(svcQueryDebugProcessMemory(&m, &page, debug, address)) &&
           (m.perm & ~Perm_W) == Perm_R && address >= m.addr &&
           address + size <= m.addr + m.size;
}

// The crash's error code: 2168-<exception type>, or for a user break the Result
// in its data (2168-0006 if unreadable).
// Otherwise 2162-0001 for a game, 2162-0002 for another program.
static Result crashResult(Handle debug) {
    static const u16 codes[] = {0xa8, 0x2a8, 0x4a8, 0x6a8, 0, 0,
                                0xca8, 0, 0x10a8, 0x12a8};
    Result rc = 0;
    if (g_exception.found && g_exception.type == DebugException_UserBreak) {
        const u64 at = *(const u64 *)(g_exception.specific + 8);
        if (!at || !readable(debug, at, 4) ||
            R_FAILED(svcReadDebugProcessMemory(&rc, debug, at, 4)))
            rc = 0xca8;
    } else if (g_exception.found &&
               g_exception.type < sizeof codes / sizeof *codes) {
        rc = codes[g_exception.type];
    }
    return rc ? rc : isGame() ? 0x2a2 : 0x4a2;
}

// Up to 0x1000 bytes at an address, then as text if they're all text, otherwise
// the strings in them.
static void putBlock(Handle debug, const char *label, u64 address, u64 size) {
    static u8 data[0x1000];
    put(label);
    put(" at ");
    hex(address, 16);
    put(", 0x");
    hexShort(size);
    put(" bytes");
    if (size > sizeof data) {
        size = sizeof data;
        put(", the first 0x1000");
    }
    put(":\n    ");
    if (!size ||
        R_FAILED(svcReadDebugProcessMemory(data, debug, address, size))) {
        put("unreadable\n");
        return;
    }
    bytes(data, size);
    u32 n = 0;
    while (n < size &&
           (isPrintable(data[n]) || data[n] == '\n' || data[n] == '\t'))
        n++;
    if (n >= 4 && (n == size || !data[n])) {
        put("  as text:\n    ");
        for (u32 k = 0; k < n; k++) {
            const char one[2] = {data[k] == '\t' ? ' ' : (char)data[k], 0};
            put(data[k] == '\n' ? "\n    " : one);
        }
        put("\n");
        return;
    }
    // A string: 4 or more printable bytes ending in a zero.
    bool any = false;
    for (u32 k = 0; k < size;) {
        u32 end = k;
        while (end < size && isPrintable(data[end])) end++;
        if (end - k >= 4 && end < size && !data[end]) {
            if (!any) put("  strings:\n");
            any = true;
            put("    +");
            hex(k, size > 0x100 ? 3 : 2);
            put(" ");
            put((const char *)data + k);
            put("\n");
        }
        k = end > k ? end : k + 1;
    }
}

// Whether the exception is one that a bad address causes.
static bool isAbort(void) {
    return g_exception.type == DebugException_InstructionAbort ||
           g_exception.type == DebugException_DataAbort ||
           g_exception.type == DebugException_AlignmentFault;
}

// Prints the exception's details and the error code. An abort's event has the
// fault address in `address` and zero in `specific`, so the code's location
// comes from the thread's PC.
static void printCrash(Handle debug) {
    put("\ncrash: ");
    if (!g_exception.found) {
        put("no exception\n");
    } else {
        const u8 *s = g_exception.specific;
        put(exceptionName(g_exception.type) ? exceptionName(g_exception.type)
                                            : "exception");
        put(" at ");
        locationNamed(debug, isAbort() && g_exception.pc ? g_exception.pc
                                                         : g_exception.address);
        put("\n");
        switch (g_exception.type) {
        case DebugException_UndefinedInstruction:
            put("  instruction ");
            hex(*(const u32 *)s, 8);
            put("\n");
            break;
        case DebugException_InstructionAbort:
        case DebugException_DataAbort:
        case DebugException_AlignmentFault:
            put("  fault address ");
            location(*(const u64 *)s ? *(const u64 *)s : g_exception.address);
            put("\n");
            break;
        case DebugException_UndefinedSystemCall:
            put("  svc 0x");
            hexShort(*(const u32 *)s);
            put("\n");
            break;
        case DebugException_UserBreak: {
            const u64 at = *(const u64 *)(s + 8), size = *(const u64 *)(s + 16);
            put("  break reason 0x");
            hexShort(*(const u32 *)s);
            put("\n");
            if (at && size)
                putBlock(debug, "  break data", at,
                         size > 0x100 ? 0x100 : size);
            break;
        }
        }
    }
    put("  error code ");
    putErrorCode(g_result);
    put("\n");
}

// The message a program can leave for its crash. The process-local region +
// 0x1C0 holds its address and size: the message itself, or a 0xD8-byte block
// marked "NNCRASH" at 8, whose entries at 0x18 and 0x30 (u8 1, address at 8,
// size at 0x10) give the message and a table. Each is recorded, up to
// 0x1000 bytes.
static void printDyingMessage(Handle debug) {
    u64 region[2];
    if (!g_process.local_region ||
        R_FAILED(svcReadDebugProcessMemory(
            region, debug, g_process.local_region + 0x1c0, sizeof region)) ||
        !region[0] || !region[1])
        return;
    put("\ndying message:\n");
    static u8 block[0xd8];
    static const char magic[] = "NNCRASH";
    bool marked = region[1] == sizeof block && !(region[0] & 0xfff) &&
                  R_SUCCEEDED(svcReadDebugProcessMemory(block, debug, region[0],
                                                        sizeof block));
    for (u32 i = 0; marked && i < 7; i++) marked = block[8 + i] == (u8)magic[i];
    if (!marked) {
        putBlock(debug, "  message", region[0], region[1]);
        return;
    }
    putBlock(debug, "  NNCRASH block", region[0], region[1]);
    for (u32 entry = 0x18; entry <= 0x30; entry += 0x18) {
        if (block[entry] != 1) continue;
        putBlock(debug, entry == 0x18 ? "  message" : "  table",
                 *(const u64 *)(block + entry + 8),
                 *(const u64 *)(block + entry + 0x10));
    }
}

// A thread's name from the SDK's ThreadType, which the thread-local region
// points to at 0x1F8. The name is a 0x20-byte buffer followed by a pointer to
// itself, so it's found by that pointer and its offset doesn't matter.
static bool threadName(Handle debug, u64 thread, char out[0x21]) {
    const u64 tls = tlsOf(thread);
    u64 type = 0;
    static u8 data[0x200];
    if (!tls ||
        R_FAILED(svcReadDebugProcessMemory(&type, debug, tls + 0x1f8, 8)) ||
        !type || (type & 7))
        return false;
    const u64 room = 0x1000 - (type & 0xfff),
              size = room < sizeof data ? room : sizeof data;
    if (R_FAILED(svcReadDebugProcessMemory(data, debug, type, size)))
        return false;
    for (u32 p = 0x20; p + 8 <= size; p += 8) {
        if (*(const u64 *)(data + p) != type + p - 0x20) continue;
        const u8 *name = data + p - 0x20;
        u32 n = 0;
        while (n < 0x20 && name[n] >= 0x20 && name[n] < 0x7f) n++;
        if (!n || (n < 0x20 && name[n])) continue;
        for (u32 k = 0; k < n; k++) out[k] = name[k];
        out[n] = 0;
        return true;
    }
    return false;
}

// ---- a loader's system call handler -----------------------------------------
// A loader with header pages may also send a game's system calls to a handler
// of its own: each `svc` in the module is a branch to a 24-byte thunk in the
// header page: stp x16, x17, [sp, #-16]!; adr x17, .; b <header + 0x80>; .word
// <svc number>; ldp x16, x17, [sp], #16; b <site + 4>. Header + 0x80 jumps to
// the handler, whose address is at header + 0x88. The handler saves the game's
// registers in a frame on a stack of its own: x16 (the handler's address) at
// 0x80, x17 (the thunk's address + 4) at 0x88, x29 and x30 at 0xE8 and 0xF0.
// When the faulting thread is inside the handler, its own frames are the
// loader's; that frame says which svc the game made, from where, and continues
// the game's backtrace from its x29.

#define A64_STP_X16_X17_PRE 0xA9BF47F0u
#define A64_ADR_X17_HERE 0x10000011u

static struct {
    bool found;
    u32 svc;
    u64 site, fp, lr;
} g_handler;

static bool isBranch(u32 insn) { return (insn & 0xFC000000u) == 0x14000000u; }
static u64 branchTarget(u64 at, u32 insn) {
    return at + (u64)((s64)((s32)(insn << 6) >> 6) * 4);
}

// Whether `value` is the address + 4 of a thunk in some module's header page,
// whose site in the module branches to it. Gives the svc number and the site.
static bool handlerThunk(Handle debug, u64 value, u32 *svc, u64 *site) {
    for (u32 i = 0; i < g_module_count; i++) {
        if (value < g_module_start[i] + 0x90 || value >= g_module_base[i])
            continue;
        const u64 thunk = value - 4;
        u32 w[6], at_site;
        if (R_FAILED(svcReadDebugProcessMemory(w, debug, thunk, sizeof w)) ||
            w[0] != A64_STP_X16_X17_PRE || w[1] != A64_ADR_X17_HERE ||
            !isBranch(w[5]))
            return false;
        const u64 from = branchTarget(thunk + 20, w[5]) - 4;
        if (from < g_module_base[i] || from >= g_module_code_end[i] ||
            R_FAILED(svcReadDebugProcessMemory(&at_site, debug, from, 4)) ||
            !isBranch(at_site) || branchTarget(from, at_site) != thunk)
            return false;
        *svc = w[3];
        *site = from;
        return true;
    }
    return false;
}

// Looks up to 32 KiB above a thread's SP for the handler's frame: a thunk's
// address + 4 with the handler's address in the word before it.
static void findHandlerFrame(Handle debug, u64 sp) {
    sp = strip(sp) & ~7ull;
    static u64 chunk[0x80];
    for (u64 at = sp & ~0x3ffull; at < sp + 0x8000; at += sizeof chunk) {
        if (R_FAILED(svcReadDebugProcessMemory(chunk, debug, at, sizeof chunk)))
            return;
        for (u32 k = 1; k < 0x80; k++) {
            const u64 slot = at + 8 * k;
            u32 svc;
            u64 site, handler, game[2];
            if (slot < sp || !handlerThunk(debug, chunk[k], &svc, &site))
                continue;
            const s32 module = moduleOf(site);
            if (R_FAILED(svcReadDebugProcessMemory(
                    &handler, debug, g_module_start[module] + 0x88, 8)) ||
                chunk[k - 1] != handler ||
                R_FAILED(svcReadDebugProcessMemory(game, debug, slot + 0x60,
                                                   sizeof game)))
                continue;
            g_handler.found = true;
            g_handler.svc = svc;
            g_handler.site = site;
            g_handler.fp = game[0];
            g_handler.lr = game[1];
            return;
        }
    }
}

// Reads `size` bytes, or up to the end of the memory region if it ends before
// that. Returns how many were read.
static u32 readUpTo(Handle debug, void *out, u64 address, u32 size) {
    if (R_SUCCEEDED(svcReadDebugProcessMemory(out, debug, address, size)))
        return size;
    MemoryInfo m = {0};
    u32 page;
    if (R_FAILED(svcQueryDebugProcessMemory(&m, &page, debug, address)) ||
        m.addr + m.size - address >= size)
        return 0;
    size = m.addr + m.size - address;
    return R_SUCCEEDED(svcReadDebugProcessMemory(out, debug, address, size))
               ? size
               : 0;
}

// Dumps 0x20 before to 0x60 after each of x0-x28 that points at readable data,
// to show the object a function was working on and where a bad pointer came
// from. Overlapping windows share one dump. Small values, unmapped addresses,
// code and anything already in the stack dump are skipped.
static void registerMemory(Handle debug, const ThreadContext *context) {
    typedef struct {
        u64 from, to;
        u32 registers;  // a bit for each register in it
    } Window;
    static Window windows[29];
    u32 count = 0;
    const u64 stack = strip(context->sp);
    for (int i = 0; i < 29; i++) {
        const u64 value = strip(context->cpu_gprs[i].x);
        if (value < 0x10000 || (value >= stack && value < stack + 0x400))
            continue;
        MemoryInfo m = {0};
        u32 page;
        if (R_FAILED(svcQueryDebugProcessMemory(&m, &page, debug, value)) ||
            !m.type || !(m.perm & Perm_R) || (m.perm & Perm_X))
            continue;
        const u64 from = value >= m.addr + 0x20 ? value - 0x20 : m.addr;
        const u64 to =
            value + 0x60 <= m.addr + m.size ? value + 0x60 : m.addr + m.size;
        Window *w = NULL;
        for (u32 k = 0; k < count && !w; k++) {
            const u64 lo = from < windows[k].from ? from : windows[k].from;
            const u64 hi = to > windows[k].to ? to : windows[k].to;
            if (from <= windows[k].to && to >= windows[k].from &&
                hi - lo <= 0x400) {
                w = &windows[k];
                w->from = lo;
                w->to = hi;
            }
        }
        if (!w) {
            w = &windows[count++];
            *w = (Window){from, to, 0};
        }
        w->registers |= 1u << i;
    }
    if (count) put("  memory at registers:\n");
    static u8 data[0x400];
    for (u32 k = 0; k < count; k++) {
        const Window *w = &windows[k];
        for (int i = 0; i < 29; i++) {
            if (!(w->registers & (1u << i))) continue;
            const u64 value = strip(context->cpu_gprs[i].x);
            put("    x");
            if (i < 10) put("0");
            dec(i);
            put(" ");
            hex(value, 16);
            if (moduleOf(value) >= 0) {
                put(" ");
                location(value);
            }
            put("\n");
        }
        if (R_FAILED(svcReadDebugProcessMemory(data, debug, w->from,
                                               w->to - w->from))) {
            put("      unreadable\n");
            continue;
        }
        for (u64 at = w->from; at < w->to;) {
            put("      ");
            hex(at, 16);
            put(" ");
            const u8 *p = data + (at - w->from);
            const u32 left = (u32)(w->to - at), run = zeroLines(p, left);
            if (run) {
                zeroNote(run);
                at += run;
            } else {
                row(p, left < 32 ? left : 32);
                at += 32;
            }
            put("\n");
        }
    }
}

// One thread: in full (every register, the backtrace and the stack) for the
// faulting thread, briefly for the rest.
static void readThread(Handle debug, u64 thread, bool full) {
    static ThreadContext context;
    const Result rc =
        svcGetDebugThreadContext(&context, debug, thread, RegisterGroup_All);
    put("\nthread ");
    hex(thread, 16);
    if (thread == g_fault_thread) put(" (faulting)");
    put("\n");
    static char name[0x21];
    if (threadName(debug, thread, name)) {
        put("  name \"");
        put(name);
        put("\"\n");
    }
    if (R_FAILED(rc)) {
        result("  context", rc);
        return;
    }
    if (full) {
        for (int i = 0; i < 29; i++) {
            put(i % 4 ? " " : "  ");
            put("x");
            if (i < 10) put("0");
            dec(i);
            put(" ");
            hex(context.cpu_gprs[i].x, 16);
            if (i % 4 == 3 || i == 28) put("\n");
        }
        put("  fp ");
        hex(context.fp, 16);
        put("  sp ");
        hex(context.sp, 16);
        put("  psr ");
        hex(context.psr, 8);
        put("  tpidr ");
        hex(context.tpidr, 16);
        put("\n");
        // As 128-bit numbers: the last 16 digits are d, the last 8 are s.
        for (int i = 0; i < 32; i++) {
            put(i % 2 ? " v" : "  v");
            if (i < 10) put("0");
            dec(i);
            put(" ");
            hex((u64)(context.fpu_gprs[i].v >> 64), 16);
            hex((u64)context.fpu_gprs[i].v, 16);
            if (i % 2) put("\n");
        }
        put("  fpcr ");
        hex(context.fpcr, 8);
        put("  fpsr ");
        hex(context.fpsr, 8);
        put("\n");
    }
    put("  pc ");
    pcNamed(debug, context.pc.x);
    put("\n  lr ");
    locationNamed(debug, context.lr);
    put("\n");
    backtrace(debug, context.fp, "  backtrace:\n");
    if (full && g_handler.found) {
        put("  in the handler for svc 0x");
        hexShort(g_handler.svc);
        put(", called at ");
        locationNamed(debug, g_handler.site);
        put("\n  the game's lr ");
        locationNamed(debug, g_handler.lr);
        put("\n");
        backtrace(debug, g_handler.fp, "  the game's backtrace:\n");
    }
    if (full) {
        put("  at pc\n");
        putInstructions(debug, context.pc.x);
        put("  at lr\n");
        putInstructions(debug, context.lr);
        static u8 stack[0x400];
        const u32 size =
            readUpTo(debug, stack, strip(context.sp), sizeof stack);
        if (size) {
            put("  stack from sp:\n    ");
            bytes(stack, size);
        }
        registerMemory(debug, &context);
        // The thread-local region starts with the IPC message buffer: the
        // thread's last request or reply.
        const u64 tls = tlsOf(thread);
        static u8 ipc[0x100];
        if (tls && R_SUCCEEDED(svcReadDebugProcessMemory(ipc, debug, tls,
                                                         sizeof ipc))) {
            put("  ipc buffer at ");
            hex(tls, 16);
            put(":\n    ");
            bytes(ipc, sizeof ipc);
        }
    }
}

// Notes a thread's PC, LR and return addresses for naming; for the faulting
// thread, a system call handler's frame too.
static void gatherThread(Handle debug, u64 thread) {
    static ThreadContext context;
    if (R_FAILED(svcGetDebugThreadContext(&context, debug, thread,
                                          RegisterGroup_All)))
        return;
    want(context.pc.x);
    want(context.lr);
    backtrace(debug, context.fp, NULL);
    if (thread != g_fault_thread) return;
    g_exception.pc = context.pc.x;
    findHandlerFrame(debug, context.sp);
    if (g_handler.found) {
        want(g_handler.site);
        want(g_handler.lr);
        backtrace(debug, g_handler.fp, NULL);
    }
}

static void readThreads(Handle debug) {
    if (g_exception.found) want(g_exception.address);
    if (g_fault_thread) gatherThread(debug, g_fault_thread);
    for (u32 t = 0; t < g_thread_count; t++)
        if (g_threads[t] != g_fault_thread) gatherThread(debug, g_threads[t]);
    resolveNames(debug);
    printCrash(debug);
    printDyingMessage(debug);
    if (g_fault_thread) readThread(debug, g_fault_thread, true);
    for (u32 t = 0; t < g_thread_count; t++)
        if (g_threads[t] != g_fault_thread)
            readThread(debug, g_threads[t], false);
}

// ---- IPC --------------------------------------------------------------------

static u64 serviceName(const char *name) {
    u64 encoded = 0;
    for (int i = 0; i < 8 && name[i]; i++)
        encoded |= (u64)(u8)name[i] << (8 * i);
    return encoded;
}

// Opens pgl, erpt:c and caps2:s through a temporary sm: session. Any it can't
// get stays INVALID_HANDLE.
static void getServices(Handle *pgl, Handle *erpt, Handle *caps) {
    *pgl = *erpt = *caps = INVALID_HANDLE;
    Handle sm_handle;
    if (R_FAILED(svcConnectToNamedPort(&sm_handle, "sm:"))) return;
    Service sm;
    serviceCreate(&sm, sm_handle);
    const u64 pid_placeholder = 0;
    // RegisterClient
    if (R_SUCCEEDED(serviceDispatchIn(&sm, 0, pid_placeholder,
                                      .in_send_pid = true))) {
        const u64 names[3] = {serviceName("pgl"), serviceName("erpt:c"),
                              serviceName("caps2:s")};
        Handle *outs[3] = {pgl, erpt, caps};
        for (int i = 0; i < 3; i++)
            serviceDispatchIn(&sm, 1, names[i],
                              .out_handle_attrs = {SfOutHandleAttr_HipcMove},
                              .out_handles = outs[i]);  // GetServiceHandle
    }
    serviceClose(&sm);
}

// Room for a screenshot: the first read-write code data region of at least
// 1 MiB past this module and its argument region. That's creport's own main
// module's data and BSS, which is unused since main never runs.
#define SCREENSHOT_SIZE 0x100000

static void *screenshotBuffer(void) {
    const u64 past = (((u64)__bss_end__ + 0xfff) & ~0xfffull) + 0x9000;
    for (u32 i = 0; i < g_region_count; i++) {
        const MemoryInfo *m = &g_regions[i];
        if (m->addr >= past && m->type == 4 && m->perm == Perm_Rw &&
            m->size >= SCREENSHOT_SIZE)
            return (void *)m->addr;
    }
    return NULL;
}

// caps2:s 101: captures the screen as a JPEG into the buffer. Returns its size,
// or 0.
static u64 screenshot(Handle caps_handle, void *buffer) {
    put("screenshot: ");
    if (caps_handle == INVALID_HANDLE || !buffer) {
        put(caps_handle == INVALID_HANDLE ? "caps2:s not opened\n"
                                          : "no room\n");
        if (caps_handle != INVALID_HANDLE) svcCloseHandle(caps_handle);
        return 0;
    }
    Service caps;
    serviceCreate(&caps, caps_handle);
    const u32 in = 0x20200;
    u64 size = 0;
    const Result rc = serviceDispatchInOut(
        &caps, 101, in, size,
        .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out |
                         SfBufferAttr_HipcMapTransferAllowsNonSecure},
        .buffers = {{buffer, SCREENSHOT_SIZE}});
    serviceClose(&caps);
    if (R_FAILED(rc) || !size || size > SCREENSHOT_SIZE) {
        result("failed", rc);
        return 0;
    }
    dec(size);
    put(" bytes\n");
    return size;
}

// pgl's TerminateProcess: TIPC command 1 with the process ID.
static Result terminate(Handle pgl, u64 process) {
    TipcService service;
    tipcCreate(&service, pgl);
    const Result rc = tipcDispatchIn(&service, 1, process);
    tipcClose(&service);
    return rc;
}

typedef struct {
    u8 id[0x14];
} AttachmentId;

typedef struct {
    u32 id, type, offset, size;
} Field;

typedef struct {
    u32 version, field_count, category, reserved;
    Field fields[20];
    u64 data;
    u32 data_free, data_size;
} Context;

_Static_assert(sizeof(Context) == 0x160, "an erpt context is 0x160 bytes");

// erpt:c 15: submits an attachment. False if erpt refused it.
static bool submitAttachment(Service *erpt, const char *name, u32 name_size,
                             const void *data, u64 size, AttachmentId *out) {
    const u32 flags = 0x10000;
    return R_SUCCEEDED(serviceDispatchInOut(
        erpt, 15, flags, *out,
        .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                         SfBufferAttr_HipcMapAlias | SfBufferAttr_In},
        .buffers = {{name, name_size}, {data, size}}));
}

static Context g_context;
static char g_strings[0x20];
static u32 g_strings_length;

static void addString(u32 id, const char *s, u32 n) {
    g_context.fields[g_context.field_count++] =
        (Field){id, 4, g_strings_length, n};
    for (u32 i = 0; i < n; i++) g_strings[g_strings_length++] = s[i];
}

static void addTrue(u32 id) {
    g_context.fields[g_context.field_count++] = (Field){id, 10, 1, 0};
}

// Files the record and screenshot with creport's ErrorInfo fields. A game's
// report is invisible (type 1), another program's visible (type 0).
static void report(Handle erpt_handle, const void *jpeg, u64 jpeg_size) {
    if (erpt_handle == INVALID_HANDLE) return;
    Service erpt;
    serviceCreate(&erpt, erpt_handle);
    static AttachmentId attachments[2];
    u32 count = 0;
    static const char screenshot_name[] = "screenshot";
    if (jpeg_size &&
        submitAttachment(&erpt, screenshot_name, sizeof screenshot_name, jpeg,
                         jpeg_size, &attachments[count]))
        count++;
    static const char name[] = "crash-report.txt";
    if (submitAttachment(&erpt, name, sizeof name, g_text, g_length,
                         &attachments[count])) {
        count++;
        char code[10], program[17];
        errorCode(g_result, code);
        for (int i = 15; i >= 0; i--)
            program[15 - i] =
                "0123456789abcdef"[(g_process.program >> (4 * i)) & 15];
        program[16] = 0;
        g_context.category = 1;  // ErrorInfo
        addTrue(751);            // CrashReportFlag
        addString(10, code, 9);  // ErrorCode
        addString(115, program, sizeof program);  // ProgramId
        addTrue(116);                             // AbortFlag
        if (isGame()) {
            addTrue(477);  // ApplicationAbortFlag
        } else {
            addTrue(118);  // FatalFlag
            addTrue(476);  // SystemAbortFlag
        }
        g_context.data_size = g_strings_length;
        const struct {
            u32 type, result, flags;
        } in = {isGame() ? 1 : 0, 0, 1};
        serviceDispatchIn(
            &erpt, 10, in,
            .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                             SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                             SfBufferAttr_HipcMapAlias | SfBufferAttr_In},
            .buffers = {{&g_context, sizeof g_context},
                        {g_strings, g_strings_length},
                        {attachments, count * sizeof *attachments}});
    }
    serviceClose(&erpt);
}

// Errors the system handles itself, so the process isn't ended here: 2002-2000
// to 2999 and 3500 to 4999 from a game, and 2011-0301 from any program.
static bool leftToSystem(void) {
    const u32 module = g_result & 0x1ff, description = (g_result >> 9) & 0x1fff;
    if ((g_result & 0x3fffff) == 0x25a0b) return true;
    return isGame() && module == 2 &&
           ((description >= 2000 && description < 3000) ||
            (description >= 3500 && description < 5000));
}

// ---- entry ------------------------------------------------------------------

// The end of this module. Its code, read-only data and data are contiguous.
static u64 moduleEnd(u64 self) {
    u64 end = self;
    for (u32 i = 0; i < g_region_count; i++)
        if (g_regions[i].addr == end &&
            (g_regions[i].type == 3 || g_regions[i].type == 4))
            end = g_regions[i].addr + g_regions[i].size;
    return end;
}

void rtld_main(u8 *self, const u64 *dynamic, u64 x0, u64 x1) {
    relocate(self, dynamic);
    readOwnMap();
    put("kaihen-creport " KAIHEN_VERSION "\nx0 ");
    hex(x0, 16);
    put(" x1 ");
    hex(x1, 16);
    put("\n");
    const u64 process = findCrashedProcess(moduleEnd((u64)self));
    if (process) {
        put("\ncrashed process ");
        dec(process);
        put("\n");
        Handle debug = INVALID_HANDLE;
        const Result rc = svcDebugActiveProcess(&debug, process);
        result("attach", rc);
        if (R_SUCCEEDED(rc)) {
            readEvents(debug);
            readMemory(debug, false);
            findModuleBases(debug);
            printModules(debug);
            g_result = crashResult(debug);
            readThreads(debug);
            readMemory(debug, true);
            result("\nclose", svcCloseHandle(debug));
        }
    } else {
        put("\ncreport's memory (address size type attr perm):\n");
        for (u32 i = 0; i < g_region_count; i++) {
            const MemoryInfo *r = &g_regions[i];
            hex(r->addr, 16);
            put(" ");
            hex(r->size, 10);
            put(" ");
            hex(r->type, 8);
            put(" ");
            hex(r->attr, 2);
            put(" ");
            hex(r->perm, 2);
            put("\n");
        }
    }
    if (!g_result) g_result = isGame() ? 0x2a2 : 0x4a2;
    Handle pgl, erpt, caps;
    getServices(&pgl, &erpt, &caps);
    put(pgl == INVALID_HANDLE ? "\npgl: not opened\n" : "\npgl: opened\n");
    const bool end = process && g_terminate && !leftToSystem();
    if (!process || !g_terminate) {
        put("process end not requested\n");
    } else if (!end) {
        put("process left to the system's error handling\n");
    } else if (isGame()) {
        put("will end process\n");
    } else if (pgl != INVALID_HANDLE) {
        result("process ended", terminate(pgl, process));
        pgl = INVALID_HANDLE;
    }
    void *jpeg = NULL;
    u64 jpeg_size = 0;
    if (process && isGame() && g_screenshot) {
        jpeg = screenshotBuffer();
        jpeg_size = screenshot(caps, jpeg);
    } else if (caps != INVALID_HANDLE) {
        svcCloseHandle(caps);
    }
    report(erpt, jpeg, jpeg_size);

    if (pgl != INVALID_HANDLE) {
        if (end && isGame()) terminate(pgl, process);
        else svcCloseHandle(pgl);
    }
}
