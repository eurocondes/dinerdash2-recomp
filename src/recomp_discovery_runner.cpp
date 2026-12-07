// recomp_discovery_runner.cpp — Native ARM64 Runner & RECOMP_DISCOVERY Harness for Diner Dash 2
// Links the translated C files of dinerdash2.exe and pflib.dll with the recomp-kit ARM64 runtime,
// DirectX shims, interpreter fallback, and discovery engine.
// Observes real execution milestones without replacing any original game logic with stubs.

#include "game_config.h"
#include "guest.h"
#include "loader.h"
#include "memory.h"
#include "imports.h"
#include "discovery.h"
#include "win32.h"
#include "../dx/dx.h"
#include "../dx/host_api.h"
#include "../host/boot.h"
#include "../host/d3d_render.h"
#include "../host/compositor.h"
#include "../host/present.h"
#include "../platform/os.h"
#include "mac_window.h"

#include <execinfo.h>
#include <inttypes.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unistd.h>
#include <vector>
#include <signal.h>
#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <unordered_set>

#include "x86.h"

static int32_t exe_lookup(uint32_t target) {
    uint32_t lo = 0, hi = recomp_func_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (recomp_func_addrs[mid] < target)
            lo = mid + 1;
        else
            hi = mid;
    }
    return (lo < recomp_func_count && recomp_func_addrs[lo] == target) ? (int32_t)lo : -1;
}

namespace {

// --- Extra Win32 shims imported by pflib.dll ---------------------------------

uint32_t g_guid_seq = 1;

void shim_CoCreateGuid(X86 *c) {
    uint32_t pguid = arg(c, 0);
    if (!pguid || !gm_valid(pguid, 16)) {
        set_eax(c, 0x80070057u); // E_INVALIDARG
        return;
    }
    uint32_t seq = g_guid_seq++;
    wr32(pguid + 0, 0x44443200u + seq);
    wr16(pguid + 4, 0x2006u);
    wr16(pguid + 6, 0x4000u | (uint16_t)(seq & 0x0fffu));
    wr8(pguid + 8, 0x80u);
    wr8(pguid + 9, 0x50u);
    wr8(pguid + 10, 0x46u);
    wr8(pguid + 11, 0x4cu);
    wr8(pguid + 12, 0x49u);
    wr8(pguid + 13, 0x42u);
    wr8(pguid + 14, (uint8_t)((seq >> 8) & 0xffu));
    wr8(pguid + 15, (uint8_t)(seq & 0xffu));
    set_eax(c, 0); // S_OK
}

void shim_SetMenuItemInfoA(X86 *c) {
    set_eax(c, 1);
}

void shim_CopyRect(X86 *c) {
    uint32_t dst = arg(c, 0), src = arg(c, 1);
    if (!dst || !src || !gm_valid(dst, 16) || !gm_valid(src, 16)) {
        set_eax(c, 0);
        return;
    }
    for (uint32_t off = 0; off < 16; off += 4)
        wr32(dst + off, rd32(src + off));
    set_eax(c, 1);
}

void shim_OffsetRect(X86 *c) {
    uint32_t rc = arg(c, 0);
    int32_t dx = (int32_t)arg(c, 1), dy = (int32_t)arg(c, 2);
    if (!rc || !gm_valid(rc, 16)) {
        set_eax(c, 0);
        return;
    }
    wr32(rc + 0, (uint32_t)((int32_t)rd32(rc + 0) + dx));
    wr32(rc + 4, (uint32_t)((int32_t)rd32(rc + 4) + dy));
    wr32(rc + 8, (uint32_t)((int32_t)rd32(rc + 8) + dx));
    wr32(rc + 12, (uint32_t)((int32_t)rd32(rc + 12) + dy));
    set_eax(c, 1);
}

void shim_MoveWindow(X86 *c) {
    set_eax(c, 1);
}

void shim_SetClassLongA(X86 *c) {
    set_eax(c, 0);
}

void shim_TrackMouseEvent(X86 *c) {
    set_eax(c, 1);
}

void shim_DrawTextA(X86 *c) {
    set_eax(c, 16);
}

void shim_wsprintfA(X86 *c) {
    uint32_t out = arg(c, 0);
    std::string fmt = gm_str(arg(c, 1), 4096);
    uint32_t va = c->r[R_ESP] + 12;
    std::string res;
    size_t i = 0;
    while (i < fmt.size()) {
        char ch = fmt[i++];
        if (ch != '%') {
            res.push_back(ch);
            continue;
        }
        if (i < fmt.size() && fmt[i] == '%') {
            res.push_back('%');
            ++i;
            continue;
        }
        while (i < fmt.size() && (fmt[i] == '-' || fmt[i] == '+' || fmt[i] == '0' ||
                                  fmt[i] == ' ' || fmt[i] == '#' ||
                                  (fmt[i] >= '0' && fmt[i] <= '9') || fmt[i] == '.'))
            ++i;
        if (i < fmt.size() && (fmt[i] == 'l' || fmt[i] == 'h' || fmt[i] == 'I'))
            ++i;
        if (i >= fmt.size())
            break;
        char spec = fmt[i++];
        uint32_t v = rd32(va);
        va += 4;
        char buf[64];
        switch (spec) {
        case 's':
        case 'S':
            res += v ? gm_str(v, 4096) : "(null)";
            break;
        case 'd':
        case 'i':
            snprintf(buf, sizeof(buf), "%" PRId32, (int32_t)v);
            res += buf;
            break;
        case 'u':
            snprintf(buf, sizeof(buf), "%" PRIu32, v);
            res += buf;
            break;
        case 'x':
            snprintf(buf, sizeof(buf), "%" PRIx32, v);
            res += buf;
            break;
        case 'X':
            snprintf(buf, sizeof(buf), "%" PRIX32, v);
            res += buf;
            break;
        case 'c':
        case 'C':
            res.push_back((char)(v & 0xff));
            break;
        default:
            break;
        }
    }
    if (out && gm_valid(out, res.size() + 1))
        gm_put_str(out, res.c_str(), res.size() + 1);
    set_eax(c, (uint32_t)res.size());
}

void shim_lstrcpynA(X86 *c) {
    uint32_t dst = arg(c, 0), src = arg(c, 1), maxlen = arg(c, 2);
    if (!dst || !maxlen) {
        set_eax(c, 0);
        return;
    }
    std::string s = src ? gm_str(src, maxlen) : "";
    gm_put_str(dst, s.c_str(), maxlen);
    set_eax(c, dst);
}

void shim_GetWindowsDirectoryA(X86 *c) {
    uint32_t buf = arg(c, 0), sz = arg(c, 1);
    const char *win = "C:\\WINDOWS";
    if (buf && sz > 0)
        gm_put_str(buf, win, sz);
    set_eax(c, (uint32_t)strlen(win));
}

void shim_FormatMessageA(X86 *c) {
    uint32_t flags = arg(c, 0), buf = arg(c, 4), sz = arg(c, 5);
    if ((flags & 0x00000100u) == 0 && buf && sz > 0) {
        gm_put_str(buf, "OK", sz);
        set_eax(c, 2);
        return;
    }
    set_eax(c, 0);
}

void shim_WritePrivateProfileStringA(X86 *c) {
    set_eax(c, 1);
}

const ImportShim g_dd2_extra_shims[] = {
    {"ole32.dll", "CoCreateGuid", 1, shim_CoCreateGuid},
    {"USER32.dll", "SetMenuItemInfoA", 4, shim_SetMenuItemInfoA},
    {"USER32.dll", "CopyRect", 2, shim_CopyRect},
    {"USER32.dll", "OffsetRect", 3, shim_OffsetRect},
    {"USER32.dll", "MoveWindow", 6, shim_MoveWindow},
    {"USER32.dll", "SetClassLongA", 3, shim_SetClassLongA},
    {"USER32.dll", "TrackMouseEvent", 1, shim_TrackMouseEvent},
    {"USER32.dll", "DrawTextA", 5, shim_DrawTextA},
    {"USER32.dll", "wsprintfA", ARGC_CDECL, shim_wsprintfA},
    {"KERNEL32.dll", "lstrcpynA", 3, shim_lstrcpynA},
    {"KERNEL32.dll", "GetWindowsDirectoryA", 2, shim_GetWindowsDirectoryA},
    {"KERNEL32.dll", "FormatMessageA", 7, shim_FormatMessageA},
    {"KERNEL32.dll", "WritePrivateProfileStringA", 4, shim_WritePrivateProfileStringA},
    {"KERNEL32.dll", "CreatePipe", 4, nullptr},
    {"KERNEL32.dll", "PeekNamedPipe", 6, nullptr},
    {"KERNEL32.dll", "GetExitCodeProcess", 2, nullptr},
    {"WININET.dll", "InternetOpenA", 5, nullptr},
    {"WININET.dll", "InternetOpenUrlA", 6, nullptr},
    {"WININET.dll", "InternetConnectA", 8, nullptr},
    {"WININET.dll", "InternetCloseHandle", 1, nullptr},
    {"WININET.dll", "InternetReadFile", 4, nullptr},
    {"WININET.dll", "InternetQueryDataAvailable", 4, nullptr},
    {"WININET.dll", "InternetSetOptionA", 4, nullptr},
    {"WININET.dll", "InternetQueryOptionA", 4, nullptr},
    {"WININET.dll", "InternetCrackUrlA", 4, nullptr},
    {"WININET.dll", "HttpOpenRequestA", 8, nullptr},
    {"WININET.dll", "HttpAddRequestHeadersA", 4, nullptr},
    {"WININET.dll", "HttpSendRequestA", 5, nullptr},
    {"WININET.dll", "HttpQueryInfoA", 5, nullptr},
};

struct Milestone {
    uint32_t addr;
    const char *name;
    uint32_t hits;
};

Milestone g_milestones[] = {
    {0x1009f5c6u, "pflib!_DllMainCRTStartup", 0},
    {0x00444168u, "dinerdash2!_WinMainCRTStartup", 0},
    {0x004244e0u, "dinerdash2!WinMain", 0},
    {0x1003e780u, "pflib!PlayFirstExec", 0},
    {0x1003e550u, "pflib!CreatePlatformData", 0},
    {0x1003c0e0u, "pflib!TPlatform::TPlatform", 0},
    {0x100792b0u, "pflib!lua_open", 0},
    {0x10078e90u, "pflib!f_luaopen", 0},
    {0x1003da00u, "pflib!TPlatform::CreateApplicationWindow", 0},
    {0x1003d5b0u, "pflib!TPlatform::WndProc", 0},
    {0x1003b9f0u, "pflib!TPlatform::InitSound", 0},
    {0x1002de30u, "pflib!TPlatform::Init3d", 0},
    {0x00423d90u, "dinerdash2!PlayFirstMain", 0},
    {0x00432ca0u, "dinerdash2!TSettings_Init", 0},
    {0x00418ca0u, "dinerdash2!TGame::ClassId", 0},
    {0x00415fc0u, "dinerdash2!TGameUILayer::ClassId", 0},
    {0x00417a50u, "dinerdash2!TGameTimer::ClassId", 0},
    {0x004072c0u, "dinerdash2!TCoinJar::ClassId", 0},
    {0x0042e1d0u, "dinerdash2!TPreLoader::ClassId", 0},
    {0x00431160u, "dinerdash2!TScreenFade::ClassId", 0},
    {0x100231d0u, "pflib!TScript::Acquire", 0},
    {0x100167a0u, "pflib!TScript::RunScript", 0},
    {0x10064a90u, "pflib!lua_dostring", 0},
    {0x10064740u, "pflib!luaL_loadfile", 0},
    {0x100648f0u, "pflib!luaL_loadbuffer", 0},
    {0x1006ed70u, "pflib!lua_load", 0},
    {0x100163b0u, "pflib!TScript::RunFunction", 0},
    {0x1006ec30u, "pflib!lua_pcall", 0},
    {0x10016af0u, "pflib!TScript::Resume", 0},
    {0x10016c10u, "pflib!TScript::Animate", 0},
    {0x10001bc0u, "pflib!TAnimTask::Pause", 0},
    {0x1003c7a0u, "pflib!TPlatform::GetEvent", 0},
    {0x10024700u, "pflib!TWindowManager::HandleEvent", 0},
    {0x10024470u, "pflib!TWindowManager::Draw", 0},
    {0x1003bb60u, "pflib!TPlatform::Begin2d", 0},
    {0x1003bbb0u, "pflib!TPlatform::End2d", 0},
    {0x00416d00u, "dinerdash2!TGame::OpenLevelIntro", 0},
    {0x00420400u, "dinerdash2!TLevelIntro::HandleEvent", 0},
    {0x00417040u, "dinerdash2!TGame::UpdateCustomerQueue", 0},
    {0x0041b050u, "dinerdash2!TGame::Update", 0},
    {0x0041c410u, "dinerdash2!TGame::Paint", 0},
    {0x00413bc0u, "dinerdash2!TFlo::Update", 0},
    {0x00403340u, "dinerdash2!TCook::Update", 0},
    {0x00422ad0u, "dinerdash2!TCustomerManager::SpawnNextCustomer", 0},
    {0x0040f230u, "dinerdash2!TCustomerGroup::Update", 0},
    {0x00423910u, "dinerdash2!TLevelOver::TLevelOver", 0},
    {0x004238f0u, "dinerdash2!TLevelOver::AnimTaskStep", 0},
    {0x00423430u, "dinerdash2!TLevelOver::Update", 0},
    {0x00422e60u, "dinerdash2!TLevelOver::ShowButtons", 0},
};

constexpr size_t kMilestoneCount = sizeof(g_milestones) / sizeof(g_milestones[0]);

constexpr size_t kRingSize = 64;
uint32_t g_recent_ring[kRingSize] = {};
uint64_t g_recent_seq = 0;
uint32_t g_presents = 0;
uint32_t g_menu_ready_frame = 0;
uint32_t g_levelintro_frame = 0;
uint32_t g_levelintro_static_draws = 0;
bool g_levelintro_dismissed = false;
uint32_t g_customer_spawn_frame = 0;

uint32_t g_recent_ret[kRingSize] = {};
uint32_t g_recent_esp[kRingSize] = {};

struct CachedOggPcm {
    uint32_t rate = 0;
    uint32_t channels = 0;
    uint32_t pcm_bytes = 0;
    double duration = 0.0;
    uint32_t pinned_guest_ptr = 0;
    std::vector<uint8_t> host_pcm;
};
static std::unordered_map<std::string, CachedOggPcm> g_ogg_pcm_cache;
static std::unordered_set<uint32_t> g_pinned_ogg_ptrs;
static uint64_t g_pinned_ogg_bytes = 0;
static constexpr uint64_t kMaxPinnedOggBytes = 48ull * 1024ull * 1024ull;

static std::string normalize_ogg_key(const std::string &raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch == '\\')
            out.push_back('/');
        else
            out.push_back((char)std::tolower(ch));
    }
    return out;
}

