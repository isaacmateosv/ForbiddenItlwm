/*
 * Stage 3a (AWDL listener MAC context on iwm) decisions, kept free of kernel
 * types so tests/iwm_awdl_mac.cpp can check them on the host.
 */
#ifndef IWM_AWDL_H
#define IWM_AWDL_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <AWDLServiceMerge.hpp>

namespace IwmAwdl {

/* The listener's firmware MAC context id; the station uses 0, the aux context 4. */
constexpr uint32_t kListenerMacId = 1;

/* AWDL's BSSID, the address Apple's AWDL action frames carry in addr3. */
constexpr uint8_t kAwdlBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};

/*
 * An Apple AWDL action frame: management/action (fc0 0xd0), body = category
 * 127 (vendor specific), OUI 00:17:f2, type 0x08. length is what is
 * contiguous from the 802.11 header.
 */
inline bool isAppleAwdlAction(const uint8_t *frame, size_t length)
{
    return frame && length >= 24 + 5 && frame[0] == 0xd0 && frame[24] == 0x7f &&
        frame[25] == 0x00 && frame[26] == 0x17 && frame[27] == 0xf2 && frame[28] == 0x08;
}

/* Why the listener isn't (or shouldn't stay) added. 0 means it should be. */
enum : uint32_t {
    kSkipDisabled   = 1u << 0,  /* -iwmawdlmac not set */
    kSkipLatched    = 1u << 1,  /* a firmware error turned it off until the next boot */
    kSkipHeld       = 1u << 2,  /* a PHY update or a state change is in progress */
    kSkipNotRun     = 1u << 3,  /* station not associated */
    kSkipNoBinding  = 1u << 4,  /* station's binding isn't in the firmware */
    kSkipGate       = 1u << 5,  /* the regulatory gate refuses the station's channel */
    kSkipShutdown   = 1u << 6,
};

struct MacInput {
    bool enabled, latched, held, shutdown, run, binding;
    uint32_t gateRefusal;        /* iwm_lar_awdl_refusal() for the station's channel */
};

constexpr uint32_t macSkip(const MacInput &in)
{
    return (in.enabled ? 0 : kSkipDisabled) | (in.latched ? kSkipLatched : 0) |
        (in.held ? kSkipHeld : 0) | (in.shutdown ? kSkipShutdown : 0) |
        (in.run ? 0 : kSkipNotRun) | (in.binding ? 0 : kSkipNoBinding) |
        (in.gateRefusal ? kSkipGate : 0);
}

/*
 * Locally administered address for the listener until macOS's AWDL address is
 * known (stage 3d): never the station's, never a group address.
 */
inline void listenerAddress(const uint8_t station[6], uint8_t out[6])
{
    for (int i = 0; i < 6; i++)
        out[i] = station[i];
    out[0] = (uint8_t)((out[0] | 0x02) & ~0x01);
    out[5] ^= 0x5a;
}

/* Stage 3b/3c: the listener's station and queue, as Linux's snif station. */
constexpr uint8_t kStaId = 2;        /* IWM_MONITOR_STA_ID; unused in station mode */
constexpr uint8_t kQueue = 2;        /* IWM_DQA_INJECT_MONITOR_QUEUE; its ring is allocated at attach */
constexpr unsigned kTxIntervalMs = 100;     /* sync interval while data flows (iwx) */
constexpr unsigned kSyncIdleMs = 45;        /* sync interval when idle (iwx kSyncIdleIntervalUS) */
constexpr unsigned kDataActiveMs = 1000;    /* "data flows" = data sent or received this recently */
constexpr unsigned syncIntervalMs(bool dataActive) { return dataActive ? kTxIntervalMs : kSyncIdleMs; }
/* Never let the listener's ring fill: a full ring would set OACTIVE and stall the station too. */
constexpr unsigned kTxMaxQueued = 112;   /* sync frames still go out above the data cap */

constexpr bool txRoom(unsigned queued) { return queued < kTxMaxQueued; }

/*
 * One TX chain (mask 1 = A, 2 = B) from the firmware's valid set, preferring one
 * BT coex leaves free. 0 only when the valid set is empty: then nothing is sent.
 */
constexpr uint8_t pickTxAnt(uint8_t valid, bool availA, bool availB)
{
    return ((valid & 1) && availA) ? 1 : ((valid & 2) && availB) ? 2 :
        (valid & 1) ? 1 : (valid & 2) ? 2 : 0;
}

/* rate_n_flags for OFDM 6 Mbit/s (PLCP 13) on the chosen chain: no CCK, HT or VHT bit, either band. */
constexpr uint32_t ofdm6RateNFlags(uint8_t ant, unsigned antPos)
{
    return uint32_t(13) | (uint32_t(ant) << antPos);
}

/*
 * Where the listener goes. Same channel (shared binding) when the station is
 * on a candidate the gate allows; otherwise, with two-channel mode enabled,
 * the first of 149, 6, 44 the gate allows, on PHY 1 with its own binding.
 * refusal[] is iwm_lar_awdl_refusal() for 6, 44, 149 and the station channel.
 */
struct Placement { unsigned channel; bool multi; };

constexpr bool isCandidate(unsigned ch) { return ch == 6 || ch == 44 || ch == 149; }

