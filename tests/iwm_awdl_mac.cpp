#include <iwm_awdl.h>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace IwmAwdl;

static MacInput ready()
{
    MacInput in{};
    in.enabled = true;
    in.run = true;
    in.binding = true;
    return in;
}

int main()
{
    // Added only when every condition holds.
    assert(macSkip(ready()) == 0);
    MacInput in = ready();
    in.enabled = false;
    assert(macSkip(in) == kSkipDisabled);
    in = ready();
    in.latched = true;
    assert(macSkip(in) == kSkipLatched);
    in = ready();
    in.held = true;
    assert(macSkip(in) == kSkipHeld);
    in = ready();
    in.shutdown = true;
    assert(macSkip(in) == kSkipShutdown);
    in = ready();
    in.run = false;
    assert(macSkip(in) == kSkipNotRun);
    in = ready();
    in.binding = false;
    assert(macSkip(in) == kSkipNoBinding);
    in = ready();
    in.gateRefusal = 0x400;
    assert(macSkip(in) == kSkipGate);
    in = MacInput{};
    assert(macSkip(in) == (kSkipDisabled | kSkipNotRun | kSkipNoBinding));

    // Apple AWDL action frame: action, category 127, OUI 00:17:f2, type 8.
    uint8_t f[40] = {};
    f[0] = 0xd0;
    f[24] = 0x7f; f[25] = 0x00; f[26] = 0x17; f[27] = 0xf2; f[28] = 0x08;
    assert(isAppleAwdlAction(f, sizeof(f)));
    assert(isAppleAwdlAction(f, 29));
    assert(!isAppleAwdlAction(f, 28));          // body cut off
    assert(!isAppleAwdlAction(nullptr, 40));
    f[28] = 0x09;                               // another Apple type
    assert(!isAppleAwdlAction(f, sizeof(f)));
    f[28] = 0x08; f[27] = 0xf3;                 // another OUI
    assert(!isAppleAwdlAction(f, sizeof(f)));
    f[27] = 0xf2; f[24] = 0x04;                 // public action, not vendor
    assert(!isAppleAwdlAction(f, sizeof(f)));
    f[24] = 0x7f; f[0] = 0x80;                  // beacon
    assert(!isAppleAwdlAction(f, sizeof(f)));
    f[0] = 0xe0;                                // action no-ack is not counted
    assert(!isAppleAwdlAction(f, sizeof(f)));

    // The listener's address: locally administered, unicast, never the station's.
    const uint8_t sta[6] = {0x38, 0xde, 0xad, 0x0b, 0xb6, 0x34};
    uint8_t a[6];
    listenerAddress(sta, a);
    assert((a[0] & 0x02) && !(a[0] & 0x01));
    assert(memcmp(a, sta, 6) != 0);
    const uint8_t group[6] = {0x01, 0x00, 0x5e, 0, 0, 1};
    listenerAddress(group, a);
    assert(!(a[0] & 0x01));
    assert(kListenerMacId == 1);

    // TX chain: from the valid set, BT-free first, never outside the set, 0 only if the set is empty.
    assert(pickTxAnt(3, true, true) == 1);
    assert(pickTxAnt(3, false, true) == 2);      // A shared with BT and busy
    assert(pickTxAnt(3, false, false) == 1);     // both busy: still a valid chain
    assert(pickTxAnt(2, true, false) == 2);      // only B valid, even if BT uses it
    assert(pickTxAnt(1, false, true) == 1);
    assert(pickTxAnt(0, true, true) == 0);
    for (unsigned v = 0; v < 4; v++)
        for (int a = 0; a < 2; a++)
            for (int b = 0; b < 2; b++) {
                uint8_t ant = pickTxAnt(uint8_t(v), a, b);
                assert(v == 0 ? ant == 0 : (ant && (ant & v) == ant && (ant == 1 || ant == 2)));
            }
    // OFDM 6 Mbit/s: PLCP 13, antenna at its position, no CCK (bit 9), HT (bit 8) or VHT (bit 26).
    const uint32_t r = ofdm6RateNFlags(2, 14);
    assert((r & 0xff) == 13 && ((r >> 14) & 3) == 2);
    assert(!(r & (1u << 9)) && !(r & (1u << 8)) && !(r & (1u << 26)));
    assert(txRoom(0) && txRoom(kTxMaxQueued - 1) && !txRoom(kTxMaxQueued));
    assert(kStaId == 2 && kQueue == 2);

    // Placement: same channel when the station is on an allowed candidate.
    Placement pl = choosePlacement(149, 0, 0x600, 0, 0, true);
    assert(pl.channel == 149 && !pl.multi);
    pl = choosePlacement(6, 0, 0x600, 0, 0, false);
    assert(pl.channel == 6 && !pl.multi);
    // Station on 161 (not a candidate): 149 on its own PHY when allowed, only with two-channel mode on.
    pl = choosePlacement(161, 0, 0x600, 0, 0x1, true);
    assert(pl.channel == 149 && pl.multi);
    pl = choosePlacement(161, 0, 0x600, 0, 0x1, false);
    assert(pl.channel == 0);
    // 149 refused (e.g. station on 36, no GO-concurrent band match): 6.
    pl = choosePlacement(36, 0, 0x600, 0x400, 0x1, true);
    assert(pl.channel == 6 && pl.multi);
    // Station on a refused candidate: never same-channel there; elsewhere if allowed.
    pl = choosePlacement(44, 0, 0x600, 0x400, 0x600, true);
    assert(pl.channel == 6 && pl.multi);
    // Everything refused, or not associated: nowhere.
    pl = choosePlacement(161, 0x400, 0x600, 0x400, 0x1, true);
    assert(pl.channel == 0 && !pl.multi);
    pl = choosePlacement(0, 0, 0, 0, 0, true);
    assert(pl.channel == 0);

    // Quota and rates.
    assert(quotaFor(1) == 128 && quotaFor(2) == 64 && quotaFor(0) == 0);
    assert(listenerPlcp(true, false) == 9);
    assert(listenerPlcp(true, true) == 13 && listenerPlcp(false, false) == 13 && listenerPlcp(false, true) == 13);
    const uint32_t d = ofdmRateNFlags(9, 1, 14);
    assert((d & 0xff) == 9 && ((d >> 14) & 3) == 1 && !(d & ((1u << 8) | (1u << 9) | (1u << 26))));
    assert(ofdmRateNFlags(13, 2, 14) == ofdm6RateNFlags(2, 14));
    assert(kDataTxQueued < 224);

    // Frame kinds and TX status.
    uint8_t df[30] = {0x88};
    df[4] = 0x5a;                                   // unicast addr1
    assert(classify(df, sizeof(df), false) == kKindDataUcast);
    df[4] = 0x01;                                   // group addr1
    assert(classify(df, sizeof(df), false) == kKindDataGroup);
    df[0] = 0x08;
    assert(classify(df, sizeof(df), false) == kKindDataGroup);
    df[0] = 0xd0;                                   // action
    assert(classify(df, sizeof(df), false) == kKindOther);
    assert(classify(df, sizeof(df), true) == kKindSync);
    assert(classify(nullptr, 0, false) == kKindOther && classify(df, 10, false) == kKindOther);
    assert(txAcked(0x01) && txAcked(0x02) && !txAcked(0x82));
    assert(txNoAck(0x82) && txNoAck(0x83) && !txNoAck(0x01) && !txNoAck(0x8e));
    assert(txAcked(0x1201) && txNoAck(0x3483));    // only the low byte counts

    // Action frame TLV inspection.
    uint8_t af[64] = {0xd0};
    af[29] = 2; af[30] = 3;                          // version 2, MIF
    af[40] = 6; af[41] = 5; af[42] = 0;              // TLV 6, 5 bytes
    af[48] = 2; af[49] = 2; af[50] = 0;              // TLV 2, 2 bytes
    ActionInfo ai{};
    assert(actionInfo(af, 55, &ai) && ai.version == 2 && ai.subtype == 3 && ai.tlv6 && ai.tlv2 && ai.tlvCount == 2);
    assert(actionInfo(af, 48, &ai) && ai.tlv6 && !ai.tlv2 && ai.tlvCount == 1);
    assert(!actionInfo(af, 52, &ai));                // TLV 2 runs past the end
    assert(!actionInfo(af, 39, &ai) && !actionInfo(nullptr, 64, &ai));

    // Pacing and caps.
    assert(syncIntervalMs(false) == 45 && syncIntervalMs(true) == 100);
    assert(kDataTxQueued < kTxMaxQueued && kTxMaxQueued < 224);

    // Per-peer service caches: two peers alternating keep their own records.
    {
        static PeerCaches<4> pc{};
        auto frame = [](uint8_t peerLast, uint16_t sui, uint8_t rec, uint8_t *f) -> size_t {
            memset(f, 0, 80);
            f[0] = 0xd0; f[15] = peerLast;
            f[40] = 6; f[41] = 5; f[42] = 0; f[46] = uint8_t(sui); f[47] = uint8_t(sui >> 8);
            f[48] = 2; f[49] = 2; f[50] = 0; f[51] = rec; f[52] = rec;
            return 53;
        };
        uint8_t f[80];
        for (int round = 0; round < 10; round++) {
            for (uint8_t p = 1; p <= 2; p++) {
                size_t n = frame(p, 7, uint8_t(round % 3 + p * 10), f);
                pc.forPeer(f + 10).note(f + 10, f, n);
            }
        }
        assert(pc.peers() == 2);
        assert(pc.resets() == 0);          // alternating peers no longer reset each other
        assert(pc.records() == 6);         // 3 distinct records per peer kept
        // A changed SUI still resets that peer's records, as iwx intends.
        size_t n = frame(1, 8, 99, f);
        pc.forPeer(f + 10).note(f + 10, f, n);
        assert(pc.resets() == 1 && pc.records() == 4);
        // Five peers in four slots: the least recently used one is evicted.
        for (uint8_t p = 3; p <= 5; p++) {
            n = frame(p, 1, 1, f);
            pc.forPeer(f + 10).note(f + 10, f, n);
        }
        assert(pc.peers() == 4 && pc.evictions == 1);
    }
    puts("iwm_awdl_mac ok");
    return 0;
}