// --- Per-Frame & Per-Subsystem Profiler --------------------------------------
struct FrameProfile {
    uint32_t frame_idx = 0;
    double dt_ms = 0.0;
    double update_ms = 0.0;
    double paint_ms = 0.0;
    double event_ms = 0.0;
    double texload_ms = 0.0;
    double sound_ms = 0.0;
    double present_ms = 0.0;
    double cursor_ms = 0.0;
    double pump_ms = 0.0;
    double appkit_ms = 0.0;
    double sendev_ms = 0.0;
    double upload_ms = 0.0;
    double pump_yield_ms = 0.0;
    double sched_wait_ms = 0.0;
    double worker_run_ms = 0.0;
    uint32_t draws = 0;
    uint32_t tex_uploads = 0;
    uint32_t flushes = 0;
    uint32_t sound_plays = 0;
    uint32_t sound_kills = 0;
    uint32_t sound_streams = 0;
    uint32_t sched_handoffs = 0;
    uint32_t appkit_events = 0;
    uint32_t mouse_coalesced = 0;
};

static std::vector<FrameProfile> g_frame_profiles;
static uint64_t g_cur_update_ns = 0;
static uint64_t g_cur_paint_ns = 0;
static uint64_t g_cur_event_ns = 0;
static uint64_t g_cur_texload_ns = 0;
static uint64_t g_cur_sound_ns = 0;
static uint64_t g_cur_present_ns = 0;
static uint64_t g_cur_cursor_ns = 0;
static uint64_t g_cur_pump_ns = 0;
static uint32_t g_cur_sound_plays = 0;
static uint32_t g_cur_sound_kills = 0;
static uint32_t g_cur_sound_streams = 0;
static uint64_t g_last_frame_ns = 0;
static bool g_had_static_draw = false;
static uint32_t g_ev_active_depth = 0;
static uint64_t g_ev_active_start_ns = 0;
static uint32_t g_last_frame_draws = 0;
static uint32_t g_last_frame_tex = 0;
static uint32_t g_last_frame_flushes = 0;

struct TableCoord {
    uint32_t ptr = 0;
    int32_t x = 0;
    int32_t y = 0;
    int32_t seats = 0;
};
static std::vector<TableCoord> g_tables;
static std::vector<TableCoord> g_food_stations;

