#!/usr/bin/env python3
"""The AP's Block Ack window next to an AWDL transfer, with net80211's own window code.

Extracts ieee80211_input_ba() and its helpers and feeds them an AP's frames mixed with an
AWDL peer's, as iwm_rx_frame() does in two-channel mode. Without IwmAwdl::stationRx() the
AP's frames disappear for long after the transfer; with it every one arrives, in order.
No firmware, RF, or macOS.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "itl80211/openbsd/net80211/ieee80211_input.c").read_text()


def body(name):
    # The definition, not the prototype: its name starts a line.
    opening = source.index("{", source.index("\n" + name + "("))
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[opening:end]


program = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "iwm_awdl.h"
typedef uint16_t u_int16_t; typedef uint8_t u_int8_t;
#define SEQ_LT(a,b) ((((u_int16_t)(a) - (u_int16_t)(b)) & 0xfff) > 2048)
constexpr int IEEE80211_BA_MAX_WINSZ = 64, IEEE80211_BA_MAX_WINMISS = 8, IEEE80211_BA_GAP_TIMEOUT = 300;
constexpr int IEEE80211_SEQ_SEQ_SHIFT = 4, IEEE80211_RXI_AMPDU_DONE = 1;
#define _KASSERT(x) assert(x)
#define XYLog(...) do {} while (0)
#define letoh16(x) (x)
struct ieee80211_frame { uint8_t i_fc[2], i_dur[2], i_addr1[6], i_addr2[6], i_addr3[6], i_seq[2]; };
struct Frame { uint8_t b[40]; int id; bool ap; };
typedef Frame *mbuf_t;
#define mtod(m, t) ((t)(m)->b)
static void mbuf_freem(mbuf_t m) { delete m; }
struct ieee80211_rxinfo { int rxi_flags = 0; };
struct ieee80211_ba_buf { mbuf_t m; ieee80211_rxinfo rxi; };
struct mbuf_list {};
typedef int CTimeout;
struct ieee80211_rx_ba {
    ieee80211_ba_buf *ba_buf; CTimeout ba_to, ba_gap_to; int ba_timeout_val;
    u_int16_t ba_winstart, ba_winend, ba_winsize, ba_head; int ba_gapwait, ba_winmiss; u_int16_t ba_missedsn;
};
struct ieee80211_node { ieee80211_rx_ba ni_rx_ba[1]; };
struct Net { unsigned inputErrors = 0; };
struct _ifnet { Net *netStat; };
struct ieee80211com { _ifnet ic_if; struct { unsigned is_ht_rx_frame_below_ba_winstart = 0, is_ht_rx_ba_no_buf = 0,
    is_ht_rx_frame_above_ba_winend = 0, is_ht_rx_ba_window_jump = 0, is_ht_rx_ba_window_slide = 0,
    is_ht_rx_ba_frame_lost = 0; } ic_stats; };
static bool gapArmed;
static void timeout_add_usec(CTimeout *, int) {}
static void timeout_add_msec(CTimeout *, int) { gapArmed = true; }
static bool timeout_pending(CTimeout *) { return gapArmed; }
static void timeout_del(CTimeout *) { gapArmed = false; }
static bool ieee80211_has_seq(const ieee80211_frame *) { return true; }
static std::vector<int> delivered;
static void ieee80211_inputm(_ifnet *, mbuf_t m, ieee80211_node *, ieee80211_rxinfo *, mbuf_list *) {
    if (m->ap) delivered.push_back(m->id);
    delete m;
}
void ieee80211_input_ba_seq(ieee80211com *ic, ieee80211_node *ni, uint8_t tid, uint16_t max_seq, mbuf_list *ml)
@SEQ@
void ieee80211_input_ba_flush(ieee80211com *ic, ieee80211_node *ni, ieee80211_rx_ba *ba, mbuf_list *ml)
@FLUSH@
int ieee80211_input_ba_gap_skip(ieee80211_rx_ba *ba)
@SKIP@
void ieee80211_ba_move_window(ieee80211com *ic, ieee80211_node *ni, u_int8_t tid, u_int16_t ssn, mbuf_list *ml)
@MOVE@
void ieee80211_input_ba(ieee80211com *ic, mbuf_t m, ieee80211_node *ni, int tid, ieee80211_rxinfo *rxi, mbuf_list *ml)
@INPUT@

static const uint8_t kOwn[6] = {2, 0, 0, 0, 0, 1}, kAp[6] = {2, 0, 0, 0, 0, 2}, kPeer[6] = {2, 0, 0, 0, 0, 3},
    kAwdl[6] = {2, 0, 0, 0, 0, 4};
struct Run {
    Net net; ieee80211com ic{}; ieee80211_node ni{}; mbuf_list ml; bool filter; int next = 0; uint16_t apSn = 100;
    explicit Run(bool f) : filter(f) {
        ic.ic_if.netStat = &net;
        auto &ba = ni.ni_rx_ba[0];
        ba.ba_buf = (ieee80211_ba_buf *)calloc(64, sizeof(ieee80211_ba_buf));
        ba.ba_winstart = 100; ba.ba_winsize = 64; ba.ba_winend = 163;
        delivered.clear(); gapArmed = false;
    }
    ~Run() { for (int i = 0; i < 64; i++) delete ni.ni_rx_ba[0].ba_buf[i].m; free(ni.ni_rx_ba[0].ba_buf); }
    void rx(bool ap, uint16_t sn) {
        Frame *m = new Frame{}; m->ap = ap; m->id = ap ? next++ : -1;
        m->b[0] = 0x88; m->b[1] = ap ? 2 : 0;
        memcpy(m->b + 4, ap ? kOwn : kAwdl, 6); memcpy(m->b + 10, ap ? kAp : kPeer, 6);
        memcpy(m->b + 16, ap ? kAp : IwmAwdl::kAwdlBssid, 6);
        m->b[22] = uint8_t(sn << 4); m->b[23] = uint8_t(sn >> 4);
        if (filter && IwmAwdl::stationRx(m->b, sizeof(m->b), kOwn, kAp, true) != IwmAwdl::StationRx::Own) { delete m; return; }
        ieee80211_rxinfo rxi; ieee80211_input_ba(&ic, m, &ni, 0, &rxi, &ml);
    }
    void ap() { rx(true, apSn); apSn = (apSn + 1) & 0xfff; }
    size_t lateAfter(uint16_t peerSn) {     // a transfer, then the home network alone
        for (int i = 0; i < 600; i++) { if (i % 20 == 0) ap(); rx(false, uint16_t(peerSn + i) & 0xfff); }
        const size_t before = delivered.size();
        for (int i = 0; i < 300; i++) ap();
        return delivered.size() - before;
    }
};
int main() {
    { Run r(false); size_t n = r.lateAfter(1000);
      printf("without the filter: %zu of 300 router frames arrive after the transfer, %u dropped silently\n", n,
             r.ic.ic_stats.is_ht_rx_frame_below_ba_winstart);
      assert(n == 0 && r.ic.ic_stats.is_ht_rx_frame_below_ba_winstart >= 300); }
    for (int sn = 0; sn < 4096; sn += 61) {
        Run r(true); assert(r.lateAfter(uint16_t(sn)) == 300); assert(delivered.size() == 330 && r.net.inputErrors == 0);
        for (size_t i = 0; i < delivered.size(); i++) assert(delivered[i] == int(i));
    }
    { // What unsticks it: a new AWDL connection whose numbers put the AP's ahead, then 8-odd errors (20:24:08).
      Run r(false); r.lateAfter(1000); const unsigned e = r.net.inputErrors;
      for (int i = 0; i < 40; i++) r.rx(false, uint16_t(r.apSn + 2100 + i) & 0xfff);
      const size_t before = delivered.size(); for (int i = 0; i < 60; i++) r.ap();
      printf("after another AWDL connection: %zu of 60 arrive, %u errors first\n", delivered.size() - before, r.net.inputErrors - e);
      assert(delivered.size() - before >= 40); }
    puts("with the filter: all of them, in order");
}
'''
for key, name in (("SEQ", "ieee80211_input_ba_seq"), ("FLUSH", "ieee80211_input_ba_flush"),
                  ("SKIP", "ieee80211_input_ba_gap_skip"), ("MOVE", "ieee80211_ba_move_window"),
                  ("INPUT", "ieee80211_input_ba")):
    program = program.replace("@" + key + "@", body(name))
with tempfile.TemporaryDirectory(prefix="forbidden-window-") as directory:
    path = Path(directory) / "window.cpp"
    path.write_text(program)
    subprocess.run(["xcrun", "clang++", "-std=c++14", "-w", "-I" + str(root / "include"), "-I" + str(root / "itlwm/hal_iwm"),
                    "-fsanitize=address,undefined", str(path), "-o", str(path.with_suffix(""))], check=True)
    subprocess.run([str(path.with_suffix(""))], check=True)
# The guard has to stand between the lookup and net80211.
driver = (root / "itlwm/hal_iwm/mac80211.cpp").read_text()
rx = driver[driver.index("\niwm_rx_frame("):]
assert rx.index("IwmAwdl::stationRx(") < rx.index("ieee80211_inputm(IC2IFP(ic), m, ni, rxi, ml)")
print("iwm station rx window: ok")
