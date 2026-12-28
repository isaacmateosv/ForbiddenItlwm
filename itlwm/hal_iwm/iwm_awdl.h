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
#include <AWDLPeerSchedule.hpp>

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

/*
 * Whether net80211 may see a received frame as the station's own.
 *
 * In STA mode ieee80211_find_rxnode() gives every frame the AP's node, and
 * ieee80211_inputm() runs QoS data through that node's Block Ack window before it
 * looks at the addresses. With the listener added (and PROMISC in two-channel mode)
 * that included the AWDL peers' data: their sequence numbers moved the AP's window,
 * and the AP's frames then counted as old and were dropped silently, for minutes
 * after the AWDL transfer (December 25). Their signal was also booked as the AP's.
 */
enum class StationRx : uint8_t { Own, Awdl, Other };
inline StationRx stationRx(const uint8_t *frame, size_t length, const uint8_t own[6], const uint8_t bssid[6],
                           bool associated)
{
    if (!frame || length < 24)
        return StationRx::Own;                      /* net80211 judges short and control frames */
    const uint8_t type = frame[0] & 0x0c, dir = frame[1] & 0x03;
    if (type != 0x00 && type != 0x08)
        return StationRx::Own;
    if (dir == 0 && !memcmp(frame + 16, kAwdlBssid, 6))
        return StationRx::Awdl;
    const bool toOther = !(frame[4] & 1) && memcmp(frame + 4, own, 6) != 0;
    if (type == 0x00) {
        /* Beacons and probe responses are scan input, whoever they were sent to. */
        const uint8_t subtype = frame[0] & 0xf0;
        return toOther && subtype != 0x80 && subtype != 0x50 ? StationRx::Other : StationRx::Own;
    }
    if (associated && (toOther || dir != 2 || memcmp(frame + 10, bssid, 6) != 0))
        return StationRx::Other;
    return StationRx::Own;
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
constexpr uint8_t kPeerStaId = 3;    /* Stage 4 RX Block Ack peer station (IWM_STA_LINK, < IWM_STATION_COUNT) */
constexpr uint8_t kQueue = 2;        /* IWM_DQA_INJECT_MONITOR_QUEUE; its ring is allocated at attach */
constexpr uint64_t kBaPeerIdleUS = 60000000ULL;     /* retire RX BA peer station after 60 s idle */
constexpr uint64_t kBaPeerSwitchQuietUS = 5000000ULL; /* hold active BA peer 5 s before TX to another peer can retire it */
constexpr uint64_t kBaFilterIdleUS = 15000000ULL;    /* restore PROMISC 15 s after last BA-peer TX/RX activity */
/* Intel 8265 (non-MQRX) returns IWM_ADD_STA_SUCCESS without BAID_VALID_MASK; only MQRX sets BAID_VALID_MASK. */
constexpr bool addBaTidOk(int err, uint32_t status, uint32_t statusMask, uint32_t statusSuccess,
                          bool mqrxSupported, uint32_t baidValidMask)
{
    return !err && (status & statusMask) == statusSuccess &&
        (!mqrxSupported || (status & baidValidMask) != 0);
}
constexpr uint64_t kBgscanDeferUS = 15000000ULL;    /* defer en0 bgscans for 15 s during active AirDrop */
constexpr uint64_t kRxDupWindowUS = 2000000ULL;
constexpr unsigned kTxIntervalMs = 100;     /* sync interval while data flows (iwx) */
constexpr unsigned kSyncIdleMs = 45;        /* sync interval when idle (iwx kSyncIdleIntervalUS) */
constexpr unsigned kDataActiveMs = 1000;    /* "data flows" = data sent or received this recently */
constexpr unsigned syncIntervalMs(bool dataActive) { return dataActive ? kTxIntervalMs : kSyncIdleMs; }
/* -itlawdlawsync: wake for the start of each peer's AW on our channel.
 * 5 ms window tolerates macOS timer/workloop jitter; 4 ms global / 12 ms per-peer
 * gaps prevent bystanders on offset AW clocks from starving another peer's AW start. */
constexpr uint64_t kAwSyncWindowUS = 5000;
constexpr uint64_t kAwSyncMinGapUS = 4000;
constexpr uint64_t kAwSyncPeerMinGapUS = 12000;
/* Keep queue 2 strictly below IWM_FRAME_LIMIT (64) so SCD window/frame limit is never exceeded. */
constexpr unsigned kTxMaxQueued = 56;       /* sync frames still go out above the data cap */

constexpr bool txRoom(unsigned queued) { return queued < kTxMaxQueued; }

/* SCD byte-count table entry: dword count in bits 0..11, sta_id in bits 12..15. */
constexpr uint16_t scdByteCountEntry(uint16_t lenBytes, uint8_t staId)
{
    return uint16_t((((lenBytes + 3u) / 4u) & 0x0fffu) | (uint16_t(staId & 0x0fu) << 12));
}

constexpr bool syncDue(uint64_t sinceSyncUS, bool dataActive, bool awTimed)
{
    if (!dataActive && awTimed && sinceSyncUS >= kAwSyncMinGapUS)
        return true;
    return sinceSyncUS >= uint64_t(syncIntervalMs(dataActive)) * 1000ULL;
}

/*
 * One TX chain (mask 1 = A, 2 = B) from the firmware's valid set, preferring one
 * BT coex leaves free. 0 only when the valid set is empty: then nothing is sent.
 */
constexpr uint8_t pickTxAnt(uint8_t valid, bool availA, bool availB)
{
    return ((valid & 1) && availA) ? 1 : ((valid & 2) && availB) ? 2 :
        (valid & 1) ? 1 : (valid & 2) ? 2 : 0;
}

/*
 * Two-antenna (2SS MIMO) AWDL TX is restricted to 5 GHz (> 14). On 2.4 GHz (ch 6)
 * Intel 8265 shares Antenna B with Bluetooth while BTLE AirDrop scans are active,
 * and fixed-rate 2SS without HW rate fallback fails repeatedly under BT contention;
 * 1SS on Antenna A (up to HT20 MCS 7 SGI, 72.2 Mbps) stays completely BT-antenna-free.
 */
constexpr bool allowTwoAntTx(unsigned channel, uint8_t validAnt, bool availA, bool availB)
{
    return channel > 14 && (validAnt & 3) == 3 && availA && availB;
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

/* Two bindings share the firmware's session (IWM_MAX_QUOTA fragments), as iwlmvm quota.c does. */
constexpr unsigned kMaxQuota = 128;
constexpr unsigned kQuotaIdleAwdl = 32;     /* 25.0% AWDL / 75.0% station while no peer is nearby */
constexpr unsigned kQuotaEn0BulkAwdl = 20;  /* 15.6% AWDL (~20 ms, > 1 AW) / 84.4% station during en0 bulk */
constexpr unsigned kQuotaPeerAwdl = 36;     /* 28.1% AWDL / 71.9% station while peer nearby or idle */
constexpr unsigned kQuotaSetupAwdl = 64;    /* 50.0% AWDL / 50.0% station for 3 s during peer service/handshake */
constexpr unsigned kQuotaBoostAwdl = 84;    /* 65.6% AWDL / 34.4% station only during real bulk awdl0 transfers */
constexpr unsigned kQuotaBulkAwdl = 104;    /* 81.25% AWDL / 18.75% station (~24.6 ms) during sustained bulk awdl0 transfers when en0 is quiet */
constexpr uint64_t kQuotaPeerHoldUS = 10000000ULL;   /* hold peer-discovery tier 10 s after last peer action frame */
constexpr uint64_t kQuotaSetupHoldUS = 3000000ULL;   /* hold setup tier 3 s after new/changed peer TLV 2 services */
/* v49/v62: unicast AWDL data with a peer (AirDrop Discover/Ask/Upload, either direction) holds the active tier
 * (or guarded 104/128 bulk tier when allowed) for 8 s (< kQuotaPeerHoldUS). A slow handshake never reaches the
 * 6 frames/s bulk threshold, and QUIC PTO backoffs or slow TLS handshakes exceed 2 s, dropping quota to 36/128. */
constexpr uint64_t kQuotaUnicastHoldUS = 8000000ULL;
/* v50: after the firmware reports missed station beacons, the listener drops to the idle tier (75% station) this long,
 * so the directed probe net80211 sends on beacon loss is answered while the radio is on the AP's channel. v49's
 * 84/128 active tier dropped the home network mid-upload (link down 12:36:18) and AWDL stops with the station. */
constexpr uint64_t kQuotaInfraGuardUS = 3000000ULL;
/* v59: after any missed station beacon, suppress the 104/128 bulk tier for 30 s (cap at 84/128) so weak/busy APs never lose beacons. */
constexpr uint64_t kQuotaBulkCoolUS = 30000000ULL;
constexpr uint64_t kQuotaBoostHoldUS = 10000000ULL;  /* legacy alias kept for bgscan / unit compatibility */
constexpr uint64_t kQuotaRetryBackoffUS = 250000ULL; /* wait 250 ms after transient ENOSPC before retrying quota */
constexpr uint64_t kAwdlBulkWindowUS = 1000000ULL;    /* 1 s traffic window for bulk awdl0 transfer detection */
constexpr uint32_t kAwdlBulkEnterFrames = 6;          /* >= 6 awdl0 data frames/s enters active 84/44 when en0 is not dominating */
constexpr uint32_t kAwdlBulkEnterBusyEn0Frames = 12;  /* >= 12 awdl0 data frames/s enters active 84/44 even while en0 is busy */
constexpr uint32_t kAwdlBulkKeepFrames = 2;           /* >= 2 awdl0 data frames/s keeps active 84/44 alive during backoff */
constexpr uint8_t  kAwdlBulkQuietChecks = 8;          /* hold active 84/44 for 8 quiet seconds when en0 is not carrying bulk traffic */
constexpr uint32_t kAwdlEn0BulkFrames = 40;           /* >= 40 en0 packets/s indicates real en0 bulk flow (e.g. AirDrop multipath) */
constexpr uint8_t  kAwdlEn0HandoverChecks = 2;        /* exit active 84/44 in 2 s once en0 dominates and awdl0 drops to keepalives */
constexpr uint8_t  kAwdlEn0BulkQuietChecks = 3;       /* hold en0-bulk quota for 3 quiet seconds */
/* v54: >= 400 LAN frames in a second is a transfer over the home network; 40 is only devices talking to each other. */
constexpr uint32_t kAwdlEn0HeavyFrames = 400;
constexpr uint64_t kAwdlEn0HeavyHoldUS = 3000000ULL;

enum QuotaLevel : uint8_t {
    kQuotaLevelIdle = 0,
    kQuotaLevelEn0Bulk = 1,
    kQuotaLevelPeer = 2,
    kQuotaLevelSetup = 3,
    kQuotaLevelActive = 4,
    kQuotaLevelBulk = 5,
};

/*
 * iwm_send_cmd() returns ENOSPC while the command ring's slot is busy; nothing was sent. v54 waits up to 100 ms for it, not
 * 20: visits take the listener out more often, and a removal that gives up latches it off until the next boot.
 */
constexpr int kCmdTries = 50;               /* 2 ms apart */
constexpr unsigned kAddRetryMs = 100;       /* v54: an add that sent nothing is tried again */

/* Transient host-side command errors where nothing was sent to firmware: never permanently latch AWDL off. */
constexpr bool isTransientCmdErr(int err, int enospc, int ebusy, int ecanceled, int enxio)
{
    return err == enospc || err == ebusy || err == ecanceled || err == enxio;
}

/*
 * v57: a command whose reply never came (iwm_send_cmd() waited 2 s: EWOULDBLOCK) while the firmware goes on
 * answering others. TIME_QUOTA carries the whole split, so sending it again is safe whether or not the first
 * one was taken. Only kQuotaLostMax losses in a row latch the listener off; a firmware error (EIO) still does
 * so at once.
 */
constexpr unsigned kQuotaLostMax = 4;
constexpr uint64_t kQuotaLostBackoffUS = 1000000ULL;
constexpr bool quotaReplyLost(int err, int ewouldblock, unsigned lostInARow)
{
    return err == ewouldblock && lostInARow < kQuotaLostMax;
}

/*
 * Command-ring slot safety helpers:
 * 1) cmdUnhandledRespMatches: only complete an unhandled RX packet via iwm_cmd_done()
 *    when it is explicitly a host-command response for a pending slot whose opcode matches.
 * 2) cmdSlotOrphaned: if ring->cur wraps all the way around (255 later commands completed
 *    on this FIFO ring) to an abandoned slot with no waiter and age >= 5 s (> 2 s sync
 *    timeout), reclaim the orphaned slot so one missed response can never wedge Wi-Fi/AWDL.
 */
constexpr uint64_t kCmdOrphanUS = 5000000ULL;

constexpr bool cmdUnhandledRespMatches(bool handled, bool isHostResp, bool slotPending,
                                       uint8_t pktOpcode, uint32_t slotCode)
{
    return !handled && isHostResp && slotPending && pktOpcode == uint8_t(slotCode & 0xffu);
}

constexpr bool cmdSlotOrphaned(bool pending, bool waiting, int queued, int ringCount,
                               uint64_t nowUS, uint64_t submitUS)
{
    return pending && !waiting && queued > 0 && queued < ringCount - 1 &&
        submitUS != 0 && nowUS >= submitUS && (nowUS - submitUS) >= kCmdOrphanUS;
}
constexpr unsigned quotaFor(unsigned bindingsActive) { return bindingsActive ? kMaxQuota / bindingsActive : 0; }

struct QuotaSplit { unsigned station, listener; };

constexpr QuotaSplit twoChannelQuota(uint8_t level)
{
    const unsigned l = level >= kQuotaLevelBulk   ? kQuotaBulkAwdl
                     : level == kQuotaLevelActive ? kQuotaBoostAwdl
                     : level == kQuotaLevelSetup  ? kQuotaSetupAwdl
                     : level == kQuotaLevelPeer   ? kQuotaPeerAwdl
                     : level == kQuotaLevelEn0Bulk ? kQuotaEn0BulkAwdl
                                                   : kQuotaIdleAwdl;
    return {kMaxQuota - l, l};
}

constexpr QuotaSplit twoChannelQuota(bool boost)
{
    return twoChannelQuota(boost ? kQuotaLevelActive : kQuotaLevelIdle);
}

constexpr const char *quotaLevelLabel(uint8_t level)
{
    return level >= kQuotaLevelBulk   ? "bulk"
         : level == kQuotaLevelActive ? "active"
         : level == kQuotaLevelSetup  ? "setup"
         : level == kQuotaLevelPeer   ? "peer"
         : level == kQuotaLevelEn0Bulk ? "en0-bulk"
                                       : "off";
}

constexpr bool stationLowLatencyQuota(uint8_t level)
{
    return level == kQuotaLevelEn0Bulk;
}

/* True if eventUS is within windowUS of nowUS, treating eventUS > nowUS (concurrent RX/TX update) as active. */
constexpr bool timeWithinUS(uint64_t nowUS, uint64_t eventUS, uint64_t windowUS)
{
    return eventUS != 0 && (nowUS < eventUS || (nowUS - eventUS) < windowUS);
}

constexpr bool baPeerSwitchAllowed(bool hasReq, bool baPeerAdded, bool txPeerValid,
                                   bool samePeer, uint64_t nowUS, uint64_t baLastUS)
{
    return !hasReq && baPeerAdded && txPeerValid && !samePeer &&
        !timeWithinUS(nowUS, baLastUS, kBaPeerSwitchQuietUS);
}

/* Only one firmware station can acknowledge aggregates. A new request must
 * not silently evict the peer still sending on the existing agreement. */
enum class BaRequest { Accept, Decline, RetireFirst };
constexpr BaRequest baRequest(bool occupied, bool samePeer, uint64_t nowUS, uint64_t lastUS)
{
    return !occupied || samePeer ? BaRequest::Accept :
        timeWithinUS(nowUS, lastUS, kBaPeerSwitchQuietUS) ? BaRequest::Decline : BaRequest::RetireFirst;
}

/*
 * v60: keep listener PROMISC off (hardware Block ACK active) for an active BA
 * peer during sparse awdl0 handshakes (Rapport PairVerify / QUIC Initial) as well
 * as bulk awdl0 transfers, and only release to PROMISC during en0-only multipath.
 */
constexpr bool baAckAllowed(bool awdlBulk, bool en0Bulk)
{
    return awdlBulk || !en0Bulk;
}

/*
 * Keep listener PROMISC off while an active two-channel RX BA peer has recent
 * awdl0 activity (sparse handshakes when en0 is quiet, or bulk awdl0 transfers),
 * and restore PROMISC after 15 s idle or during en0-only multipath keepalives so
 * multicast/Bonjour and other peers are not blinded.
 */
constexpr bool baFilterOffWanted(bool multi, bool baActive, uint64_t nowUS, uint64_t baLastUS,
                                 bool awdlBulk = true)
{
    return multi && baActive && awdlBulk && timeWithinUS(nowUS, baLastUS, kBaFilterIdleUS);
}

/*
 * Two-channel MAC filter flags: when RX BA disables PROMISC (baFilterOff), keep
 * CONTROL_AND_MGMT enabled so peer AWDL Action Frames (PSF/MIF) and ADDBA mgmt
 * frames are never dropped during active transfers.
 */
constexpr uint32_t listenerFilterFlags(bool multi, bool baFilterOff,
                                       uint32_t promisc, uint32_t ctrlMgmt, uint32_t acceptGrp)
{
    if (!multi)
        return acceptGrp;
    return baFilterOff ? (ctrlMgmt | acceptGrp) : (promisc | ctrlMgmt | acceptGrp);
}

/*
 * Detects real bulk data flowing on awdl0 (e.g. legacy TCP AirDrop, pre-migration
 * burst, or awdl0-only QUIC fallback) vs sparse background Continuity / QUIC-over-en0
 * keepalives. Exits active 84/44 quickly (2 s) when en0 is actively dominating, while
 * holding 84/44 for 8 s when en0 is idle/unreachable so QUIC backoffs don't trap awdl0.
 */
struct AwdlBulkDetector {
    uint64_t lastCheckUS;
    uint32_t lastFrames;
    uint32_t lastEn0Frames;
    uint8_t quietChecks;
    uint8_t en0HandoverChecks;
    uint8_t en0QuietChecks;
    bool bulk;
    bool en0Bulk;
    uint64_t en0HeavyUS;    /* v54: last time a window had kAwdlEn0HeavyFrames */

    bool en0Heavy(uint64_t nowUS) const
    {
        return en0HeavyUS != 0 && (nowUS < en0HeavyUS || nowUS - en0HeavyUS < kAwdlEn0HeavyHoldUS);
    }

    void clear()
    {
        en0HeavyUS = 0;
        lastCheckUS = 0;
        lastFrames = 0;
        lastEn0Frames = 0;
        quietChecks = 0;
        en0HandoverChecks = 0;
        en0QuietChecks = 0;
        bulk = false;
        en0Bulk = false;
    }

    bool note(uint64_t nowUS, uint32_t frames, uint32_t en0Frames = 0)
    {
        if (!lastCheckUS || nowUS < lastCheckUS) {
            lastCheckUS = nowUS;
            lastFrames = frames;
            lastEn0Frames = en0Frames;
            return bulk;
        }
        const uint32_t delta = frames - lastFrames;
        const uint32_t en0Delta = en0Frames - lastEn0Frames;
        const bool en0Dominating =
            (en0Delta >= kAwdlEn0BulkFrames && uint64_t(en0Delta) >= 4ULL * uint64_t(delta));
        /* Not over a longer gap (the listener was away): that says nothing about the rate. */
        if (en0Delta >= kAwdlEn0HeavyFrames && nowUS - lastCheckUS <= kAwdlBulkWindowUS + kAwdlBulkWindowUS / 2)
            en0HeavyUS = nowUS;
        if (!bulk) {
            const uint32_t enterThresh = en0Dominating ? kAwdlBulkEnterBusyEn0Frames : kAwdlBulkEnterFrames;
            if (delta >= enterThresh) {
                bulk = true;
                en0Bulk = false;
                en0QuietChecks = 0;
                quietChecks = 0;
                en0HandoverChecks = 0;
                lastCheckUS = nowUS;
                lastFrames = frames;
                lastEn0Frames = en0Frames;
                return true;
            }
            if (en0Dominating) {
                en0Bulk = true;
                en0QuietChecks = 0;
            }
            if (nowUS - lastCheckUS >= kAwdlBulkWindowUS) {
                if (en0Dominating) {
                    en0Bulk = true;
                    en0QuietChecks = 0;
                } else if (en0Bulk && ++en0QuietChecks >= kAwdlEn0BulkQuietChecks) {
                    en0Bulk = false;
                    en0QuietChecks = 0;
                }
                lastCheckUS = nowUS;
                lastFrames = frames;
                lastEn0Frames = en0Frames;
            }
            return false;
        }
        if (nowUS - lastCheckUS < kAwdlBulkWindowUS)
            return true;
        lastCheckUS = nowUS;
        lastFrames = frames;
        lastEn0Frames = en0Frames;
        if (en0Dominating && delta < kAwdlBulkEnterFrames) {
            if (++en0HandoverChecks >= kAwdlEn0HandoverChecks) {
                quietChecks = 0;
                en0HandoverChecks = 0;
                bulk = false;
                en0Bulk = true;
                en0QuietChecks = 0;
                return false;
            }
        } else {
            en0HandoverChecks = 0;
        }
        if (delta >= kAwdlBulkKeepFrames) {
            quietChecks = 0;
            return true;
        }
        if (++quietChecks < kAwdlBulkQuietChecks)
            return true;
        quietChecks = 0;
        en0HandoverChecks = 0;
        bulk = false;
        en0Bulk = en0Dominating;
        en0QuietChecks = 0;
        return false;
    }
};

/*
 * en0 LAN-peer frame classifier for the en0-bulk tier. AirDrop's multipath en0
 * path is always LAN-local (RFC1918/169.254 IPv4, IPv6 link-local or ULA), while
 * internet bulk (browsers, cloud sync, the Claude app) has a public far end. Only
 * LAN-peer frames may push the listener down to 20/128; otherwise unrelated en0
 * downloads starve an in-progress awdl0-only transfer into postPeerAbsence.
 * f/len: start of the 802.11 frame (copied out of the mbuf). RX checks the IP
 * source (FromDS), TX the destination (ToDS). ccmpHdr: an 8-byte CCMP header
 * follows the MAC header (hardware-decrypted RX). A-MSDU: first subframe.
 */
constexpr bool lanIPv4(const uint8_t *a)
{
    return a[0] == 10 || (a[0] == 172 && (a[1] & 0xf0) == 16) ||
        (a[0] == 192 && a[1] == 168) || (a[0] == 169 && a[1] == 254);
}

constexpr bool lanIPv6(const uint8_t *a)
{
    return (a[0] == 0xfe && (a[1] & 0xc0) == 0x80) || (a[0] & 0xfe) == 0xfc;
}

inline bool en0LanPeerFrame(const uint8_t *f, size_t len, bool rx, bool ccmpHdr)
{
    if (len < 24 || (f[0] & 0x0c) != 0x08 || (f[0] & 0x40))    /* data with payload only */
        return false;
    const uint8_t ds = f[1] & 0x03;
    if (ds != (rx ? 0x02 : 0x01))                             /* station path; AWDL is ds 0 */
        return false;
    size_t off = 24;
    bool amsdu = false;
    if (f[0] & 0x80) {                                         /* QoS */
        if (len < 26)
            return false;
        amsdu = (f[24] & 0x80) != 0;
        off = 26;
        if (f[1] & 0x80)                                       /* +HTC */
            off += 4;
    }
    if (f[1] & 0x40) {
        if (!ccmpHdr)
            return false;
        off += 8;
    }
    if (amsdu)
        off += 14;
    if (len < off + 8 || f[off] != 0xaa || f[off + 1] != 0xaa || f[off + 2] != 0x03)
        return false;
    const uint16_t et = uint16_t(f[off + 6] << 8 | f[off + 7]);
    off += 8;
    if (et == 0x0800) {
        if (len < off + 20 || (f[off] >> 4) != 4)
            return false;
        return lanIPv4(f + off + (rx ? 12 : 16));
    }
    if (et == 0x86dd) {
        if (len < off + 40 || (f[off] >> 4) != 6)
            return false;
        return lanIPv6(f + off + (rx ? 8 : 24));
    }
    return false;
}

constexpr size_t kEn0LanPeekLen = 24 + 2 + 4 + 8 + 14 + 8 + 40;

constexpr uint8_t quotaLevelWanted(uint64_t nowUS, bool awdlBulk,
                                   uint64_t lastPeerSvcUS = 0, uint64_t lastPeerRxUS = 0,
                                   uint64_t lastDataUS = 0, bool en0Bulk = false,
                                   uint64_t lastUnicastUS = 0, uint64_t lastInfraMissUS = 0,
                                   uint8_t searchFloor = kQuotaLevelIdle,
                                   bool allowBulk = false)
{
    /* The station link outranks every AWDL tier: losing it stops AWDL too. */
    if (timeWithinUS(nowUS, lastInfraMissUS, kQuotaInfraGuardUS))
        return kQuotaLevelIdle;
    if (awdlBulk) {
        if (allowBulk && !en0Bulk && !timeWithinUS(nowUS, lastInfraMissUS, kQuotaBulkCoolUS))
            return kQuotaLevelBulk;
        return kQuotaLevelActive;
    }
    /* Not while AirDrop's LAN (en0) path carries the transfer: v44's en0-bulk split stays. */
    if (!en0Bulk && timeWithinUS(nowUS, lastUnicastUS, kQuotaUnicastHoldUS)) {
        if (allowBulk && !timeWithinUS(nowUS, lastInfraMissUS, kQuotaBulkCoolUS))
            return kQuotaLevelBulk;
        return kQuotaLevelActive;
    }
    /* v54: ChannelSearch::searchFloor(). */
    if (searchFloor >= kQuotaLevelActive)
        return kQuotaLevelActive;
    if (searchFloor >= kQuotaLevelSetup || timeWithinUS(nowUS, lastPeerSvcUS, kQuotaSetupHoldUS))
        return kQuotaLevelSetup;
    if (en0Bulk)
        return kQuotaLevelEn0Bulk;
    if (timeWithinUS(nowUS, lastPeerRxUS, kQuotaPeerHoldUS) ||
        timeWithinUS(nowUS, lastDataUS, kQuotaPeerHoldUS))
        return kQuotaLevelPeer;
    return kQuotaLevelIdle;
}

/*
 * v54: contactUS below is the last time a peer really talked to this Mac: unicast from it, or one of ours acknowledged.
 * Sending alone is no contact: macOS goes on for a while with a device that has left.
 *
 * Searching. macOS looks for someone over AWDL, or announces this Mac to someone: it sent multicast on awdl0 (mDNS
 * asks at 0, 1, 4, 13 and 40 s). Until someone answers, the listener needs time most. On December 24 it had the least
 * instead, 20/128: the Mac was also talking to devices on the home network, and that counted as en0 bulk. It still
 * counts once a peer has answered (AirDrop's own LAN path) or when it is a real transfer.
 */
constexpr uint64_t kSearchMulticastUS = 30000000ULL;
constexpr uint64_t kSearchAnsweredUS = 120000000ULL;

constexpr bool searching(uint64_t nowUS, uint64_t lastMulticastUS, uint64_t contactUS, bool en0Bulk, bool en0Heavy)
{
    return timeWithinUS(nowUS, lastMulticastUS, kSearchMulticastUS) && !en0Heavy &&
        !(en0Bulk && timeWithinUS(nowUS, contactUS, kSearchAnsweredUS));
}

/*
 * v54: visits to channel 6. The listener stays on one channel, 149 beside a home network elsewhere, and finds only
 * devices that come there. A native Mac doesn't: beside a home network on 161 macOS asks for the sequence
 *     149 149 149 149 149 149 161 161 6 149 149 149 149 149 161 161     (December 24, IO80211Family's log)
 * and calls 6 and 149 its social channels. Every AWDL device is on 6 for that one slot in sixteen, whatever its region or
 * home network, and sends its full announcement there. Following it slot by slot would mean moving the listener twice a
 * second. So while a search has no answer the listener goes there a few times, for two AWDL periods each, announcing this
 * Mac on channel 6 meanwhile.
 *   - A nearby device there has the main channel in its schedule too: the largest share after the return, to meet it.
 *   - It hasn't: stay a while, and for as long as it sends data. That is the only place where it can be reached.
 *   - macOS has unicast for a device that was on the main channel a moment ago: back at once (holdFor).
 * No visit without a search, nor while data flows with a peer. Someone else nearby on the main channel makes the visits
 * rarer but doesn't stop them: it may not be the one looked for. The move is the one made when the home network changes
 * channel: the listener is taken out of the firmware and put back on the other channel. It hasn't failed since v16, but
 * there were at most four in one boot, and a firmware error keeps AWDL off until the next one. So visits are few, and fewer
 * still while they find nobody who is only there. -iwmawdlnovisit turns them off.
 */
constexpr unsigned kVisitChannel = 6;
constexpr int kNearbyDbm = -72;                     /* the same room; most of the neighbours' devices are weaker */
constexpr uint64_t kVisitUS = 2300000ULL;           /* 2 x 1024 TU, and the move */
constexpr uint64_t kVisitEveryUS = 5000000ULL;      /* time on the main channel before a visit */
constexpr uint64_t kVisitEveryNearbyUS = 10000000ULL; /* the same while someone nearby is heard there */
constexpr uint64_t kVisitEveryLaterUS = 15000000ULL;  /* the same after the first kVisitsAtFirst */
constexpr uint32_t kVisitsAtFirst = 3;
constexpr uint32_t kVisitsPerSearch = 4;            /* the last one 37 s into a search; AirDrop gives up at 45 s */
constexpr uint32_t kVisitsInVain = 8;               /* so many in a row that found nobody who is only there: ... */
constexpr uint32_t kVisitsPerSearchLater = 2;       /* ... this many per search, until one does */
constexpr uint64_t kVisitStayUS = 5000000ULL;       /* after a frame of a device that is only there */
constexpr uint64_t kVisitStayMaxUS = 15000000ULL;   /* without data from it; it may be somebody else's */
constexpr uint64_t kVisitContactUS = 10000000ULL;   /* contact this recently: no visit */
constexpr uint64_t kOnMainUS = 15000000ULL;         /* heard on the main channel this recently: it is there */

inline bool scheduleHas(const uint8_t *channels, size_t count, unsigned channel)
{
    for (size_t i = 0; i < count; i++)
        if (channel && channels[i] == channel)
            return true;
    return false;
}

struct ChannelSearch {
    unsigned visitChannel;      /* 0: none under way */
    uint64_t visitStartUS, visitUntilUS;
    uint64_t sinceUS;           /* on this channel, and searching, since */
    uint64_t nearbyUS;          /* last frame of a nearby device on the main channel */
    uint64_t metUS;             /* last frame, on a visit, of one that has the main channel in its schedule */
    bool staying;               /* for `only`, which hasn't */
    uint8_t only[6];
    bool isSearching;           /* as of the last tick */
    uint32_t visitsThisSearch;
    uint32_t inVain;            /* visits since the last frame of a device that was only there */
    uint32_t searches, visits, nearbyFrames, metFrames, onlyFrames, sentBack;

    void clear() { memset(this, 0, sizeof(*this)); }

    /* The listener has started on a channel. */
    void arrived(uint64_t nowUS) { sinceUS = nowUS; }

    /* An action frame from a peer, in dBm. namesMain: its schedule has the main channel in it. */
    void heard(uint64_t nowUS, unsigned channel, const uint8_t peer[6], int dbm, bool scheduleKnown, bool namesMain)
    {
        if (dbm < kNearbyDbm)
            return;
        nearbyFrames++;
        if (!visitChannel || channel != visitChannel) {
            nearbyUS = nowUS;
            return;
        }
        if (!scheduleKnown)
            return;
        if (namesMain) {
            metFrames++;
            metUS = nowUS;
            return;
        }
        onlyFrames++;
        inVain = 0;
        if (!staying) {
            staying = true;
            memcpy(only, peer, sizeof(only));
        }
        if (memcmp(only, peer, sizeof(only)))
            return;
        const uint64_t limit = visitStartUS + kVisitStayMaxUS;
        stayUntil(nowUS + kVisitStayUS < limit ? nowUS + kVisitStayUS : limit);
    }

    /* Unicast data from a peer to this Mac: the visit lasts while the device it stays for sends some. */
    void dataFrom(uint64_t nowUS, unsigned channel, const uint8_t peer[6])
    {
        if (visitChannel && channel == visitChannel && staying && !memcmp(only, peer, sizeof(only)))
            stayUntil(nowUS + kVisitStayUS);
    }

    /*
     * Before unicast to a device goes out; onMainUS: when it was last heard on the main channel. True: the frame waits,
     * and the listener goes back there now.
     */
    bool holdFor(uint64_t nowUS, unsigned channel, const uint8_t target[6], uint64_t onMainUS)
    {
        if (!visitChannel || channel != visitChannel || !timeWithinUS(nowUS, onMainUS, kOnMainUS) ||
            (staying && !memcmp(only, target, sizeof(only))))
            return false;
        if (nowUS < visitUntilUS) {
            visitUntilUS = nowUS;
            sentBack++;
        }
        return true;
    }

    /* Where the listener should be when the placement says `main`. Ends by itself when the visit's time is over. */
    unsigned channelFor(uint64_t nowUS, unsigned main, bool multi, bool visitAllowed) const
    {
        return multi && visitAllowed && visitChannel && visitChannel != main && nowUS < visitUntilUS ?
            visitChannel : main;
    }

    /* Each tick. True when a visit starts now. */
    bool tick(uint64_t nowUS, bool searchingNow, bool contact, bool mayVisit, unsigned channel)
    {
        if (visitChannel && nowUS >= visitUntilUS) {
            visitChannel = 0;
            staying = false;
        }
        if (searchingNow && !isSearching) {
            searches++;
            visitsThisSearch = 0;
            sinceUS = nowUS;
        }
        isSearching = searchingNow;
        if (!searchingNow || contact || !mayVisit || visitChannel || channel == kVisitChannel ||
            visitsThisSearch >= (inVain >= kVisitsInVain ? kVisitsPerSearchLater : kVisitsPerSearch))
            return false;
        const uint64_t every = visitsThisSearch >= kVisitsAtFirst ? kVisitEveryLaterUS :
            timeWithinUS(nowUS, nearbyUS, kVisitEveryUS) ? kVisitEveryNearbyUS : kVisitEveryUS;
        if (timeWithinUS(nowUS, sinceUS, every))
            return false;
        visitsThisSearch++;
        visits++;
        inVain++;
        visitChannel = kVisitChannel;
        staying = false;
        visitStartUS = nowUS;
        visitUntilUS = nowUS + kVisitUS;
        return true;
    }

    /* The least time share for this phase (quotaLevelWanted). Visits are short, so they get the largest one. */
    uint8_t searchFloor(uint64_t nowUS) const
    {
        if ((visitChannel && nowUS < visitUntilUS) || (isSearching && timeWithinUS(nowUS, metUS, kVisitEveryUS)))
            return kQuotaLevelActive;
        return isSearching ? kQuotaLevelSetup : kQuotaLevelIdle;
    }

private:
    void stayUntil(uint64_t untilUS)
    {
        if (visitUntilUS < untilUS)
            visitUntilUS = untilUS;
    }
};

/*
 * v54: fewer TIME_QUOTA commands. Each one makes the firmware set up its schedule again; Linux sends one only when a
 * share moves by more than 4 of 128. On December 24 there were 42 in 50 minutes, almost all back and forth. Now a
 * larger share comes at once and a smaller one after it has been wanted for 3 s without a break. Not delayed: the
 * station guard, and giving way to a real transfer over the home network.
 */
constexpr uint64_t kQuotaLowerUS = 3000000ULL;
constexpr unsigned kQuotaMinChange = 4;

struct QuotaSettle {
    uint64_t lowerSinceUS;

    void clear() { lowerSinceUS = 0; }
    uint8_t settle(uint64_t nowUS, uint8_t current, uint8_t wanted, bool atOnce)
    {
        if (atOnce || twoChannelQuota(wanted).listener >= twoChannelQuota(current).listener) {
            lowerSinceUS = 0;
            return wanted;
        }
        if (!lowerSinceUS || nowUS < lowerSinceUS)
            lowerSinceUS = nowUS;
        if (nowUS - lowerSinceUS < kQuotaLowerUS)
            return current;
        lowerSinceUS = 0;
        return wanted;
    }
};

constexpr bool quotaWorthSending(uint8_t sent, uint8_t wanted)
{
    const unsigned a = twoChannelQuota(sent).listener, b = twoChannelQuota(wanted).listener;
    return (a > b ? a - b : b - a) > kQuotaMinChange ||
        stationLowLatencyQuota(sent) != stationLowLatencyQuota(wanted);
}

/* Defer periodic en0 background scans while AirDrop is actively transferring or discovering services. */
constexpr bool bgscanDeferWanted(uint64_t nowUS, uint64_t lastDataUS, uint64_t lastPeerSvcUS,
                                 uint8_t quotaLevel)
{
    return quotaLevel >= kQuotaLevelSetup || quotaLevel == kQuotaLevelEn0Bulk ||
        timeWithinUS(nowUS, lastDataUS, kBgscanDeferUS) ||
        timeWithinUS(nowUS, lastPeerSvcUS, kBgscanDeferUS);
}

/*
 * Per-peer IEEE 802.11 RX duplicate filter for AWDL unicast data frames (separate from
 * the station AP's dup_data so promiscuous / AP traffic can never clobber AWDL retries
 * and duplicate 802.11 retries never trigger bogus TCP DupACKs / Fast Retransmits).
 */
template <unsigned N>
struct PeerRxDupFilter {
    struct Entry {
        bool used;
        uint8_t peer[6];
        uint32_t lastUse;
        bool seen[9];         /* TID 0..7 + slot 8 for non-QoS */
        uint16_t lastSeq[9];
        uint64_t lastUS[9];
        uint16_t headSeq[9];
        uint64_t seenMask[9];
    };
    Entry entries[N];
    uint32_t clock;

    void clear() { memset(this, 0, sizeof(*this)); }

    bool isDuplicateAndNote(const uint8_t peer[6], uint8_t tid, uint16_t seqCtrl, bool isRetry, uint64_t nowUS)
    {
        if (!peer)
            return false;
        const unsigned t = tid < 8 ? tid : 8u;
        ++clock;
        int idx = -1;
        for (unsigned i = 0; i < N; i++) {
            if (entries[i].used && !memcmp(entries[i].peer, peer, 6)) {
                idx = int(i);
                break;
            }
        }
        if (idx < 0) {
            unsigned victim = 0;
            for (unsigned i = 0; i < N; i++) {
                if (!entries[i].used) { victim = i; break; }
                if (entries[i].lastUse < entries[victim].lastUse) victim = i;
            }
            memset(&entries[victim], 0, sizeof(entries[victim]));
            entries[victim].used = true;
            memcpy(entries[victim].peer, peer, 6);
            idx = int(victim);
        }
        Entry &e = entries[idx];
        e.lastUse = clock;
        const bool fresh = e.seen[t] && timeWithinUS(nowUS, e.lastUS[t], kRxDupWindowUS);
        bool dup = false;
        if ((seqCtrl & 0xfu) != 0) {
            dup = isRetry && fresh && e.lastSeq[t] == seqCtrl;
        } else {
            const uint16_t seq = uint16_t(seqCtrl >> 4);
            if (!fresh) {
                e.headSeq[t] = seq;
                e.seenMask[t] = 1ULL;
                dup = false;
            } else {
                const uint16_t diff = uint16_t((seq - e.headSeq[t]) & 0xfffu);
                if (diff == 0) {
                    dup = isRetry && ((e.seenMask[t] & 1ULL) != 0);
                    e.seenMask[t] |= 1ULL;
                } else if (diff < 2048u) {
                    e.seenMask[t] = (diff >= 64u) ? 1ULL : ((e.seenMask[t] << diff) | 1ULL);
                    e.headSeq[t] = seq;
                    dup = false;
                } else {
                    const uint16_t back = uint16_t(4096u - diff);
                    if (back < 64u) {
                        const uint64_t bit = 1ULL << back;
                        dup = isRetry && ((e.seenMask[t] & bit) != 0);
                        e.seenMask[t] |= bit;
                    } else {
                        e.headSeq[t] = seq;
                        e.seenMask[t] = 1ULL;
                        dup = false;
                    }
                }
            }
        }
        e.seen[t] = true;
        e.lastSeq[t] = seqCtrl;
        e.lastUS[t] = nowUS;
        return dup;
    }
};

/*
 * v56: puts a Block Ack session's frames back in order before awdl0 sees them, as 802.11 asks of
 * the receiver. The 8265 firmware acknowledges the A-MPDU but doesn't reorder it, so a retried
 * subframe used to reach macOS after its successors, which QUIC and TCP take for a loss.
 *
 * Nothing is dropped for being late: a frame below the window goes straight up. Only a second copy
 * of a frame that is still waiting is. A frame waits kOrderWaitUS at most (Linux: also 100 ms).
 * Everything runs inside the main command gate; no allocation.
 */
constexpr uint64_t kOrderWaitUS = 100000ULL;
/* Most observed gaps closed within 5 ms. In the host burst test 32 ms
 * also covers repeated retries. Late frames still go up. */
constexpr uint64_t kShortOrderWaitUS = 32000ULL;
constexpr size_t kBarLength = 20;

/* Basic or compressed, single TID, without FCS. Never interpret a multi-TID
 * BAR's per-TID info as a starting sequence number. */
inline bool parseBar(const uint8_t *f, size_t n, const uint8_t own[6], const uint8_t peer[6],
                     uint8_t tids, uint8_t &tid, uint16_t &ssn)
{
    if (!f || n != kBarLength || f[0] != 0x84 || (f[1] & 0xc7) ||
        memcmp(f + 4, own, 6) || memcmp(f + 10, peer, 6) ||
        (f[16] & 0xfa) || (f[17] & 0x0f) || (f[18] & 0x0f))
        return false;
    tid = f[17] >> 4;
    if (tid >= 8 || !(tids & (1u << tid)))
        return false;
    ssn = uint16_t((f[18] | (f[19] << 8)) >> 4);
    return true;
}
constexpr unsigned kOrderSlots = 64;
constexpr size_t kOrderFrameMax = 2304;

struct RxOrder {
    struct Slot { uint64_t us; uint16_t length; uint8_t bytes[kOrderFrameMax]; };
    struct Tid {
        bool on;
        uint8_t session;
        uint16_t window, start;
        unsigned held;
        uint8_t slot[kOrderSlots];      /* index + 1 into slots, by sequence number % 64; 0 = empty */
    };
    Tid tids[8];
    uint64_t used;
    Slot slots[kOrderSlots];
    uint32_t nInOrder, nHeld, nLate, nSkipped, nExpired, nResync, nDup, nFull;
    uint32_t nBar, nBarMoved, nBarReleased, nBarSkipped, nTimeoutSkipped;
    unsigned maxHeld;
    uint64_t maxWaitUS;

    /* The last frame handed up without a session, per TID: a session may start with some already here. */
    struct Before { bool seen; uint8_t peer[6]; uint16_t seq; } before[8];

    static constexpr uint16_t seqDiff(uint16_t a, uint16_t b) { return uint16_t((a - b) & 0xfffu); }

    /* Forgets waiting frames and sessions; the counters stay. */
    void clear() { memset(tids, 0, sizeof(tids)); memset(before, 0, sizeof(before)); used = 0; }

    void noteBefore(const uint8_t peer[6], unsigned tid, uint16_t seq)
    {
        if (tid >= 8)
            return;
        before[tid].seen = true;
        memcpy(before[tid].peer, peer, 6);
        before[tid].seq = seq & 0xfffu;
    }

    unsigned waiting() const
    {
        unsigned n = 0;
        for (const Tid &q : tids)
            n += q.held;
        return n;
    }

    /* A frame of `session` on `tid`. deliver(bytes, length) gets this and any waiting frames, in order. */
    template <class Deliver>
    void frame(const uint8_t peer[6], unsigned tid, uint8_t session, uint16_t ssn, uint16_t window, uint16_t seq,
               const uint8_t *bytes, size_t length, uint64_t nowUS, Deliver &&deliver)
    {
        if (tid >= 8 || length > kOrderFrameMax) {
            deliver(bytes, length);
            return;
        }
        Tid &q = tids[tid];
        seq &= 0xfffu;
        if (!q.on || q.session != session) {
            end(tid, nowUS, deliver);
            q.on = true;
            q.session = session;
            q.start = ssn & 0xfffu;
            const uint16_t next = seqDiff(before[tid].seq, 0xfff);
            if (before[tid].seen && !memcmp(before[tid].peer, peer, 6) && seqDiff(next, q.start) <= kOrderSlots)
                q.start = next;
            before[tid].seen = false;
            q.window = window && window <= kOrderSlots ? window : uint16_t(kOrderSlots);
        }
        uint16_t ahead = seqDiff(seq, q.start);
        const bool below = ahead >= 2048;
        if (below ? 4096u - ahead > kOrderSlots : ahead >= q.window + kOrderSlots) {
            /* Further off than a window can explain: the sender counts from somewhere else now. */
            nResync++;
            releaseTo(q, uint16_t(q.start + kOrderSlots), nowUS, deliver, false);
            q.start = seq;
            ahead = 0;
        } else if (below) {
            nLate++;
            deliver(bytes, length);
            return;
        } else if (ahead >= q.window) {
            releaseTo(q, uint16_t(seq - q.window + 1), nowUS, deliver, true);
            drain(q, nowUS, deliver);
            ahead = seqDiff(seq, q.start);
        }
        if (ahead == 0) {
            nInOrder++;
            q.start = seqDiff(seq, 0xfff);
            deliver(bytes, length);
            drain(q, nowUS, deliver);
            return;
        }
        uint8_t &place = q.slot[seq % kOrderSlots];
        if (place) {
            nDup++;
            return;
        }
        if (!~used) {
            /* Only with several busy TIDs: this one goes up as it is. */
            nFull++;
            releaseTo(q, uint16_t(seq + 1), nowUS, deliver, true);
            deliver(bytes, length);
            drain(q, nowUS, deliver);
            return;
        }
        const unsigned i = unsigned(__builtin_ctzll(~used));
        used |= 1ULL << i;
        slots[i].us = nowUS;
        slots[i].length = uint16_t(length);
        memcpy(slots[i].bytes, bytes, length);
        place = uint8_t(i + 1);
        nHeld++;
        if (++q.held > maxHeld)
            maxHeld = q.held;
    }

    /* The session is over: what still waits goes up, in order. */
    template <class Deliver>
    void end(unsigned tid, uint64_t nowUS, Deliver &&deliver)
    {
        if (tid >= 8 || !tids[tid].on)
            return;
        Tid &q = tids[tid];
        q.on = false;
        releaseTo(q, uint16_t(q.start + kOrderSlots), nowUS, deliver, false);
    }

    /* Advance even when no frame is held yet. Otherwise the first frame
     * after a BAR can sit waiting for a sequence the sender has retired. */
    template <class Deliver>
    void bar(unsigned tid, uint8_t session, uint16_t ssn, uint64_t nowUS, Deliver &&deliver)
    {
        nBar++;
        if (tid >= 8 || !tids[tid].on || tids[tid].session != session)
            return;
        const Tid &q = tids[tid];
        const uint16_t start = q.start;
        const unsigned held = q.held;
        const uint32_t skipped = nSkipped;
        moveTo(tid, ssn, nowUS, deliver);
        if (q.start != start)
            nBarMoved++;
        nBarReleased += held - q.held;
        nBarSkipped += nSkipped - skipped;
    }

    /* The peer's Block Ack request: it won't send anything before `ssn` again. */
    template <class Deliver>
    void moveTo(unsigned tid, uint16_t ssn, uint64_t nowUS, Deliver &&deliver)
    {
        if (tid >= 8 || !tids[tid].on)
            return;
        Tid &q = tids[tid];
        const uint16_t ahead = seqDiff(ssn, q.start);
        if (!ahead || ahead > 2u * kOrderSlots)
            return;
        releaseTo(q, ssn, nowUS, deliver, true);
        drain(q, nowUS, deliver);
    }

    /* Gives up on gaps older than kOrderWaitUS. Returns the microseconds until the next check, 0 = none. */
    template <class Deliver>
    uint64_t expire(uint64_t nowUS, Deliver &&deliver, uint64_t waitUS = kOrderWaitUS)
    {
        uint64_t next = 0;
        for (Tid &q : tids) {
            if (!q.held)
                continue;
            int last = -1;
            for (unsigned i = 0; i < kOrderSlots; i++) {
                const uint8_t at = q.slot[(q.start + i) % kOrderSlots];
                if (at && nowUS - slots[at - 1].us >= waitUS)
                    last = int(i);
            }
            if (last >= 0) {
                nExpired++;
                const uint32_t skipped = nSkipped;
                releaseTo(q, uint16_t(q.start + last + 1), nowUS, deliver, true);
                nTimeoutSkipped += nSkipped - skipped;
                drain(q, nowUS, deliver);
            }
            for (unsigned i = 0; q.held && i < kOrderSlots; i++) {
                const uint8_t at = q.slot[i];
                if (!at)
                    continue;
                const uint64_t age = nowUS - slots[at - 1].us;
                const uint64_t left = age < waitUS ? waitUS - age : 1;
                if (!next || left < next)
                    next = left;
            }
        }
        return next;
    }

private:
    /* Moves the window's start to `to`, handing up what waited before it. */
    template <class Deliver>
    void releaseTo(Tid &q, uint16_t to, uint64_t nowUS, Deliver &&deliver, bool countGaps)
    {
        for (unsigned n = seqDiff(to & 0xfffu, q.start); n; n--) {
            if (!releaseHead(q, nowUS, deliver) && countGaps)
                nSkipped++;
        }
    }
    template <class Deliver>
    void drain(Tid &q, uint64_t nowUS, Deliver &&deliver)
    {
        while (q.held && q.slot[q.start % kOrderSlots])
            releaseHead(q, nowUS, deliver);
    }
    /* The window moves before the frame goes up, and its slot is free only after. */
    template <class Deliver>
    bool releaseHead(Tid &q, uint64_t nowUS, Deliver &&deliver)
    {
        uint8_t &place = q.slot[q.start % kOrderSlots];
        const uint8_t at = place;
        place = 0;
        q.start = seqDiff(q.start, 0xfff);
        if (!at)
            return false;
        q.held--;
        Slot &s = slots[at - 1];
        if (nowUS > s.us && nowUS - s.us > maxWaitUS)
            maxWaitUS = nowUS - s.us;
        deliver(s.bytes, s.length);
        used &= ~(1ULL << (at - 1));
        return true;
    }
};

/* Effective listener PHY width in MHz: PHY 1 is always 20 MHz; PHY 0 matches the station's BSS width. */
constexpr unsigned listenerWidthMhz(bool multi, unsigned stationWidthMhz)
{
    if (multi)
        return 20;
    return (stationWidthMhz == 80 || stationWidthMhz == 40) ? stationWidthMhz : 20;
}

/* AWDL RX data rate/width histogram bucket for live verification of peer modulation. */
enum RxRateBucket : uint8_t {
    kRxRateLegacy = 0,
    kRxRateHt20 = 1,
    kRxRateHt40 = 2,
    kRxRateVht20 = 3,
    kRxRateVht40 = 4,
    kRxRateVht80 = 5,
    kRxRateCount = 6,
};

constexpr RxRateBucket classifyRxRate(bool isHt, bool isVht, unsigned bwCode)
{
    if (isVht)
        return bwCode >= 2 ? kRxRateVht80 : bwCode == 1 ? kRxRateVht40 : kRxRateVht20;
    if (isHt)
        return bwCode >= 1 ? kRxRateHt40 : kRxRateHt20;
    return kRxRateLegacy;
}

/* Data frames: OFDM 24 Mbit/s (PLCP 9) unicast floor, 6 Mbit/s (PLCP 13) group; management always 6. */
constexpr uint8_t listenerPlcp(bool isData, bool isGroup) { return (isData && !isGroup) ? 9 : 13; }

constexpr uint32_t ofdmRateNFlags(uint8_t plcp, uint8_t ant, unsigned antPos)
{
    return uint32_t(plcp) | (uint32_t(ant) << antPos);
}

/*
 * Adaptive unicast AWDL data TX rate ladder for Intel 8265 (hal_iwm/rs.h bit layout):
 *   0: OFDM 24 Mbit/s (1SS)        5: HT20 2SS MCS 12 (78 Mbps, 2 ants)
 *   1: HT20 1SS MCS 4 (39 Mbps)    6: HT20 2SS MCS 15 SGI (144.4 Mbps, 2 ants)
 *   2: HT20 1SS MCS 5 (52 Mbps)    7: VHT80 2SS MCS 4 (351 Mbps, 80 MHz + 2 ants)
 *   3: HT20 1SS MCS 7 (65 Mbps)    8: VHT80 2SS MCS 7 (585 Mbps, 80 MHz + 2 ants)
 *   4: HT20 1SS MCS 7 SGI (72.2)
 * Steps up when < 5% fail in a 32-frame window; steps down when > 10% fail.
 * Short control frames (<= 256 B: TCP SYNs/ACKs/FINs, unicast NDP mirrors) always
 * use 1SS OFDM 24 Mbit/s on the BT-free single antenna for maximum reliability.
 */
constexpr size_t kShortControlTxMaxBytes = 256;
constexpr uint32_t kRateHtMsk      = 1u << 8;
constexpr uint32_t kRateVhtMsk     = 1u << 26;
constexpr uint32_t kRateBw80       = 2u << 11;
constexpr uint32_t kRateSgiMsk     = 1u << 13;
constexpr unsigned kRateAntPos     = 14;
constexpr uint32_t kRateAntAbMsk   = 3u << 14;
constexpr unsigned kRateHtNssPos   = 3;
constexpr unsigned kRateVhtNssPos  = 4;
constexpr unsigned kTxRateWindow   = 32;
constexpr unsigned kTxRateSteps    = 9;

constexpr unsigned maxTxRateStep(unsigned widthMhz, bool twoAnts)
{
    if (widthMhz == 80 && twoAnts)
        return 8;
    if (twoAnts)
        return 6;
    return 4;
}

constexpr uint32_t unicastRateNFlags(unsigned step, uint8_t singleAnt, unsigned widthMhz, bool twoAnts)
{
    const unsigned cap = maxTxRateStep(widthMhz, twoAnts);
    const unsigned eff = step <= cap ? step : cap;
    const uint32_t ant1 = uint32_t(singleAnt) << kRateAntPos;
    switch (eff) {
        case 0:  return uint32_t(9) | ant1;
        case 1:  return kRateHtMsk | 4u | ant1;
        case 2:  return kRateHtMsk | 5u | ant1;
        case 3:  return kRateHtMsk | 7u | ant1;
        case 4:  return kRateHtMsk | kRateSgiMsk | 7u | ant1;
        case 5:  return kRateHtMsk | (1u << kRateHtNssPos) | 4u | kRateAntAbMsk;
        case 6:  return kRateHtMsk | kRateSgiMsk | (1u << kRateHtNssPos) | 7u | kRateAntAbMsk;
        case 7:  return kRateVhtMsk | kRateBw80 | (1u << kRateVhtNssPos) | 4u | kRateAntAbMsk;
        default: return kRateVhtMsk | kRateBw80 | (1u << kRateVhtNssPos) | 7u | kRateAntAbMsk;
    }
}

constexpr uint32_t unicastDataRateNFlags(size_t frameLen, unsigned step, uint8_t singleAnt,
                                         unsigned widthMhz, bool twoAnts)
{
    return unicastRateNFlags(frameLen <= kShortControlTxMaxBytes ? 0u : step,
                             singleAnt, widthMhz, twoAnts);
}

/*
 * BT-coex TX priority for AWDL frames on queue 2: 5 GHz never collides with BT (0);
 * 2.4 GHz (ch 6) management/group frames use 3 and unicast data uses MPLUT priority 2
 * so background BLE scans cannot starve ch-6 AWDL traffic when en0 is on 5 GHz.
 */
constexpr uint8_t coexTxPrio(unsigned channel, bool isData, bool isGroup, bool mplutEnabled)
{
    if (channel == 0 || channel > 14)
        return 0;
    if (!isData || isGroup)
        return 3;
    return mplutEnabled ? 2 : 3;
}

/*
 * macOS IO80211Family enforces a strict 2.4 GHz-only "bubble" threshold of [-45, -55] dBm
 * (assuming 5 GHz discovery covers normal desk distance). On static-NVM cards limited to
 * 2.4 GHz ch 6, genuine nearby peers (-46..-68 dBm) get marked Not Routable ("outside bubble"),
 * tearing down their NDP llentry mid-transfer and blocking even incoming SYN-ACKs.
 * Lift genuine nearby 2.4 GHz peers (-68..-43 dBm) to -42 dBm while leaving distant
 * bystanders (< -68 dBm) and all 5 GHz frames untouched.
 */
constexpr int32_t k24GHzBubbleFloorDbm = -68;
constexpr int32_t k24GHzBubbleReportDbm = -42;

constexpr int32_t reportedActionRssiDbm(unsigned channel, int32_t actualDbm)
{
    return (channel > 0 && channel <= 14 && actualDbm >= k24GHzBubbleFloorDbm &&
            actualDbm < k24GHzBubbleReportDbm)
        ? k24GHzBubbleReportDbm : actualDbm;
}

constexpr const char *txRateLabel(unsigned step)
{
    switch (step) {
        case 0:  return "ofdm24";
        case 1:  return "ht20-mcs4";
        case 2:  return "ht20-mcs5";
        case 3:  return "ht20-mcs7";
        case 4:  return "ht20-mcs7-sgi";
        case 5:  return "ht20-2ss-mcs12";
        case 6:  return "ht20-2ss-mcs15-sgi";
        case 7:  return "vht80-2ss-mcs4";
        default: return "vht80-2ss-mcs7";
    }
}

/* Frames needing >= this many HW retries or >= 2.5 ms air time (firmware VER_3 leaves failure_frame=0
 * when STA_RATE is off) count as degraded for rate stepping. */
constexpr uint8_t kTxRateHeavyRetries = 3;
constexpr uint16_t kTxHeavyAirUS = 2500;

inline void stepTxRate(uint8_t &step, uint32_t &winOk, uint32_t &winFail,
                       uint32_t &ups, uint32_t &downs, bool ok, unsigned maxStep,
                       uint8_t retries = 0, uint16_t mediaTimeUS = 0)
{
    if (step > maxStep)
        step = uint8_t(maxStep);
    if (ok && retries < kTxRateHeavyRetries && mediaTimeUS < kTxHeavyAirUS)
        winOk++;
    else
        winFail++;
    const uint32_t total = winOk + winFail;
    if (total < kTxRateWindow)
        return;
    if (winFail * 10 > total && step > 0) {
        step--;
        downs++;
    } else if (winFail * 20 < total && step < maxStep) {
        step++;
        ups++;
    }
    winOk = 0;
    winFail = 0;
}

/* Pump pacing: 1 ms while pumping/held, 2 ms while data is warm, up to 20 ms idle (or sooner for peer AW). */
constexpr unsigned kActivePumpTickMs = 1;
constexpr unsigned kDataTickMs = 2;
constexpr unsigned kIdleTickMs = 20;
constexpr unsigned kDataTxQueued = 28;      /* caps queue-2 bufferbloat (~40 KB) while saturating 72..585 Mbps */
constexpr unsigned kDataTxRefillMark = 18;  /* refill queue 2 immediately in-gate once ring drops here */

/*
 * Two-channel Action-Frame keepalive cache: during long two-channel transfers when a peer's
 * periodic PSF/MIF Action Frames miss our active quota window for > 2.8 s while live HW RX
 * data or TX ACKs are still flowing within 3.5 s, replay the peer's latest valid Action Frame
 * with updated 802.11 seq + phyTime/targetTime so macOS doesn't drop the NDP peer at 6.0 s.
 */
constexpr size_t kAfKeepaliveMaxBytes = 1536;
constexpr uint64_t kAfKeepaliveDataWindowUS = 3500000ULL;
constexpr uint64_t kAfKeepaliveSilenceUS = 2800000ULL;
constexpr uint64_t kAfKeepaliveMaxAgeUS = 60000000ULL;
constexpr uint64_t kAfKeepaliveEn0MaxAgeUS = 25000000ULL;

template <unsigned N>
struct PeerAfKeepalive {
    struct Entry {
        bool used;
        uint8_t peer[6];
        uint32_t lastUse;
        uint32_t channel;
        int32_t rssi;
        size_t len;
        uint64_t rxUS;
        uint64_t lastDeliverUS;
        uint64_t lastDataUS;
        uint16_t replays;
        uint8_t frame[kAfKeepaliveMaxBytes];
    };
    Entry entries[N];
    uint32_t clock;

    void clear() { memset(this, 0, sizeof(*this)); }

    void noteAction(const uint8_t peer[6], const uint8_t *frame, size_t len, uint32_t channel,
                    int32_t rssi, uint64_t nowUS)
    {
        if (!peer || !frame || len < 40 || len > kAfKeepaliveMaxBytes)
            return;
        ++clock;
        int idx = -1;
        for (unsigned i = 0; i < N; i++) {
            if (entries[i].used && !memcmp(entries[i].peer, peer, 6)) {
                idx = int(i);
                break;
            }
        }
        if (idx < 0) {
            unsigned victim = 0;
            for (unsigned i = 0; i < N; i++) {
                if (!entries[i].used) { victim = i; break; }
                if (entries[i].lastUse < entries[victim].lastUse) victim = i;
            }
            memset(&entries[victim], 0, sizeof(entries[victim]));
            entries[victim].used = true;
            memcpy(entries[victim].peer, peer, 6);
            idx = int(victim);
        }
        Entry &e = entries[idx];
        e.lastUse = clock;
        e.channel = channel;
        e.rssi = rssi;
        e.len = len;
        e.rxUS = nowUS;
        e.lastDeliverUS = nowUS;
        e.replays = 0;
        memcpy(e.frame, frame, len);
    }

    void noteData(const uint8_t peer[6], uint64_t nowUS)
    {
        if (!peer)
            return;
        ++clock;
        for (unsigned i = 0; i < N; i++) {
            if (entries[i].used && !memcmp(entries[i].peer, peer, 6)) {
                entries[i].lastDataUS = nowUS;
                entries[i].lastUse = clock;
                return;
            }
        }
    }

    bool takeKeepalive(uint64_t nowUS, uint32_t activeChannel, uint8_t *outBuf, size_t outCap,
                       size_t *outLen, int32_t *outRssi, bool en0Bulk = false)
    {
        if (!outBuf || !outLen || !outRssi)
            return false;
        for (unsigned i = 0; i < N; i++) {
            Entry &e = entries[i];
            if (!e.used || e.len < 40 || e.len > outCap || e.channel != activeChannel)
                continue;
            const bool awdlOk = timeWithinUS(nowUS, e.lastDataUS, kAfKeepaliveDataWindowUS) &&
                timeWithinUS(nowUS, e.rxUS, kAfKeepaliveMaxAgeUS);
            const bool en0Ok = en0Bulk && timeWithinUS(nowUS, e.rxUS, kAfKeepaliveEn0MaxAgeUS);
            if (!awdlOk && !en0Ok)
                continue;
            if (nowUS < e.lastDeliverUS || (nowUS - e.lastDeliverUS) < kAfKeepaliveSilenceUS)
                continue;
            memcpy(outBuf, e.frame, e.len);
            ++e.replays;
            const uint16_t sc0 = uint16_t(outBuf[22] | (uint16_t(outBuf[23]) << 8));
            const uint16_t nextSeq = uint16_t(((sc0 >> 4) + e.replays) & 0xfffu);
            const uint16_t sc1 = uint16_t((nextSeq << 4) | (sc0 & 0xfu));
            outBuf[22] = uint8_t(sc1);
            outBuf[23] = uint8_t(sc1 >> 8);
            const uint32_t deltaUS = uint32_t(nowUS >= e.rxUS ? (nowUS - e.rxUS) : 0ULL);
            auto advanceU32 = [deltaUS](uint8_t *p) {
                const uint32_t v = uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
                    (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
                const uint32_t nv = v + deltaUS;
                p[0] = uint8_t(nv);
                p[1] = uint8_t(nv >> 8);
                p[2] = uint8_t(nv >> 16);
                p[3] = uint8_t(nv >> 24);
            };
            advanceU32(outBuf + 32);
            advanceU32(outBuf + 36);
            e.lastDeliverUS = nowUS;
            *outLen = e.len;
            *outRssi = e.rssi;
            return true;
        }
        return false;
    }
};

constexpr unsigned nextTickMs(bool dataActive, bool awSyncOn, uint64_t untilAwUS, bool immediateWork = false)
{
    if (immediateWork)
        return kActivePumpTickMs;
    unsigned ms = dataActive ? kDataTickMs : kIdleTickMs;
    if (!dataActive && awSyncOn && untilAwUS) {
        const unsigned awMs = untilAwUS >= 1000ULL ? unsigned(untilAwUS / 1000ULL) : 1u;
        if (awMs < ms)
            ms = awMs;
    }
    return ms;
}

/* Diagnostics: what each queue-2 frame was, so its completion can be counted per kind. */
enum FrameKind : uint8_t {
    kKindNone = 0, kKindSync = 1, kKindDataUcast = 2, kKindDataGroup = 3,
    kKindOther = 4, kKindDataUcastShort = 5
};

/*
 * Build a 33-byte IEEE 802.11 ADDBA Response declining Block Ack (Status = 37,
 * WLAN_STATUS_REQUEST_DECLINED) in reply to an incoming ADDBA Request on AWDL.
 * Without an explicit decline, Broadcom peers stall repeatedly waiting for ADDBA timeout.
 */
constexpr size_t kAddbaFrameLen = 33;
constexpr uint16_t kStatusRequestDeclined = 37;

inline bool buildAddbaDeclineFields(const uint8_t peer[6], const uint8_t ownAddr[6], const uint8_t bssid[6],
                                     uint8_t token, uint8_t tid, bool immediate, uint8_t out[kAddbaFrameLen])
{
    if (!peer || !ownAddr || !bssid || !out || (peer[0] & 1) || tid >= 8)
        return false;
    memset(out, 0, kAddbaFrameLen);
    out[0] = 0xd0;                                 /* Management / Action */
    memcpy(out + 4, peer, 6);                      /* addr1 (DA) = peer SA */
    memcpy(out + 10, ownAddr, 6);                  /* addr2 (SA) = our AWDL MAC */
    memcpy(out + 16, bssid, 6);                    /* addr3 = AWDL BSSID */
    out[24] = 3;                                   /* Category: Block Ack */
    out[25] = 1;                                   /* Action: ADDBA Response */
    out[26] = token;                               /* Dialog Token */
    out[27] = uint8_t(kStatusRequestDeclined & 0xff);
    out[28] = uint8_t(kStatusRequestDeclined >> 8);
    const uint16_t baParam = uint16_t((immediate ? 2u : 0u) | (unsigned(tid) << 2));
    out[29] = uint8_t(baParam & 0xff);             /* BA Policy + TID; A-MSDU=0, BufSize=0 */
    out[30] = uint8_t(baParam >> 8);
    return true;
}

inline bool buildAddbaDecline(const uint8_t *req, size_t reqLen, const uint8_t ownAddr[6],
                              uint8_t out[kAddbaFrameLen])
{
    if (!req || !ownAddr || !out || reqLen < kAddbaFrameLen)
        return false;
    if (req[0] != 0xd0 || req[24] != 3 || req[25] != 0)
        return false;
    const uint16_t params = uint16_t(req[27] | (uint16_t(req[28]) << 8));
    const uint8_t tid = uint8_t((params >> 2) & 0x0fu);
    return buildAddbaDeclineFields(req + 10, ownAddr, kAwdlBssid, req[26], tid, (params & 2u) != 0, out);
}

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

/*
 * Per-peer AWDL schedule table (up to N nearby Apple devices) for -itlawdlawsync
 * and the iface161 send gate (holding data TX while a peer is away/dozing).
 * Unlike a single slot, an idle nearby device cannot starve another peer that just
 * opened AirDrop. All accesses happen under the workloop command gate.
 */
constexpr uint64_t kGateAwWindowUS = 4000;
constexpr uint64_t kGateAwakeUS = 100000;
/* Peer actively exchanged data or HW-ACKed our unicast frames this recently -> active Data session on our channel. */
constexpr uint64_t kGateLiveDataRxUS = 2500000;
/* Two-channel hold ceiling for active multi-slot schedules (present > 5; kept below TCP 375 ms SYN RTO). */
constexpr uint64_t kGateTwoChanCeilingUS = 200000;
/* Idle sparse two-channel ceiling (1..5 of 16 slots: up to 15 EAWs = 983.04 ms away, e.g. pres=3 is 852 ms). */
constexpr uint64_t kGateSparseTwoChanCeilingUS = 1100000;
/* Two-channel 8265 hears sparse peers every 2..5 s; 8 s keeps <= 0.2 ms drift while preserving AW sync + gate. */
constexpr uint64_t kIwmPeerScheduleStaleUS = 8000000ULL;

/*
 * Extract the 48-bit peer MAC from an IPv6 Neighbor Solicitation (ICMPv6 type 135)
 * targeting a link-local EUI-64 AWDL address (fe80::XXYY:ZZff:feAA:BBCC).
 */
inline bool extractIpv6NdpTargetMac(const uint8_t *ip, size_t ipLen, const uint8_t dstMac[6], uint8_t out[6])
{
    if (!ip || !dstMac || !out || ipLen < 40 + 24)
        return false;
    if (dstMac[0] != 0x33 || dstMac[1] != 0x33 || dstMac[2] != 0xff)
        return false;
    if ((ip[0] >> 4) != 6 || ip[6] != 58 || ip[7] != 255)
        return false;
    const uint8_t *icmp = ip + 40;
    if (icmp[0] != 135 || icmp[1] != 0)
        return false;
    const uint8_t *tgt = icmp + 8;
    if (tgt[0] != 0xfe || tgt[1] != 0x80 ||
        tgt[2] || tgt[3] || tgt[4] || tgt[5] || tgt[6] || tgt[7] ||
        tgt[11] != 0xff || tgt[12] != 0xfe)
        return false;
    const uint8_t mac[6] = {
        uint8_t(tgt[8] ^ 0x02), tgt[9], tgt[10], tgt[13], tgt[14], tgt[15]
    };
    if ((mac[0] & 1) || mac[3] != dstMac[3] || mac[4] != dstMac[4] || mac[5] != dstMac[5])
        return false;
    memcpy(out, mac, 6);
    return true;
}

/* Target peer MAC of a queued AWDL Ethernet frame: unicast DA or ICMPv6 NS EUI-64 target. */
inline bool extractEthTxTarget(const uint8_t *eth, size_t len, uint8_t out[6], bool *isGroup = nullptr)
{
    if (!eth || !out || len < 14 + 40 || eth[12] != 0x86 || eth[13] != 0xdd)
        return false;
    if (!(eth[0] & 1)) {
        bool nonzero = false;
        for (unsigned i = 0; i < 6; ++i)
            nonzero |= eth[i] != 0;
        if (!nonzero)
            return false;
        memcpy(out, eth, 6);
        if (isGroup)
            *isGroup = false;
        return true;
    }
    if (extractIpv6NdpTargetMac(eth + 14, len - 14, eth, out)) {
        if (isGroup)
            *isGroup = true;
        return true;
    }
    return false;
}

/* Target peer MAC of an 802.11 AWDL group data frame carrying an ICMPv6 Neighbor Solicitation. */
inline bool extractFrameNdpTargetMac(const uint8_t *frame, size_t len, uint8_t out[6])
{
    if (!frame || !out || len < 24 + 16 + 40 + 24 || frame[0] != 0x08)
        return false;
    return extractIpv6NdpTargetMac(frame + 40, len - 40, frame + 4, out);
}

struct GateCounters {
    uint32_t holds, awayTicks, dozeTicks, forced;
    uint8_t lastPresent;
};

template <unsigned N>
struct PeerSchedules {
    struct Entry {
        bool used;
        uint8_t peer[6];
        uint32_t lastUse;
        uint64_t lastRxUS;
        uint64_t lastDataRxUS;
        uint64_t lastTxAckUS;
        uint64_t lastAwSyncUS;
        uint64_t gateSinceUS;
        uint64_t gateLimitUS;
        uint8_t gateKind;
        ItlAWDL::PeerSchedule sched;
    };
    Entry entries[N];
    uint32_t clock;

    void clear()
    {
        for (unsigned i = 0; i < N; i++) {
            entries[i].used = false;
            entries[i].lastUse = 0;
            entries[i].lastRxUS = 0;
            entries[i].lastDataRxUS = 0;
            entries[i].lastTxAckUS = 0;
            entries[i].lastAwSyncUS = 0;
            entries[i].gateSinceUS = 0;
            entries[i].gateLimitUS = 0;
            entries[i].gateKind = 0;
            entries[i].sched.assumeZero = true;
            entries[i].sched.staleUS = kIwmPeerScheduleStaleUS;
            entries[i].sched.reset();
        }
        clock = 0;
    }

    int find(const uint8_t peer[6]) const
    {
        for (unsigned i = 0; i < N; i++)
            if (entries[i].used && !memcmp(entries[i].peer, peer, 6))
                return int(i);
        return -1;
    }

    Entry &forPeer(const uint8_t peer[6], uint64_t nowUS)
    {
        ++clock;
        int idx = find(peer);
        if (idx >= 0) {
            entries[idx].lastUse = clock;
            return entries[idx];
        }
        unsigned victim = 0;
        for (unsigned i = 0; i < N; i++) {
            if (!entries[i].used || !entries[i].sched.fresh(nowUS)) {
                victim = i;
                goto take;
            }
            if (entries[i].lastUse < entries[victim].lastUse)
                victim = i;
        }
    take:
        entries[victim].used = true;
        memcpy(entries[victim].peer, peer, 6);
        entries[victim].lastUse = clock;
        entries[victim].lastRxUS = 0;
        entries[victim].lastDataRxUS = 0;
        entries[victim].lastTxAckUS = 0;
        entries[victim].lastAwSyncUS = 0;
        entries[victim].gateSinceUS = 0;
        entries[victim].gateLimitUS = 0;
        entries[victim].gateKind = 0;
        entries[victim].sched.assumeZero = true;
        entries[victim].sched.staleUS = kIwmPeerScheduleStaleUS;
        entries[victim].sched.reset();
        return entries[victim];
    }

    bool noteAction(const uint8_t peer[6], const uint8_t *frame, size_t len, uint64_t nowUS, uint8_t channel)
    {
        ItlAWDL::PeerSyncInfo sync{};
        bool badSeq = false;
        if (ItlAWDL::peerSyncFromAction(frame, len, &sync, &badSeq)) {
            Entry &e = forPeer(peer, nowUS);
            e.lastRxUS = nowUS;
            e.sched.notePeerFrame(nowUS);
            e.sched.note(sync, nowUS, channel);
            return true;
        }
        const int idx = find(peer);
        if (idx >= 0) {
            entries[idx].lastRxUS = nowUS;
            if (badSeq)
                entries[idx].sched.invalidate();
            else
                entries[idx].sched.notePeerFrame(nowUS);
        }
        return false;
    }

    void noteDataFrame(const uint8_t peer[6], uint64_t nowUS)
    {
        const int idx = find(peer);
        if (idx >= 0) {
            entries[idx].lastRxUS = nowUS;
            entries[idx].lastDataRxUS = nowUS;
            entries[idx].sched.notePeerFrame(nowUS);
        }
    }

    void noteTxAck(const uint8_t peer[6], uint64_t nowUS)
    {
        if (!peer)
            return;
        const int idx = find(peer);
        if (idx >= 0)
            entries[idx].lastTxAckUS = nowUS;
    }

    const uint8_t *mostRecentPeer(uint64_t nowUS) const
    {
        const Entry *best = nullptr;
        for (unsigned i = 0; i < N; i++) {
            const Entry &e = entries[i];
            if (!e.used || !e.sched.known() || !e.sched.fresh(nowUS))
                continue;
            if (!best || e.lastRxUS > best->lastRxUS)
                best = &e;
        }
        return best ? best->peer : nullptr;
    }

    bool gateClosedFor(const uint8_t peer[6], uint64_t nowUS, GateCounters *c = nullptr, bool allowDoze = true)
    {
        if (!peer)
            return false;
        const int idx = find(peer);
        if (idx < 0)
            return false;
        Entry &e = entries[idx];
        const unsigned present = e.sched.presentEntries();
        if (c)
            c->lastPresent = uint8_t(present);
        /* Never gate on an unknown, stale, or 0-entry schedule (a peer we heard on our channel
         * whose TLV 18 lists 0 entries for our channel would otherwise stall every burst until forced). */
        if (!e.sched.known() || !e.sched.fresh(nowUS) || present == 0) {
            e.gateSinceUS = 0;
            e.gateKind = 0;
            return false;
        }
        /* Peer is actively exchanging data or HW-ACKing our frames on our channel: never stall mid-transfer. */
        if (timeWithinUS(nowUS, e.lastDataRxUS, kGateLiveDataRxUS) ||
            timeWithinUS(nowUS, e.lastTxAckUS, kGateLiveDataRxUS)) {
            e.gateSinceUS = 0;
            e.gateKind = 0;
            return false;
        }
        const bool dozing = allowDoze && present <= ItlAWDL::kPeerDozeMaxEntries &&
            (!e.lastRxUS || (nowUS >= e.lastRxUS && nowUS - e.lastRxUS > kGateAwakeUS));
        const auto gate = e.sched.sendGate(nowUS, dozing, kGateAwWindowUS);
        if (gate == ItlAWDL::PeerSchedule::SendGate::Open) {
            e.gateSinceUS = 0;
            e.gateKind = 0;
            return false;
        }
        const uint8_t kind = uint8_t(gate);
        if (!e.gateSinceUS || kind != e.gateKind) {
            if (!e.gateSinceUS && c)
                c->holds++;
            e.gateSinceUS = nowUS;
            e.gateKind = kind;
            uint64_t lim;
            if (gate == ItlAWDL::PeerSchedule::SendGate::Away) {
                if (!allowDoze && present <= ItlAWDL::kPeerDozeMaxEntries) {
                    const uint64_t until = e.sched.usUntilPresentAw(nowUS, true);
                    lim = until ? (until + ItlAWDL::kPeerResumeLateUS + 2000) : kGateTwoChanCeilingUS;
                    if (lim > kGateSparseTwoChanCeilingUS)
                        lim = kGateSparseTwoChanCeilingUS;
                } else {
                    lim = e.sched.pauseLimitUS(nowUS);
                    if (!allowDoze && lim > kGateTwoChanCeilingUS)
                        lim = kGateTwoChanCeilingUS;
                }
            } else {
                lim = e.sched.awUS() + 2000;
            }
            e.gateLimitUS = lim;
        }
        if (nowUS - e.gateSinceUS < e.gateLimitUS) {
            if (c)
                (gate == ItlAWDL::PeerSchedule::SendGate::Away ? c->awayTicks : c->dozeTicks)++;
            return true;
        }
        if (e.gateLimitUS) {
            if (c)
                c->forced++;
            e.gateLimitUS = 0;
        }
        return false;
    }

    bool anyInPresentAwStart(uint64_t nowUS, uint64_t windowUS) const
    {
        for (unsigned i = 0; i < N; i++) {
            const Entry &e = entries[i];
            if (!e.used || !e.sched.inPresentAwStart(nowUS, windowUS, true))
                continue;
            if (e.lastAwSyncUS && nowUS >= e.lastAwSyncUS && nowUS - e.lastAwSyncUS < kAwSyncPeerMinGapUS)
                continue;
            return true;
        }
        return false;
    }

    void noteSyncSent(uint64_t nowUS, uint64_t windowUS)
    {
        for (unsigned i = 0; i < N; i++) {
            Entry &e = entries[i];
            if (e.used && e.sched.inPresentAwStart(nowUS, windowUS, true))
                e.lastAwSyncUS = nowUS;
        }
    }

    uint64_t minUsUntilPresentAw(uint64_t nowUS) const
    {
        uint64_t best = 0;
        for (unsigned i = 0; i < N; i++) {
            if (!entries[i].used)
                continue;
            const uint64_t u = entries[i].sched.usUntilPresentAw(nowUS, true);
            if (u && (!best || u < best))
                best = u;
        }
        return best;
    }

    unsigned freshCount(uint64_t nowUS) const
    {
        unsigned n = 0;
        for (unsigned i = 0; i < N; i++)
            if (entries[i].used && entries[i].sched.fresh(nowUS))
                n++;
        return n;
    }
};

/*
 * v48 diagnostics: per nearby peer, whether its sync/schedule TLVs parse (and if not, why, with the
 * raw TLV 18 header), the last parsed channel sequence, and how many unicast data frames we sent it
 * were ACKed. Read-only but for onMainUS, which ChannelSearch::holdFor() goes by (v54). Never cleared while the driver
 * runs, so it outlives the listener's moves.
 */
template <unsigned N>
struct PeerDiag {
    struct Entry {
        bool used;
        uint8_t peer[6];
        uint32_t lastUse;
        uint32_t syncOk, syncRefused;
        uint8_t lastWhy;
        ItlAWDL::SyncParseDiag lastRefused;
        uint8_t channels[ItlAWDL::kPeerSeqEntries];
        uint8_t ourChannel;
        uint16_t awPeriodTU;
        uint32_t txOk, txNoAck, txOther;
        /* v54: when, how loud and where it was heard: "was that device here during the attempt?" */
        uint64_t firstUS, lastUS;
        uint64_t onMainUS;      /* last time on the listener's main channel */
        int8_t bestDbm, lastDbm;
        uint8_t lastChannel;
        uint32_t onVisitChannel;
    };
    Entry entries[N];
    uint32_t clock;

    void clear() { memset(this, 0, sizeof(*this)); }

    Entry *find(const uint8_t peer[6])
    {
        for (unsigned i = 0; i < N; i++)
            if (entries[i].used && !memcmp(entries[i].peer, peer, 6))
                return &entries[i];
        return nullptr;
    }

    Entry &forPeer(const uint8_t peer[6])
    {
        ++clock;
        if (Entry *e = find(peer)) {
            e->lastUse = clock;
            return *e;
        }
        unsigned victim = 0;
        for (unsigned i = 0; i < N; i++) {
            if (!entries[i].used) { victim = i; break; }
            if (entries[i].lastUse < entries[victim].lastUse) victim = i;
        }
        Entry &e = entries[victim];
        memset(&e, 0, sizeof(e));
        e.used = true;
        memcpy(e.peer, peer, 6);
        e.lastUse = clock;
        return e;
    }

    void noteSync(const uint8_t peer[6], bool ok, const ItlAWDL::SyncParseDiag &d,
                  const ItlAWDL::PeerSyncInfo &info, uint8_t ourChannel)
    {
        Entry &e = forPeer(peer);
        e.lastWhy = d.why;
        if (ok) {
            e.syncOk++;
            memcpy(e.channels, info.channels, sizeof(e.channels));
            e.ourChannel = ourChannel;
            e.awPeriodTU = info.awPeriodTU;
        } else {
            e.syncRefused++;
            e.lastRefused = d;
        }
    }

    /* After noteSync(), which makes the entry. */
    void noteHeard(const uint8_t peer[6], uint64_t nowUS, int dbm, uint8_t channel, bool main)
    {
        Entry *e = find(peer);
        if (!e)
            return;
        const int8_t d = int8_t(dbm < -127 ? -127 : dbm > 0 ? 0 : dbm);
        if (!e->firstUS) {
            e->firstUS = nowUS;
            e->bestDbm = d;
        }
        if (d > e->bestDbm)
            e->bestDbm = d;
        e->lastUS = nowUS;
        e->lastDbm = d;
        e->lastChannel = channel;
        if (main)
            e->onMainUS = nowUS;
        if (channel == kVisitChannel)
            e->onVisitChannel++;
    }

    /* Counts only for peers already seen in an action frame (no new entries from TX). */
    void noteTx(const uint8_t peer[6], bool ok, bool noAck)
    {
        Entry *e = find(peer);
        if (!e)
            return;
        if (ok) e->txOk++;
        else if (noAck) e->txNoAck++;
        else e->txOther++;
    }

    static unsigned presentOn(const Entry &e)
    {
        unsigned n = 0;
        for (unsigned k = 0; k < ItlAWDL::kPeerSeqEntries; k++)
            n += e.ourChannel && e.channels[k] == e.ourChannel;
        return n;
    }
};

} // namespace IwmAwdl

#endif /* IWM_AWDL_H */