void crash_dump_handler(int sig) {
    printf("\n=== CRASH DUMP (sig=%d, total_calls=%" PRIu64 ") ===\n", sig, g_recent_seq);
    uint64_t count = g_recent_seq < kRingSize ? g_recent_seq : kRingSize;
    uint64_t start = g_recent_seq - count;
    for (uint64_t i = 0; i < count; ++i) {
        size_t slot = (start + i) & (kRingSize - 1);
        printf("  [-%02" PRIu64 "] addr=0x%08x ret=0x%08x esp=0x%08x\n",
               count - i, g_recent_ring[slot], g_recent_ret[slot], g_recent_esp[slot]);
    }
    X86 *c = guest_current_context();
    if (c) {
        uint32_t esp = c->r[R_ESP];
        printf("Stack around ESP=0x%08x:\n", esp);
        for (int off = -32; off <= 64; off += 4) {
            uint32_t a = esp + off;
            if (gm_valid(a, 4))
                printf("  [ESP%+03d = 0x%08x] = 0x%08x\n", off, a, rd32(a));
        }
    }
    fflush(stdout);
    os_exit_immediately(5);
}

void record_recent(uint32_t addr, X86 *c) {
    static bool installed = false;
    if (!installed) {
        installed = true;
        struct sigaction sa = {};
        sa.sa_handler = crash_dump_handler;
        sigaction(SIGSEGV, &sa, nullptr);
        sigaction(SIGBUS, &sa, nullptr);
    }
    uint64_t pos = g_recent_seq++;
    size_t slot = pos & (kRingSize - 1);
    g_recent_ring[slot] = addr;
    uint32_t esp = c->r[R_ESP];
    g_recent_esp[slot] = esp;
    g_recent_ret[slot] = (esp + 4 <= GUEST_SIZE) ? rd32(esp) : 0;
}

void record_milestone_hit(uint32_t addr, X86 *c) {
    record_recent(addr, c);
    if (addr == 0x00416d00u && g_levelintro_frame == 0) {
        g_levelintro_frame = g_presents;
        printf("[auto] OpenLevelIntro hit at frame %u\n", g_presents);
        fflush(stdout);
    }
    if (addr == 0x00420400u && !g_levelintro_dismissed) {
        g_levelintro_dismissed = true;
        printf("[auto] TLevelIntro::HandleEvent hit at frame %u\n", g_presents);
        fflush(stdout);
    }
    if (addr == 0x0040f230u) {
        if (g_customer_spawn_frame == 0) {
            g_customer_spawn_frame = g_presents;
            printf("[auto] TCustomerGroup::Update first hit at frame %u\n", g_presents);
            fflush(stdout);
        }
        uint32_t tptr = c->r[R_ECX];
        if (tptr && gm_valid(tptr, 0xd0)) {
            bool known = false;
            for (const auto &t : g_tables)
                if (t.ptr == tptr) { known = true; break; }
            if (!known && g_tables.size() < 16) {
                int32_t seats = (int32_t)rd32(tptr + 0xc);
                int32_t tx = (int32_t)rd32(tptr + 0x14);
                int32_t ty = (int32_t)rd32(tptr + 0x18);
                if (tx > 50 && tx < 780 && ty > 50 && ty < 580) {
                    g_tables.push_back({tptr, tx, ty, seats});
                    printf("[auto] Discovered Table #%zu (%d seats) at (%d, %d) ptr=0x%08x\n",
                           g_tables.size(), seats, tx, ty, tptr);
                    fflush(stdout);
                }
            }
        }
    }
    for (size_t i = 0; i < kMilestoneCount; ++i) {
        if (g_milestones[i].addr == addr) {
            uint32_t hit = ++g_milestones[i].hits;
            if (hit <= 10) {
                uint32_t esp = c->r[R_ESP];
                uint32_t ret = (esp + 16 <= GUEST_SIZE) ? rd32(esp) : 0;
                uint32_t a0 = (esp + 16 <= GUEST_SIZE) ? rd32(esp + 4) : 0;
                uint32_t a1 = (esp + 16 <= GUEST_SIZE) ? rd32(esp + 8) : 0;
                uint32_t a2 = (esp + 16 <= GUEST_SIZE) ? rd32(esp + 12) : 0;
                auto peek_str = [](uint32_t p) -> std::string {
                    if (p < 0x00400000u || p >= GUEST_SIZE - 64)
                        return "";
                    std::string s;
                    for (int k = 0; k < 60; ++k) {
                        uint8_t ch = g_mem[p + k];
                        if (ch == 0)
                            break;
                        if (ch < 32 || ch > 126)
                            return "";
                        s.push_back((char)ch);
                    }
                    return s.size() >= 3 ? s : "";
                };
                std::string s0 = peek_str(a0);
                std::string s1 = peek_str(a1);
                std::string s2 = peek_str(a2);
                std::string scx = peek_str(c->r[R_ECX]);
                printf("[milestone #%u] 0x%08x %s (ret=0x%08x esp=0x%08x ecx=0x%08x args=[0x%08x, 0x%08x, 0x%08x])",
                       hit, addr, g_milestones[i].name, ret, esp, c->r[R_ECX], a0, a1, a2);
                if (!s0.empty())
                    printf(" a0=\"%s\"", s0.c_str());
                if (!s1.empty())
                    printf(" a1=\"%s\"", s1.c_str());
                if (!s2.empty())
                    printf(" a2=\"%s\"", s2.c_str());
                if (!scx.empty())
                    printf(" ecx=\"%s\"", scx.c_str());
                printf("\n");
                fflush(stdout);
            }
            break;
        }
    }
}

void exe_trace_hook(X86 *c, uint32_t idx) {
    uint32_t addr = recomp_func_addrs[idx];
    if (!recomp_env("WINDOW") || recomp_env("AUTO_PLAY") || recomp_env("TRACE_MILESTONES"))
        record_milestone_hit(addr, c);
    if (addr == 0x0041b050u || addr == 0x0041c410u || addr == 0x00441c60u) {
        uint64_t t0 = os_monotonic_ns();
        recomp_base_ptrs[idx](c);
        uint64_t dt = os_monotonic_ns() - t0;
        if (addr == 0x0041b050u)
            g_cur_update_ns += dt;
        else if (addr == 0x0041c410u)
            g_cur_paint_ns += dt;
        else
            g_cur_texload_ns += dt;
        return;
    }
    recomp_base_ptrs[idx](c);
}