inline Placement choosePlacement(unsigned station, uint32_t ref6, uint32_t ref44, uint32_t ref149,
                                 uint32_t refStation, bool multiAllowed)
{
    if (station && isCandidate(station) && refStation == 0)
        return {station, false};
    if (!station || !multiAllowed)
        return {0, false};
    if (ref149 == 0)
        return {149, true};
    if (ref6 == 0)
        return {6, true};
    if (ref44 == 0)
        return {44, true};
    return {0, false};
}

/* Two bindings share the firmware's session (IWM_MAX_QUOTA fragments) equally, as iwlmvm does. */
constexpr unsigned kMaxQuota = 128;
constexpr unsigned quotaFor(unsigned bindingsActive) { return bindingsActive ? kMaxQuota / bindingsActive : 0; }

/* Data frames: OFDM 24 Mbit/s (PLCP 9) unicast, 6 Mbit/s (PLCP 13) group; management always 6. */
constexpr uint8_t listenerPlcp(bool isData, bool isGroup) { return (isData && !isGroup) ? 9 : 13; }

constexpr uint32_t ofdmRateNFlags(uint8_t plcp, uint8_t ant, unsigned antPos)
{
    return uint32_t(plcp) | (uint32_t(ant) << antPos);
}

/* Pump pacing: sync frames every kTxIntervalMs; data ticks faster while macOS has frames queued. */
constexpr unsigned kDataTickMs = 10;
constexpr unsigned kDataTxQueued = 96;   /* below kTxMaxQueued; ring 2 never gets near IWM_TX_RING_HIMARK (224) */

/* Diagnostics: what each queue-2 frame was, so its completion can be counted per kind. */
enum FrameKind : uint8_t { kKindNone = 0, kKindSync = 1, kKindDataUcast = 2, kKindDataGroup = 3, kKindOther = 4 };

inline FrameKind classify(const uint8_t *frame, size_t length, bool isSync)
{
    if (isSync)
        return kKindSync;
    if (!frame || length < 24)
        return kKindOther;
    const bool isData = (frame[0] & 0x0c) == 0x08;
    if (!isData)
        return kKindOther;
    return (frame[4] & 1) ? kKindDataGroup : kKindDataUcast;
}

/* TX status low byte: 0x01 success, 0x02 direct done (ACKed); 0x82/0x83 retry limit (no ACK). */
constexpr bool txAcked(uint32_t status) { return (status & 0xff) == 0x01 || (status & 0xff) == 0x02; }
constexpr bool txNoAck(uint32_t status) { return (status & 0xff) == 0x82 || (status & 0xff) == 0x83; }

/*
 * Diagnostics on a received AWDL action frame (TLVs from byte 40, iwx's kActionTlvStart):
 * version (byte 29), subtype (byte 30: 0 PSF, 3 MIF), and whether it carries TLV 6 (service
 * update indicator) and TLV 2 (service records). Returns false for a malformed TLV list.
 */
struct ActionInfo { uint8_t version, subtype; bool tlv6, tlv2; unsigned tlvCount; };

inline bool actionInfo(const uint8_t *f, size_t length, ActionInfo *out)
{
    if (!f || !out || length < 40)
        return false;
    *out = ActionInfo{f[29], f[30], false, false, 0};
    size_t offset = 40;
    while (length - offset >= 3) {
        const size_t n = size_t(f[offset + 1]) | (size_t(f[offset + 2]) << 8);
        if (n > length - offset - 3)
            return false;
        if (f[offset] == 6) out->tlv6 = true;
        if (f[offset] == 2) out->tlv2 = true;
        out->tlvCount++;
        offset += 3 + n;
    }
    return true;
}

/*
 * One ItlAWDL::PeerServiceCache per sender. iwx keeps a single cache, so with two Apple
 * devices nearby each one's frame wiped the other's records (iwm v11: 4005 resets in
 * 4208 frames). A peer keeps its slot; a new peer takes a free slot or the least
 * recently used one.
 */
template <unsigned N>
struct PeerCaches {
    ItlAWDL::PeerServiceCache cache[N];
    uint32_t lastUse[N];
    uint32_t clock;
    uint32_t evictions;

    ItlAWDL::PeerServiceCache &forPeer(const uint8_t peer[6])
    {
        unsigned victim = 0;
        ++clock;
        for (unsigned i = 0; i < N; i++) {
            if (cache[i].valid && !memcmp(cache[i].peer, peer, 6)) {
                lastUse[i] = clock;
                return cache[i];
            }
        }
        for (unsigned i = 0; i < N; i++) {
            if (!cache[i].valid) { victim = i; goto take; }
            if (lastUse[i] < lastUse[victim]) victim = i;
        }
        ++evictions;
    take:
        cache[victim].clear();
        memcpy(cache[victim].peer, peer, 6);
        lastUse[victim] = clock;
        return cache[victim];
    }
    unsigned records() const { unsigned r = 0; for (unsigned i = 0; i < N; i++) r += cache[i].records; return r; }
    uint32_t resets() const { uint32_t r = 0; for (unsigned i = 0; i < N; i++) r += cache[i].resets; return r; }
    unsigned peers() const { unsigned p = 0; for (unsigned i = 0; i < N; i++) p += cache[i].valid ? 1 : 0; return p; }
};

} // namespace IwmAwdl

#endif /* IWM_AWDL_H */
