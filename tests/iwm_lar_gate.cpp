#include <iwm_lar.h>
#include <cassert>
#include <cstdio>
#include <initializer_list>

using namespace IwmLar;

/* LAR mode with every condition met. */
static GateInput lar(unsigned ch)
{
    GateInput in{};
    in.staticNvm = false;
    in.mapApplied = true;
    in.fwMcc = uint16_t('U' << 8 | 'S');
    in.fwSource = kSourceWifi;
    in.associated = true;
    in.bssChannel = ch;
    in.apCountryKnown = true;
    in.apCountry[0] = 'U';
    in.apCountry[1] = 'S';
    in.channel = ch;
    in.flags = kValid | kIbss | kActive;
    return in;
}

/* Static-NVM mode (LAR off in the NVM): no firmware country at all. */
static GateInput nvm(unsigned ch, uint16_t flags, unsigned bss)
{
    GateInput in{};
    in.staticNvm = true;
    in.mapApplied = false;
    in.fwMcc = 0;
    in.fwSource = 0;
    in.associated = true;
    in.bssChannel = bss;
    in.apCountryKnown = true;
    in.apCountry[0] = 'U';
    in.apCountry[1] = 'S';
    in.channel = ch;
    in.flags = flags;
    return in;
}

int main()
{
    bool irc = true;

    /* ---- LAR mode ---- */
    for (unsigned ch : {6u, 44u, 149u})
        assert(awdlRefusal(lar(ch), &irc) == 0 && !irc);
    assert(awdlRefusal(lar(1)) == kRefuseNotCandidate);
    assert(awdlRefusal(lar(36)) == kRefuseNotCandidate);
    assert(awdlRefusal(lar(153)) == kRefuseNotCandidate);

    GateInput in = lar(149);
    in.mapApplied = false;
    assert(awdlRefusal(in) & kRefuseNoMap);
    in = lar(149);
    in.fwSource = 2; // BIOS
    assert(awdlRefusal(in) == kRefuseNoCountry);
    in = lar(149);
    in.fwMcc = uint16_t('Z' << 8 | 'Z');
    in.apCountry[0] = in.apCountry[1] = 'Z';
    assert(awdlRefusal(in) == kRefuseNoCountry);
    in = lar(149);
    in.fwMcc = 0x3030;
    assert(awdlRefusal(in) & kRefuseNoCountry);

    in = lar(149);
    in.associated = false;
    assert(awdlRefusal(in) == kRefuseNotAssociated);
    in = lar(149);
    in.apCountryKnown = false;
    assert(awdlRefusal(in) == kRefuseApCountryUnknown);
    in = lar(149);
    in.apCountry[0] = 'C';
    in.apCountry[1] = 'A';
    assert(awdlRefusal(in) == kRefuseApCountryDiffers);
    in = lar(149);
    in.apCountry[0] = 'u';
    assert(awdlRefusal(in) == kRefuseApCountryDiffers);

    in = lar(149);
    in.flags = 0;
    assert(awdlRefusal(in) == kRefuseInvalid);
    in = lar(44);
    in.flags |= kRadar;
    assert(awdlRefusal(in) == kRefuseRadar);
    // Bit 7 is NVM_CHANNEL_UNIFORM, not radar.
    in = lar(44);
    in.flags |= kUniform;
    assert(awdlRefusal(in) == 0);
    // The LAR map's IBSS bit isn't used (iwl_nvm_get_regdom_bw_flags).
    in = lar(149);
    in.flags &= ~kIbss;
    assert(awdlRefusal(in) == 0);
    in = lar(149);
    in.flags |= kIndoorOnly;
    assert(awdlRefusal(in) == kRefuseIndoorOnly);
    in = lar(149);
    in.flags &= ~kActive;
    assert(awdlRefusal(in) == kRefuseNoIr);

    // GO-concurrent: same channel, or same U-NII band on 5 GHz.
    in = lar(149);
    in.flags = kValid | kGoConcurrent;
    assert(awdlRefusal(in, &irc) == 0 && irc);
    in.bssChannel = 157;
    assert(awdlRefusal(in, &irc) == 0 && irc);
    in.bssChannel = 165;
    assert(awdlRefusal(in, &irc) == 0 && irc);
    in.bssChannel = 36;
    assert(awdlRefusal(in, &irc) == kRefuseNoIr && !irc);
    in = lar(44);
    in.flags = kValid | kGoConcurrent;
    in.bssChannel = 48;
    assert(awdlRefusal(in, &irc) == 0 && irc);
    in.bssChannel = 52;
    assert(awdlRefusal(in) == kRefuseNoIr);
    in = lar(6);
    in.flags = kValid | kGoConcurrent;
    in.bssChannel = 1;
    assert(awdlRefusal(in) == kRefuseNoIr);
    in.bssChannel = 6;
    assert(awdlRefusal(in, &irc) == 0 && irc);
    // Never without a learned, matching country; never on radar or indoor-only channels.
    in = lar(149);
    in.flags = kValid | kGoConcurrent;
    in.fwSource = 2;
    assert(awdlRefusal(in, &irc) == (kRefuseNoCountry | kRefuseNoIr) && !irc);
    in = lar(149);
    in.flags = kValid | kGoConcurrent;
    in.apCountry[1] = 'X';
    assert(awdlRefusal(in) == (kRefuseApCountryDiffers | kRefuseNoIr));
    in = lar(44);
    in.flags = kValid | kGoConcurrent | kIndoorOnly;
    assert(awdlRefusal(in) == (kRefuseIndoorOnly | kRefuseNoIr));
    in = lar(44);
    in.flags = kValid | kGoConcurrent | kRadar;
    assert(awdlRefusal(in) == (kRefuseRadar | kRefuseNoIr));
    // GO_CONCURRENT on an active channel changes nothing.
    in = lar(149);
    in.flags |= kGoConcurrent;
    assert(awdlRefusal(in, &irc) == 0 && !irc);

    /* ---- Static-NVM mode ---- */
    // No firmware map or country is needed, and none is compared with the AP.
    in = nvm(6, kValid | kIbss | kActive, 6);
    assert(awdlRefusal(in, &irc) == 0 && !irc);
    in.apCountry[0] = 'C';
    in.apCountry[1] = 'A';
    assert(awdlRefusal(in) == 0);
    // The rest of the gate still holds.
    in = nvm(6, kValid | kIbss | kActive, 6);
    in.associated = false;
    assert(awdlRefusal(in) == kRefuseNotAssociated);
    in = nvm(6, kValid | kIbss | kActive, 6);
    in.apCountryKnown = false;
    assert(awdlRefusal(in) == kRefuseApCountryUnknown);
    assert(awdlRefusal(nvm(36, kValid | kIbss | kActive, 36)) == kRefuseNotCandidate);
    assert(awdlRefusal(nvm(149, 0, 149)) == kRefuseInvalid);
    assert(awdlRefusal(nvm(44, kValid | kIbss | kActive | kRadar, 44)) == kRefuseRadar);
    assert(awdlRefusal(nvm(44, kValid | kIbss | kActive | kUniform, 44)) == 0);
    // A clear IBSS bit is NO_IR in the static map (iwl_get_channel_flags)...
    assert(awdlRefusal(nvm(149, kValid | kActive, 36), &irc) == kRefuseNoIr && !irc);
    // ...which GO-concurrent can relax under the band rule...
    assert(awdlRefusal(nvm(149, kValid | kActive | kGoConcurrent, 161), &irc) == 0 && irc);
    assert(awdlRefusal(nvm(149, kValid | kActive | kGoConcurrent, 36)) == kRefuseNoIr);
    // ...but never on an indoor-only channel.
    assert(awdlRefusal(nvm(44, kValid | kActive | kGoConcurrent | kIndoorOnly, 48)) ==
           (kRefuseIndoorOnly | kRefuseNoIr));

    // The test stick's NVM (8265, LAR off), associated to a US AP on 161:
    //   6 = 0x034b  valid ibss active go-conc 20 40
    //  44 = 0x07e1  valid indoor go-conc uniform 20 40 80
    // 149 = 0x07c1  valid go-conc uniform 20 40 80
    assert(awdlRefusal(nvm(6, 0x034b, 161), &irc) == 0 && !irc);
    assert(awdlRefusal(nvm(149, 0x07c1, 161), &irc) == 0 && irc);
    assert(awdlRefusal(nvm(44, 0x07e1, 161), &irc) == (kRefuseIndoorOnly | kRefuseNoIr) && !irc);
    // The same AP on 2.4 GHz: 149 loses the relaxation, 6 doesn't need it.
    assert(awdlRefusal(nvm(149, 0x07c1, 6)) == kRefuseNoIr);
    assert(awdlRefusal(nvm(6, 0x034b, 1)) == 0);

    /* ---- Country element parsing ---- */
    {
        uint8_t beacon[64] = {0x80};
        beacon[36] = 0; beacon[37] = 2; beacon[38] = 'x'; beacon[39] = 'y';
        beacon[40] = 7; beacon[41] = 3; beacon[42] = 'U'; beacon[43] = 'S'; beacon[44] = ' ';
        uint8_t cc[2] = {};
        assert(beaconCountry(beacon, 45, cc) && cc[0] == 'U' && cc[1] == 'S');
        assert(!beaconCountry(beacon, 44, cc));
        assert(!beaconCountry(beacon, 40, cc));
        beacon[0] = 0x50;
        assert(beaconCountry(beacon, 45, cc));
        beacon[0] = 0x40;
        assert(!beaconCountry(beacon, 45, cc));
        beacon[0] = 0x80;
        beacon[41] = 1;
        assert(!beaconCountry(beacon, 45, cc));
        beacon[37] = 200;
        assert(!beaconCountry(beacon, 64, cc));
        assert(!beaconCountry(nullptr, 64, cc));
        assert(!beaconCountry(beacon, 20, cc));
    }
    puts("iwm_lar_gate ok");
    /* ---- v45 U-NII-3 band beacon hint (static NVM, test card's real flags) ---- */
    {
        bool bh = false;
        GateInput in = nvm(149, 0x07c1, 5);                     /* station on 2.4 GHz ch 5 */
        assert(awdlRefusal(in, &irc, &bh) == kRefuseNoIr && !irc && !bh);
        in.bandHint = true; in.bandHintCountry[0] = 'U'; in.bandHintCountry[1] = 'S';
        assert(awdlRefusal(in, &irc, &bh) == 0 && !irc && bh);  /* AP on 161 advertising US */
        in.bandHintCountry[1] = 'C';                            /* "UC" != AP's "US" */
        assert(awdlRefusal(in, &irc, &bh) == kRefuseNoIr && !bh);
        in.bandHintCountry[1] = 'S';
        in.apCountryKnown = false;
        assert(awdlRefusal(in, &irc, &bh) & kRefuseApCountryUnknown);
        in.apCountryKnown = true; in.associated = false;
        assert(awdlRefusal(in, &irc, &bh) & kRefuseNotAssociated);
        in.associated = true;
        in.channel = 44; in.flags = 0x07e1;                     /* indoor-only 44 never opens */
        assert(awdlRefusal(in, &irc, &bh) & kRefuseIndoorOnly);
        assert(!bh);
        in.channel = 149; in.flags = 0x07c1 | kRadar;           /* radar never opens */
        assert(awdlRefusal(in, &irc, &bh) & kRefuseRadar);
        in.flags = 0x07c1 & ~kGoConcurrent;                     /* needs the GO_CONCURRENT mark */
        assert(awdlRefusal(in, &irc, &bh) == kRefuseNoIr);
        GateInput l = lar(149);                                 /* LAR mode: never */
        l.bssChannel = 5; l.flags = kValid | kGoConcurrent; l.bandHint = true; l.bandHintCountry[0] = 'U'; l.bandHintCountry[1] = 'S';
        assert(awdlRefusal(l, &irc, &bh) & kRefuseNoIr);
        in = nvm(149, 0x07c1, 161);                             /* same-band station: GO-concurrent still wins */
        in.bandHint = true; in.bandHintCountry[0] = 'U'; in.bandHintCountry[1] = 'S';
        assert(awdlRefusal(in, &irc, &bh) == 0 && irc && !bh);
    }
    /* ---- v61 per-country U-NII-3 band-hint cache ---- */
    {
        BandHintCache cache{};
        const uint8_t us[2] = {'U', 'S'};
        const uint8_t ca[2] = {'C', 'A'};
        const uint8_t gb[2] = {'G', 'B'};
        const uint8_t de[2] = {'D', 'E'};
        const uint8_t jp[2] = {'J', 'P'};
        const uint8_t b1[6] = {1, 2, 3, 4, 5, 1};
        const uint8_t b2[6] = {1, 2, 3, 4, 5, 2};
        const uint64_t t0 = 1000000ULL;
        unsigned fresh = 0;

        // Non-U-NII-3 channel or zero timestamp rejected.
        assert(!bandHintRecord(cache, t0, 36, us, b1));
        assert(!bandHintRecord(cache, t0, 6, us, b1));
        assert(!bandHintRecord(cache, 0, 149, us, b1));
        assert(bandHintDisplay(cache, t0, true, us, &fresh) == nullptr && fresh == 0);

        // Matching country recorded first, then different-country neighbor: matching hint survives.
        assert(bandHintRecord(cache, t0, 149, us, b1));
        assert(bandHintRecord(cache, t0 + 5000000ULL, 149, ca, b2));
        const BandHintEntry *hit = bandHintFind(cache, t0 + 10000000ULL, 149, true, us);
        assert(hit && hit->cc[0] == 'U' && hit->cc[1] == 'S' && hit->ch == 149);
        assert(!bandHintFind(cache, t0 + 10000000ULL, 149, true, gb));
        assert(!bandHintFind(cache, t0 + 10000000ULL, 149, false, us));
        assert(!bandHintFind(cache, t0 + 10000000ULL, 44, true, us));

        // Display prefers fresh AP-matching country over newer mismatched neighbor.
        const BandHintEntry *disp = bandHintDisplay(cache, t0 + 10000000ULL, true, us, &fresh);
        assert(disp && disp->cc[0] == 'U' && disp->cc[1] == 'S' && fresh == 2);
        disp = bandHintDisplay(cache, t0 + 10000000ULL, true, gb, &fresh);
        assert(disp && disp->cc[0] == 'C' && disp->cc[1] == 'A' && fresh == 2);

        // Re-recording already-fresh country returns false and updates timestamp/channel.
        assert(!bandHintRecord(cache, t0 + 20000000ULL, 157, us, b2));
        hit = bandHintFind(cache, t0 + 21000000ULL, 149, true, us);
        assert(hit && hit->ch == 157 && hit->timeUs == t0 + 20000000ULL && hit->bssid[5] == 2);

        // Reverse order: neighbor first, then matching country before association.
        BandHintCache cache2{};
        assert(bandHintRecord(cache2, t0, 149, ca, b2));
        assert(bandHintRecord(cache2, t0 + 1000000ULL, 153, us, b1));
        assert(bandHintFind(cache2, t0 + 2000000ULL, 149, true, us) != nullptr);
        assert(bandHintFind(cache2, t0 + 2000000ULL, 149, true, ca) != nullptr);

        // Expiry after kBandHintTtlUs: find returns nullptr, re-record returns true.
        const uint64_t tExp = t0 + 20000000ULL + kBandHintTtlUs;
        assert(!bandHintFresh(*hit, tExp));
        assert(bandHintFind(cache, tExp, 149, true, us) == nullptr);
        assert(bandHintRecord(cache, tExp, 149, us, b1));
        assert(bandHintFind(cache, tExp + 1, 149, true, us) != nullptr);

        // Stale slot evicted before fresh slots when full.
        BandHintCache cache3{};
        assert(bandHintRecord(cache3, t0, 149, us, b1));
        assert(bandHintRecord(cache3, t0 + kBandHintTtlUs + 1, 149, ca, b2));
        assert(bandHintRecord(cache3, t0 + kBandHintTtlUs + 2, 149, gb, b2));
        assert(bandHintRecord(cache3, t0 + kBandHintTtlUs + 3, 149, de, b2));
        const uint64_t tFill = t0 + kBandHintTtlUs + 4;
        assert(bandHintRecord(cache3, tFill, 149, jp, b2));
        assert(bandHintFind(cache3, tFill, 149, true, us) == nullptr);
        assert(bandHintFind(cache3, tFill, 149, true, ca) != nullptr);
        assert(bandHintFind(cache3, tFill, 149, true, gb) != nullptr);
        assert(bandHintFind(cache3, tFill, 149, true, de) != nullptr);
        assert(bandHintFind(cache3, tFill, 149, true, jp) != nullptr);

        // Full with 4 fresh countries: 5th evicts oldest (LRU).
        BandHintCache cache4{};
        assert(bandHintRecord(cache4, t0 + 10, 149, us, b1));
        assert(bandHintRecord(cache4, t0 + 20, 149, ca, b2));
        assert(bandHintRecord(cache4, t0 + 30, 149, gb, b2));
        assert(bandHintRecord(cache4, t0 + 40, 149, de, b2));
        assert(bandHintRecord(cache4, t0 + 50, 149, jp, b2));
        assert(bandHintFind(cache4, t0 + 50, 149, true, us) == nullptr);
        assert(bandHintFind(cache4, t0 + 50, 149, true, ca) != nullptr);
        assert(bandHintFind(cache4, t0 + 50, 149, true, jp) != nullptr);

        // End-to-end with awdlRefusal.
        bool bh = false;
        GateInput g = nvm(149, 0x07c1, 5);
        const BandHintEntry *m = bandHintFind(cache4, t0 + 50, g.channel, g.apCountryKnown, g.apCountry);
        assert(m == nullptr);
        assert(awdlRefusal(g, &irc, &bh) == kRefuseNoIr && !bh);
        g.apCountry[0] = 'C'; g.apCountry[1] = 'A';
        m = bandHintFind(cache4, t0 + 50, g.channel, g.apCountryKnown, g.apCountry);
        assert(m != nullptr);
        g.bandHint = true; g.bandHintCountry[0] = m->cc[0]; g.bandHintCountry[1] = m->cc[1];
        assert(awdlRefusal(g, &irc, &bh) == 0 && !irc && bh);
    }
    return 0;
}