void pflib_trace_hook(X86 *c, uint32_t idx) {
    const RecompModule *m = recomp_module_named("pflib.dll");
    if (!m)
        return;
    uint32_t addr = m->func_addrs[idx];
    if (addr == 0x1002b050u) {
        // _WriteDbg__YAXPADZZ: skip synchronous fopen/fseek/fprintf/fflush/fclose on logfile.txt
        // and OutputDebugStringA during windowed gameplay unless explicitly requested.
        uint32_t esp = c->r[R_ESP];
        if (recomp_env("WINDOW") && !recomp_env("AUTO_PLAY") && !recomp_env("WRITE_LOGFILE")) {
            c->eip = rd32(esp);
            c->r[R_ESP] = esp + 4u;
            recomp_return(c);
            return;
        }
        uint32_t ret = (esp + 8 <= GUEST_SIZE) ? rd32(esp) : 0;
        uint32_t fmt_va = (esp + 8 <= GUEST_SIZE) ? rd32(esp + 4) : 0;
        std::string fmt = fmt_va ? gm_str(fmt_va, 2048) : "";
        uint32_t va = esp + 8;
        std::string res;
        size_t i = 0;
        while (i < fmt.size()) {
            char ch = fmt[i++];
            if (ch != '%') {
                res.push_back(ch);
                continue;
            }
            if (i < fmt.size() && fmt[i] == '%') {
                res.push_back('%');
                ++i;
                continue;
            }
            while (i < fmt.size() && (fmt[i] == '-' || fmt[i] == '+' || fmt[i] == '0' ||
                                      fmt[i] == ' ' || fmt[i] == '#' ||
                                      (fmt[i] >= '0' && fmt[i] <= '9') || fmt[i] == '.'))
                ++i;
            if (i < fmt.size() && (fmt[i] == 'l' || fmt[i] == 'h' || fmt[i] == 'I'))
                ++i;
            if (i >= fmt.size())
                break;
            char spec = fmt[i++];
            char buf[64];
            if (spec == 'f' || spec == 'g' || spec == 'e') {
                uint64_t bits = ((uint64_t)rd32(va + 4) << 32) | rd32(va);
                va += 8;
                double dv = 0.0;
                memcpy(&dv, &bits, sizeof(dv));
                snprintf(buf, sizeof(buf), "%g", dv);
                res += buf;
                continue;
            }
            uint32_t v = rd32(va);
            va += 4;
            switch (spec) {
            case 's':
            case 'S':
                res += v ? gm_str(v, 2048) : "(null)";
                break;
            case 'd':
            case 'i':
                snprintf(buf, sizeof(buf), "%" PRId32, (int32_t)v);
                res += buf;
                break;
            case 'u':
                snprintf(buf, sizeof(buf), "%" PRIu32, v);
                res += buf;
                break;
            case 'x':
            case 'p':
                snprintf(buf, sizeof(buf), "0x%" PRIx32, v);
                res += buf;
                break;
            case 'X':
                snprintf(buf, sizeof(buf), "0x%" PRIX32, v);
                res += buf;
                break;
            case 'c':
                res.push_back((char)(v & 0xff));
                break;
            default:
                break;
            }
        }
        while (!res.empty() && (res.back() == '\n' || res.back() == '\r'))
            res.pop_back();
        if (res.find("Load time:") != std::string::npos && g_menu_ready_frame == 0) {
            g_menu_ready_frame = g_presents + 6;
            printf("[auto] Preloader finished at frame %u -> menu_ready_frame=%u\n",
                   g_presents, g_menu_ready_frame);
            fflush(stdout);
        }
        if (res.find("TEXT CALLIBRATION PIXELS") == std::string::npos) {
            static uint32_t dbg_count = 0;
            if (++dbg_count <= 300) {
                printf("[WriteDbg #%u ret=0x%08x] %s\n", dbg_count, ret, res.c_str());
                fflush(stdout);
            }
        }
        if (!recomp_env("WRITE_LOGFILE")) {
            c->eip = rd32(esp);
            c->r[R_ESP] = esp + 4u;
            recomp_return(c);
            return;
        }
    }
    if (g_menu_ready_frame > 0 && g_presents >= g_menu_ready_frame && (!recomp_env("WINDOW") || recomp_env("TRACE_UI"))) {
        if (addr == 0x10024700u) {
            uint32_t ev = rd32(c->r[R_ESP] + 4);
            if (ev && gm_valid(ev, 20) && rd32(ev) != 2 && rd32(ev) != 1) {
                printf("[ev frame=%u] TWindowManager::HandleEvent type=%u sub=%u x=%d y=%d flags=0x%x\n",
                       g_presents, rd32(ev), rd32(ev + 4), (int32_t)rd32(ev + 8), (int32_t)rd32(ev + 12), rd32(ev + 16));
                fflush(stdout);
            }
        }
    }
    if (addr == 0x1003a970u) {
        // Retire redundant background software cursor thread (0x1003a970) cleanly on entry.
        uint32_t esp = c->r[R_ESP];
        c->r[R_EAX] = 0;
        c->eip = rd32(esp);
        c->r[R_ESP] = esp + 8u;
        recomp_return(c);
        return;
    }
    if (addr == 0x1002c8f0u) {
        // When TDXContext::UpdateCursor is called from WM_MOUSEMOVE (arg3 == 0) during active
        // gameplay, update the stored cursor coordinates [ECX + 0x368 / 0x36c] without locking
        // TDXContextMouseMutex or doing 4 primary-surface Blts + Lock/Unlock mid-frame, because
        // TDXContext::Present (arg3 == 1) already draws the cursor every frame at 60 Hz.
        uint32_t esp = c->r[R_ESP];
        uint32_t ecx = c->r[R_ECX];
        if (gm_valid(esp + 16, 4) && ecx && gm_valid(ecx + 0x3b0u, 4)) {
            uint32_t out_pt = rd32(esp + 4);
            int32_t x = (int32_t)rd32(esp + 8);
            int32_t y = (int32_t)rd32(esp + 12);
            uint32_t from_present = rd32(esp + 16);
            if (!from_present && g_presents > 5 && rd32(ecx + 0x20u) != 0) {
                if (x >= 0 && y >= 0) {
                    wr32(ecx + 0x368u, (uint32_t)x);
                    wr32(ecx + 0x36cu, (uint32_t)y);
                }
                if (out_pt && gm_valid(out_pt, 8)) {
                    wr32(out_pt + 0, rd32(ecx + 0x368u));
                    wr32(out_pt + 4, rd32(ecx + 0x36cu));
                }
                c->r[R_EAX] = out_pt;
                c->eip = rd32(esp);
                c->r[R_ESP] = esp + 20u;
                recomp_return(c);
                return;
            }
        }
    }
    uint32_t prev_presents = g_presents;
    if (!recomp_env("WINDOW") || recomp_env("AUTO_PLAY") || recomp_env("TRACE_MILESTONES"))
        record_milestone_hit(addr, c);
    if (addr == 0x100451c0u) {
        // TOggSpooler::~TOggSpooler: keep pinned cached PCM blocks resident in guest heap.
        uint32_t ecx = c->r[R_ECX];
        if (ecx && gm_valid(ecx, 4)) {
            uint32_t pcm_ptr = rd32(ecx);
            if (pcm_ptr && g_pinned_ogg_ptrs.find(pcm_ptr) != g_pinned_ogg_ptrs.end())
                wr32(ecx, 0u);
        }
        m->base_ptrs[idx](c);
        return;
    }
    if (addr == 0x10045200u) {
        // TOggSpooler::Init: pre-decode into RAM (bStreamOnly = 0) and cache decoded PCM
        // so dynamic music segment chaining (cafe_music_a1..a6) and repeated streams do not
        // re-run x87 Vorbis decoding (35-103 ms) on the main thread.
        uint32_t esp = c->r[R_ESP];
        uint32_t ecx = c->r[R_ECX];
        if (gm_valid(esp + 8, 4))
            wr8(esp + 8, 0);
        std::string key;
        if (ecx && gm_valid(ecx, 0x20) && gm_valid(esp + 4, 4)) {
            uint32_t path_va = rd32(esp + 4);
            if (path_va)
                key = normalize_ogg_key(gm_str(path_va, 512));
        }
        if (!key.empty()) {
            auto it = g_ogg_pcm_cache.find(key);
            if (it != g_ogg_pcm_cache.end()) {
                const CachedOggPcm &ce = it->second;
                uint32_t dst_ptr = ce.pinned_guest_ptr;
                if (!dst_ptr && !ce.host_pcm.empty()) {
                    // Allocate via guest CRT operator new[] (0x100997f6) only if unpinned;
                    // pinned entries (the common case up to 48 MB) reuse dst_ptr directly.
                    dst_ptr = 0;
                }
                if (dst_ptr && gm_valid(dst_ptr, ce.pcm_bytes)) {
                    wr32(ecx + 0x00u, dst_ptr);
                    wr32(ecx + 0x04u, ce.rate);
                    wr32(ecx + 0x08u, ce.channels);
                    wr32(ecx + 0x0cu, 0u);
                    wrf64(ecx + 0x10u, ce.duration);
                    wr32(ecx + 0x18u, ce.pcm_bytes);
                    wr32(ecx + 0x1cu, 0u);
                    c->r[R_EAX] = (c->r[R_EAX] & 0xffffff00u) | 1u;
                    c->eip = rd32(esp);
                    c->r[R_ESP] = esp + 12u;
                    recomp_return(c);
                    return;
                }
            }
        }
        uint64_t t_ogg0 = boot_on_run_thread() ? os_monotonic_ns() : 0;
        m->base_ptrs[idx](c);
        if (t_ogg0 > 0)
            g_cur_sound_ns += (os_monotonic_ns() - t_ogg0);
        if (!key.empty() && (c->r[R_EAX] & 0xffu) != 0 && ecx && gm_valid(ecx, 0x20)) {
            uint32_t pcm_ptr = rd32(ecx + 0x00u);
            uint32_t pcm_bytes = rd32(ecx + 0x18u);
            if (pcm_ptr && pcm_bytes > 0 && gm_valid(pcm_ptr, pcm_bytes) &&
                g_pinned_ogg_bytes + pcm_bytes <= kMaxPinnedOggBytes) {
                CachedOggPcm ce;
                ce.rate = rd32(ecx + 0x04u);
                ce.channels = rd32(ecx + 0x08u);
                ce.duration = rdf64(ecx + 0x10u);
                ce.pcm_bytes = pcm_bytes;
                ce.pinned_guest_ptr = pcm_ptr;
                g_pinned_ogg_ptrs.insert(pcm_ptr);
                g_pinned_ogg_bytes += pcm_bytes;
                g_ogg_pcm_cache.emplace(std::move(key), std::move(ce));
            }
        }
        return;
    }
    if (addr == 0x10046ae0u || addr == 0x10046ed0u || addr == 0x10047080u ||
        addr == 0x10047150u || addr == 0x10047640u || addr == 0x10047cc0u ||
        addr == 0x10047fc0u || addr == 0x100490f0u || addr == 0x10049440u ||
        addr == 0x10049540u || addr == 0x10049b90u || addr == 0x10049ee0u ||
        addr == 0x1004a230u) {
        if (addr == 0x10046ed0u || addr == 0x10049ee0u) ++g_cur_sound_plays;
        if (addr == 0x10047150u || addr == 0x10047fc0u || addr == 0x1004a230u) ++g_cur_sound_kills;
        if (addr == 0x10049540u) ++g_cur_sound_streams;
        static __thread uint32_t t_snd_depth = 0;
        uint64_t t0 = (t_snd_depth++ == 0 && boot_on_run_thread()) ? os_monotonic_ns() : 0;
        m->base_ptrs[idx](c);
        if (--t_snd_depth == 0 && t0 > 0)
            g_cur_sound_ns += (os_monotonic_ns() - t0);
        return;
    }
    if (addr == 0x1003c7a0u || addr == 0x10024700u) {
        const bool on_run = boot_on_run_thread();
        if (on_run && g_ev_active_depth++ == 0)
            g_ev_active_start_ns = os_monotonic_ns();
        m->base_ptrs[idx](c);
        if (on_run && g_ev_active_depth > 0 && --g_ev_active_depth == 0 && g_ev_active_start_ns > 0) {
            uint64_t now = os_monotonic_ns();
            if (now > g_ev_active_start_ns)
                g_cur_event_ns += (now - g_ev_active_start_ns);
            g_ev_active_start_ns = 0;
        }
        return;
    }
    if (addr == 0x1002d590u || addr == 0x1002c8f0u) {
        uint64_t t0 = os_monotonic_ns();
        m->base_ptrs[idx](c);
        uint64_t dt = os_monotonic_ns() - t0;
        if (addr == 0x1002d590u)
            g_cur_present_ns += dt;
        else
            g_cur_cursor_ns += dt;
        return;
    }
    m->base_ptrs[idx](c);
    if (addr == 0x10024470u) {
        bool is_static = (g_presents == prev_presents);
        if (recomp_env("WINDOW")) {
            uint64_t t_pump0 = os_monotonic_ns();
            mac_window_pump(is_static);
            g_cur_pump_ns += (os_monotonic_ns() - t_pump0);
            if (mac_window_should_close() && !boot_close_requested()) {
                host_post_message(host_main_window(), 0x0012 /* WM_QUIT */, 0, 0);
                boot_request_close("user closed macOS window");
            }
        }
        if (is_static) {
            g_had_static_draw = true;
            boot_clock_advance();
            if (g_levelintro_frame > 0 && !g_levelintro_dismissed && recomp_env("AUTO_PLAY") &&
                g_presents >= g_levelintro_frame + 30) {
                ++g_levelintro_static_draws;
                uint32_t hwnd = host_main_window();
                if (hwnd && (g_levelintro_static_draws == 6 || g_levelintro_static_draws == 30)) {
                    printf("[auto] frame %u (static draw %u): clicking Let's Play on levelintro.lua (449, 526)\n",
                           g_presents, g_levelintro_static_draws);
                    fflush(stdout);
                    host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, 0, 449, 526);
                    host_post_client_mouse_message(hwnd, 0x0201 /* WM_LBUTTONDOWN */, 1, 449, 526);
                } else if (hwnd && (g_levelintro_static_draws == 10 || g_levelintro_static_draws == 34)) {
                    host_post_client_mouse_message(hwnd, 0x0202 /* WM_LBUTTONUP */, 0, 449, 526);
                    host_post_key_message(0x0102 /* WM_CHAR */, 0x0d /* VK_RETURN */, 0);
                }
            }
        }
    }
}

