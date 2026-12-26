"""Run the 8265 receive length/status checks through the real AWDL BAR handler.

The reorder helper alone passed on v56 even though the preceding 24-byte
length check discarded every single-TID request. Stub only the device and
stop before the ordinary data path touches an mbuf.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
hal = root / "itlwm/hal_iwm"
rx = (hal / "rx.cpp").read_text()
awdl = (hal / "awdl.cpp").read_text()
start = rx.index("\niwm_rx_mpdu(")
checks = rx[rx.index("{", start):rx.index("mbuf_setdata(", start)]
start = awdl.index("\niwm_awdl_note_bar(")
handler = awdl[start:awdl.index("\n}", start) + 2]

program = r"""
#include <cassert>
#include "iwm_awdl.h"
using mbuf_t = unsigned *;
static void mbuf_freem(mbuf_t m) { ++*m; }
struct ieee80211_frame { uint8_t bytes[24]; };
struct ieee80211_frame_cts { uint8_t bytes[10]; };
struct ieee80211_rxinfo {};
struct ieee80211_rx_status {};
struct ieee80211com {
    unsigned ic_opmode;
    struct { unsigned is_rx_tooshort; } ic_stats;
    struct Stats { unsigned inputErrors; } stats, *netStat = &stats;
};
struct iwm_rx_phy_info { unsigned cfg_phy_cnt, channel; };
struct iwm_rx_mpdu_res_start { uint16_t byte_count, reserved; };
struct iwm_softc {
    ieee80211com sc_ic{};
    iwm_rx_phy_info sc_last_phy_info{0,149};
    unsigned sc_rx_crc, sc_rx_overrun, sc_rx_bad_phy;
    bool sc_awdl_active = true, sc_awdl_order_enabled = true;
    bool sc_awdl_addr_known = true, sc_awdl_ba_peer_added = true;
    unsigned sc_awdl_channel = 149;
    uint8_t sc_awdl_addr[6] = {2,0,0,0,0,1}, sc_awdl_ba_peer[6] = {2,0,0,0,0,2};
    uint8_t sc_awdl_ba_tids = 1, sc_awdl_ba_tid_session[8] = {1};
};
#define IC2IFP(ic) (ic)
#define IEEE80211_M_MONITOR 8
#define IWM_RX_MPDU_RES_STATUS_CRC_OK 1
#define IWM_RX_MPDU_RES_STATUS_OVERRUN_OK 2
#define le16toh(x) (x)
#define le32toh(x) (x)
#define letoh32(x) (x)
static IwmAwdl::RxOrder iwm_awdl_rx_order{};
static uint64_t iwm_awdl_uptime_us() { return 1000; }
struct Driver {
    unsigned delivered = 0, ordinary = 0;
    void iwm_awdl_deliver_data(iwm_softc *, const uint8_t *f, size_t n) {
        assert(n == 1 && f[0] == 42);
        delivered++;
    }
    void """ + handler + """
    void receive(iwm_softc *sc, mbuf_t m, void *pktdata, size_t maxlen)
    """ + checks + r"""
        ordinary++;
    }
};
int main() {
    Driver driver;
    iwm_softc sc{};
    struct Packet { iwm_rx_mpdu_res_start desc; uint8_t frame[20]; uint32_t status; };
    Packet p{{20,0}, {0x84}, 3};
    memcpy(p.frame + 4, sc.sc_awdl_addr, 6);
    memcpy(p.frame + 10, sc.sc_awdl_ba_peer, 6);
    p.frame[16] = 4;
    p.frame[18] = 0x20;
    const uint8_t data = 42;
    auto &o = iwm_awdl_rx_order;
    o.frame(sc.sc_awdl_ba_peer, 0, 1, 1, 64, 2, &data, 1, 10, [](const uint8_t *, size_t) { assert(false); });
    auto receive = [&](size_t length = sizeof(Packet)) {
        unsigned freed = 0;
        driver.receive(&sc, &freed, &p, length);
        assert(freed == 1 && !driver.ordinary);
    };
    for (size_t n = 0; n < sizeof(Packet); n++) receive(n);
    p.status = 2; receive(); p.status = 1; receive(); p.status = 3;
    sc.sc_last_phy_info.channel = 6; receive(); sc.sc_last_phy_info.channel = 149;
    sc.sc_awdl_active = false; receive(); sc.sc_awdl_active = true;
    sc.sc_awdl_order_enabled = false; receive(); sc.sc_awdl_order_enabled = true;
    sc.sc_awdl_ba_tids = 2; receive(); sc.sc_awdl_ba_tids = 1;
    p.frame[0] = 0x88; receive(); p.frame[0] = 0x84;
    assert(sc.sc_rx_crc == 1 && sc.sc_rx_overrun == 1);
    assert(o.waiting() == 1 && !o.nBar && !driver.delivered);
    receive();
    assert(!o.waiting() && o.nBar == 1 && o.nBarReleased == 1 && driver.delivered == 1);
}
"""

with tempfile.TemporaryDirectory() as td:
    source = Path(td) / "bar.cpp"
    source.write_text(program)
    exe = Path(td) / "bar"
    subprocess.run(["xcrun", "clang++", "-std=c++14", "-fsanitize=address,undefined",
                    "-I" + str(hal), "-I" + str(root / "include"), str(source), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("iwm_awdl_bar ok")
