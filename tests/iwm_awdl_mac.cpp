#include <iwm_awdl.h>
#include <cassert>
#include <vector>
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

    // Pacing, caps, and SCD byte-count table encoding.
    assert(syncIntervalMs(false) == 45 && syncIntervalMs(true) == 100);
    assert(kDataTxQueued < kTxMaxQueued && kTxMaxQueued < 64);
    assert(scdByteCountEntry(8, 0) == 2);
    assert(scdByteCountEntry(8, 2) == (2u | (2u << 12)));
    assert(scdByteCountEntry(9, 2) == (3u | (2u << 12)));
    assert(scdByteCountEntry(1500, 2) == (375u | (2u << 12)));
    assert((scdByteCountEntry(100, 0x12) >> 12) == 2);

    // AW-timed sync and tick pacing.
    assert(!syncDue(kAwSyncMinGapUS - 1, false, true));
    assert(syncDue(kAwSyncMinGapUS, false, true));
    assert(!syncDue(kAwSyncMinGapUS, true, true));     // data active ignores AW-timed sync
    assert(!syncDue(44999, false, false));
    assert(syncDue(45000, false, false));
    assert(!syncDue(99999, true, false));
    assert(syncDue(100000, true, false));
    assert(nextTickMs(true, true, 5000) == kDataTickMs);
    assert(nextTickMs(true, true, 5000, true) == kActivePumpTickMs);
    assert(nextTickMs(false, false, 5000, true) == kActivePumpTickMs);
    assert(nextTickMs(false, false, 5000) == kIdleTickMs);
    assert(nextTickMs(false, true, 0) == kIdleTickMs);
    assert(nextTickMs(false, true, 50000) == kIdleTickMs);
    assert(nextTickMs(false, true, 5000) == 5);
    assert(nextTickMs(false, true, 400) == 1);
    assert(kDataTxRefillMark > 0 && kDataTxRefillMark < kDataTxQueued);

    // Adaptive unicast TX rate ladder (OFDM 24 -> HT20 1SS/2SS -> VHT80 2SS).
    {
        assert(maxTxRateStep(20, false) == 4);
        assert(maxTxRateStep(20, true) == 6);
        assert(maxTxRateStep(80, false) == 4);
        assert(maxTxRateStep(80, true) == 8);
        assert(unicastRateNFlags(0, 1, 20, false) == (9u | (1u << 14)));
        assert(unicastRateNFlags(1, 2, 20, false) == (kRateHtMsk | 4u | (2u << 14)));
        assert(unicastRateNFlags(4, 1, 20, false) == (kRateHtMsk | kRateSgiMsk | 7u | (1u << 14)));
        assert(unicastRateNFlags(6, 1, 20, true) == (kRateHtMsk | kRateSgiMsk | (1u << 3) | 7u | kRateAntAbMsk));
        // Clamps to 1SS MCS 7 SGI when second antenna is busy with BT coex.
        assert(unicastRateNFlags(6, 1, 20, false) == unicastRateNFlags(4, 1, 20, false));
        // VHT80 2SS MCS 7 only at 80 MHz with 2 antennas.
        assert(unicastRateNFlags(8, 1, 80, true) == (kRateVhtMsk | kRateBw80 | (1u << 4) | 7u | kRateAntAbMsk));
        assert(unicastRateNFlags(8, 1, 20, true) == unicastRateNFlags(6, 1, 20, true));

        uint8_t step = 0;
        uint32_t wOk = 0, wFail = 0, ups = 0, downs = 0;
        // 32 clean ACKs -> steps up from 0 to 1.
        for (unsigned i = 0; i < kTxRateWindow; i++)
            stepTxRate(step, wOk, wFail, ups, downs, true, 6);
        assert(step == 1 && ups == 1 && downs == 0);
        // 25% failures (8/32) -> steps back down to 0.
        for (unsigned i = 0; i < kTxRateWindow; i++)
            stepTxRate(step, wOk, wFail, ups, downs, i >= 8, 6);
        assert(step == 0 && downs == 1);
    }

    // Per-peer AW schedules: two peers on channel 149 both wake the listener without starving each other.
    {
        static PeerSchedules<4> ps{};
        ps.clear();
        auto makeSyncFrame = [](uint16_t awCounter, uint16_t downTU, uint8_t ch, uint8_t *out) -> size_t {
            memset(out, 0, 128);
            out[0] = 0xd0;
            // TLV 4 (sync params, 31 bytes) at offset 40
            out[40] = 4; out[41] = 31; out[42] = 0;
            uint8_t *v4 = out + 43;
            v4[1] = uint8_t(downTU & 0xff); v4[2] = uint8_t(downTU >> 8);
            v4[5] = 16; v4[6] = 0;          // awPeriodTU = 16 TU -> EAW = 64 TU = 65536 us, AW = 16384 us
            v4[27] = 4;                     // presence mode 4
            v4[29] = uint8_t(awCounter & 0xff); v4[30] = uint8_t(awCounter >> 8);
            // TLV 18 (channel sequence, 38 bytes) at offset 74
            out[74] = 18; out[75] = 38; out[76] = 0;
            uint8_t *v18 = out + 77;
            v18[0] = 15; v18[1] = 3; v18[2] = 0; v18[3] = 3; v18[4] = 0xff; v18[5] = 0xff;
            for (unsigned k = 0; k < 16; k++) {
                v18[6 + 2 * k] = ch;
                v18[7 + 2 * k] = ch <= 14 ? 81 : 124;
            }
            return 77 + 38;
        };
        uint8_t sf[128];
        const uint8_t p1[6] = {0x02, 0, 0, 0, 0, 0x01};
        const uint8_t p2[6] = {0x02, 0, 0, 0, 0, 0x02};
        const uint64_t t0 = 1000000ULL;
        // Peer 1: downCounter = 16 TU (16384 us) -> next EAW starts at t0 + 16384 us.
        size_t n1 = makeSyncFrame(4, 16, 149, sf);
        assert(ps.noteAction(p1, sf, n1, t0, 149));
        // Peer 2: downCounter = 8 TU (8192 us) -> next EAW starts at t0 + 8192 us (sooner than peer 1!).
        size_t n2 = makeSyncFrame(8, 8, 149, sf);
        assert(ps.noteAction(p2, sf, n2, t0, 149));
        assert(ps.freshCount(t0) == 2);
        assert(ps.minUsUntilPresentAw(t0) == 8192ULL);
        assert(ps.anyInPresentAwStart(t0 + 8192ULL + 500ULL, kAwSyncWindowUS));
        assert(ps.anyInPresentAwStart(t0 + 16384ULL + 500ULL, kAwSyncWindowUS));
        assert(!ps.anyInPresentAwStart(t0 + 6000ULL, kAwSyncWindowUS));
        // Per-peer AW sync dedup: serving peer 2 at t0+8692 marks peer 2 served for this AW,
        // while peer 1 (offset 8 ms later) still triggers at t0+16884 without being starved.
        ps.noteSyncSent(t0 + 8192ULL + 500ULL, kAwSyncWindowUS);
        assert(!ps.anyInPresentAwStart(t0 + 8192ULL + 2000ULL, kAwSyncWindowUS));
        assert(ps.anyInPresentAwStart(t0 + 16384ULL + 500ULL, kAwSyncWindowUS));
        // Send gate: peer present only in entry 0 (ch 6) and away on ch 149 for entries 1..15.
        {
            uint8_t sf6[128];
            size_t n6 = makeSyncFrame(0, 16, 149, sf6);
            sf6[77 + 6] = 6; sf6[77 + 7] = 81;   // only entry 0 is on ch 6
            const uint8_t p3[6] = {0x02, 0, 0, 0, 0, 0x03};
            assert(ps.noteAction(p3, sf6, n6, t0 + 100ULL, 6));
            assert(ps.mostRecentPeer(t0 + 100ULL) != nullptr &&
                   memcmp(ps.mostRecentPeer(t0 + 100ULL), p3, 6) == 0);
            // At t0 + 100 + 25000 us, peer is in entry 1 (ch 149 -> Away from ch 6).
            GateCounters gc{};
            assert(ps.gateClosedFor(p3, t0 + 100ULL + 25000ULL, &gc));
            assert(gc.holds == 1 && gc.awayTicks == 1);
            // Bounded hold: past the 450 ms ceiling, gate force-opens instead of starving.
            assert(!ps.gateClosedFor(p3, t0 + 100ULL + 25000ULL + 500000ULL, &gc));
            assert(gc.forced == 1);
            // Once a data frame arrives from p3, p3 is awake (not dozing) during its present entry.
            ps.noteDataFrame(p3, t0 + 100ULL + 16384ULL + 1000ULL);
            assert(!ps.gateClosedFor(p3, t0 + 100ULL + 16384ULL + 6000ULL, &gc));
        }
        // Two-channel Away-only gating (allowDoze=false) vs same-channel (allowDoze=true):
        // peer present in entry 0 (ch 149) only, idle > kGateAwakeUS, past the 4 ms AW window.
        {
            uint8_t sf149[128];
            size_t n149 = makeSyncFrame(0, 64, 161, sf149); // start of EAW 0 (downTU=64)
            sf149[77 + 6] = 149; sf149[77 + 7] = 124;      // entry 0 is on ch 149; entries 1..15 away on 161
            const uint8_t p4[6] = {0x02, 0, 0, 0, 0, 0x04};
            assert(ps.noteAction(p4, sf149, n149, t0, 149));
            // 10 ms into EAW 0 (present on ch 149, past 4 ms AW window):
            // make lastRxUS older than kGateAwakeUS so peer counts as dozing.
            ps.entries[ps.find(p4)].lastRxUS = 0;
            GateCounters gcMulti{}, gcSame{};
            // allowDoze=false (two-channel): open while peer is on ch 149!
            assert(!ps.gateClosedFor(p4, t0 + 10000ULL, &gcMulti, false));
            assert(gcMulti.dozeTicks == 0 && gcMulti.awayTicks == 0);
            // allowDoze=true (same-channel): closed for Doze past the 4 ms AW window!
            assert(ps.gateClosedFor(p4, t0 + 10000ULL, &gcSame, true));
            assert(gcSame.dozeTicks == 1);
            // At t0 + 70000 us (entry 1, peer is on ch 161 -> Away): BOTH modes close the gate!
            assert(ps.gateClosedFor(p4, t0 + 70000ULL, &gcMulti, false));
            assert(gcMulti.awayTicks == 1);
            // Sparse 1-in-16 two-channel hold covers the full 15-EAW (983 ms) away gap instead of forcing at 300 ms!
            assert(ps.gateClosedFor(p4, t0 + 70000ULL + 350000ULL, &gcMulti, false));
            assert(ps.gateClosedFor(p4, t0 + 70000ULL + 900000ULL, &gcMulti, false));
            assert(gcMulti.forced == 0);
            // Opens right when EAW 16 (entry 0, ch 149) starts at t0 + 16 * 65536 = t0 + 1048576 us (+ 1 ms margin).
            assert(!ps.gateClosedFor(p4, t0 + 16ULL * 65536ULL + 2000ULL, &gcMulti, false));
            // Idle sparse two-channel schedules (presentEntries <= 5, e.g. pres=3 on ch 149 -> 852 ms away,
            // pres=4 on ch 6 -> 786 ms away) hold through the full away run instead of forcing at 200 ms.
            {
                uint8_t sfPres3[128];
                size_t nPres3 = makeSyncFrame(0, 64, 161, sfPres3);
                for (unsigned k = 0; k < 3; ++k) {
                    sfPres3[77 + 6 + 2 * k] = 149;
                    sfPres3[77 + 7 + 2 * k] = 124;
                }
                const uint8_t p5[6] = {0x02, 0, 0, 0, 0, 0x05};
                assert(ps.noteAction(p5, sfPres3, nPres3, t0, 149));
                // Schedule remains fresh across two-channel 2..5 s gaps (up to kIwmPeerScheduleStaleUS = 8 s).
                assert(ps.entries[ps.find(p5)].sched.fresh(t0 + 4000000ULL));
                assert(!ps.entries[ps.find(p5)].sched.fresh(t0 + kIwmPeerScheduleStaleUS));
                GateCounters gc3{};
                const uint64_t awayT = t0 + 3ULL * 65536ULL + 5000ULL;
                assert(ps.gateClosedFor(p5, awayT, &gc3, false));
                assert(ps.gateClosedFor(p5, awayT + 250000ULL, &gc3, false));
                assert(ps.gateClosedFor(p5, awayT + 700000ULL, &gc3, false));
                assert(gc3.forced == 0);
                // Opens cleanly once EAW 16 (entry 0, ch 149) starts.
                assert(!ps.gateClosedFor(p5, t0 + 16ULL * 65536ULL + 2000ULL, &gc3, false));
                // Live HW TX ACK keeps the gate open for 2.5 s so mid-transfer bursts never stall.
                ps.noteTxAck(p5, awayT + 300000ULL);
                assert(!ps.gateClosedFor(p5, awayT + 300000ULL + 1500000ULL, &gc3, false));
            }
            // Active multi-slot two-channel schedule (presentEntries > 5, e.g. Data mode 7/16) stays capped at 200 ms.
            {
                uint8_t sfData[128];
                size_t nData = makeSyncFrame(0, 64, 161, sfData);
                for (unsigned k = 0; k < 7; ++k) {
                    sfData[77 + 6 + 2 * k] = 149;
                    sfData[77 + 7 + 2 * k] = 124;
                }
                const uint8_t p5d[6] = {0x02, 0, 0, 0, 0, 0x15};
                assert(ps.noteAction(p5d, sfData, nData, t0, 149));
                GateCounters gcd{};
                const uint64_t awayT = t0 + 7ULL * 65536ULL + 5000ULL;
                assert(ps.gateClosedFor(p5d, awayT, &gcd, false));
                assert(ps.gateClosedFor(p5d, awayT + 150000ULL, &gcd, false));
                assert(!ps.gateClosedFor(p5d, awayT + kGateTwoChanCeilingUS, &gcd, false));
                assert(gcd.forced == 1);
            }
            // Live data RX from peer overrides a stale Away entry so TCP ACKs never stall (up to 2.5 s).
            ps.noteDataFrame(p4, t0 + 250000ULL);
            assert(!ps.gateClosedFor(p4, t0 + 250000ULL + 10000ULL, &gcMulti, false));
            assert(!ps.gateClosedFor(p4, t0 + 250000ULL + 1500000ULL, &gcMulti, false));
            // A peer heard on our channel whose TLV 18 has 0 entries on our channel must NEVER be gated.
            {
                uint8_t sfZero[128];
                size_t nZero = makeSyncFrame(0, 64, 149, sfZero);
                const uint8_t p6[6] = {0x02, 0, 0, 0, 0, 0x06};
                assert(ps.noteAction(p6, sfZero, nZero, t0, 6));
                GateCounters gc0{};
                assert(!ps.gateClosedFor(p6, t0 + 10000ULL, &gc0, false));
                assert(gc0.holds == 0 && gc0.forced == 0 && gc0.lastPresent == 0);
            }
        }
        // IPv6 Neighbor Solicitation (ICMPv6 type 135) target MAC extraction for Ethernet and 802.11 frames.
        {
            uint8_t eth[14 + 40 + 24] = {};
            // Solicited-node multicast for fe80::0011:22ff:fe33:4455 -> peer MAC 02:11:22:33:44:55
            const uint8_t wantMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
            eth[0] = 0x33; eth[1] = 0x33; eth[2] = 0xff; eth[3] = 0x33; eth[4] = 0x44; eth[5] = 0x55;
            eth[12] = 0x86; eth[13] = 0xdd;
            eth[14] = 0x60; eth[14 + 6] = 58; eth[14 + 7] = 255;
            eth[14 + 40] = 135; eth[14 + 41] = 0;
            uint8_t *tgt = eth + 14 + 40 + 8;
            tgt[0] = 0xfe; tgt[1] = 0x80;
            tgt[8] = 0x00; tgt[9] = 0x11; tgt[10] = 0x22;
            tgt[11] = 0xff; tgt[12] = 0xfe;
            tgt[13] = 0x33; tgt[14] = 0x44; tgt[15] = 0x55;
            uint8_t got[6] = {};
            bool isGrp = false;
            assert(extractEthTxTarget(eth, sizeof(eth), got, &isGrp));
            assert(isGrp && memcmp(got, wantMac, 6) == 0);
            // 802.11 AWDL data frame layout (24-byte 802.11 + 16-byte LLC/AWDL + IPv6 at offset 40)
            uint8_t dot11[24 + 16 + 40 + 24] = {};
            dot11[0] = 0x08;
            memcpy(dot11 + 4, eth, 6);
            memcpy(dot11 + 40, eth + 14, 40 + 24);
            memset(got, 0, sizeof(got));
            assert(extractFrameNdpTargetMac(dot11, sizeof(dot11), got));
            assert(memcmp(got, wantMac, 6) == 0);
            // Non-NDP multicast (mDNS 33:33:00:00:00:fb) must NOT match.
            eth[2] = 0x00;
            assert(!extractEthTxTarget(eth, sizeof(eth), got, &isGrp));
            // Unicast IPv6 Ethernet frame extracts DA directly.
            memcpy(eth, wantMac, 6);
            assert(extractEthTxTarget(eth, sizeof(eth), got, &isGrp));
            assert(!isGrp && memcmp(got, wantMac, 6) == 0);
        }
        ps.clear();
        assert(ps.freshCount(t0) == 0 && ps.minUsUntilPresentAw(t0) == 0);
    }

    // Two-channel 5-tier demand-driven quota split (idle 96/32, en0-bulk 108/20, peer 92/36, setup 64/64, active 44/84).
    {
        const QuotaSplit idle = twoChannelQuota(kQuotaLevelIdle);
        const QuotaSplit en0b = twoChannelQuota(kQuotaLevelEn0Bulk);
        const QuotaSplit peer = twoChannelQuota(kQuotaLevelPeer);
        const QuotaSplit setup = twoChannelQuota(kQuotaLevelSetup);
        const QuotaSplit active = twoChannelQuota(kQuotaLevelActive);
        const QuotaSplit bulk = twoChannelQuota(kQuotaLevelBulk);
        assert(idle.station == 96 && idle.listener == 32 && idle.station + idle.listener == kMaxQuota);
        assert(en0b.station == 108 && en0b.listener == 20 && en0b.station + en0b.listener == kMaxQuota);
        assert(peer.station == 92 && peer.listener == 36 && peer.station + peer.listener == kMaxQuota);
        assert(setup.station == 64 && setup.listener == 64 && setup.station + setup.listener == kMaxQuota);
        assert(active.station == 44 && active.listener == 84 && active.station + active.listener == kMaxQuota);
        assert(bulk.station == 24 && bulk.listener == 104 && bulk.station + bulk.listener == kMaxQuota);
        assert(strcmp(quotaLevelLabel(kQuotaLevelEn0Bulk), "en0-bulk") == 0);
        assert(strcmp(quotaLevelLabel(kQuotaLevelBulk), "bulk") == 0);
        assert(stationLowLatencyQuota(kQuotaLevelEn0Bulk) &&
               !stationLowLatencyQuota(kQuotaLevelIdle) &&
               !stationLowLatencyQuota(kQuotaLevelPeer) &&
               !stationLowLatencyQuota(kQuotaLevelSetup) &&
               !stationLowLatencyQuota(kQuotaLevelActive) &&
               !stationLowLatencyQuota(kQuotaLevelBulk));
        assert(twoChannelQuota(false).listener == idle.listener && twoChannelQuota(true).listener == active.listener);
        assert(bulk.station >= 24 && bulk.listener > active.listener &&
               active.station > 0 && active.listener > setup.listener &&
               setup.listener > peer.listener && peer.listener > idle.listener &&
               idle.listener > en0b.listener && en0b.listener >= 20);
        assert(quotaLevelWanted(1000000ULL, false, 0, 0, 0) == kQuotaLevelIdle);
        assert(quotaLevelWanted(5000000ULL, false, 0, 1000000ULL, 0) == kQuotaLevelPeer);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 1000000ULL) == kQuotaLevelPeer);
        assert(quotaLevelWanted(5000000ULL, false, 0, 1000000ULL, 1000000ULL, true) == kQuotaLevelEn0Bulk);
        assert(quotaLevelWanted(1000000ULL + kQuotaPeerHoldUS, false, 0, 1000000ULL, 1000000ULL) == kQuotaLevelIdle);
        assert(quotaLevelWanted(5000000ULL, false, 4000000ULL, 1000000ULL, 0, true) == kQuotaLevelSetup);
        assert(quotaLevelWanted(4000000ULL + kQuotaSetupHoldUS, false, 4000000ULL, 4000000ULL, 0) == kQuotaLevelPeer);
        assert(quotaLevelWanted(5000000ULL, true, 0, 1000000ULL, 0, true) == kQuotaLevelActive);
        // Concurrent RX/TX updating lastDataUS slightly AFTER nowUS stays active at peer tier (never thrashes!).
        assert(quotaLevelWanted(1000000ULL, false, 0, 0, 1000050ULL) == kQuotaLevelPeer);
        // v49/v62: recent unicast data with a peer holds the active tier (8 s), not while en0 carries the transfer.
        assert(quotaLevelWanted(5000000ULL, false, 0, 4000000ULL, 4000000ULL, false, 4000000ULL) == kQuotaLevelActive);
        assert(quotaLevelWanted(4000000ULL + kQuotaUnicastHoldUS - 1, false, 0, 4000000ULL, 4000000ULL, false, 4000000ULL) == kQuotaLevelActive);
        assert(quotaLevelWanted(4000000ULL + kQuotaUnicastHoldUS, false, 0, 4000000ULL, 4000000ULL, false, 4000000ULL) == kQuotaLevelPeer);
        assert(quotaLevelWanted(5000000ULL, false, 0, 4000000ULL, 4000000ULL, true, 4000000ULL) == kQuotaLevelEn0Bulk);
        assert(quotaLevelWanted(5000000ULL, false, 4500000ULL, 0, 0, false, 4000000ULL) == kQuotaLevelActive);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, false, 0) == kQuotaLevelIdle);
        // v50: missed station beacons in the last 3 s force the idle tier, over bulk, unicast and setup.
        assert(quotaLevelWanted(5000000ULL, true, 4900000ULL, 4900000ULL, 4900000ULL, false, 4900000ULL, 4000000ULL) == kQuotaLevelIdle);
        assert(quotaLevelWanted(4000000ULL + kQuotaInfraGuardUS - 1, true, 0, 0, 0, false, 0, 4000000ULL) == kQuotaLevelIdle);
        assert(quotaLevelWanted(4000000ULL + kQuotaInfraGuardUS, true, 0, 0, 0, false, 0, 4000000ULL) == kQuotaLevelActive);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, false, 4900000ULL, 0) == kQuotaLevelActive);
        // v54: a search holds half the session. Over en0 bulk and the peer tier, never over the station guard, nor
        // under a transfer.
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, false, 0, 0, kQuotaLevelSetup) == kQuotaLevelSetup);
        assert(quotaLevelWanted(5000000ULL, false, 0, 4900000ULL, 4900000ULL, true, 0, 0, kQuotaLevelSetup) == kQuotaLevelSetup);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, true, 0, 0, kQuotaLevelActive) == kQuotaLevelActive);
        assert(quotaLevelWanted(5000000ULL, true, 0, 0, 0, false, 0, 0, kQuotaLevelSetup) == kQuotaLevelActive);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, false, 0, 4000000ULL, kQuotaLevelActive) == kQuotaLevelIdle);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, true, 0, 0, kQuotaLevelIdle) == kQuotaLevelEn0Bulk);
        // v59: guarded 104/128 bulk tier during sustained awdl0 bulk when en0 is quiet and beacons are clean.
        assert(quotaLevelWanted(5000000ULL, true, 0, 0, 0, false, 0, 0, kQuotaLevelIdle, true) == kQuotaLevelBulk);
        assert(quotaLevelWanted(5000000ULL, true, 0, 0, 0, false, 0, 0, kQuotaLevelIdle, false) == kQuotaLevelActive);
        assert(quotaLevelWanted(5000000ULL, true, 0, 0, 0, true, 0, 0, kQuotaLevelIdle, true) == kQuotaLevelActive);
        assert(quotaLevelWanted(5000000ULL, true, 0, 0, 0, false, 0, 4000000ULL, kQuotaLevelIdle, true) == kQuotaLevelIdle);
        assert(quotaLevelWanted(4000000ULL + kQuotaInfraGuardUS, true, 0, 0, 0, false, 0, 4000000ULL, kQuotaLevelIdle, true) == kQuotaLevelActive);
        assert(quotaLevelWanted(4000000ULL + kQuotaBulkCoolUS - 1, true, 0, 0, 0, false, 0, 4000000ULL, kQuotaLevelIdle, true) == kQuotaLevelActive);
        assert(quotaLevelWanted(4000000ULL + kQuotaBulkCoolUS, true, 0, 0, 0, false, 0, 4000000ULL, kQuotaLevelIdle, true) == kQuotaLevelBulk);
        // v62: guarded 104/128 bulk promotion on recent unicast activity, plus extended holds.
        assert(kQuotaUnicastHoldUS == 8000000ULL && kQuotaUnicastHoldUS < kQuotaPeerHoldUS);
        assert(kBaFilterIdleUS == 15000000ULL);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, false, 4900000ULL, 0, kQuotaLevelIdle, true) == kQuotaLevelBulk);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, false, 4900000ULL, 0, kQuotaLevelIdle, false) == kQuotaLevelActive);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, true, 4900000ULL, 0, kQuotaLevelIdle, true) == kQuotaLevelEn0Bulk);
        assert(quotaLevelWanted(5000000ULL, false, 0, 0, 0, false, 4900000ULL, 4000000ULL, kQuotaLevelIdle, true) == kQuotaLevelIdle);
        assert(quotaLevelWanted(4000000ULL + kQuotaInfraGuardUS, false, 0, 0, 0, false,
                                4000000ULL + kQuotaInfraGuardUS - 100000ULL, 4000000ULL, kQuotaLevelIdle, true) == kQuotaLevelActive);
        assert(quotaLevelWanted(4000000ULL + kQuotaBulkCoolUS - 1, false, 0, 0, 0, false,
                                4000000ULL + kQuotaBulkCoolUS - 100000ULL, 4000000ULL, kQuotaLevelIdle, true) == kQuotaLevelActive);
        assert(quotaLevelWanted(4000000ULL + kQuotaBulkCoolUS, false, 0, 0, 0, false,
                                4000000ULL + kQuotaBulkCoolUS - 100000ULL, 4000000ULL, kQuotaLevelIdle, true) == kQuotaLevelBulk);
        assert(timeWithinUS(1000000ULL, 1000050ULL, kDataActiveMs * 1000ULL));
        assert(!timeWithinUS(1000000ULL, 0, kDataActiveMs * 1000ULL));

        // Bulk awdl0 + en0 detector:
        // 1) Sparse Continuity/background (1-5 frames/s) stays non-bulk; en0 dominating immediately sets en0Bulk
        //    and holds for 2 quiet windows before clearing on the 3rd.
        AwdlBulkDetector bd{};
        assert(!bd.note(1000000ULL, 10, 100) && !bd.en0Bulk);
        assert(!bd.note(2000000ULL, 10 + kAwdlBulkEnterFrames - 1, 105) && !bd.en0Bulk);
        assert(!bd.note(3000000ULL, 18, 200) && bd.en0Bulk);
        for (int qw = 1; qw < kAwdlEn0BulkQuietChecks; qw++) {
            assert(!bd.note(3000000ULL + uint64_t(qw) * kAwdlBulkWindowUS, 18, 205) && bd.en0Bulk);
        }
        assert(!bd.note(3000000ULL + uint64_t(kAwdlEn0BulkQuietChecks) * kAwdlBulkWindowUS, 18, 210) && !bd.en0Bulk);
        // 2) awdl0-only fallback with QUIC backoff pause: enters at >= 6 frames/s when en0 is quiet (clears en0Bulk),
        //    survives 7 quiet 1 s windows, resets streak on >= 2 frames/s, and exits on 8th quiet window.
        assert(bd.note(6200000ULL, 18 + kAwdlBulkEnterFrames, 215) && !bd.en0Bulk);
        for (int w = 1; w < kAwdlBulkQuietChecks; w++)
            assert(bd.note(6200000ULL + uint64_t(w) * kAwdlBulkWindowUS, 18 + kAwdlBulkEnterFrames, 220));
        // Activity (>= kAwdlBulkKeepFrames) resets the quiet streak cleanly.
        assert(bd.note(6200000ULL + uint64_t(kAwdlBulkQuietChecks) * kAwdlBulkWindowUS,
                       18 + kAwdlBulkEnterFrames + kAwdlBulkKeepFrames, 225));
        for (int w = 1; w < kAwdlBulkQuietChecks; w++)
            assert(bd.note(6200000ULL + uint64_t(kAwdlBulkQuietChecks + w) * kAwdlBulkWindowUS,
                           18 + kAwdlBulkEnterFrames + kAwdlBulkKeepFrames, 230));
        // 8th consecutive quiet window with quiet en0 exits bulk.
        assert(!bd.note(6200000ULL + uint64_t(2 * kAwdlBulkQuietChecks) * kAwdlBulkWindowUS,
                        18 + kAwdlBulkEnterFrames + kAwdlBulkKeepFrames, 235) && !bd.en0Bulk);
        // 3) Fast en0 multipath handover: while in bulk, en0 surging (>= 40 pkt/s and >= 4 * awdlDelta)
        //    while awdl0 drops to keepalives (< 6 frames/s, even >= 2) stays 1 window and exits in 2 s to en0Bulk=true.
        bd.clear();
        assert(!bd.note(1000000ULL, 0, 0));
        assert(bd.note(1200000ULL, kAwdlBulkEnterFrames, 5));
        assert(bd.note(2200000ULL, kAwdlBulkEnterFrames + 3, 5 + kAwdlEn0BulkFrames));     // window 1 -> stay
        assert(!bd.note(3200000ULL, kAwdlBulkEnterFrames + 6, 5 + 2 * kAwdlEn0BulkFrames) && bd.en0Bulk); // window 2 -> handover
        // 4) Busy en0 guard: when en0 dominates, 6..11 awdl frames/s does NOT enter bulk, but >= 12 does (and clears en0Bulk).
        bd.clear();
        assert(!bd.note(1000000ULL, 0, 0));
        assert(!bd.note(2000000ULL, kAwdlBulkEnterBusyEn0Frames - 1, 100) && bd.en0Bulk);
        assert(bd.note(2500000ULL, (kAwdlBulkEnterBusyEn0Frames - 1) + kAwdlBulkEnterBusyEn0Frames, 200) && !bd.en0Bulk);
        // 5) v44 en0 LAN-peer classifier: only LAN-local far ends count toward en0-bulk.
        {
            auto mk = [](uint8_t *f, bool rx, bool qos, bool prot, bool v6, const uint8_t *peer) -> size_t {
                memset(f, 0, 160);
                f[0] = qos ? 0x88 : 0x08;
                f[1] = (rx ? 0x02 : 0x01) | (prot ? 0x40 : 0);
                size_t o = qos ? 26 : 24;
                if (prot) o += 8;
                const uint8_t llc[6] = {0xaa, 0xaa, 0x03, 0, 0, 0};
                memcpy(f + o, llc, 6);
                f[o + 6] = v6 ? 0x86 : 0x08; f[o + 7] = v6 ? 0xdd : 0x00;
                o += 8;
                if (v6) { f[o] = 0x60; memcpy(f + o + (rx ? 8 : 24), peer, 16); return o + 40; }
                f[o] = 0x45; memcpy(f + o + (rx ? 12 : 16), peer, 4); return o + 20;
            };
            uint8_t f[160];
            const uint8_t lan4[4] = {192, 168, 0, 40}, pub4[4] = {160, 79, 104, 10};
            uint8_t ll6[16] = {0xfe, 0x80}, pub6[16] = {0x26, 0x07};
            size_t n = mk(f, true, true, true, false, lan4);
            assert(en0LanPeerFrame(f, n, true, true));           // HW-decrypted QoS RX from LAN AirDrop peer
            assert(!en0LanPeerFrame(f, n, true, false));          // protected without CCMP-header knowledge: refuse
            n = mk(f, true, true, true, false, pub4);
            assert(!en0LanPeerFrame(f, n, true, true));          // internet download (public source) never counts
            n = mk(f, false, true, false, false, lan4);
            assert(en0LanPeerFrame(f, n, false, false));         // TX to LAN peer (destination checked)
            n = mk(f, false, true, false, false, pub4);
            assert(!en0LanPeerFrame(f, n, false, false));        // TX to internet (our private src ignored)
            n = mk(f, true, false, false, true, ll6);
            assert(en0LanPeerFrame(f, n, true, false));          // IPv6 link-local
            n = mk(f, true, false, false, true, pub6);
            assert(!en0LanPeerFrame(f, n, true, false));         // IPv6 global
            n = mk(f, true, true, false, false, lan4);
            f[1] = 0x00;                                          // AWDL (no DS bits) is never en0
            assert(!en0LanPeerFrame(f, n, true, false));
            assert(!en0LanPeerFrame(f, 20, true, false));
        }
        // Listener width and RX rate classification helpers.
        assert(listenerWidthMhz(true, 80) == 20);
        assert(listenerWidthMhz(true, 40) == 20);
        assert(listenerWidthMhz(false, 80) == 80);
        assert(listenerWidthMhz(false, 40) == 40);
        assert(listenerWidthMhz(false, 20) == 20);
        assert(classifyRxRate(false, false, 0) == kRxRateLegacy);
        assert(classifyRxRate(true, false, 0) == kRxRateHt20);
        assert(classifyRxRate(true, false, 1) == kRxRateHt40);
        assert(classifyRxRate(false, true, 0) == kRxRateVht20);
        assert(classifyRxRate(false, true, 1) == kRxRateVht40);
        assert(classifyRxRate(false, true, 2) == kRxRateVht80);
        // Transient host command ring errors must not permanently latch AWDL off; EIO still does.
        assert(isTransientCmdErr(28, 28, 16, 89, 6));
        assert(isTransientCmdErr(16, 28, 16, 89, 6));
        assert(isTransientCmdErr(89, 28, 16, 89, 6));
        assert(isTransientCmdErr(6, 28, 16, 89, 6));
        assert(!isTransientCmdErr(5, 28, 16, 89, 6));
        /* v57: a TIME_QUOTA without a reply goes out again, up to kQuotaLostMax in a row; a firmware error (EIO) never. */
        assert(!isTransientCmdErr(35, 28, 16, 89, 6));
        for (unsigned lost = 0; lost < kQuotaLostMax; lost++)
            assert(quotaReplyLost(35, 35, lost));
        assert(!quotaReplyLost(35, 35, kQuotaLostMax));
        assert(!quotaReplyLost(5, 35, 0) && !quotaReplyLost(6, 35, 0) && !quotaReplyLost(0, 35, 0));
        // Command-ring unhandled-response fallback requires opcode match + pending host response.
        assert(cmdUnhandledRespMatches(false, true, true, 0x0d, 0x10d));
        assert(!cmdUnhandledRespMatches(true, true, true, 0x0d, 0x10d));
        assert(!cmdUnhandledRespMatches(false, false, true, 0x0d, 0x10d));
        assert(!cmdUnhandledRespMatches(false, true, false, 0x0d, 0x10d));
        assert(!cmdUnhandledRespMatches(false, true, true, 0x0e, 0x10d));
        // Command-ring orphaned slot reclamation requires abandoned non-waiting slot >= 5 s old on non-full ring.
        assert(cmdSlotOrphaned(true, false, 1, 256, 10000000ULL, 1000000ULL));
        assert(!cmdSlotOrphaned(true, true, 1, 256, 10000000ULL, 1000000ULL));
        assert(!cmdSlotOrphaned(false, false, 1, 256, 10000000ULL, 1000000ULL));
        assert(!cmdSlotOrphaned(true, false, 255, 256, 10000000ULL, 1000000ULL));
        assert(!cmdSlotOrphaned(true, false, 1, 256, 5999999ULL, 1000000ULL));
        assert(!cmdSlotOrphaned(true, false, 1, 256, 10000000ULL, 0));
        // 2SS MIMO restricted to 5 GHz (> 14); 2.4 GHz (ch 6) stays 1SS on BT-free Antenna A.
        assert(!allowTwoAntTx(6, 3, true, true));
        assert(!allowTwoAntTx(11, 3, true, true));
        assert(allowTwoAntTx(44, 3, true, true));
        assert(allowTwoAntTx(149, 3, true, true));
        assert(!allowTwoAntTx(149, 1, true, true));
        // Retry-aware adaptive TX rate ladder: heavy retries (>= 3) or >= 2.5 ms air time or > 10% loss step down;
        // short unicast control frames (<= 256 B) always stay on robust 1SS OFDM 24 Mbit/s.
        static_assert(kDataTxRefillMark < kDataTxQueued && kDataTxQueued < kTxMaxQueued && kTxMaxQueued < 64,
                      "queue 2 watermarks must stay strictly below IWM_FRAME_LIMIT");
        assert(unicastDataRateNFlags(112, 6, 1, 20, true) == unicastRateNFlags(0, 1, 20, true));
        assert(unicastDataRateNFlags(256, 8, 1, 80, true) == unicastRateNFlags(0, 1, 80, true));
        assert(unicastDataRateNFlags(257, 6, 1, 20, true) == unicastRateNFlags(6, 1, 20, true));
        assert(unicastDataRateNFlags(1480, 8, 1, 80, true) == unicastRateNFlags(8, 1, 80, true));
        // BT-coex TX priority: 2.4 GHz AWDL gets priority 3 (mgmt/group) and 2/3 (data); 5 GHz gets 0.
        assert(coexTxPrio(149, false, true, true) == 0 && coexTxPrio(44, true, false, true) == 0);
        assert(coexTxPrio(6, false, false, true) == 3 && coexTxPrio(6, true, true, true) == 3);
        assert(coexTxPrio(6, true, false, true) == 2 && coexTxPrio(6, true, false, false) == 3);
        // 2.4 GHz-only bubble RSSI guard: nearby ch-6 peers (-68..-43 dBm) lift to -42 dBm;
        // distant bystanders (< -68 dBm), strong peers (>= -42 dBm), and 5 GHz stay untouched.
        assert(reportedActionRssiDbm(6, -35) == -35);
        assert(reportedActionRssiDbm(6, -42) == -42);
        assert(reportedActionRssiDbm(6, -46) == -42);
        assert(reportedActionRssiDbm(6, -54) == -42);
        assert(reportedActionRssiDbm(6, -68) == -42);
        assert(reportedActionRssiDbm(6, -69) == -69);
        assert(reportedActionRssiDbm(6, -77) == -77);
        assert(reportedActionRssiDbm(149, -54) == -54);
        assert(reportedActionRssiDbm(44, -60) == -60);
        // ADDBA Response (Status = 37, Request Declined) builder.
        {
            uint8_t req[kAddbaFrameLen] = {};
            const uint8_t peerMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
            const uint8_t ownMac[6]  = {0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
            req[0] = 0xd0;
            memcpy(req + 4, ownMac, 6);
            memcpy(req + 10, peerMac, 6);
            memcpy(req + 16, kAwdlBssid, 6);
            req[24] = 3; req[25] = 0; req[26] = 0x42; // Category BA, ADDBA Request, dialog 0x42
            req[27] = 0x07; req[28] = 0x10;           // A-MSDU=1, Policy=1, TID=1 (0x04), BufSize=64
            uint8_t resp[kAddbaFrameLen] = {};
            assert(buildAddbaDecline(req, sizeof(req), ownMac, resp));
            assert(resp[0] == 0xd0 && resp[1] == 0x00);
            assert(memcmp(resp + 4, peerMac, 6) == 0 && memcmp(resp + 10, ownMac, 6) == 0);
            assert(memcmp(resp + 16, kAwdlBssid, 6) == 0);
            assert(resp[24] == 3 && resp[25] == 1 && resp[26] == 0x42);
            assert(resp[27] == 37 && resp[28] == 0); // Status = 37 (Request Declined)
            assert(resp[29] == 0x06 && resp[30] == 0x00); // Policy=1 + TID=1 preserved; A-MSDU=0, BufSize=0
            assert(resp[31] == 0x00 && resp[32] == 0x00);
            assert(!buildAddbaDecline(req, 32, ownMac, resp));
            req[10] |= 1; // multicast SA rejected
            assert(!buildAddbaDecline(req, sizeof(req), ownMac, resp));
        }
        uint8_t rStep = 6;
        uint32_t rOk = 0, rFail = 0, rUps = 0, rDowns = 0;
        for (unsigned i = 0; i < kTxRateWindow; ++i)
            stepTxRate(rStep, rOk, rFail, rUps, rDowns, true, 6, i < 4 ? 3 : 0); // 4/32 = 12.5% (> 10%) steps down
        assert(rStep == 5 && rDowns == 1);
        for (unsigned i = 0; i < kTxRateWindow; ++i)
            stepTxRate(rStep, rOk, rFail, rUps, rDowns, true, 6, 0, i < 4 ? 2600 : 300); // heavy air time steps down too
        assert(rStep == 4 && rDowns == 2);
        for (unsigned i = 0; i < kTxRateWindow; ++i)
            stepTxRate(rStep, rOk, rFail, rUps, rDowns, true, 6, 2, 300); // healthy frames step back up
        assert(rStep == 5 && rUps == 1);
    }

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

    // Per-peer 802.11 RX duplicate filter and background scan deferral.
    {
        static PeerRxDupFilter<4> dups{};
        const uint8_t peer1[6] = {0x02, 0, 0, 0, 0, 0x01};
        const uint8_t peer2[6] = {0x02, 0, 0, 0, 0, 0x02};
        const uint64_t t0 = 50000000ULL;
        // Initial frame accepted; non-retry same seq accepted; retry same seq within 2 s dropped.
        assert(!dups.isDuplicateAndNote(peer1, 0, 0x1230, false, t0));
        assert(!dups.isDuplicateAndNote(peer1, 0, 0x1230, false, t0 + 1000));
        assert(dups.isDuplicateAndNote(peer1, 0, 0x1230, true, t0 + 2000));
        // Different TID or different peer is not a duplicate.
        assert(!dups.isDuplicateAndNote(peer1, 1, 0x1230, true, t0 + 3000));
        assert(!dups.isDuplicateAndNote(peer2, 0, 0x1230, true, t0 + 4000));
        // Same seq retried past kRxDupWindowUS is accepted again.
        assert(!dups.isDuplicateAndNote(peer1, 0, 0x1230, true, t0 + 2000 + kRxDupWindowUS + 1));

        // 64-MPDU A-MPDU sliding window: out-of-order and duplicates across buffered MPDUs.
        const uint64_t t1 = t0 + 10000000ULL;
        const auto scCtrl = [](uint16_t seq, uint8_t frag = 0) -> uint16_t {
            return uint16_t((seq << 4) | (frag & 0xfu));
        };
        assert(!dups.isDuplicateAndNote(peer1, 2, scCtrl(100), false, t1));
        assert(!dups.isDuplicateAndNote(peer1, 2, scCtrl(102), false, t1 + 10));
        assert(!dups.isDuplicateAndNote(peer1, 2, scCtrl(103), false, t1 + 20));
        assert(!dups.isDuplicateAndNote(peer1, 2, scCtrl(101), true, t1 + 30));  // out-of-order retry
        assert(dups.isDuplicateAndNote(peer1, 2, scCtrl(101), true, t1 + 40));   // duplicate retry
        assert(dups.isDuplicateAndNote(peer1, 2, scCtrl(102), true, t1 + 50));   // duplicate retry
        assert(!dups.isDuplicateAndNote(peer1, 2, scCtrl(102), false, t1 + 60)); // non-retry accepted
        // Large forward jump (>= 64) shifts seq 103 out of the 64-MPDU window.
        assert(!dups.isDuplicateAndNote(peer1, 2, scCtrl(200), false, t1 + 70));
        assert(!dups.isDuplicateAndNote(peer1, 2, scCtrl(103), true, t1 + 80));
        // 12-bit sequence wrap-around (4095 -> 0 -> 1 -> out-of-order 4094).
        assert(!dups.isDuplicateAndNote(peer1, 3, scCtrl(4095), false, t1 + 100));
        assert(!dups.isDuplicateAndNote(peer1, 3, scCtrl(0), false, t1 + 110));
        assert(!dups.isDuplicateAndNote(peer1, 3, scCtrl(1), false, t1 + 120));
        assert(dups.isDuplicateAndNote(peer1, 3, scCtrl(4095), true, t1 + 130));
        assert(!dups.isDuplicateAndNote(peer1, 3, scCtrl(4094), false, t1 + 140));
        assert(dups.isDuplicateAndNote(peer1, 3, scCtrl(4094), true, t1 + 150));

        // Non-MQRX (8265) vs MQRX ADD_STA BA status check.
        assert(addBaTidOk(0, 0x1, 0xff, 0x1, false, 0x8000));
        assert(!addBaTidOk(0, 0x0, 0xff, 0x1, false, 0x8000));
        assert(!addBaTidOk(5, 0x1, 0xff, 0x1, false, 0x8000));
        assert(!addBaTidOk(0, 0x1, 0xff, 0x1, true, 0x8000));
        assert(addBaTidOk(0, 0x8001, 0xff, 0x1, true, 0x8000));

        // Background scan deferral: off when idle or peer-only, on during en0-bulk/setup/active or multipath data.
        assert(!bgscanDeferWanted(t0, 0, 0, kQuotaLevelIdle));
        assert(!bgscanDeferWanted(t0, 0, 0, kQuotaLevelPeer));
        assert(bgscanDeferWanted(t0, 0, 0, kQuotaLevelEn0Bulk));
        assert(bgscanDeferWanted(t0, 0, 0, kQuotaLevelSetup));
        assert(bgscanDeferWanted(t0, 0, 0, kQuotaLevelActive));
        assert(bgscanDeferWanted(t0, 0, 0, kQuotaLevelBulk));
        assert(bgscanDeferWanted(t0, t0 - kBgscanDeferUS + 1000, 0, kQuotaLevelPeer));
        assert(bgscanDeferWanted(t0, t0 - kBgscanDeferUS + 1000, 0, kQuotaLevelIdle));
        assert(bgscanDeferWanted(t0, 0, t0 - kBgscanDeferUS + 1000, kQuotaLevelIdle));
        assert(!bgscanDeferWanted(t0, t0 - kBgscanDeferUS, 0, kQuotaLevelIdle));

        // BA peer switch guard: hold active BA peer for kBaPeerSwitchQuietUS before switching.
        assert(!baPeerSwitchAllowed(false, true, true, false, t1, t1 - 1000000ULL));
        assert(baPeerSwitchAllowed(false, true, true, false, t1, t1 - kBaPeerSwitchQuietUS));
        assert(!baPeerSwitchAllowed(false, true, true, true, t1, t1 - kBaPeerSwitchQuietUS - 1000ULL));
        assert(!baPeerSwitchAllowed(true, true, true, false, t1, t1 - kBaPeerSwitchQuietUS - 1000ULL));
        assert(baRequest(false, false, t1, 0) == BaRequest::Accept);
        assert(baRequest(true, true, t1, t1) == BaRequest::Accept);
        assert(baRequest(true, false, t1, t1 + 1) == BaRequest::Decline);
        assert(baRequest(true, false, t1, t1 - kBaPeerSwitchQuietUS + 1) == BaRequest::Decline);
        assert(baRequest(true, false, t1, t1 - kBaPeerSwitchQuietUS) == BaRequest::RetireFirst);

        // Two-channel Action-Frame keepalive cache.
        static PeerAfKeepalive<4> ka{};
        uint8_t af[64]{};
        af[0] = 0xd0;
        const uint16_t initSc = uint16_t(4095u << 4);
        af[22] = uint8_t(initSc);
        af[23] = uint8_t(initSc >> 8);
        af[32] = 0x10; af[33] = 0x27; // phyTime = 10000 (0x2710)
        af[36] = 0x20; af[37] = 0x4e; // targetTime = 20000 (0x4e20)
        uint8_t kaOut[128]{};
        size_t kaLen = 0;
        int32_t kaRssi = 0;

        const uint64_t tBase = 100000000ULL;
        ka.noteAction(peer1, af, sizeof(af), 149, -50, tBase);
        // Does not fire without recent noteData.
        assert(!ka.takeKeepalive(tBase + kAfKeepaliveSilenceUS + 1000ULL, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        // Add live data heartbeat; still does not fire before kAfKeepaliveSilenceUS.
        ka.noteData(peer1, tBase + 2000000ULL);
        assert(!ka.takeKeepalive(tBase + kAfKeepaliveSilenceUS - 1ULL, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        // Wrong channel does not fire.
        assert(!ka.takeKeepalive(tBase + kAfKeepaliveSilenceUS + 100000ULL, 6, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        // Fires once >= kAfKeepaliveSilenceUS with live data; advances 12-bit seq (4095 -> 0) and LE timestamps.
        const uint64_t tFire1 = tBase + kAfKeepaliveSilenceUS + 100000ULL;
        assert(ka.takeKeepalive(tFire1, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        assert(kaLen == sizeof(af) && kaRssi == -50);
        const uint16_t gotSc1 = uint16_t(kaOut[22] | (uint16_t(kaOut[23]) << 8));
        assert((gotSc1 >> 4) == 0u);
        auto readU32 = [](const uint8_t *p) -> uint32_t {
            return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
        };
        const uint32_t d1 = uint32_t(tFire1 - tBase);
        assert(readU32(kaOut + 32) == 10000u + d1);
        assert(readU32(kaOut + 36) == 20000u + d1);
        // Enforces kAfKeepaliveSilenceUS before second replay.
        ka.noteData(peer1, tFire1 + 500000ULL);
        assert(!ka.takeKeepalive(tFire1 + kAfKeepaliveSilenceUS - 1ULL, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        // Fires second replay advancing seq 0 -> 1.
        const uint64_t tFire2 = tFire1 + kAfKeepaliveSilenceUS;
        ka.noteData(peer1, tFire2 - 100000ULL);
        assert(ka.takeKeepalive(tFire2, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        assert((uint16_t(kaOut[22] | (uint16_t(kaOut[23]) << 8)) >> 4) == 1u);
        // Stops firing once noteData is older than kAfKeepaliveDataWindowUS.
        const uint64_t tStaleData = (tFire2 - 100000ULL) + kAfKeepaliveDataWindowUS;
        assert(!ka.takeKeepalive(tStaleData + kAfKeepaliveSilenceUS, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        // Stops firing when real AF exceeds kAfKeepaliveMaxAgeUS even with fresh data.
        ka.noteData(peer1, tBase + kAfKeepaliveMaxAgeUS);
        assert(!ka.takeKeepalive(tBase + kAfKeepaliveMaxAgeUS + 1000ULL, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        // en0-bulk keepalive bridge: replays at >= kAfKeepaliveSilenceUS with no awdl0 data up to kAfKeepaliveEn0MaxAgeUS (25 s).
        ka.clear();
        ka.noteAction(peer1, af, sizeof(af), 149, -50, tBase);
        assert(!ka.takeKeepalive(tBase + kAfKeepaliveSilenceUS + 1000ULL, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi, false));
        assert(ka.takeKeepalive(tBase + kAfKeepaliveSilenceUS + 1000ULL, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi, true));
        assert(!ka.takeKeepalive(tBase + kAfKeepaliveEn0MaxAgeUS + 1000ULL, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi, true));
        // New real noteAction resets rxUS, lastDeliverUS, and replays.
        const uint64_t tReset = tBase + kAfKeepaliveMaxAgeUS + 2000000ULL;
        ka.noteAction(peer1, af, sizeof(af), 149, -45, tReset);
        assert(!ka.takeKeepalive(tReset + 1000000ULL, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        ka.noteData(peer1, tReset + 2500000ULL);
        assert(ka.takeKeepalive(tReset + kAfKeepaliveSilenceUS, 149, kaOut, sizeof(kaOut), &kaLen, &kaRssi));
        assert(kaRssi == -45 && (uint16_t(kaOut[22] | (uint16_t(kaOut[23]) << 8)) >> 4) == 0u);
    }

    // Two-channel RX BA filter: stay off on bidirectional peer activity, restore PROMISC after 15 s idle.
    {
        const uint64_t tLast = 10000000ULL;
        assert(!baFilterOffWanted(false, true, tLast, tLast));
        assert(!baFilterOffWanted(true, false, tLast, tLast));
        assert(!baFilterOffWanted(true, true, tLast, 0));
        assert(baFilterOffWanted(true, true, tLast, tLast));
        assert(baFilterOffWanted(true, true, tLast + kBaFilterIdleUS - 1ULL, tLast));
        assert(!baFilterOffWanted(true, true, tLast + kBaFilterIdleUS, tLast));
        assert(baFilterOffWanted(true, true, tLast, tLast + 50ULL));
        assert(!baFilterOffWanted(true, true, tLast, tLast, false));
        assert(baFilterOffWanted(true, true, tLast, tLast, true));
        assert(baAckAllowed(false, false));   // sparse awdl0 handshake (no en0 bulk) -> HW BA ACK on
        assert(baAckAllowed(true, false));    // awdl0 bulk -> HW BA ACK on
        assert(baAckAllowed(true, true));     // awdl0 bulk while en0 busy -> HW BA ACK on
        assert(!baAckAllowed(false, true));   // en0-only multipath keepalives -> restore PROMISC
        assert(baFilterOffWanted(true, true, tLast, tLast, baAckAllowed(false, false)));
        assert(!baFilterOffWanted(true, true, tLast, tLast, baAckAllowed(false, true)));
        assert(listenerFilterFlags(false, false, 1, 2, 4) == 4);
        assert(listenerFilterFlags(false, true, 1, 2, 4) == 4);
        assert(listenerFilterFlags(true, false, 1, 2, 4) == (1 | 2 | 4));
        assert(listenerFilterFlags(true, true, 1, 2, 4) == (2 | 4));
    }
    {
        static PeerDiag<2> pd;
        pd.clear();
        const uint8_t a[6] = {1, 2, 3, 4, 5, 6}, b[6] = {1, 2, 3, 4, 5, 7}, c[6] = {9, 9, 9, 9, 9, 9};
        ItlAWDL::PeerSyncInfo info{};
        for (unsigned k = 0; k < 16; k++) info.channels[k] = k < 7 ? 149 : 6;
        info.awPeriodTU = 16;
        ItlAWDL::SyncParseDiag ok{}, bad{};
        bad.why = ItlAWDL::kSyncSeqHeader; bad.seqHeader[1] = 0;
        pd.noteTx(a, true, false);                       /* unknown peer: no entry */
        assert(!pd.find(a));
        pd.noteSync(a, true, ok, info, 149);
        pd.noteSync(a, false, bad, info, 149);
        pd.noteTx(a, true, false); pd.noteTx(a, false, true); pd.noteTx(a, false, false);
        auto *e = pd.find(a);
        assert(e && e->syncOk == 1 && e->syncRefused == 1 && e->lastWhy == ItlAWDL::kSyncSeqHeader);
        assert(e->txOk == 1 && e->txNoAck == 1 && e->txOther == 1 && PeerDiag<2>::presentOn(*e) == 7);
        pd.noteSync(b, true, ok, info, 149);
        pd.noteSync(c, true, ok, info, 149);             /* evicts least recently used (a) */
        assert(!pd.find(a) && pd.find(b) && pd.find(c));
    }
    // v54: when, how loud and where a device was heard. onMainUS is what holdFor goes by.
    {
        const uint8_t phone[6] = {2, 0, 0, 0, 0, 1};
        PeerDiag<3> pd{};
        ItlAWDL::SyncParseDiag ok{};
        ItlAWDL::PeerSyncInfo info{};
        pd.noteHeard(phone, 500, -60, 149, true);
        assert(!pd.find(phone));            /* noteSync() makes the entry */
        pd.noteSync(phone, true, ok, info, 149);
        pd.noteHeard(phone, 1000, -60, 149, true);
        pd.noteHeard(phone, 2000, -48, 6, false);
        pd.noteHeard(phone, 3000, -71, 6, false);
        const auto *e = pd.find(phone);
        assert(e && e->firstUS == 1000 && e->lastUS == 3000 && e->onMainUS == 1000);
        assert(e->bestDbm == -48 && e->lastDbm == -71 && e->onVisitChannel == 2);
    }
    puts("iwm_awdl_mac ok");
    // v54: when macOS is searching. The clock starts at 1 s: 0 means "never".
    {
        const uint64_t s1 = 1000000ULL, t0 = 1000 * s1;
        assert(!searching(t0, 0, 0, false, false));
        assert(searching(t0 + 29 * s1, t0, 0, false, false) && !searching(t0 + 30 * s1, t0, 0, false, false));
        // December 24: macOS asked on awdl0 at these times (s after 01:36:00) and gave up at 82 s and 148 s. One search
        // each, although the Mac was talking to devices on the home network throughout.
        const unsigned asked[] = {32, 33, 34, 35, 39, 50, 100, 101, 104, 113, 140};
        unsigned starts = 0;
        bool was = false;
        for (unsigned at = 0; at < 200; ++at) {
            uint64_t last = 0;
            for (unsigned a : asked)
                if (a <= at)
                    last = t0 + a * s1;
            const bool is = searching(t0 + at * s1, last, 0, true, false);
            starts += is && !was;
            assert(!(at >= 32 && at < 80) || is);
            assert(!(at >= 100 && at < 170) || is);
            was = is;
        }
        assert(starts == 2 && !was);
        // AirDrop's own LAN path ends it once a peer has answered, and so does a real transfer.
        assert(!searching(t0 + 5 * s1, t0, t0 + s1, true, false));
        assert(searching(t0 + 5 * s1, t0, t0 + s1, false, false));
        assert(!searching(t0 + s1, t0, 0, true, true));

        // How heavy the traffic on the home network is.
        AwdlBulkDetector d{};
        (void)d.note(t0, 0, 0);
        (void)d.note(t0 + s1, 0, kAwdlEn0HeavyFrames - 1);
        assert(d.en0Bulk && !d.en0Heavy(t0 + s1));
        (void)d.note(t0 + 2 * s1, 0, 2 * kAwdlEn0HeavyFrames);
        assert(d.en0Heavy(t0 + 2 * s1) && d.en0Heavy(t0 + 4 * s1) && !d.en0Heavy(t0 + 5 * s1));
        // The listener was away for 20 s: what passed meanwhile is not a rate.
        AwdlBulkDetector g{};
        (void)g.note(t0, 0, 0);
        (void)g.note(t0 + 20 * s1, 0, 5000);
        assert(!g.en0Heavy(t0 + 20 * s1));
        d.clear();
        assert(!d.en0Heavy(t0 + 2 * s1));
    }

    // v54: visits to channel 6.
    {
        const uint64_t s1 = 1000000ULL, ms = 1000ULL, t0 = 1000 * s1;
        const uint8_t phone[6] = {2, 0, 0, 0, 0, 1}, other[6] = {2, 0, 0, 0, 0, 2};
        // A search with nobody nearby on 149, up to the start of its first visit.
        auto toVisit = [&](ChannelSearch &c, uint64_t t) {
            for (; !c.tick(t, true, false, true, 149); t += 20 * ms)
                assert(t < t0 + 3600 * s1);
            return t;
        };

        // No search, no visit, however long.
        ChannelSearch q{};
        q.arrived(t0);
        for (uint64_t t = t0; t < t0 + 3600 * s1; t += s1)
            assert(!q.tick(t, false, false, true, 149) && q.channelFor(t, 149, true, true) == 149);
        assert(q.visits == 0 && q.searches == 0 && q.searchFloor(t0) == kQuotaLevelIdle);

        // The listener has been on 149 for hours when the search starts: 149 gets its 5 s first.
        ChannelSearch c{};
        c.arrived(t0 - 900 * s1);
        assert(!c.tick(t0, true, false, true, 149) && c.searchFloor(t0) == kQuotaLevelSetup);
        uint64_t t = toVisit(c, t0);
        assert(t == t0 + kVisitEveryUS && c.visits == 1 && c.searches == 1);
        assert(c.channelFor(t, 149, true, true) == 6 && c.searchFloor(t) == kQuotaLevelActive);
        // Only beside a home network on another channel, and only if the gate allows channel 6.
        assert(c.channelFor(t, 149, false, true) == 149 && c.channelFor(t, 149, true, false) == 149);
        // Two AWDL periods, and over without anyone having to end it.
        assert(c.channelFor(t + 2 * 1024 * 1024, 149, true, true) == 6);
        assert(c.channelFor(t + kVisitUS, 149, true, true) == 149);
        // The share for the return is set before the next tick has seen that the visit is over.
        assert(c.searchFloor(t + kVisitUS) == kQuotaLevelSetup);
        assert(!c.tick(t + kVisitUS, true, false, true, 6) && c.visitChannel == 0);
        assert(c.searchFloor(t + kVisitUS) == kQuotaLevelSetup);

        // A 45 s attempt with nobody there: four visits, 35 s of it on 149. An endless search has no more.
        ChannelSearch l{};
        uint64_t on6 = 0;
        unsigned moves = 0, at = 149;
        for (t = t0; t < t0 + 900 * s1; t += 20 * ms) {
            // As the driver: the tick first asks where to be, and moves the listener before anything else.
            const unsigned want = l.channelFor(t, 149, true, true);
            if (want != at) {
                at = want;
                l.arrived(t);
                moves++;
            }
            (void)l.tick(t, true, false, true, at);
            on6 += at == 6 ? 20 * ms : 0;
            if (t == t0 + 45 * s1)
                assert(l.visits == 4 && on6 < 10 * s1);
        }
        assert(l.visits == kVisitsPerSearch && l.searches == 1 && moves == 2 * kVisitsPerSearch && at == 149);
        // The next search has its own.
        assert(!l.tick(t, false, false, true, 149) && toVisit(l, t) && l.searches == 2);

        // Visits that find nobody get fewer: two attempts with four each, then two each. A device that is only on
        // channel 6 changes that back; one that is on both channels doesn't, as it can be met on 149.
        auto lonely = [&](ChannelSearch &c, uint64_t from) {
            const uint32_t before = c.visits;
            unsigned now = 149;
            for (uint64_t u = from; u < from + 45 * s1; u += 20 * ms) {
                const unsigned want = c.channelFor(u, 149, true, true);
                if (want != now) {
                    now = want;
                    c.arrived(u);
                }
                (void)c.tick(u, true, false, true, now);
            }
            (void)c.tick(from + 60 * s1, false, false, true, 149);
            return c.visits - before;
        };
        ChannelSearch f{};
        assert(lonely(f, t0) == 4 && lonely(f, t0 + 100 * s1) == 4 && f.inVain == kVisitsInVain);
        assert(lonely(f, t0 + 200 * s1) == 2 && lonely(f, t0 + 300 * s1) == 2);
        uint64_t fv = toVisit(f, t0 + 400 * s1);
        f.heard(fv + 300 * ms, 6, other, -50, true, true);
        assert(!f.tick(fv + 30 * s1, false, false, true, 149) && lonely(f, t0 + 500 * s1) == 2);
        fv = toVisit(f, t0 + 600 * s1);
        f.heard(fv + 300 * ms, 6, phone, -50, true, false);
        assert(!f.tick(fv + 30 * s1, false, false, true, 149) && lonely(f, t0 + 700 * s1) == 4);

        // The phone is only on channel 6 (no 149 in its schedule): stay, but not for ever without data.
        ChannelSearch o{};
        const uint64_t ov = toVisit(o, t0);
        for (t = ov; o.channelFor(t, 149, true, true) == 6; t += 500 * ms) {
            o.heard(t, 6, phone, -50, true, false);
            assert(!o.tick(t, true, false, true, 6) && t < ov + 60 * s1);
        }
        assert(t - ov >= kVisitStayMaxUS && t - ov <= kVisitStayMaxUS + s1 && o.onlyFrames > 20);
        // Its data keeps the listener there through a transfer of two minutes, and unicast to it goes out.
        ChannelSearch x{};
        const uint64_t xv = toVisit(x, t0);
        x.heard(xv + 300 * ms, 6, phone, -50, true, false);
        for (t = xv + 400 * ms; t < xv + 120 * s1; t += 500 * ms) {
            x.dataFrom(t, 6, phone);
            assert(!x.holdFor(t, 6, phone, t0) && !x.tick(t, true, true, true, 6));
            assert(x.channelFor(t, 149, true, true) == 6);
        }
        assert(x.channelFor(t + kVisitStayUS, 149, true, true) == 149 && x.sentBack == 0);
        // Data from another device doesn't.
        x.dataFrom(t, 6, other);
        assert(x.channelFor(t + kVisitStayUS, 149, true, true) == 149);

        // macOS answers a sender that waits on 149 ("Accept" after 20 s) in the middle of a visit: back at once, and the
        // frame waits. Our own sending never holds the listener on channel 6.
        ChannelSearch h{};
        const uint64_t hv = toVisit(h, t0);
        // A device that hasn't been heard on 149 lately may as well be on channel 6: its frame doesn't end the visit.
        assert(!h.holdFor(hv + 400 * ms, 6, other, 0) && !h.holdFor(hv + 400 * ms, 6, other, hv + 400 * ms - kOnMainUS));
        assert(h.sentBack == 0 && h.channelFor(hv + 400 * ms, 149, true, true) == 6);
        assert(h.holdFor(hv + 500 * ms, 6, other, hv - s1) && h.channelFor(hv + 500 * ms, 149, true, true) == 149);
        assert(h.holdFor(hv + 501 * ms, 6, other, hv - s1) && h.sentBack == 1);
        assert(!h.tick(hv + 520 * ms, true, true, true, 6) && h.visitChannel == 0);
        assert(!h.holdFor(hv + 540 * ms, 149, other, hv - s1));
        // Also while it stays for the phone.
        ChannelSearch y{};
        const uint64_t yv = toVisit(y, t0);
        y.heard(yv + 300 * ms, 6, phone, -50, true, false);
        assert(!y.holdFor(yv + 400 * ms, 6, phone, yv - s1) && y.holdFor(yv + 400 * ms, 6, other, yv - s1));
        assert(y.channelFor(yv + 400 * ms, 149, true, true) == 149);

        // A nearby device that has 149 too: no longer there than planned, then the largest share for 5 s. It doesn't hide
        // the phone, which is on channel 6 in the same slot.
        ChannelSearch m{};
        const uint64_t mv = toVisit(m, t0);
        m.heard(mv + 300 * ms, 6, other, -50, true, true);
        assert(m.metFrames == 1 && m.visitUntilUS == mv + kVisitUS);
        assert(!m.tick(mv + kVisitUS, true, false, true, 6) && m.visitChannel == 0);
        assert(m.searchFloor(mv + kVisitUS) == kQuotaLevelActive);
        assert(m.searchFloor(mv + 300 * ms + kVisitEveryUS) == kQuotaLevelSetup);
        ChannelSearch z{};
        const uint64_t zv = toVisit(z, t0);
        z.heard(zv + 300 * ms, 6, other, -50, true, true);
        z.heard(zv + 320 * ms, 6, phone, -50, true, false);
        assert(z.staying && !memcmp(z.only, phone, 6) && z.visitUntilUS == zv + 320 * ms + kVisitStayUS);
        // A neighbour's device through the wall changes nothing, nor does a frame without a readable schedule.
        ChannelSearch w{};
        const uint64_t wv = toVisit(w, t0);
        w.heard(wv + ms, 6, other, -80, true, false);
        w.heard(wv + ms, 6, other, -80, true, true);
        w.heard(wv + ms, 6, other, -50, false, false);
        assert(w.visitUntilUS == wv + kVisitUS && w.nearbyFrames == 1 && !w.metFrames && !w.onlyFrames && !w.staying);

        // Someone else nearby on 149 makes the visits rarer, but there still are visits.
        ChannelSearch n{};
        for (t = t0; !n.tick(t, true, false, true, 149); t += 20 * ms)
            n.heard(t, 149, other, -50, true, true);
        assert(t == t0 + kVisitEveryNearbyUS);
        // Data flowing with a peer, or no leave to visit: none. Nor when the listener already is on channel 6.
        ChannelSearch k{};
        for (t = t0; t < t0 + 60 * s1; t += 20 * ms)
            assert(!k.tick(t, true, true, true, 149) && !k.tick(t, true, false, false, 149) &&
                   !k.tick(t, true, false, true, 6));
    }

    // v54: a larger share at once, a smaller one after 3 s without a break.
    {
        const uint64_t s1 = 1000000ULL, t0 = 1000 * s1;
        QuotaSettle q{};
        assert(q.settle(t0, kQuotaLevelIdle, kQuotaLevelSetup, false) == kQuotaLevelSetup);
        assert(q.settle(t0, kQuotaLevelSetup, kQuotaLevelPeer, false) == kQuotaLevelSetup);
        assert(q.settle(t0 + 2 * s1, kQuotaLevelSetup, kQuotaLevelIdle, false) == kQuotaLevelSetup);
        assert(q.settle(t0 + 3 * s1, kQuotaLevelSetup, kQuotaLevelIdle, false) == kQuotaLevelIdle);
        // A break starts the 3 s again.
        assert(q.settle(t0 + 4 * s1, kQuotaLevelSetup, kQuotaLevelPeer, false) == kQuotaLevelSetup);
        assert(q.settle(t0 + 6 * s1, kQuotaLevelSetup, kQuotaLevelSetup, false) == kQuotaLevelSetup);
        assert(q.settle(t0 + 8 * s1, kQuotaLevelSetup, kQuotaLevelPeer, false) == kQuotaLevelSetup);
        assert(q.settle(t0 + 11 * s1, kQuotaLevelSetup, kQuotaLevelPeer, false) == kQuotaLevelPeer);
        // en0-bulk is the smallest share although its number is above idle's.
        assert(q.settle(t0 + 20 * s1, kQuotaLevelIdle, kQuotaLevelEn0Bulk, false) == kQuotaLevelIdle);
        assert(q.settle(t0 + 21 * s1, kQuotaLevelEn0Bulk, kQuotaLevelIdle, false) == kQuotaLevelIdle);
        // The station guard and a real LAN transfer don't wait.
        assert(q.settle(t0 + 30 * s1, kQuotaLevelActive, kQuotaLevelIdle, true) == kQuotaLevelIdle);
        assert(q.settle(t0 + 31 * s1, kQuotaLevelActive, kQuotaLevelEn0Bulk, true) == kQuotaLevelEn0Bulk);
        // v59: bulk steps up immediately, drops at once on guard/heavy en0, and holds 3 s before stepping down to active.
        assert(q.settle(t0 + 40 * s1, kQuotaLevelActive, kQuotaLevelBulk, false) == kQuotaLevelBulk);
        assert(q.settle(t0 + 41 * s1, kQuotaLevelBulk, kQuotaLevelIdle, true) == kQuotaLevelIdle);
        assert(q.settle(t0 + 42 * s1, kQuotaLevelBulk, kQuotaLevelActive, false) == kQuotaLevelBulk);
        assert(q.settle(t0 + 44 * s1, kQuotaLevelBulk, kQuotaLevelActive, false) == kQuotaLevelBulk);
        assert(q.settle(t0 + 45 * s1, kQuotaLevelBulk, kQuotaLevelActive, false) == kQuotaLevelActive);
        // As Linux: 32 against 36 of 128 isn't worth a command; the station's low latency is.
        assert(!quotaWorthSending(kQuotaLevelIdle, kQuotaLevelPeer) && !quotaWorthSending(kQuotaLevelPeer, kQuotaLevelIdle));
        assert(quotaWorthSending(kQuotaLevelIdle, kQuotaLevelEn0Bulk) && quotaWorthSending(kQuotaLevelSetup, kQuotaLevelPeer));
        assert(!quotaWorthSending(kQuotaLevelSetup, kQuotaLevelSetup));
    }

    // v55: only the AP's frames to us reach net80211.
    {
        const uint8_t own[6] = {2, 0, 0, 0, 0, 1}, ap[6] = {2, 0, 0, 0, 0, 2}, other[6] = {2, 0, 0, 0, 0, 3};
        const uint8_t group[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        const auto rx = [&](uint8_t fc0, uint8_t fc1, const uint8_t *a1, const uint8_t *a2, const uint8_t *a3, bool run) {
            uint8_t f[26] = {fc0, fc1};
            memcpy(f + 4, a1, 6); memcpy(f + 10, a2, 6); memcpy(f + 16, a3, 6);
            return stationRx(f, sizeof(f), own, ap, run);
        };
        const uint8_t flags[] = {0x02, 0x0a, 0x42};
        for (uint8_t fc1 : flags) {                     // plain, retried, protected
            assert(rx(0x88, fc1, own, ap, other, true) == StationRx::Own);
            assert(rx(0x08, fc1, group, ap, other, true) == StationRx::Own);
            assert(rx(0x88, fc1, other, ap, own, true) == StationRx::Other);
            assert(rx(0x88, fc1, own, other, ap, true) == StationRx::Other);
        }
        assert(rx(0x88, 0x01, ap, other, own, true) == StationRx::Other);
        assert(rx(0x88, 0x00, own, other, kAwdlBssid, true) == StationRx::Awdl);
        assert(rx(0x88, 0x00, group, other, kAwdlBssid, false) == StationRx::Awdl);
        assert(rx(0xd0, 0x00, group, other, kAwdlBssid, true) == StationRx::Awdl);
        // While joining, data is left to net80211; the AP's management frames always.
        assert(rx(0x88, 0x02, own, other, ap, false) == StationRx::Own);
        const uint8_t mgmt[] = {0x10, 0x30, 0xa0, 0xb0, 0xc0, 0xd0};
        for (uint8_t fc0 : mgmt) {
            assert(rx(fc0, 0x00, own, ap, ap, false) == StationRx::Own);
            assert(rx(fc0, 0x00, group, ap, ap, true) == StationRx::Own);
            assert(rx(fc0, 0x00, other, ap, ap, true) == StationRx::Other);
        }
        assert(rx(0x80, 0x00, group, other, other, true) == StationRx::Own);
        assert(rx(0x50, 0x00, other, other, other, true) == StationRx::Own);
        assert(rx(0x84, 0x00, own, ap, ap, true) == StationRx::Own);
        const uint8_t shortFrame[16] = {0x88};
        assert(stationRx(shortFrame, sizeof(shortFrame), own, ap, true) == StationRx::Own);
        assert(stationRx(nullptr, 0, own, ap, true) == StationRx::Own);
    }

    // Only a single-TID BAR from the current peer on an agreed TID may release data.
    {
        const uint8_t own[6] = {2, 0, 0, 0, 0, 1}, peer[6] = {2, 0, 0, 0, 0, 2};
        uint8_t f[kBarLength] = {0x84};
        memcpy(f + 4, own, 6);
        memcpy(f + 10, peer, 6);
        f[16] = 4; f[17] = 0x60; f[18] = 0x30; f[19] = 0x12;
        uint8_t tid = 0;
        uint16_t ssn = 0;
        const auto bar = [&] { return parseBar(f, sizeof(f), own, peer, 0x41, tid, ssn); };
        assert(bar() && tid == 6 && ssn == 0x123);
        for (size_t n = 0; n <= 32; n++)
            assert(parseBar(f, n, own, peer, 0x41, tid, ssn) == (n == 20));
        assert(!parseBar(nullptr, 20, own, peer, 0x41, tid, ssn));
        for (unsigned i : {0u, 1u, 4u, 10u, 17u, 18u}) {
            f[i] ^= 1; assert(!bar()); f[i] ^= 1;
        }
        f[16] = 6; assert(!bar());  // multi-TID
        f[16] = 0; assert(bar());   // basic
        f[17] = 0x80; assert(!bar());
        f[17] = 0x10; assert(!bar());
        f[17] = 0; assert(bar() && tid == 0);
    }

    // v56: the Block Ack peer's frames back in order.
    {
        static RxOrder o{};
        const uint8_t peer[6] = {2, 0, 0, 0, 0, 1}, otherPeer[6] = {2, 0, 0, 0, 0, 2};
        std::vector<uint16_t> up;
        const auto deliver = [&](const uint8_t *b, size_t n) {
            assert(n == 40u + b[0] % 7u && b[n - 1] == 0xee);
            up.push_back(uint16_t(b[0] | b[1] << 8));
        };
        uint64_t now = 1000000;
        const auto rx = [&](uint16_t seq, unsigned tid = 0, uint8_t session = 1, uint16_t ssn = 100, uint16_t window = 64) {
            uint8_t b[64] = {};
            b[0] = uint8_t(seq);
            b[1] = uint8_t(seq >> 8);
            const size_t n = 40u + b[0] % 7u;
            b[n - 1] = 0xee;
            o.frame(peer, tid, session, ssn, window, seq, b, n, now, deliver);
        };
        const auto got = [&](std::vector<uint16_t> want) { const bool ok = up == want; up.clear(); return ok; };
        const auto reset = [&] { o.clear(); up.clear(); };

        // In order: straight up. A retried frame: its successors wait for it.
        rx(100); rx(101); assert(got({100, 101}) && !o.used);
        rx(103); rx(104); assert(got({}) && o.waiting() == 2);
        rx(104); assert(o.nDup == 1 && o.waiting() == 2);
        now += 5000; rx(102); assert(got({102, 103, 104}) && !o.used && o.maxWaitUS == 5000);
        // Below the window: late, never dropped.
        rx(90); assert(got({90}) && o.nLate == 1);

        // A gap that never fills: given up after kOrderWaitUS, not before; younger frames keep waiting.
        rx(106); now += 60000; rx(108); assert(got({}));
        assert(o.expire(now, deliver) == 40000 && got({}));
        now += 40000; assert(o.expire(now, deliver) == 60000 && got({106}) && o.nSkipped == 1);
        now += 60000; assert(o.expire(now, deliver) == 0 && got({108}) && !o.used);
        rx(105); assert(got({105}));
        // An older frame behind a younger gap filler goes with everything before it.
        rx(111); now += 90000; rx(110); now += 10000;
        assert(o.expire(now, deliver) == 0 && got({110, 111}));

        // Past the window's end: it slides, the lost ones are skipped.
        rx(114); rx(112 + 64); assert(got({}) && o.waiting() == 2);
        rx(112 + 66); assert(got({114}) && o.waiting() == 2);
        // The Block Ack request moves it; an old, odd or empty one doesn't.
        o.moveTo(0, 90, now, deliver); o.moveTo(0, 1000, now, deliver); o.moveTo(9, 0, now, deliver); assert(got({}));
        o.moveTo(0, 176, now, deliver); assert(got({176}));
        // A new session or the end of one hands up what waits, in order.
        rx(178 + 2); rx(5, 0, 2, 5); assert(got({178, 180, 5}) && !o.used);
        rx(8, 0, 2, 5); rx(7, 0, 2, 5); o.end(0, now, deliver); assert(got({7, 8}) && !o.used);
        // Counting from elsewhere, forwards or backwards: no frame waits or is lost.
        reset(); rx(100); rx(102); rx(900); rx(901); assert(got({100, 102, 900, 901}) && o.nResync == 1);
        rx(100); rx(101); assert(got({100, 101}) && o.nResync == 2);
        // Sequence numbers wrap.
        reset(); rx(4094, 0, 3, 4094); rx(0, 0, 3, 4094); rx(1, 0, 3, 4094); rx(4095, 0, 3, 4094);
        assert(got({4094, 4095, 0, 1}));
        // Frames that came before the session was agreed leave no gap; another peer's don't count.
        reset(); o.noteBefore(peer, 0, 102); rx(103); assert(got({103}) && !o.used);
        reset(); o.noteBefore(otherPeer, 0, 102); rx(103); assert(got({}) && o.waiting() == 1);
        reset(); o.noteBefore(peer, 0, 50); rx(100); assert(got({100}));
        // TIDs are separate; with every slot taken a frame still goes up.
        reset();
        for (uint16_t i = 1; i < 64; i++) rx(uint16_t(100 + i), 0);
        rx(101, 1); assert(got({}) && !~o.used);
        rx(103, 1); assert(got({101, 103}) && o.nFull == 1 && o.waiting() == 63);
        rx(100, 0); assert(up.size() == 64 && !o.used);
        // v58: handle the peer's BAR before the timer, even across wrap.
        reset();
        rx(4094, 0, 3, 4094); rx(0, 0, 3, 4094); assert(got({4094}));
        o.bar(0, 2, 0, now, deliver);  // TID reused, old session
        o.bar(0, 3, 4094, now, deliver);
        o.bar(0, 3, 900, now, deliver);
        assert(got({}) && o.waiting() == 1 && !o.nBarMoved);
        o.bar(0, 3, 0, now, deliver);
        assert(got({0}) && !o.used && o.nBarReleased == 1 && o.nBarSkipped == 1);
        o.bar(0, 3, 4, now, deliver);
        rx(4, 0, 3, 4094);
        assert(got({4}) && o.nBar == 5 && o.nBarMoved == 2 && o.nBarSkipped == 4);
        // A gap still lets quick retries catch up, but doesn't stall 63 frames for 100 ms.
        reset();
        const uint32_t expired = o.nTimeoutSkipped;
        rx(101); now += 5000; rx(100); assert(got({100, 101}));
        for (uint16_t seq = 103; seq <= 165; seq++) rx(seq);
        now += kShortOrderWaitUS - 1;
        assert(o.expire(now, deliver, kShortOrderWaitUS) == 1 && got({}));
        assert(o.expire(++now, deliver, kShortOrderWaitUS) == 0);
        assert(up.size() == 63 && up.front() == 103 && up.back() == 165 && o.nTimeoutSkipped == expired + 1);
        up.clear(); rx(102); assert(got({102}) && !o.used);
        // Too long for a slot, or no such TID: straight up.
        reset();
        std::vector<uint8_t> big(kOrderFrameMax + 1);
        size_t bigUp = 0;
        o.frame(peer, 0, 1, 100, 64, 105, big.data(), big.size(), now, [&](const uint8_t *, size_t n) { bigUp = n; });
        o.frame(peer, 8, 1, 100, 64, 105, big.data(), 10, now, [&](const uint8_t *, size_t n) { bigUp += n; });
        assert(bigUp == big.size() + 10 && !o.used);

        // A transfer as measured: A-MPDUs of up to 32, retried subframes in a later one, a few never sent again.
        // `early` counts frames that see three or more later ones first, which QUIC takes for a loss.
        const auto transfer = [&](bool ordered, unsigned retryPct, unsigned lostPerMille, unsigned &early,
                                  unsigned &missing, uint64_t waitUS = kOrderWaitUS) {
            reset();
            uint32_t rnd = 12345;
            const auto random = [&](unsigned n) { rnd = rnd * 1103515245u + 12345u; return (rnd >> 16) % n; };
            std::vector<unsigned> order;
            const auto note = [&](const uint8_t *b, size_t) { order.push_back(b[0] | b[1] << 8 | b[2] << 16); };
            std::vector<unsigned> pending;
            unsigned next = 0, sent = 0, lost = 0;
            const unsigned total = 60000;
            while (next < total || !pending.empty()) {
                const unsigned base = pending.empty() ? next : pending.front();
                std::vector<unsigned> again, burst = pending;
                while (burst.size() < 32 && next < total && next < base + 64) burst.push_back(next++);
                for (unsigned n : burst) {
                    if (random(1000) < lostPerMille) { lost++; continue; }
                    if (random(100) < retryPct) { again.push_back(n); continue; }
                    uint8_t b[8] = {uint8_t(n), uint8_t(n >> 8), uint8_t(n >> 16)};
                    sent++;
                    if (ordered) o.frame(peer, 0, 1, 0, 64, uint16_t(n & 0xfff), b, sizeof(b), now, note);
                    else note(b, sizeof(b));
                    now += 200;
                }
                now += 2000;
                pending = again;
                if (ordered) o.expire(now, note, waitUS);
            }
            now += kOrderWaitUS;
            if (ordered) o.expire(now, note, waitUS);
            assert(order.size() == sent && !o.used);
            missing = total - unsigned(order.size()) - lost;
            early = 0;
            unsigned top[3] = {0, 0, 0}, seen = 0;
            for (unsigned n : order) {
                if (seen >= 3 && n < top[2]) early++;
                for (unsigned i = 0, v = n; i < 3; i++) if (seen <= i || v > top[i]) { const unsigned t = top[i]; top[i] = v; v = t; }
                seen++;
            }
        };
        unsigned before = 0, after = 0, gone = 0;
        transfer(false, 8, 0, before, gone); assert(!gone && before > 2000);
        transfer(true, 8, 0, after, gone); assert(!gone && after == 0);
        std::printf("awdl order: 60000 frames, 8%% retried: %u look lost before, %u after\n", before, after);
        transfer(true, 8, 1, after, gone); assert(!gone && after == 0);
        transfer(true, 30, 5, after, gone); assert(!gone && after == 0);
        for (unsigned retryPct : {8u, 15u, 30u}) {
            transfer(true, retryPct, 1, after, gone, kShortOrderWaitUS);
            assert(!gone && !after);
            std::printf("awdl order: %u ms, %u%% retries and 0.1%% loss: %u early, %u additionally missing\n",
                        unsigned(kShortOrderWaitUS / 1000), retryPct, after, gone);
        }
    }

    return 0;
}