void install_milestone_observers() {
    const bool lightweight_window =
        recomp_env("WINDOW") && !recomp_env("AUTO_PLAY") && !recomp_env("TRACE_MILESTONES");
    if (!lightweight_window) {
        for (size_t i = 0; i < kMilestoneCount; ++i) {
            int32_t idx = exe_lookup(g_milestones[i].addr);
            if (idx >= 0) {
                recomp_hook_ptrs[idx] = exe_trace_hook;
                __atomic_store_n(&recomp_hooked[idx], 1, __ATOMIC_RELEASE);
            }
        }
        int32_t tex_idx = exe_lookup(0x00441c60u);
        if (tex_idx >= 0) {
            recomp_hook_ptrs[tex_idx] = exe_trace_hook;
            __atomic_store_n(&recomp_hooked[tex_idx], 1, __ATOMIC_RELEASE);
        }
    } else {
        // Hook TGame::Update, TGame::Paint, and TAnimatedTexture::LoadTextures for lightweight profiling
        for (uint32_t target : {0x0041b050u, 0x0041c410u, 0x00441c60u}) {
            int32_t idx = exe_lookup(target);
            if (idx >= 0) {
                recomp_hook_ptrs[idx] = exe_trace_hook;
                __atomic_store_n(&recomp_hooked[idx], 1, __ATOMIC_RELEASE);
            }
        }
    }
    if (const RecompModule *pflib = recomp_module_named("pflib.dll")) {
        auto hook_pflib = [&](uint32_t target) {
            uint32_t lo = 0, hi = pflib->func_count;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2;
                if (pflib->func_addrs[mid] < target)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            if (lo < pflib->func_count && pflib->func_addrs[lo] == target) {
                pflib->hook_ptrs[lo] = pflib_trace_hook;
                __atomic_store_n(&pflib->hooked[lo], 1, __ATOMIC_RELEASE);
            }
        };
        hook_pflib(0x1003a970u); // Retire background cursor thread
        hook_pflib(0x1002b050u); // Skip synchronous logfile.txt disk I/O in _WriteDbg
        hook_pflib(0x100451c0u); // TOggSpooler::~TOggSpooler (preserve pinned PCM cache)
        hook_pflib(0x10045200u); // TOggSpooler::Init (pre-decode & cache Ogg PCM in RAM)
        hook_pflib(0x10046ae0u); // TSound::Get
        hook_pflib(0x10046ed0u); // TSound::Play
        hook_pflib(0x10047080u); // TSound::Pause
        hook_pflib(0x10047150u); // TSound::Kill
        hook_pflib(0x10047640u); // TSound::SetCompleteAction
        hook_pflib(0x10047cc0u); // TSound::~TSound
        hook_pflib(0x10047fc0u); // TSoundManager::KillAllSounds
        hook_pflib(0x100490f0u); // TSoundManager::InternalHandleNotifications
        hook_pflib(0x10049440u); // TSoundManager::HandleNotifications
        hook_pflib(0x10049540u); // TSoundStream::Stream
        hook_pflib(0x10049b90u); // TSoundStream::Init
        hook_pflib(0x10049ee0u); // TSoundStream::Play
        hook_pflib(0x1004a230u); // TSoundStream::Kill
        hook_pflib(0x1003c7a0u); // TPlatform::GetEvent
        hook_pflib(0x10024700u); // TWindowManager::HandleEvent
        hook_pflib(0x1002d590u); // TDXContext::Present
        hook_pflib(0x1002c8f0u); // TDXContext::UpdateCursor
        hook_pflib(0x10024470u); // TWindowManager::Draw (for static window pump)
        if (!lightweight_window) {
            for (size_t i = 0; i < kMilestoneCount; ++i)
                hook_pflib(g_milestones[i].addr);
        }
    }
}

double g_max_seconds = 10.0;
uint32_t g_max_frames = 30;

