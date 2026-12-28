/*
 * Regulatory decisions for iwm's AWDL gate, kept free of kernel types so
 * tests/iwm_lar_gate.cpp can check them on the host.
 *
 * Nothing here changes a channel, a country or a power limit. The input is the
 * device's own channel map, read the way iwlwifi reads it:
 *  - LAR mode (iwl_mvm_is_lar_supported()): the firmware's MCC_UPDATE reply,
 *    flags as iwl_nvm_get_regdom_bw_flags() maps them;
 *  - static mode (LAR off in the NVM of an IWL_NVM_EXT part such as the 8265):
 *    the factory NVM map, flags as iwl_get_channel_flags() maps them.
 * These helpers only say whether that map, plus the associated AP, permits
 * AWDL to start on one of its fixed channels.
 */
#ifndef IWM_LAR_H
#define IWM_LAR_H

#include <stdint.h>
#include <stddef.h>

namespace IwmLar {

/* NVM / MCC_UPDATE per-channel flags (low 16 bits), as iwlwifi's iwl-nvm-parse.h. */
constexpr uint16_t kValid = 1 << 0;
constexpr uint16_t kIbss = 1 << 1;
constexpr uint16_t kActive = 1 << 3;
constexpr uint16_t kRadar = 1 << 4;
constexpr uint16_t kIndoorOnly = 1 << 5;
constexpr uint16_t kGoConcurrent = 1 << 6;
constexpr uint16_t kUniform = 1 << 7;   /* not a radar flag; iwm and iwx call it "DFS" */

constexpr uint8_t kSourceWifi = 5; /* IWM_MCC_SOURCE_WIFI */

/* A country the firmware says it learned from Wi-Fi: two upper-case letters, not the world domain. */
constexpr bool countryLearned(uint16_t mcc, uint8_t source)
{
    return source == kSourceWifi && (mcc >> 8) >= 'A' && (mcc >> 8) <= 'Z' &&
        (mcc & 0xff) >= 'A' && (mcc & 0xff) <= 'Z' && mcc != uint16_t('Z' << 8 | 'Z');
}

/* AWDL's own channel may only be one of these. */
constexpr bool awdlCandidate(unsigned ch)
{
    return ch == 6 || ch == 44 || ch == 149;
}

/* 5 GHz U-NII sub-band of a 20 MHz channel, as cfg80211_get_unii(); 0 if none. */
constexpr unsigned unii(unsigned ch)
{
    return (ch >= 36 && ch <= 48) ? 1 : (ch >= 52 && ch <= 64) ? 2 :
        (ch >= 100 && ch <= 144) ? 3 : (ch >= 149 && ch <= 165) ? 4 : 0;
}

/* Why a channel is refused. 0 means allowed. */
enum : uint32_t {
    kRefuseNotCandidate     = 1u << 0,  /* not 6, 44 or 149 */
    kRefuseNoMap            = 1u << 1,  /* LAR mode: no MCC_UPDATE reply applied yet */
    kRefuseNoCountry        = 1u << 2,  /* LAR mode: no country learned from Wi-Fi */
    kRefuseNotAssociated    = 1u << 3,
    kRefuseApCountryUnknown = 1u << 4,  /* no Country IE seen from the associated AP */
    kRefuseApCountryDiffers = 1u << 5,  /* LAR mode: AP's Country IE != firmware's country */
    kRefuseInvalid          = 1u << 6,  /* channel not in the map */
    kRefuseRadar            = 1u << 7,  /* RADAR bit (4) */
    /* 1u << 8 retired: a clear IBSS bit is NO_IR in static mode, not a refusal of its own */
    kRefuseIndoorOnly       = 1u << 9,
    kRefuseNoIr             = 1u << 10, /* NO_IR, and the GO-concurrent relaxation doesn't apply */
};

struct GateInput {
    bool staticNvm;           /* LAR not supported: the factory NVM map is the input */
    bool mapApplied;          /* LAR mode: an MCC_UPDATE reply has been applied this firmware run */
    uint16_t fwMcc;           /* LAR mode: from that reply */
    uint8_t fwSource;         /* LAR mode: from that reply */
    bool associated;          /* station in RUN with a known channel */
    unsigned bssChannel;      /* the station's primary channel */
    bool apCountryKnown;      /* a Country IE was seen from the current BSSID */
    uint8_t apCountry[2];
    unsigned channel;         /* the AWDL channel asked about */
    uint16_t flags;           /* the map's flags for that channel, 0 if absent */
    bool bandHint;            /* static mode: a recent beacon from an AP in the channel's U-NII band */
    uint8_t bandHintCountry[2]; /* that beacon's Country IE */
};

/*
 * Per-country U-NII-3 band-hint cache (v61). A single slot let a neighbor AP
 * advertising a different Country IE overwrite a fresh hint matching the
 * associated AP's country, refusing ch 149 and forcing AWDL onto ch 6.
 */
struct BandHintEntry {
    uint64_t timeUs;
    uint8_t cc[2];
    uint8_t ch;
    uint8_t bssid[6];
};

constexpr size_t kBandHintSlots = 4;
constexpr uint64_t kBandHintTtlUs = 30ULL * 60ULL * 1000000ULL;

struct BandHintCache {
    BandHintEntry entries[kBandHintSlots];
};

constexpr bool bandHintFresh(const BandHintEntry &e, uint64_t nowUs)
{
    return e.timeUs != 0 && nowUs >= e.timeUs && (nowUs - e.timeUs) < kBandHintTtlUs;
}

inline bool bandHintRecord(BandHintCache &cache, uint64_t nowUs, uint8_t ch,
                           const uint8_t cc[2], const uint8_t bssid[6])
{
    if (unii(ch) != 4 || nowUs == 0)
        return false;
    for (size_t i = 0; i < kBandHintSlots; i++) {
        BandHintEntry &e = cache.entries[i];
        if (e.timeUs != 0 && e.cc[0] == cc[0] && e.cc[1] == cc[1]) {
            const bool wasFresh = bandHintFresh(e, nowUs);
            e.timeUs = nowUs;
            e.ch = ch;
            for (size_t j = 0; j < 6; j++)
                e.bssid[j] = bssid ? bssid[j] : 0;
            return !wasFresh;
        }
    }
    size_t victim = kBandHintSlots;
    for (size_t i = 0; i < kBandHintSlots; i++) {
        if (cache.entries[i].timeUs == 0) {
            victim = i;
            break;
        }
    }
    if (victim == kBandHintSlots) {
        for (size_t i = 0; i < kBandHintSlots; i++) {
            if (!bandHintFresh(cache.entries[i], nowUs)) {
                victim = i;
                break;
            }
        }
    }
    if (victim == kBandHintSlots) {
        victim = 0;
        for (size_t i = 1; i < kBandHintSlots; i++) {
            if (cache.entries[i].timeUs < cache.entries[victim].timeUs)
                victim = i;
        }
    }
    BandHintEntry &dst = cache.entries[victim];
    dst.timeUs = nowUs;
    dst.cc[0] = cc[0];
    dst.cc[1] = cc[1];
    dst.ch = ch;
    for (size_t j = 0; j < 6; j++)
        dst.bssid[j] = bssid ? bssid[j] : 0;
    return true;
}

inline const BandHintEntry *bandHintFind(const BandHintCache &cache, uint64_t nowUs,
                                         unsigned ch, bool apCountryKnown, const uint8_t apCc[2])
{
    if (unii(ch) != 4 || !apCountryKnown)
        return nullptr;
    for (size_t i = 0; i < kBandHintSlots; i++) {
        const BandHintEntry &e = cache.entries[i];
        if (bandHintFresh(e, nowUs) && unii(e.ch) == unii(ch) &&
            e.cc[0] == apCc[0] && e.cc[1] == apCc[1])
            return &e;
    }
    return nullptr;
}

inline const BandHintEntry *bandHintDisplay(const BandHintCache &cache, uint64_t nowUs,
                                            bool apCountryKnown, const uint8_t apCc[2],
                                            unsigned *freshCount = nullptr)
{
    unsigned fresh = 0;
    const BandHintEntry *match = nullptr;
    const BandHintEntry *newest = nullptr;
    for (size_t i = 0; i < kBandHintSlots; i++) {
        const BandHintEntry &e = cache.entries[i];
        if (e.timeUs == 0)
            continue;
        if (!newest || e.timeUs > newest->timeUs)
            newest = &e;
        if (bandHintFresh(e, nowUs)) {
            fresh++;
            if (apCountryKnown && e.cc[0] == apCc[0] && e.cc[1] == apCc[1])
                match = &e;
        }
    }
    if (freshCount)
        *freshCount = fresh;
    return match ? match : newest;
}

/* NO_IR as iwlwifi derives it: !ACTIVE in either map; also !IBSS in the static NVM map. */
constexpr bool noIr(uint16_t flags, bool staticNvm)
{
    return !(flags & kActive) || (staticNvm && !(flags & kIbss));
}

/*
 * cfg80211's IR-concurrent relaxation (cfg80211_ir_permissive_check_wdev) for
 * a channel iwlwifi marked IR_CONCURRENT (GO_CONCURRENT set and the channel
 * NO_IR): allowed while a connected station uses the same channel or, on
 * 5 GHz, the same U-NII band; a station on 149-161 doesn't open 165.
 */
constexpr bool goConcurrentAllows(uint16_t flags, bool staticNvm, unsigned ch, bool associated,
                                  unsigned bss)
{
    return (flags & kGoConcurrent) && noIr(flags, staticNvm) && associated && bss != 0 &&
        (ch == bss || (unii(ch) != 0 && unii(ch) == unii(bss) && !(ch == 165 && bss != 165)));
}

/*
 * Band beacon hint (user-chosen relaxation, v45; more permissive than Linux,
 * whose beacon hints are per channel): in static-NVM mode, a GO_CONCURRENT
 * channel in U-NII-3 (149) that is NO_IR only because of the factory map may be
 * used while associated on any band, if an AP in that same U-NII band was heard
 * recently advertising the same Country IE as the associated AP. Never for
 * radar or indoor-only channels, and never in LAR mode.
 */
constexpr bool bandHintAllows(uint16_t flags, bool staticNvm, unsigned ch, bool hint,
                              const uint8_t *hintCc, bool apCountryKnown, const uint8_t *apCc)
{
    return staticNvm && ch == 149 && (flags & kValid) && (flags & kGoConcurrent) &&
        !(flags & (kRadar | kIndoorOnly)) && noIr(flags, staticNvm) && hint && apCountryKnown &&
        hintCc[0] == apCc[0] && hintCc[1] == apCc[1];
}

inline uint32_t awdlRefusal(const GateInput &in, bool *irConcurrentUsed = nullptr,
                            bool *bandHintUsed = nullptr)
{
    uint32_t why = 0;
    if (irConcurrentUsed)
        *irConcurrentUsed = false;
    if (bandHintUsed)
        *bandHintUsed = false;
    if (!awdlCandidate(in.channel))
        why |= kRefuseNotCandidate;
    if (!in.staticNvm) {
        if (!in.mapApplied)
            why |= kRefuseNoMap;
        else if (!countryLearned(in.fwMcc, in.fwSource))
            why |= kRefuseNoCountry;
    }
    if (!in.associated)
        why |= kRefuseNotAssociated;
    else if (!in.apCountryKnown)
        why |= kRefuseApCountryUnknown;
    else if (!in.staticNvm && in.mapApplied &&
             (uint16_t(in.apCountry[0] << 8 | in.apCountry[1]) != in.fwMcc))
        why |= kRefuseApCountryDiffers;
    if (!(in.flags & kValid)) {
        why |= kRefuseInvalid;
        return why;
    }
    if (in.flags & kRadar)
        why |= kRefuseRadar;
    if (in.flags & kIndoorOnly)
        why |= kRefuseIndoorOnly;
    if (noIr(in.flags, in.staticNvm)) {
        /* The relaxation is only considered once every other condition holds. */
        if (!why && goConcurrentAllows(in.flags, in.staticNvm, in.channel, in.associated,
                                       in.bssChannel)) {
            if (irConcurrentUsed)
                *irConcurrentUsed = true;
        } else if (!why && bandHintAllows(in.flags, in.staticNvm, in.channel, in.bandHint,
                                          in.bandHintCountry, in.apCountryKnown, in.apCountry)) {
            if (bandHintUsed)
                *bandHintUsed = true;
        } else {
            why |= kRefuseNoIr;
        }
    }
    return why;
}

/*
 * The Country element of a beacon or probe response, without assuming an FCS.
 * frame starts at the 802.11 header; length is what is contiguous there.
 * Returns false when it isn't such a frame or carries no well-formed element.
 */
inline bool beaconCountry(const uint8_t *frame, size_t length, uint8_t out[2])
{
    if (!frame || length < 36 || (frame[0] != 0x80 && frame[0] != 0x50))
        return false;
    for (size_t i = 36; i + 2 <= length;) {
        const size_t len = frame[i + 1];
        if (i + 2 + len > length)
            return false;
        if (frame[i] == 7) {
            if (len < 2)
                return false;
            out[0] = frame[i + 2];
            out[1] = frame[i + 3];
            return true;
        }
        i += 2 + len;
    }
    return false;
}

} // namespace IwmLar

#endif /* IWM_LAR_H */
