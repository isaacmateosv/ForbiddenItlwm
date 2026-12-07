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

    // Pacing, caps, and SCD byte-count table encoding.
    assert(syncIntervalMs(false) == 45 && syncIntervalMs(true) == 100);
    assert(kDataTxQueued < kTxMaxQueued && kTxMaxQueued < 64);
    assert(scdByteCountEntry(8, 0) == 2);
    assert(scdByteCountEntry(8, 2) == (2u | (2u << 12)));
    assert(scdByteCountEntry(9, 2) == (3u | (2u << 12)));
    assert(scdByteCountEntry(1500, 2) == (375u | (2u << 12)));
    assert((scdByteCountEntry(100, 0x12) >> 12) == 2);

    // AW-timed sync and tick pacing.
    assert(!syncDue(7999, false, true));
    assert(syncDue(8000, false, true));
    assert(!syncDue(8000, true, true));     // data active ignores AW-timed sync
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
        assert(!ps.anyInPresentAwStart(t0 + 4000ULL, kAwSyncWindowUS));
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
            // Two-channel hold ceiling is 300 ms (covers a 1-in-16 ch-6 peer's 246 ms away gap).
            assert(ps.gateClosedFor(p4, t0 + 70000ULL + 150000ULL, &gcMulti, false));
            assert(!ps.gateClosedFor(p4, t0 + 70000ULL + kGateTwoChanCeilingUS, &gcMulti, false));
            assert(gcMulti.forced == 1);
            // Live data RX from peer overrides a stale Away entry so TCP ACKs never stall.
            ps.noteDataFrame(p4, t0 + 250000ULL);
            assert(!ps.gateClosedFor(p4, t0 + 250000ULL + 10000ULL, &gcMulti, false));
        }
        ps.clear();
        assert(ps.freshCount(t0) == 0 && ps.minUsUntilPresentAw(t0) == 0);
    }

    // Two-channel demand-driven quota split (idle 64/64, active AirDrop boost 24/104, 12 s hold).
    {
        const QuotaSplit idle = twoChannelQuota(false);
        const QuotaSplit active = twoChannelQuota(true);
        assert(idle.station == 64 && idle.listener == 64 && idle.station + idle.listener == kMaxQuota);
        assert(active.station == 24 && active.listener == 104 && active.station + active.listener == kMaxQuota);
        assert(active.station > 0 && active.listener > idle.listener);
        assert(!quotaBoostWanted(1000000ULL, 0, false));
        assert(quotaBoostWanted(1000000ULL, 0, true));
        assert(quotaBoostWanted(5000000ULL, 1000000ULL, false));
        assert(!quotaBoostWanted(1000000ULL + kQuotaBoostHoldUS, 1000000ULL, false));
        // Peer TLV 2 service advertisement boosts quota even before any data flows.
        assert(quotaBoostWanted(5000000ULL, 0, false, 4000000ULL));
        assert(!quotaBoostWanted(4000000ULL + kQuotaBoostHoldUS, 0, false, 4000000ULL));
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
        // Retry-aware adaptive TX rate ladder: heavy retries (>= 3) step down even when finally ACKed.
        static_assert(kDataTxRefillMark < kDataTxQueued && kDataTxQueued < kTxMaxQueued && kTxMaxQueued < 64,
                      "queue 2 watermarks must stay strictly below IWM_FRAME_LIMIT");
        uint8_t rStep = 6;
        uint32_t rOk = 0, rFail = 0, rUps = 0, rDowns = 0;
        for (unsigned i = 0; i < kTxRateWindow; ++i)
            stepTxRate(rStep, rOk, rFail, rUps, rDowns, true, 6, i < 8 ? 3 : 0); // 25% heavy retries
        assert(rStep == 5 && rDowns == 1);
        for (unsigned i = 0; i < kTxRateWindow; ++i)
            stepTxRate(rStep, rOk, rFail, rUps, rDowns, true, 6, 2); // <= 2 retries stays healthy & steps up
        assert(rStep == 6 && rUps == 1);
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
    puts("iwm_awdl_mac ok");
    return 0;
}