void runner_tick() {
    static uint32_t last_injected_frame = 0;
    uint32_t hwnd = host_main_window();
    if (hwnd && g_presents != last_injected_frame && recomp_env("AUTO_PLAY") && g_menu_ready_frame > 0) {
        last_injected_frame = g_presents;
        uint32_t f0 = g_menu_ready_frame;
        auto move_to = [&](int32_t x, int32_t y) {
            host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, 0, x, y);
        };
        auto click_at = [&](int32_t x, int32_t y) {
            host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, 0, x, y);
            host_post_client_mouse_message(hwnd, 0x0201 /* WM_LBUTTONDOWN */, 1, x, y);
        };
        auto release_at = [&](int32_t x, int32_t y) {
            host_post_client_mouse_message(hwnd, 0x0202 /* WM_LBUTTONUP */, 0, x, y);
        };
        if (g_presents == f0) {
            printf("[auto] frame %u: hover Story Mode (170, 295)\n", g_presents);
            move_to(170, 295);
        } else if (g_presents == f0 + 3) {
            printf("[auto] frame %u: click Story Mode (170, 295)\n", g_presents);
            click_at(170, 295);
        } else if (g_presents == f0 + 5) {
            release_at(170, 295);
        } else if (recomp_env("FRESH_PROFILE")) {
            if (g_presents == f0 + 18) {
                printf("[auto] frame %u: typing 'Flo' into entername.lua\n", g_presents);
                host_post_key_message(0x0102 /* WM_CHAR */, 'F', 0);
                host_post_key_message(0x0102 /* WM_CHAR */, 'l', 0);
                host_post_key_message(0x0102 /* WM_CHAR */, 'o', 0);
            } else if (g_presents == f0 + 28) {
                printf("[auto] frame %u: pressing Enter on entername.lua\n", g_presents);
                host_post_key_message(0x0102 /* WM_CHAR */, 0x0d /* VK_RETURN */, 0);
            } else if (g_presents == f0 + 48) {
                printf("[auto] frame %u: clicking Next on comic_1_1.lua (741, 534)\n", g_presents);
                click_at(741, 534);
            } else if (g_presents == f0 + 50) {
                release_at(741, 534);
            } else if (g_presents == f0 + 68) {
                printf("[auto] frame %u: clicking Next on comic_1_2.lua (741, 534)\n", g_presents);
                click_at(741, 534);
            } else if (g_presents == f0 + 70) {
                release_at(741, 534);
            } else if (g_presents == f0 + 88) {
                printf("[auto] frame %u: clicking Play on chooserestaurant.lua (400, 570)\n", g_presents);
                click_at(400, 570);
            } else if (g_presents == f0 + 90) {
                release_at(400, 570);
            }
        } else {
            if (g_presents == f0 + 18) {
                printf("[auto] frame %u: clicking Play on chooserestaurant.lua (400, 570)\n", g_presents);
                click_at(400, 570);
            } else if (g_presents == f0 + 20) {
                release_at(400, 570);
            }
        }
        if (g_levelintro_frame > 0 && !g_levelintro_dismissed) {
            uint32_t dt_intro = g_presents - g_levelintro_frame;
            if (dt_intro == 6 || dt_intro == 42) {
                printf("[auto] frame %u: pressing Enter on levelintro.lua (letsplay)\n", g_presents);
                host_post_key_message(0x0102 /* WM_CHAR */, 0x0d /* VK_RETURN */, 0);
            } else if (dt_intro == 44 || dt_intro == 80) {
                printf("[auto] frame %u: clicking Let's Play on levelintro.lua (449, 526)\n", g_presents);
                click_at(449, 526);
            } else if (dt_intro == 46 || dt_intro == 82) {
                release_at(449, 526);
            }
        }
        if (g_customer_spawn_frame > 0 && g_presents >= g_customer_spawn_frame + 10) {
            uint32_t rel = g_presents - (g_customer_spawn_frame + 10);
            uint32_t cycle = rel % 40;
            uint32_t step = rel / 40;
            // Seat waiting customer groups across all discovered tables, click tables, ticket station, food counter, and move mouse continuously!
            int32_t tx = 550, ty = 265;
            if (!g_tables.empty()) {
                const auto &t = g_tables[step % g_tables.size()];
                tx = t.x;
                ty = t.y;
            }
            if (cycle == 0) {
                click_at(75, 450);
            } else if (cycle == 2) {
                host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, 1, 250, 350);
            } else if (cycle == 4) {
                host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, 1, tx, ty);
            } else if (cycle == 6) {
                release_at(tx, ty);
            } else if (cycle == 12) {
                click_at(tx, ty);
            } else if (cycle == 14) {
                release_at(tx, ty);
            } else if (cycle == 20) {
                // Click ticket station / food counter area
                click_at(225, 115);
            } else if (cycle == 22) {
                release_at(225, 115);
            } else if (cycle == 26) {
                click_at(380, 115);
            } else if (cycle == 28) {
                release_at(380, 115);
            } else if (cycle == 32 && !g_tables.empty()) {
                const auto &t2 = g_tables[(step + 1) % g_tables.size()];
                click_at(t2.x, t2.y);
            } else if (cycle == 34 && !g_tables.empty()) {
                const auto &t2 = g_tables[(step + 1) % g_tables.size()];
                release_at(t2.x, t2.y);
            } else {
                // Continuous mouse movement across restaurant
                int32_t mx = 150 + (int32_t)((g_presents * 17) % 550);
                int32_t my = 150 + (int32_t)((g_presents * 11) % 350);
                move_to(mx, my);
            }
        }
    }
    if (g_presents >= g_max_frames || boot_elapsed() >= g_max_seconds) {
        if (!boot_close_requested()) { host_post_message(host_main_window(), 0x0012 /* WM_QUIT */, 0, 0); }
        boot_request_close("discovery runner cap reached");
    }
}

void runner_report(FILE *out, bool abnormal) {
    discovery_write();
    fprintf(out, "\n=== DINER DASH 2 ARM64 RECOMP DISCOVERY REPORT ===\n");
    fprintf(out, "stop_reason: %s (abnormal=%d)\n", boot_stop_reason(), abnormal ? 1 : 0);
    fprintf(out, "elapsed_sec: %.2f\n", boot_elapsed());
    fprintf(out, "presented_frames: %u\n", g_presents);
    if (!g_frame_profiles.empty()) {
        std::vector<double> dts;
        dts.reserve(g_frame_profiles.size());
        double sum_dt = 0, sum_upd = 0, sum_pnt = 0, sum_ev = 0, sum_texload = 0, sum_snd = 0, sum_prs = 0, sum_cur = 0, sum_pmp = 0;
        double sum_appkit = 0, sum_sendev = 0, sum_upl = 0, sum_pyld = 0, sum_swait = 0, sum_wkr = 0;
        uint64_t sum_draws = 0, sum_tex = 0, sum_flushes = 0, sum_plays = 0, sum_kills = 0, sum_streams = 0;
        uint64_t sum_handoffs = 0, sum_aev = 0, sum_mcoal = 0;
        size_t over_50 = 0, over_100 = 0, over_500 = 0;
        for (const auto &fp : g_frame_profiles) {
            dts.push_back(fp.dt_ms);
            if (fp.dt_ms > 50.0) ++over_50;
            if (fp.dt_ms > 100.0) ++over_100;
            if (fp.dt_ms > 500.0) ++over_500;
            sum_dt += fp.dt_ms;
            sum_upd += fp.update_ms;
            sum_pnt += fp.paint_ms;
            sum_ev += fp.event_ms;
            sum_texload += fp.texload_ms;
            sum_snd += fp.sound_ms;
            sum_prs += fp.present_ms;
            sum_cur += fp.cursor_ms;
            sum_pmp += fp.pump_ms;
            sum_appkit += fp.appkit_ms;
            sum_sendev += fp.sendev_ms;
            sum_upl += fp.upload_ms;
            sum_pyld += fp.pump_yield_ms;
            sum_swait += fp.sched_wait_ms;
            sum_wkr += fp.worker_run_ms;
            sum_draws += fp.draws;
            sum_tex += fp.tex_uploads;
            sum_flushes += fp.flushes;
            sum_plays += fp.sound_plays;
            sum_kills += fp.sound_kills;
            sum_streams += fp.sound_streams;
            sum_handoffs += fp.sched_handoffs;
            sum_aev += fp.appkit_events;
            sum_mcoal += fp.mouse_coalesced;
        }
        std::sort(dts.begin(), dts.end());
        size_t n = dts.size();
        double p50 = dts[n * 50 / 100];
        double p95 = dts[n * 95 / 100];
        double p99 = dts[n * 99 / 100];
        double max_dt = dts.back();
        double mean_dt = sum_dt / n;
        fprintf(out, "\n=== GAMEPLAY FRAME TIME & SUBSYSTEM PROFILE (%zu gameplay frames) ===\n", n);
        fprintf(out, "  Frame Time (ms): Mean=%.2f ms (%.1f FPS) | P50=%.2f ms (%.1f FPS) | P95=%.2f ms (%.1f FPS) | P99=%.2f ms (%.1f FPS) | Max=%.2f ms (%.1f FPS)\n",
                mean_dt, mean_dt > 0 ? 1000.0 / mean_dt : 0.0,
                p50, p50 > 0 ? 1000.0 / p50 : 0.0,
                p95, p95 > 0 ? 1000.0 / p95 : 0.0,
                p99, p99 > 0 ? 1000.0 / p99 : 0.0,
                max_dt, max_dt > 0 ? 1000.0 / max_dt : 0.0);
        fprintf(out, "  Slow Frames:     >50ms=%zu | >100ms=%zu | >500ms=%zu\n", over_50, over_100, over_500);
        fprintf(out, "  Subsystem Avg (ms/frame): Update=%.2f ms | Paint=%.2f ms | Event=%.2f ms | TexLoad=%.2f ms | Present=%.2f ms | Audio=%.2f ms | Cursor=%.2f ms | Pump=%.2f ms\n",
                sum_upd / n, sum_pnt / n, sum_ev / n, sum_texload / n, sum_prs / n, sum_snd / n, sum_cur / n, sum_pmp / n);
        fprintf(out, "  Wait/Host Avg (ms/frame): AppKit=%.2f ms (sendEv=%.2f ms) | Upload=%.2f ms | PumpYield=%.2f ms | SchedWait=%.2f ms | WorkerBaton=%.2f ms\n",
                sum_appkit / n, sum_sendev / n, sum_upl / n, sum_pyld / n, sum_swait / n, sum_wkr / n);
        fprintf(out, "  Counters Avg (/frame):    Draws=%.1f | TexUploads=%.2f | Flushes=%.2f | SoundPlays=%llu | SoundKills=%llu | StreamTicks=%llu | Handoffs=%llu | AppKitEv=%llu | MouseCoal=%llu\n",
                (double)sum_draws / n, (double)sum_tex / n, (double)sum_flushes / n,
                (unsigned long long)sum_plays, (unsigned long long)sum_kills, (unsigned long long)sum_streams,
                (unsigned long long)sum_handoffs, (unsigned long long)sum_aev, (unsigned long long)sum_mcoal);
    }
    fprintf(out, "total_guest_calls: %" PRIu64 "\n", g_recent_seq);
    fprintf(out, "recent_guest_calls (last %zu):\n", kRingSize);
    uint64_t count = g_recent_seq < kRingSize ? g_recent_seq : kRingSize;
    uint64_t start = g_recent_seq - count;
    for (uint64_t i = 0; i < count; ++i) {
        fprintf(out, "  [-%02" PRIu64 "] 0x%08x\n", count - i, g_recent_ring[(start + i) & (kRingSize - 1)]);
    }
    void *bt[32];
    int nbt = backtrace(bt, 32);
    char **syms = backtrace_symbols(bt, nbt);
    if (syms) {
        fprintf(out, "host_backtrace:\n");
        for (int i = 0; i < nbt; ++i)
            fprintf(out, "  %s\n", syms[i]);
        free(syms);
    }
    fprintf(out, "registered_modules: %u\n", recomp_module_count());
    for (uint32_t i = 0; i < recomp_module_count(); ++i) {
        const RecompModule *m = recomp_module_at(i);
        fprintf(out, "  module[%u]: %s [0x%08x..0x%08x) funcs=%u\n",
                i, m->name, m->base, m->end, m->func_count);
    }
    fprintf(out, "milestones_reached:\n");
    for (size_t i = 0; i < kMilestoneCount; ++i) {
        if (g_milestones[i].hits > 0) {
            fprintf(out, "  [HIT x%u] 0x%08x %s\n",
                    g_milestones[i].hits, g_milestones[i].addr, g_milestones[i].name);
        } else {
            fprintf(out, "  [   0   ] 0x%08x %s\n",
                    g_milestones[i].addr, g_milestones[i].name);
        }
    }
    boot_print_undeliverable(out);
    boot_print_import_stats(out, abnormal);
    fflush(out);
}

} // namespace


