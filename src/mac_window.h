#pragma once
#include <stdint.h>

struct MacWindowPumpStats {
    uint64_t appkit_ns = 0;
    uint64_t send_event_ns = 0;
    uint64_t upload_ns = 0;
    uint64_t yield_ns = 0;
    uint32_t events_drained = 0;
    uint32_t mouse_coalesced = 0;
};

void mac_window_init(int w, int h);
void mac_window_present(const void *bgra, int w, int h, int pitch);
void mac_window_pump(bool is_static_draw);
bool mac_window_should_close();
void mac_window_take_stats(MacWindowPumpStats *out);