#include "../host/gpu/fake/fake_device.h"

namespace gpu {
std::unique_ptr<Device> metal_create_device();
extern "C" double _ZN3gpu11MetalDevice14refresh_periodENS_9SwapchainE(void *, uint64_t) { return 1.0 / 60.0; }
} // namespace gpu

static std::unique_ptr<gpu::Device> g_gpu_device;
static D3DRenderer *g_d3d_renderer = nullptr;

gpu::Device *host_present_device() { return g_gpu_device.get(); }
bool host_present_running() { return false; }
bool host_present_gpu_ready() { return g_gpu_device != nullptr; }
void host_present_set_input(const CompositorInput *) {}
void host_present_drop_current() {}
std::shared_ptr<void> host_present_target_lease(gpu::Texture) { return nullptr; }
bool host_present_stage_texture(gpu::Texture, int, int, int, int, gpu::CommandBuffer) { return false; }
void host_present_track_command(gpu::CommandBuffer) {}
HostSceneTarget host_present_acquire_target(int, int, int, int) { return {}; }

extern "C" uint32_t host_dump_every(void) {
    const char *e = recomp_env("DUMP_EVERY");
    return e ? (uint32_t)strtoul(e, nullptr, 0) : 0;
}
extern "C" const char *host_dump_dir(void) { return "build/recomp/frames"; }
extern "C" void host_stats_note_readback(HostReadbackReason) {}
extern "C" void host_stats_note_upload(uint32_t) {}
extern "C" int host_write_ppm(const char *path, const uint8_t *rgb, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    size_t n = (size_t)w * (size_t)h * 3;
    bool ok = fwrite(rgb, 1, n, f) == n;
    fclose(f);
    return ok ? 1 : 0;
}

#include "mac_window.h"

extern "C" void host_set_display_mode(int w, int h, int bpp) {
    printf("[host] display mode %dx%d %dbpp\n", w, h, bpp);
    fflush(stdout);
    if (recomp_env("WINDOW")) {
        mac_window_init(w, h);
    }
}

extern "C" void host_present(const void *pixels, int w, int h, int bpp, const uint32_t *palette, int pitch) {
    (void)palette;
    // If called from a background guest worker thread (e.g., pflib's TDXContext cursor thread
    // blitting the mouse cursor onto the primary surface), only forward the visual update to
    // the window and do NOT increment g_presents or advance the main loop clock.
    if (!boot_on_run_thread()) {
        if (recomp_env("WINDOW") && pixels && w > 0 && h > 0 && bpp == 32) {
            mac_window_present(pixels, w, h, pitch);
        }
        return;
    }
    boot_note_primary_present();
    boot_clock_advance();
    uint32_t idx = ++g_presents;
    uint64_t frame_now_ns = os_monotonic_ns();
    if (g_ev_active_depth > 0 && g_ev_active_start_ns > 0) {
        if (frame_now_ns > g_ev_active_start_ns)
            g_cur_event_ns += (frame_now_ns - g_ev_active_start_ns);
        g_ev_active_start_ns = frame_now_ns;
    }
    uint32_t tot_draws = host_d3d_total_draws();
    uint32_t tot_tex = host_d3d_total_textures();
    uint32_t tot_flushes = host_d3d_total_flushes();
    MacWindowPumpStats pstats{};
    mac_window_take_stats(&pstats);
    uint64_t sched_wait_ns = 0, worker_run_ns = 0;
    uint32_t sched_handoffs = 0;
    host_sched_take_stats(&sched_wait_ns, &worker_run_ns, &sched_handoffs);
    const bool was_paused_modal =
        (g_cur_update_ns == 0 && g_last_frame_ns > 0 && (frame_now_ns - g_last_frame_ns) > 100000000ull);
    g_had_static_draw = false;
    if (!was_paused_modal &&
        (g_customer_spawn_frame > 0 ? (idx > g_customer_spawn_frame + 5) : (!recomp_env("AUTO_PLAY") && idx > 300)) &&
        g_last_frame_ns > 0) {
        FrameProfile fp;
        fp.frame_idx = idx;
        fp.dt_ms = (double)(frame_now_ns - g_last_frame_ns) / 1e6;
        fp.update_ms = (double)g_cur_update_ns / 1e6;
        fp.paint_ms = (double)g_cur_paint_ns / 1e6;
        fp.event_ms = (double)g_cur_event_ns / 1e6;
        fp.texload_ms = (double)g_cur_texload_ns / 1e6;
        fp.sound_ms = (double)g_cur_sound_ns / 1e6;
        fp.present_ms = (double)g_cur_present_ns / 1e6;
        fp.cursor_ms = (double)g_cur_cursor_ns / 1e6;
        fp.pump_ms = (double)g_cur_pump_ns / 1e6;
        fp.appkit_ms = (double)pstats.appkit_ns / 1e6;
        fp.sendev_ms = (double)pstats.send_event_ns / 1e6;
        fp.upload_ms = (double)pstats.upload_ns / 1e6;
        fp.pump_yield_ms = (double)pstats.yield_ns / 1e6;
        fp.sched_wait_ms = (double)sched_wait_ns / 1e6;
        fp.worker_run_ms = (double)worker_run_ns / 1e6;
        fp.draws = tot_draws - g_last_frame_draws;
        fp.tex_uploads = tot_tex - g_last_frame_tex;
        fp.flushes = tot_flushes - g_last_frame_flushes;
        fp.sound_plays = g_cur_sound_plays;
        fp.sound_kills = g_cur_sound_kills;
        fp.sound_streams = g_cur_sound_streams;
        fp.sched_handoffs = sched_handoffs;
        fp.appkit_events = pstats.events_drained;
        fp.mouse_coalesced = pstats.mouse_coalesced;
        g_frame_profiles.push_back(fp);
        if (fp.dt_ms >= 50.0 || (fp.dt_ms >= 28.0 && recomp_env("TRACE_SLOW_FRAMES"))) {
            printf("[slow-frame #%u] dt=%.2f ms (upd=%.2f, pnt=%.2f, ev=%.2f, tex=%.2f, snd=%.2f, prs=%.2f, cur=%.2f, pmp=%.2f | ak=%.2f, se=%.2f, upl=%.2f, pyld=%.2f, sw=%.2f, wkr=%.2f) draws=%u tex_up=%u flushes=%u snd_plays=%u snd_kills=%u streams=%u ho=%u aev=%u mc=%u\n",
                   idx, fp.dt_ms, fp.update_ms, fp.paint_ms, fp.event_ms, fp.texload_ms, fp.sound_ms, fp.present_ms, fp.cursor_ms, fp.pump_ms,
                   fp.appkit_ms, fp.sendev_ms, fp.upload_ms, fp.pump_yield_ms, fp.sched_wait_ms, fp.worker_run_ms,
                   fp.draws, fp.tex_uploads, fp.flushes, fp.sound_plays, fp.sound_kills, fp.sound_streams,
                   fp.sched_handoffs, fp.appkit_events, fp.mouse_coalesced);
            fflush(stdout);
        }
    }
    g_last_frame_ns = frame_now_ns;
    g_last_frame_draws = tot_draws;
    g_last_frame_tex = tot_tex;
    g_last_frame_flushes = tot_flushes;
    g_cur_update_ns = g_cur_paint_ns = g_cur_event_ns = g_cur_texload_ns = g_cur_sound_ns = g_cur_present_ns = g_cur_cursor_ns = g_cur_pump_ns = 0;
    g_cur_sound_plays = g_cur_sound_kills = g_cur_sound_streams = 0;

    if (recomp_env("WINDOW") && pixels && w > 0 && h > 0 && bpp == 32) {
        mac_window_present(pixels, w, h, pitch);
        if (mac_window_should_close() && !boot_close_requested()) {
            host_post_message(host_main_window(), 0x0012 /* WM_QUIT */, 0, 0);
            boot_request_close("user closed macOS window");
        }
    }
    uint32_t nonbg = 0, distinct = 0;
    if (pixels && w > 0 && h > 0 && bpp == 32 && recomp_env("SAVE_FRAMES")) {
        uint8_t seen[4096] = {};
        const uint8_t *base = (const uint8_t *)pixels;
        uint32_t p0 = 0;
        memcpy(&p0, base, 4);
        p0 &= 0x00ffffffu;
        for (int y = 0; y < h; ++y) {
            const uint8_t *row = base + (size_t)y * pitch;
            for (int x = 0; x < w; ++x) {
                uint32_t p = 0;
                memcpy(&p, row + x * 4, 4);
                uint32_t rgb24 = p & 0x00ffffffu;
                if (rgb24 != p0) ++nonbg;
                uint32_t b = (((rgb24 >> 20) & 0xf) << 8) | (((rgb24 >> 12) & 0xf) << 4) | ((rgb24 >> 4) & 0xf);
                if (!seen[b]) { seen[b] = 1; ++distinct; }
            }
        }
        if (idx <= 10 || idx == 196 || (g_levelintro_frame > 0 && idx >= g_levelintro_frame && idx <= g_levelintro_frame + 50) || (idx % 5) == 0) {
            os_mkdir("build/recomp/frames");
            std::vector<uint8_t> rgb((size_t)w * h * 3);
            for (int y = 0; y < h; ++y) {
                const uint8_t *row = base + (size_t)y * pitch;
                uint8_t *out = rgb.data() + (size_t)y * w * 3;
                for (int x = 0; x < w; ++x) {
                    out[x * 3 + 0] = row[x * 4 + 2];
                    out[x * 3 + 1] = row[x * 4 + 1];
                    out[x * 3 + 2] = row[x * 4 + 0];
                }
            }
            char path[256];
            snprintf(path, sizeof(path), "build/recomp/frames/frame_%04u.ppm", idx);
            host_write_ppm(path, rgb.data(), w, h);
        }
    }
    static uint64_t s_last_log_ns = 0;
    static uint32_t s_last_log_idx = 0;
    const uint32_t log_mod = recomp_env("WINDOW") ? 120u : 100u;
    if (idx <= 10 || (idx % log_mod) == 0) {
        uint64_t now_ns = os_monotonic_ns();
        double dt_ms = (s_last_log_ns > 0 && now_ns > s_last_log_ns) ? (double)(now_ns - s_last_log_ns) / 1e6 : 0.0;
        uint32_t df = idx - s_last_log_idx;
        double fps = (dt_ms > 0.0 && df > 0) ? (1000.0 * df / dt_ms) : 0.0;
        double mspf = (df > 0) ? (dt_ms / df) : 0.0;
        s_last_log_ns = now_ns;
        s_last_log_idx = idx;
        printf("[host] presented frame #%u (%dx%d %dbpp, %.1f FPS, %.2f ms/f, distinct=%u, nonbg=%u, d3d_draws=%u, d3d_tex=%u, d3d_flushes=%u)\n",
               idx, w, h, bpp, fps, mspf, distinct, nonbg, tot_draws, tot_tex, tot_flushes);
        fflush(stdout);
    }
    runner_tick();
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    if (recomp_env("WINDOW")) {
        g_max_seconds = 86400.0;
        g_max_frames = 0xffffffffu;
        mac_window_init(800, 600);
    }
    if (const char *s = recomp_env("MAX_SECONDS"))
        g_max_seconds = strtod(s, nullptr);
    if (const char *f = recomp_env("MAX_FRAMES"))
        g_max_frames = (uint32_t)strtoul(f, nullptr, 0);
    if (recomp_env("FRESH_PROFILE")) {
        remove("AppData/PlayFirst/dinerdash2/prefs.dat");
        remove("Game Files/AppData/PlayFirst/dinerdash2/prefs.dat");
    }

    imports_register(g_dd2_extra_shims, sizeof(g_dd2_extra_shims) / sizeof(g_dd2_extra_shims[0]));

    static std::string g_resolved_exe_path;
    if (!recomp_env("EXE")) {
        auto exists_file = [](const std::string &p) -> bool {
            return access(p.c_str(), R_OK) == 0;
        };
        char exe_buf[PATH_MAX] = {};
        uint32_t exe_sz = sizeof(exe_buf);
        if (_NSGetExecutablePath(exe_buf, &exe_sz) == 0) {
            char real_buf[PATH_MAX] = {};
            const char *self = realpath(exe_buf, real_buf) ? real_buf : exe_buf;
            std::string dir(self);
            size_t slash = dir.find_last_of('/');
            if (slash != std::string::npos) {
                dir.resize(slash);
                const std::string res_candidates[] = {
                    dir + "/../Resources/DinerDash2.exe",
                    dir + "/../Resources/dinerdash2.exe",
                    dir + "/../Resources/Game Files/DinerDash2.exe",
                    dir + "/../Resources/Game Files/dinerdash2.exe",
                };
                for (const auto &c : res_candidates) {
                    if (exists_file(c)) {
                        g_resolved_exe_path = c;
                        break;
                    }
                }
            }
        }
        if (g_resolved_exe_path.empty()) {
            const char *cwd_candidates[] = {
                "DinerDash2.exe",
                "dinerdash2.exe",
                "Game Files/DinerDash2.exe",
                "Game Files/dinerdash2.exe",
            };
            for (const char *c : cwd_candidates) {
                if (exists_file(c)) {
                    g_resolved_exe_path = c;
                    break;
                }
            }
        }
    }

    BootOptions opts;
    opts.name = "dinerdash2-recomp-arm64";
    if (!g_resolved_exe_path.empty())
        opts.exe = g_resolved_exe_path.c_str();
    opts.activate = true;
    opts.load_mods = false;
    opts.tick = runner_tick;
    opts.report = runner_report;
    opts.deadline_seconds = g_max_seconds;
    opts.deadline_grace = 3.0;
    opts.close_unwind_grace = 2.0;

    const char *metal_env = recomp_env("METAL_GPU");
    const bool want_metal =
        !metal_env || (strcmp(metal_env, "0") != 0 && strcmp(metal_env, "false") != 0);
    if (want_metal)
        g_gpu_device = gpu::metal_create_device();
    const char *backend_kind = "Metal GPU";
    if (!g_gpu_device) {
        g_gpu_device = std::make_unique<gpu::FakeDevice>();
        backend_kind = "CPU FakeDevice software";
    }
    if (g_gpu_device) {
        g_d3d_renderer = new D3DRenderer(g_gpu_device.get());
        if (g_d3d_renderer->ok()) {
            D3DRenderer::setShared(g_d3d_renderer);
            printf("[host] D3DRenderer initialized successfully (%s backend)\n", backend_kind);
        } else {
            printf("[host] WARNING: D3DRenderer failed to initialize (%s backend)\n", backend_kind);
        }
    }
    if (!boot_load(opts)) {
        fprintf(stderr, "dinerdash2-recomp-arm64: boot_load failed: %s\n", loader_error());
        return 2;
    }

    imports_register(g_dd2_extra_shims, sizeof(g_dd2_extra_shims) / sizeof(g_dd2_extra_shims[0]));
    install_milestone_observers();

    printf("dinerdash2-recomp-arm64: loaded %s (entry=0x%08x, base=0x%08x..0x%08x, iat_patched=%u, aux_modules=%u)\n",
           loader_exe_path().c_str(), loader_entry_point(), loader_image_base(),
           loader_image_limit(), loader_iat_patched(), recomp_module_count());
    fflush(stdout);

    boot_run();

    boot_report_lock();
    runner_report(stdout, false);
    boot_report_unlock();
    return 0;
}
