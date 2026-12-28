/*
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/*
 * Stage 3a: an AWDL listener MAC context beside the station, in the station's
 * binding (same channel), with no station, queue or TX of its own. Off unless
 * the boot-arg -iwmawdlmac is set.
 *
 * Order rules (a MAC still bound when its binding goes is a firmware assert):
 *   add:    MAC_CONTEXT ADD (id 1)   -> BINDING MODIFY macs = {station, listener}
 *   remove: BINDING MODIFY macs = {station} -> MAC_CONTEXT REMOVE (id 1)
 * Removal happens before anything else at the start of every state change, at
 * the start of a PHY update, and whenever the gate stops allowing the
 * station's channel. Adds run only on sc_nswq (serialized with
 * iwm_newstate_task); sc_awdl_lock covers chan_ctxt_task, which runs on systq.
 * Any firmware error while the listener is active, or any listener command
 * failure, latches it off until the next boot.
 *
 * Everything is published to the IORegistry root as ITLIwmAwdl* and ITLIwmFw*;
 * log lines start with "itlwm: AWDL:" or "itlwm: FW:".
 */

#include "ItlIwm.hpp"
#include "iwm_awdl.h"
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include "rs.h"
#include <AWDLDataFrame.hpp>
#include <AWDLServiceMerge.hpp>
#include <AWDLFrameParser.hpp>
#include <AWDLBlockAck.hpp>

static_assert(IwmAwdl::kRateHtMsk == RATE_MCS_HT_MSK, "HT rate bit mismatch");
static_assert(IwmAwdl::kRateVhtMsk == RATE_MCS_VHT_MSK, "VHT rate bit mismatch");
static_assert(IwmAwdl::kRateBw80 == RATE_MCS_CHAN_WIDTH_80, "BW80 rate bit mismatch");
static_assert(IwmAwdl::kRateSgiMsk == RATE_MCS_SGI_MSK, "SGI rate bit mismatch");
static_assert(IwmAwdl::kRateAntPos == RATE_MCS_ANT_POS, "ANT pos mismatch");
static_assert(IwmAwdl::kRateAntAbMsk == RATE_MCS_ANT_AB_MSK, "ANT_AB mask mismatch");
static_assert(IwmAwdl::kRateHtNssPos == RATE_HT_MCS_NSS_POS, "HT NSS pos mismatch");
static_assert(IwmAwdl::kRateVhtNssPos == RATE_VHT_MCS_NSS_POS, "VHT NSS pos mismatch");

/* Each peer's service records across its frames, one cache per sender (iwx keeps one). RX is in the gate. */
static IwmAwdl::PeerCaches<32> iwm_awdl_service_caches;
/* Per-peer AWDL schedules for -itlawdlawsync. All reads, writes and clears run inside the main command gate. */
static IwmAwdl::PeerSchedules<32> iwm_awdl_peer_schedules;
/* v48 read-only per-peer schedule/TX diagnostics (ITLIwmAwdlPeerSched); same command-gate rules. */
static IwmAwdl::PeerDiag<8> iwm_awdl_peer_diag;
/* Per-peer 802.11 unicast RX duplicate filter (inside main command gate). */
static IwmAwdl::PeerRxDupFilter<32> iwm_awdl_rx_dups;
/* v56: the Block Ack peer's frames, back in order (inside main command gate). */
static IwmAwdl::RxOrder iwm_awdl_rx_order;
/* Two-channel Action-Frame keepalive cache (inside main command gate). */
static IwmAwdl::PeerAfKeepalive<4> iwm_awdl_af_keepalive;
static uint8_t iwm_awdl_ka_buf[IwmAwdl::kAfKeepaliveMaxBytes];
/* Pending peer ADDBA requests (noted in gate, handled by iwm_awdl_ba_handle on sc_nswq). */
static ItlAWDL::PendingAddbaRequests iwm_awdl_ba_pending;
/* Two-channel awdl0 bulk detector (gates active 84/44 quota boost so en0 multipath stays unstarved). */
static IwmAwdl::AwdlBulkDetector iwm_awdl_bulk{};
/* v54: visits to channel 6 while macOS searches. Written inside the main command gate only; iwm_awdl_place() reads it. */
static IwmAwdl::ChannelSearch iwm_awdl_search{};
/* v54: when a smaller time share is due (sc_nswq only). */
static IwmAwdl::QuotaSettle iwm_awdl_settle{};

/* One AWDL data frame for awdl0, with the four zero bytes after it awdl0 expects (RX is in the gate). */
static uint8_t iwm_awdl_data_buf[2304 + 4];

/*
 * The listener's channel and active PHY width for the Airport layer's frame builders
 * (itlAWDLFixedChannel()/itlAWDLChannelClass()/itlAWDLForce20MHz() in ItlIwx.cpp read them).
 * 0 while iwm's listener isn't active.
 */
unsigned itlIwmAwdlChannel;
unsigned itlIwmAwdlWidth;

extern IOReturn itlAWDLBuildSyncProbe(IOEthernetController *, mbuf_t *, uint64_t);
extern IOReturn itlAWDLReceiveAction(IOEthernetController *, mbuf_t, size_t, uint32_t, int32_t);
extern void itlAWDLObserveData(IOEthernetController *, const uint8_t *, size_t);
extern bool itlAWDLServiceTransmit(IOEthernetController *);
extern IOReturn itlAWDLBuildTransmit(IOEthernetController *, mbuf_t *);
extern IOReturn itlAWDLBuildTransmit(IOEthernetController *, mbuf_t *, const uint8_t *, bool);
extern unsigned itlAWDLTransmitQueued(IOEthernetController *);
extern bool itlAWDLPeekTransmitHead(IOEthernetController *, uint8_t *, size_t, size_t *);

/*
 * iwm_send_cmd() returns ENOSPC when the command ring's current slot is still
 * busy with an earlier command: nothing was sent. That happens during a scan
 * or reassociation burst and is transient, so every listener command retries
 * it (IwmAwdl::kCmdTries, 2 ms apart) before returning. Task context
 * only, never inside the gate (the gate's lambdas below send no commands).
 */
#define IWM_AWDL_RETRY(expr) ({                                         \
        int _awdl_err;                                                  \
        for (int _awdl_try = 0;; _awdl_try++) {                         \
            _awdl_err = (expr);                                         \
            if (_awdl_err != ENOSPC || _awdl_try >= IwmAwdl::kCmdTries - 1 || \
                (sc->sc_flags & IWM_FLAG_SHUTDOWN))                     \
                break;                                                  \
            sc->sc_awdl_cmd_retries++;                                  \
            IOSleep(2);                                                 \
        }                                                               \
        _awdl_err; })
#define iwm_send_cmd_pdu(...)           IWM_AWDL_RETRY(this->iwm_send_cmd_pdu(__VA_ARGS__))
#define iwm_send_cmd_pdu_status(...)    IWM_AWDL_RETRY(this->iwm_send_cmd_pdu_status(__VA_ARGS__))
#define iwm_update_quotas(...)          IWM_AWDL_RETRY(this->iwm_update_quotas(__VA_ARGS__))
#define iwm_flush_tx_path(...)          IWM_AWDL_RETRY(this->iwm_flush_tx_path(__VA_ARGS__))
#define iwm_phy_ctxt_update(...)        IWM_AWDL_RETRY(this->iwm_phy_ctxt_update(__VA_ARGS__))

static uint64_t
iwm_awdl_uptime_us()
{
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}

static uint8_t
iwm_awdl_ucode_ac(int ac)
{
    /* Same mapping as mac80211.cpp's iwm_mvm_mac80211_ac_to_ucode_ac(). */
    static const uint8_t map[] = { IWM_AC_BE, IWM_AC_BK, IWM_AC_VI, IWM_AC_VO };
    return map[ac];
}

static unsigned
iwm_awdl_station_channel(struct ieee80211com *ic)
{
    struct ieee80211_node *ni = ic->ic_bss;
    if (ic->ic_state != IEEE80211_S_RUN || !ni || !ni->ni_chan || ni->ni_chan == IEEE80211_CHAN_ANYC)
        return 0;
    return ieee80211_chan2ieee(ic, ni->ni_chan);
}

static unsigned
iwm_awdl_station_width_mhz(struct ieee80211com *ic)
{
    struct ieee80211_node *ni = ic->ic_bss;
    if (ic->ic_state != IEEE80211_S_RUN || !ni)
        return 20;
    switch (ni->ni_chw) {
        case IEEE80211_CHAN_WIDTH_80:
        case IEEE80211_CHAN_WIDTH_160:
            return 80;
        case IEEE80211_CHAN_WIDTH_40:
            return 40;
        default:
            return 20;
    }
}

void ItlIwm::
iwm_awdl_attach(struct iwm_softc *sc)
{
    int dummy;
    sc->sc_awdl_enabled = PE_parse_boot_argn("-iwmawdlmac", &dummy, sizeof(dummy)) ? 1 : 0;
    /* 3c needs 3b, and both need 3a. RX hand-off to awdl0 comes with the listener. */
    sc->sc_awdl_tx_enabled = sc->sc_awdl_enabled && PE_parse_boot_argn("-iwmawdltx", &dummy, sizeof(dummy));
    sc->sc_awdl_sta_enabled = sc->sc_awdl_enabled &&
        (sc->sc_awdl_tx_enabled || PE_parse_boot_argn("-iwmawdlsta", &dummy, sizeof(dummy)));
    sc->sc_awdl_rx_forward = sc->sc_awdl_enabled;
    /* The same flag iwx parses: macOS's peer manager needs the peer's whole service set in each frame. */
    sc->sc_awdl_svcmerge = sc->sc_awdl_enabled && PE_parse_boot_argn("-itlawdlsvcmerge", &dummy, sizeof(dummy));
    /* -itlawdlawsync: wake for peers' Availability Windows on our channel, as iwx. */
    sc->sc_awdl_awsync = sc->sc_awdl_tx_enabled && PE_parse_boot_argn("-itlawdlawsync", &dummy, sizeof(dummy));
    sc->sc_awdl_gate_enabled = sc->sc_awdl_awsync && !PE_parse_boot_argn("-itlawdlcoexnogate", &dummy, sizeof(dummy));
    iwm_awdl_peer_schedules.clear();
    iwm_awdl_peer_diag.clear();
    iwm_awdl_rx_dups.clear();
    iwm_awdl_rx_order.clear();
    iwm_awdl_af_keepalive.clear();
    iwm_awdl_ba_pending.clear();
    iwm_awdl_bulk.clear();
    iwm_awdl_search.clear();
    iwm_awdl_settle.clear();
    sc->sc_awdl_ba_failed_gen = -1;
    /* Two-channel mode: the listener on PHY 1 when the station isn't on an allowed AWDL channel. */
    sc->sc_awdl_multi_enabled = sc->sc_awdl_sta_enabled &&
        PE_parse_boot_argn("-iwmawdlmulti", &dummy, sizeof(dummy));
    sc->sc_awdl_visits_enabled = sc->sc_awdl_multi_enabled &&
        !PE_parse_boot_argn("-iwmawdlnovisit", &dummy, sizeof(dummy));
    timeout_set(&sc->sc_awdl_tx_to, iwm_awdl_tx_timeout, sc);
    timeout_set(&sc->sc_awdl_order_to, iwm_awdl_order_timeout, sc);
    sc->sc_awdl_order_enabled = !PE_parse_boot_argn("-iwmawdlnoorder", &dummy, sizeof(dummy));
    sc->sc_awdl_order_wait_us = PE_parse_boot_argn("-iwmawdllongorder", &dummy, sizeof(dummy))
        ? IwmAwdl::kOrderWaitUS : IwmAwdl::kShortOrderWaitUS;
    sc->sc_awdl_bulk_quota_enabled = !PE_parse_boot_argn("-iwmawdlnobulkquota", &dummy, sizeof(dummy));
    task_set(&sc->awdl_tx_task, iwm_awdl_tx_task, sc, "awdl_tx_task");
    sc->sc_awdl_lock = IOLockAlloc();
    if (!sc->sc_awdl_lock)
        sc->sc_awdl_enabled = 0;
    task_set(&sc->awdl_task, iwm_awdl_task, sc, "awdl_task");
    if (sc->sc_awdl_enabled)
        IOLog("itlwm: AWDL: listener enabled: station/queue %d, TX %d, RX to awdl0 %d, two-channel %d\n",
              sc->sc_awdl_sta_enabled, sc->sc_awdl_tx_enabled, sc->sc_awdl_rx_forward, sc->sc_awdl_multi_enabled);
    iwm_awdl_publish(sc);
}

void ItlIwm::
iwm_awdl_detach(struct iwm_softc *sc)
{
    if (sc->sc_awdl_lock) {
        IOLockFree(sc->sc_awdl_lock);
        sc->sc_awdl_lock = NULL;
    }
}

/* MAC_CONTEXT_CMD for the listener: ADD/MODIFY fill it, REMOVE sends only id and action. */
int ItlIwm::
iwm_awdl_mac_cmd(struct iwm_softc *sc, uint32_t action)
{
    struct ieee80211com *ic = &sc->sc_ic;
    struct iwm_mac_ctx_cmd cmd;
    int i;

    memset(&cmd, 0, sizeof(cmd));
    cmd.id_and_color = htole32(IWM_FW_CMD_ID_AND_COLOR(IwmAwdl::kListenerMacId, 0));
    cmd.action = htole32(action);
    if (action != IWM_FW_CTXT_ACTION_REMOVE) {
        /* The listener's own channel decides its band, not the station's. */
        const bool is2g = sc->sc_awdl_want_ch && sc->sc_awdl_want_ch <= 14;
        cmd.mac_type = htole32(IWM_FW_MAC_TYPE_LISTENER);
        cmd.tsf_id = htole32(IWM_TSF_ID_B);
        if (sc->sc_awdl_addr_known)
            memcpy(cmd.node_addr, sc->sc_awdl_addr, sizeof(cmd.node_addr));
        else
            IwmAwdl::listenerAddress(ic->ic_myaddr, cmd.node_addr);
        memcpy(cmd.bssid_addr, IwmAwdl::kAwdlBssid, sizeof(cmd.bssid_addr));
        /* ACK rates: OFDM 6/12/24 on both bands; CCK 1/2/5.5/11 only on 2.4 GHz. */
        cmd.cck_rates = htole32(is2g ? 0x0f : 0);
        cmd.ofdm_rates = htole32(0x15);
        cmd.qos_flags = htole32(IWM_MAC_QOS_FLG_TGN);
        /* EDCA as iwm_mac_ctxt_cmd_common() fills it (Linux fills it for its LISTENER too). */
#define IWM_AWDL_EXP2(x)    ((1 << (x)) - 1)
        for (i = 0; i < EDCA_NUM_AC; i++) {
            struct ieee80211_edca_ac_params *ac = &ic->ic_edca_ac[i];
            uint8_t ucode_ac = iwm_awdl_ucode_ac(i);
            cmd.ac[ucode_ac].cw_min = htole16(IWM_AWDL_EXP2(ac->ac_ecwmin));
            cmd.ac[ucode_ac].cw_max = htole16(IWM_AWDL_EXP2(ac->ac_ecwmax));
            cmd.ac[ucode_ac].aifsn = ac->ac_aifsn;
            cmd.ac[ucode_ac].fifos_mask = (1 << iwm_ac_to_tx_fifo[i]);
            cmd.ac[ucode_ac].edca_txop = htole16(ac->ac_txoplimit * 32);
        }
#undef IWM_AWDL_EXP2
        /*
         * Same channel as the station: group frames only, no promiscuous receive
         * (it would take the station's frames). On its own channel (PHY 1) the
         * listener also needs AWDL's unicast data, so promiscuous there, as iwx.
         */
        cmd.filter_flags = htole32(IwmAwdl::listenerFilterFlags(
            sc->sc_awdl_want_multi != 0, sc->sc_awdl_ba_filter_off != 0,
            IWM_MAC_FILTER_IN_PROMISC, IWM_MAC_FILTER_IN_CONTROL_AND_MGMT, IWM_MAC_FILTER_ACCEPT_GRP));
    }
    return iwm_send_cmd_pdu(sc, IWM_MAC_CONTEXT_CMD, 0, sizeof(cmd), &cmd);
}

/* BINDING_CONTEXT_CMD MODIFY of the station's binding, with or without the listener in macs[1]. */
int ItlIwm::
iwm_awdl_binding_cmd(struct iwm_softc *sc, bool with_listener)
{
    struct ieee80211com *ic = &sc->sc_ic;
    struct iwm_node *in = (struct iwm_node *)ic->ic_bss;
    struct iwm_phy_ctxt *phyctxt = in ? in->in_phyctxt : NULL;
    struct iwm_binding_cmd cmd;
    uint32_t status;
    size_t len;
    int i, err;

    if (!phyctxt || !phyctxt->channel)
        return EINVAL;
    memset(&cmd, 0, sizeof(cmd));
    cmd.id_and_color = htole32(IWM_FW_CMD_ID_AND_COLOR(phyctxt->id, phyctxt->color));
    cmd.action = htole32(IWM_FW_CTXT_ACTION_MODIFY);
    cmd.phy = htole32(IWM_FW_CMD_ID_AND_COLOR(phyctxt->id, phyctxt->color));
    cmd.macs[0] = htole32(IWM_FW_CMD_ID_AND_COLOR(in->in_id, in->in_color));
    for (i = 1; i < IWM_MAX_MACS_IN_BINDING; i++)
        cmd.macs[i] = htole32(IWM_FW_CTXT_INVALID);
    if (with_listener)
        cmd.macs[1] = htole32(IWM_FW_CMD_ID_AND_COLOR(IwmAwdl::kListenerMacId, 0));
    /* lmac_id and length exactly as iwm_binding_cmd(). */
    if (IEEE80211_IS_CHAN_2GHZ(phyctxt->channel) ||
        !isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_CDB_SUPPORT))
        cmd.lmac_id = htole32(IWM_LMAC_24G_INDEX);
    else
        cmd.lmac_id = htole32(IWM_LMAC_5G_INDEX);
    if (isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_BINDING_CDB_SUPPORT))
        len = sizeof(cmd);
    else
        len = sizeof(struct iwm_binding_cmd_v1);
    status = 0;
    err = iwm_send_cmd_pdu_status(sc, IWM_BINDING_CONTEXT_CMD, len, &cmd, &status);
    if (err == 0 && status != 0)
        err = EIO;
    return err;
}

/* BINDING_CONTEXT_CMD ADD/REMOVE of PHY 1 with only the listener in it (two-channel mode). */
int ItlIwm::
iwm_awdl_own_binding_cmd(struct iwm_softc *sc, uint32_t action)
{
    struct iwm_phy_ctxt *phyctxt = &sc->sc_phyctxt[1];
    struct iwm_binding_cmd cmd;
    uint32_t status;
    size_t len;
    int i, err;

    if (!phyctxt->channel)
        return EINVAL;
    memset(&cmd, 0, sizeof(cmd));
    cmd.id_and_color = htole32(IWM_FW_CMD_ID_AND_COLOR(phyctxt->id, phyctxt->color));
    cmd.action = htole32(action);
    cmd.phy = htole32(IWM_FW_CMD_ID_AND_COLOR(phyctxt->id, phyctxt->color));
    for (i = 0; i < IWM_MAX_MACS_IN_BINDING; i++)
        cmd.macs[i] = htole32(IWM_FW_CTXT_INVALID);
    if (action != IWM_FW_CTXT_ACTION_REMOVE)
        cmd.macs[0] = htole32(IWM_FW_CMD_ID_AND_COLOR(IwmAwdl::kListenerMacId, 0));
    if (IEEE80211_IS_CHAN_2GHZ(phyctxt->channel) ||
        !isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_CDB_SUPPORT))
        cmd.lmac_id = htole32(IWM_LMAC_24G_INDEX);
    else
        cmd.lmac_id = htole32(IWM_LMAC_5G_INDEX);
    len = isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_BINDING_CDB_SUPPORT) ? sizeof(cmd) :
        sizeof(struct iwm_binding_cmd_v1);
    status = 0;
    err = iwm_send_cmd_pdu_status(sc, IWM_BINDING_CONTEXT_CMD, len, &cmd, &status);
    if (err == 0 && status != 0)
        err = EIO;
    return err;
}

/* Where the listener should be now (IwmAwdl::choosePlacement, and a visit on top); channel 0 = nowhere. */
void ItlIwm::
iwm_awdl_place(struct iwm_softc *sc, unsigned *channel, bool *multi)
{
    const unsigned st = iwm_awdl_station_channel(&sc->sc_ic);
    if (!st) {
        *channel = 0;
        *multi = false;
        return;
    }
    const IwmAwdl::Placement pl = IwmAwdl::choosePlacement(st,
        iwm_lar_awdl_refusal(sc, 6, NULL), iwm_lar_awdl_refusal(sc, 44, NULL),
        iwm_lar_awdl_refusal(sc, 149, NULL), iwm_lar_awdl_refusal(sc, st, NULL),
        sc->sc_awdl_multi_enabled != 0);
    sc->sc_awdl_main_ch = pl.channel;
    *channel = !pl.channel ? 0 :
        iwm_awdl_search.channelFor(iwm_awdl_uptime_us(), pl.channel, pl.multi,
                                   !iwm_lar_awdl_refusal(sc, IwmAwdl::kVisitChannel, NULL));
    *multi = pl.multi;
}

/* v54: the time share the listener starts with on a channel, so that a visit doesn't need a second TIME_QUOTA. */
static uint8_t
iwm_awdl_first_level(struct iwm_softc *sc)
{
    const uint64_t now = iwm_awdl_uptime_us();
    return IwmAwdl::quotaLevelWanted(now, false, 0, 0, 0, false, 0, sc->sc_awdl_infra_miss_us,
                                     iwm_awdl_search.searchFloor(now));
}

static void
iwm_awdl_latch(struct iwm_softc *sc, const char *reason)
{
    if (!sc->sc_awdl_latched) {
        sc->sc_awdl_latched = 1;
        sc->sc_awdl_latch_reason = reason;
        IOLog("itlwm: AWDL: listener latched off until the next boot: %s\n", reason);
    }
}

/*
 * TIME_QUOTA while the listener comes or goes: sent once more if its reply got lost, because the next
 * commands build on it. Called with sc_awdl_lock held.
 */
int ItlIwm::
iwm_awdl_quotas(struct iwm_softc *sc, struct iwm_node *in)
{
    const int gen = sc->sc_generation;
    int err = iwm_update_quotas(sc, in, 1);
    sc->sc_awdl_quota_sends++;
    if (err == EWOULDBLOCK && gen == sc->sc_generation && !(sc->sc_flags & IWM_FLAG_SHUTDOWN)) {
        sc->sc_awdl_quota_lost++;
        err = iwm_update_quotas(sc, in, 1);
        sc->sc_awdl_quota_sends++;
    }
    if (!err)
        sc->sc_awdl_quota_lost_row = 0;
    return err;
}

/*
 * Stage 3b, as Linux's snif station: queue 2 mapped to the BE FIFO first, then
 * ADD_STA sta 2 (general purpose, listener's MAC, any address, queue 2).
 * Called with sc_awdl_lock held, after the listener is bound.
 */
int ItlIwm::
iwm_awdl_sta_add(struct iwm_softc *sc)
{
    struct iwm_add_sta_cmd cmd;
    uint32_t status;
    size_t cmdsize;
    int err;

    iwm_reset_tx_ring(sc, &sc->txq[IwmAwdl::kQueue]);
    sc->sc_awdl_last_op = "queue-enable";
    /*
     * iwm_enable_txq() writes SCD registers and asserts the NIC lock, as in
     * iwm_init_hw() and the BA task. The only call here that needs it: every
     * other callee in this file sends firmware commands, which don't.
     */
    for (int attempt = 0;; attempt++) {
        if (!iwm_nic_lock(sc))
            return EBUSY;
        err = iwm_enable_txq(sc, IwmAwdl::kStaId, IwmAwdl::kQueue, iwm_ac_to_tx_fifo[EDCA_AC_BE], 0,
                             IWM_MAX_TID_COUNT, 0);
        iwm_nic_unlock(sc);
        /* The retry sleeps with the NIC lock released. */
        if (err != ENOSPC || attempt >= IwmAwdl::kCmdTries - 1)
            break;
        sc->sc_awdl_cmd_retries++;
        IOSleep(2);
    }
    if (err)
        return err;
    memset(&cmd, 0, sizeof(cmd));
    cmd.sta_id = IwmAwdl::kStaId;
    if (isset(sc->sc_ucode_api, IWM_UCODE_TLV_API_STA_TYPE))
        cmd.station_type = IWM_STA_GENERAL_PURPOSE;
    cmd.mac_id_n_color = htole32(IWM_FW_CMD_ID_AND_COLOR(IwmAwdl::kListenerMacId, 0));
    IEEE80211_ADDR_COPY(&cmd.addr, etheranyaddr);
    cmd.tfd_queue_msk = htole32(1 << IwmAwdl::kQueue);
    cmd.tid_disable_tx = htole16(0xffff);
    uint32_t sta_flags = sc->sc_awdl_width == 80 ? IWM_STA_FLG_FAT_EN_80MHZ :
        sc->sc_awdl_width == 40 ? IWM_STA_FLG_FAT_EN_40MHZ : IWM_STA_FLG_FAT_EN_20MHZ;
    sta_flags |= iwm_mimo_enabled(sc) ? IWM_STA_FLG_MIMO_EN_MIMO2 : IWM_STA_FLG_MIMO_EN_SISO;
    cmd.station_flags = htole32(sta_flags);
    cmd.station_flags_msk = htole32(IWM_STA_FLG_FAT_EN_MSK | IWM_STA_FLG_MIMO_EN_MSK);
    cmdsize = isset(sc->sc_ucode_api, IWM_UCODE_TLV_API_STA_TYPE) ? sizeof(cmd) :
        sizeof(struct iwm_add_sta_cmd_v7);
    status = IWM_ADD_STA_SUCCESS;
    sc->sc_awdl_last_op = "sta-add";
    err = iwm_send_cmd_pdu_status(sc, IWM_ADD_STA, cmdsize, &cmd, &status);
    if (!err && (status & IWM_ADD_STA_STATUS_MASK) != IWM_ADD_STA_SUCCESS)
        err = EIO;
    if (err) {
        struct iwm_scd_txq_cfg_cmd q = {};
        q.scd_queue = IwmAwdl::kQueue;
        q.enable = IWM_SCD_CFG_DISABLE_QUEUE;
        q.sta_id = IwmAwdl::kStaId;
        q.tid = IWM_MAX_TID_COUNT;
        (void)iwm_send_cmd_pdu(sc, IWM_SCD_QUEUE_CFG, 0, sizeof(q), &q);
        return err;
    }
    sc->sc_awdl_sta_active = 1;
    return 0;
}

/* Queue 2 flushed, station 2 removed, queue 2 disabled, ring reset. Before the unbind. */
void ItlIwm::
iwm_awdl_sta_remove(struct iwm_softc *sc)
{
    const int gen = sc->sc_generation;
    struct iwm_rm_sta_cmd rm;
    struct iwm_scd_txq_cfg_cmd q = {};
    int err;

    if (!sc->sc_awdl_sta_active)
        return;
    /*
     * Close TX inside the command gate BEFORE flushing or removing the station/queue:
     * the synchronous firmware commands below sleep (releasing the gate), so awdl_tx_task
     * on sc_nswq could otherwise enter the gate and ring WRPTR on a disabled queue.
     */
    auto closeTx = [](struct iwm_softc *s) {
        s->sc_awdl_sta_active = 0;
        s->sc_tx_timer[IwmAwdl::kQueue] = 0;
        s->sc_awdl_tx_peer_valid = 0;
        s->sc_awdl_tx_rate_step = 0;
        s->sc_awdl_tx_rate_win_ok = 0;
        s->sc_awdl_tx_rate_win_fail = 0;
        memset(s->sc_awdl_slot_kind, 0, sizeof(s->sc_awdl_slot_kind));
        memset(s->sc_awdl_slot_tx_us, 0, sizeof(s->sc_awdl_slot_tx_us));
        iwm_awdl_peer_schedules.clear();
        iwm_awdl_rx_dups.clear();
        iwm_awdl_rx_order.clear();
        iwm_awdl_af_keepalive.clear();
        iwm_awdl_ba_pending.clear();
    };
    if (getMainWorkLoop() && getMainWorkLoop()->inGate()) {
        closeTx(sc);
    } else if (getMainCommandGate()) {
        getMainCommandGate()->runAction(
            [](OSObject *, void *a0, void *, void *, void *) -> IOReturn {
                auto *s = static_cast<struct iwm_softc *>(a0);
                s->sc_awdl_sta_active = 0;
                s->sc_tx_timer[IwmAwdl::kQueue] = 0;
                s->sc_awdl_tx_peer_valid = 0;
                s->sc_awdl_tx_rate_step = 0;
                s->sc_awdl_tx_rate_win_ok = 0;
                s->sc_awdl_tx_rate_win_fail = 0;
                memset(s->sc_awdl_slot_kind, 0, sizeof(s->sc_awdl_slot_kind));
                memset(s->sc_awdl_slot_tx_us, 0, sizeof(s->sc_awdl_slot_tx_us));
                iwm_awdl_peer_schedules.clear();
                iwm_awdl_rx_dups.clear();
                iwm_awdl_rx_order.clear();
                iwm_awdl_af_keepalive.clear();
                iwm_awdl_ba_pending.clear();
                return kIOReturnSuccess;
            }, sc);
    } else {
        closeTx(sc);
    }
    sc->sc_awdl_last_op = "queue-flush";
    err = iwm_flush_tx_path(sc, 1 << IwmAwdl::kQueue);
    if (err && gen == sc->sc_generation)
        IOLog("itlwm: AWDL: flush of queue %d failed: %d\n", IwmAwdl::kQueue, err);
    if (gen == sc->sc_generation) {
        memset(&rm, 0, sizeof(rm));
        rm.sta_id = IwmAwdl::kStaId;
        sc->sc_awdl_last_op = "sta-remove";
        err = iwm_send_cmd_pdu(sc, IWM_REMOVE_STA, 0, sizeof(rm), &rm);
        if (err && gen == sc->sc_generation) {
            sc->sc_awdl_last_err = err;
            iwm_awdl_latch(sc, "REMOVE_STA (listener) failed");
        }
    }
    if (gen == sc->sc_generation) {
        q.scd_queue = IwmAwdl::kQueue;
        q.enable = IWM_SCD_CFG_DISABLE_QUEUE;
        q.sta_id = IwmAwdl::kStaId;
        q.tid = IWM_MAX_TID_COUNT;
        sc->sc_awdl_last_op = "queue-disable";
        (void)iwm_send_cmd_pdu(sc, IWM_SCD_QUEUE_CFG, 0, sizeof(q), &q);
    }
    iwm_reset_tx_ring(sc, &sc->txq[IwmAwdl::kQueue]);
}

/*
 * Called with sc_awdl_lock held, with sc_awdl_want_ch/want_multi set.
 * Same channel: MAC ADD -> station's binding MODIFY {station, listener}.
 * Two-channel:  PHY 1 to the channel (20 MHz) -> MAC ADD -> BINDING ADD (PHY 1)
 *               -> TIME_QUOTA {station, listener} (64-byte v2, equal shares).
 * Then station 2 and queue 2. Any failure unwinds in reverse and latches off.
 */
int ItlIwm::
iwm_awdl_mac_add(struct iwm_softc *sc)
{
    struct ieee80211com *ic = &sc->sc_ic;
    struct iwm_node *in = (struct iwm_node *)ic->ic_bss;
    const int gen = sc->sc_generation;
    const unsigned ch = sc->sc_awdl_want_ch;
    const bool multi = sc->sc_awdl_want_multi != 0;
    const unsigned width = IwmAwdl::listenerWidthMhz(multi, iwm_awdl_station_width_mhz(ic));
    int err;
    int stage = 0;  /* 1 MAC added, 2 bound, 3 quota includes it */
    const char *what = NULL;

    if (!ch || ch > IEEE80211_CHAN_MAX || !ic->ic_channels[ch].ic_freq)
        return EINVAL;
    if (multi) {
        const uint8_t chains = iwm_mimo_enabled(sc) ? 2 : 1;
        sc->sc_awdl_last_op = "phy1";
        err = iwm_phy_ctxt_update(sc, &sc->sc_phyctxt[1], &ic->ic_channels[ch], chains, chains, 0);
        if (gen != sc->sc_generation)
            goto cancelled;
        if (err) {
            sc->sc_awdl_phy_err++;
            what = "PHY 1 update failed";
            goto fail;
        }
    }
    sc->sc_awdl_last_op = "mac-add";
    err = iwm_awdl_mac_cmd(sc, IWM_FW_CTXT_ACTION_ADD);
    if (gen != sc->sc_generation)
        goto cancelled;
    if (err) {
        what = "MAC_CONTEXT ADD failed";
        goto fail;
    }
    stage = 1;
    sc->sc_awdl_last_op = "bind";
    err = multi ? iwm_awdl_own_binding_cmd(sc, IWM_FW_CTXT_ACTION_ADD) : iwm_awdl_binding_cmd(sc, true);
    if (gen != sc->sc_generation)
        goto cancelled;
    if (err) {
        what = multi ? "BINDING ADD (PHY 1) failed" : "BINDING MODIFY (add) failed";
        goto fail;
    }
    stage = 2;
    if (multi) {
        sc->sc_awdl_multi = 1;
        sc->sc_awdl_quota_boost = (int)iwm_awdl_first_level(sc);
        iwm_awdl_settle.clear();
        sc->sc_awdl_last_op = "quota";
        err = iwm_awdl_quotas(sc, in);
        if (gen != sc->sc_generation)
            goto cancelled;
        if (err) {
            sc->sc_awdl_quota_err++;
            what = "TIME_QUOTA (two bindings) failed";
            goto fail;
        }
        stage = 3;
    }
    sc->sc_awdl_width = width;
    sc->sc_awdl_tx_rate_step = 0;
    sc->sc_awdl_tx_rate_win_ok = 0;
    sc->sc_awdl_tx_rate_win_fail = 0;
    if (sc->sc_awdl_sta_enabled) {
        err = iwm_awdl_sta_add(sc);
        if (gen != sc->sc_generation)
            goto cancelled;
        if (err) {
            what = "listener station/queue add failed";
            goto fail;
        }
    }
    sc->sc_awdl_ba_peer_added = 0;
    sc->sc_awdl_ba_tids = 0;
    sc->sc_awdl_ba_tid_teardown = 0;
    sc->sc_awdl_ba_filter_off = 0;
    sc->sc_awdl_ba_last_us = 0;
    iwm_awdl_bulk.clear();
    if (getMainWorkLoop() && getMainWorkLoop()->inGate()) {
        iwm_awdl_peer_schedules.clear();
        iwm_awdl_rx_dups.clear();
        iwm_awdl_rx_order.clear();
        iwm_awdl_af_keepalive.clear();
        iwm_awdl_ba_pending.clear();
        iwm_awdl_search.arrived(iwm_awdl_uptime_us());
    } else if (getMainCommandGate()) {
        getMainCommandGate()->runAction(
            [](OSObject *, void *, void *, void *, void *) -> IOReturn {
                iwm_awdl_peer_schedules.clear();
                iwm_awdl_rx_dups.clear();
                iwm_awdl_rx_order.clear();
                iwm_awdl_af_keepalive.clear();
                iwm_awdl_ba_pending.clear();
                iwm_awdl_search.arrived(iwm_awdl_uptime_us());
                return kIOReturnSuccess;
            });
    }
    sc->sc_awdl_last_op = NULL;
    sc->sc_awdl_last_err = 0;
    sc->sc_awdl_active = 1;
    sc->sc_awdl_generation = gen;
    sc->sc_awdl_channel = ch;
    sc->sc_awdl_width = width;
    sc->sc_awdl_adds++;
    itlIwmAwdlChannel = ch;
    itlIwmAwdlWidth = width;
    IOLog("itlwm: AWDL: listener added on channel %u/%u MHz (%s, station %d)\n", ch, width,
          multi ? "own PHY and binding, quota split" : "station's binding", sc->sc_awdl_sta_active);
    if (sc->sc_awdl_tx_enabled && sc->sc_awdl_sta_active)
        timeout_add_msec(&sc->sc_awdl_tx_to, IwmAwdl::kIdleTickMs);
    return 0;

fail:
    sc->sc_awdl_last_err = err;
    IOLog("itlwm: AWDL: %s: %d; unwinding\n", what, err);
    if (stage >= 3 || (stage >= 2 && multi)) {
        sc->sc_awdl_multi = 0;
        sc->sc_awdl_quota_boost = 0;
        sc->sc_awdl_last_peer_rx_us = 0;
        iwm_awdl_bulk.clear();
        sc->sc_awdl_last_op = "quota";
        (void)iwm_awdl_quotas(sc, in);
    }
    if (stage >= 2) {
        sc->sc_awdl_last_op = "unbind";
        if (multi)
            (void)iwm_awdl_own_binding_cmd(sc, IWM_FW_CTXT_ACTION_REMOVE);
        else
            (void)iwm_awdl_binding_cmd(sc, false);
    }
    if (stage >= 1) {
        sc->sc_awdl_last_op = "mac-remove";
        (void)iwm_awdl_mac_cmd(sc, IWM_FW_CTXT_ACTION_REMOVE);
    }
    sc->sc_awdl_multi = 0;
    sc->sc_awdl_quota_boost = 0;
    sc->sc_awdl_width = 0;
    sc->sc_awdl_last_op = NULL;
    /* If nothing was committed to firmware yet and the host ring was merely busy, retry instead of latching off. */
    if (stage == 0 && IwmAwdl::isTransientCmdErr(err, ENOSPC, EBUSY, ECANCELED, ENXIO))
        return err;
    iwm_awdl_latch(sc, what);
    return err;
cancelled:
    sc->sc_awdl_multi = 0;
    sc->sc_awdl_quota_boost = 0;
    sc->sc_awdl_width = 0;
    sc->sc_awdl_last_op = NULL;
    return ECANCELED;
}

/* Removes the listener if it is in the firmware. Takes sc_awdl_lock. */
void ItlIwm::
iwm_awdl_mac_remove(struct iwm_softc *sc, const char *why)
{
    int err;

    if (!sc->sc_awdl_lock)
        return;
    IOLockLock(sc->sc_awdl_lock);
    if (!sc->sc_awdl_active) {
        IOLockUnlock(sc->sc_awdl_lock);
        return;
    }
    if (sc->sc_awdl_generation != sc->sc_generation) {
        /* The firmware restarted: nothing of the listener is left in it. */
        timeout_del(&sc->sc_awdl_tx_to);
        sc->sc_awdl_width = 0;
        itlIwmAwdlChannel = 0;
        itlIwmAwdlWidth = 0;
        if (getMainWorkLoop() && getMainWorkLoop()->inGate()) {
            sc->sc_awdl_sta_active = 0;
            iwm_awdl_peer_schedules.clear();
            iwm_awdl_rx_dups.clear();
            iwm_awdl_rx_order.clear();
            iwm_awdl_af_keepalive.clear();
            iwm_awdl_ba_pending.clear();
        } else if (getMainCommandGate()) {
            getMainCommandGate()->runAction(
                [](OSObject *, void *a0, void *, void *, void *) -> IOReturn {
                    static_cast<struct iwm_softc *>(a0)->sc_awdl_sta_active = 0;
                    iwm_awdl_peer_schedules.clear();
                    iwm_awdl_rx_dups.clear();
                    iwm_awdl_rx_order.clear();
                    iwm_awdl_af_keepalive.clear();
                    iwm_awdl_ba_pending.clear();
                    return kIOReturnSuccess;
                }, sc);
        } else {
            sc->sc_awdl_sta_active = 0;
        }
        sc->sc_awdl_multi = 0;
        sc->sc_awdl_quota_boost = 0;
        sc->sc_awdl_last_peer_rx_us = 0;
        iwm_awdl_bulk.clear();
        sc->sc_awdl_ba_peer_added = 0;
        sc->sc_awdl_ba_tids = 0;
        sc->sc_awdl_ba_tid_teardown = 0;
        sc->sc_awdl_ba_filter_off = 0;
        sc->sc_awdl_ba_last_us = 0;
        sc->sc_awdl_active = 0;
        iwm_awdl_bulk.clear();
        IOLockUnlock(sc->sc_awdl_lock);
        iwm_awdl_publish(sc);
        return;
    }
    const int gen = sc->sc_generation;
    timeout_del(&sc->sc_awdl_tx_to);
    sc->sc_awdl_width = 0;
    itlIwmAwdlChannel = 0;
    itlIwmAwdlWidth = 0;
    /* Retire any Stage 4 RX BA peer station before removing listener station/binding. */
    iwm_awdl_ba_remove_peer(sc, false);
    /* Queue 2 and station 2 go first: nothing may still reference the listener when it's unbound. */
    iwm_awdl_sta_remove(sc);
    if (sc->sc_awdl_multi) {
        /* The quota stops naming PHY 1's binding before that binding goes. */
        sc->sc_awdl_multi = 0;
        sc->sc_awdl_quota_boost = 0;
        sc->sc_awdl_last_peer_rx_us = 0;
        iwm_awdl_bulk.clear();
        if (gen == sc->sc_generation) {
            sc->sc_awdl_last_op = "quota";
            err = iwm_awdl_quotas(sc, (struct iwm_node *)sc->sc_ic.ic_bss);
            if (err && gen == sc->sc_generation) {
                sc->sc_awdl_quota_err++;
                sc->sc_awdl_last_err = err;
                iwm_awdl_latch(sc, "TIME_QUOTA (station only) failed");
            }
        }
        if (gen == sc->sc_generation) {
            sc->sc_awdl_last_op = "unbind";
            err = iwm_awdl_own_binding_cmd(sc, IWM_FW_CTXT_ACTION_REMOVE);
            if (err && gen == sc->sc_generation) {
                sc->sc_awdl_last_err = err;
                iwm_awdl_latch(sc, "BINDING REMOVE (PHY 1) failed");
            }
        }
    } else {
        sc->sc_awdl_last_op = "unbind";
        err = iwm_awdl_binding_cmd(sc, false);
        if (err && gen == sc->sc_generation) {
            sc->sc_awdl_last_err = err;
            IOLog("itlwm: AWDL: BINDING MODIFY (remove listener) failed: %d\n", err);
            iwm_awdl_latch(sc, "BINDING MODIFY (remove) failed");
        }
    }
    if (gen == sc->sc_generation) {
        /* Removed even after a failed unbind: a MAC left behind would outlive the station. */
        sc->sc_awdl_last_op = "mac-remove";
        err = iwm_awdl_mac_cmd(sc, IWM_FW_CTXT_ACTION_REMOVE);
        if (err && gen == sc->sc_generation) {
            sc->sc_awdl_last_err = err;
            IOLog("itlwm: AWDL: MAC_CONTEXT REMOVE (listener) failed: %d\n", err);
            iwm_awdl_latch(sc, "MAC_CONTEXT REMOVE failed");
        }
    }
    sc->sc_awdl_last_op = NULL;
    sc->sc_awdl_active = 0;
    sc->sc_awdl_removes++;
    IOLog("itlwm: AWDL: listener MAC removed (%s)\n", why);
    IOLockUnlock(sc->sc_awdl_lock);
    iwm_awdl_publish(sc);
}

/* Adds or removes the listener as the current state wants. On sc_nswq or in newstate_task only. */
void ItlIwm::
iwm_awdl_mac_update(struct iwm_softc *sc, const char *why)
{
    struct ieee80211com *ic = &sc->sc_ic;
    const unsigned ch = iwm_awdl_station_channel(ic);
    IwmAwdl::MacInput in = {};

    in.enabled = sc->sc_awdl_enabled != 0;
    in.latched = sc->sc_awdl_latched != 0;
    in.held = sc->sc_awdl_held != 0;
    in.shutdown = (sc->sc_flags & IWM_FLAG_SHUTDOWN) != 0;
    in.run = ch != 0;
    in.binding = (sc->sc_flags & IWM_FLAG_BINDING_ACTIVE) != 0;
    unsigned want = 0;
    bool wantMulti = false;
    if (ch)
        iwm_awdl_place(sc, &want, &wantMulti);
    /* No channel the gate allows (and, without -iwmawdlmulti, not the station's): the gate bit. */
    in.gateRefusal = (ch && !want) ? 1 : 0;
    const uint32_t skip = IwmAwdl::macSkip(in);
    sc->sc_awdl_skip = skip;

    if (skip || (sc->sc_awdl_active &&
                 (sc->sc_awdl_channel != want || (sc->sc_awdl_multi != 0) != wantMulti))) {
        iwm_awdl_mac_remove(sc, why);
    }
    if (!skip && !sc->sc_awdl_latched && !sc->sc_awdl_active && sc->sc_awdl_lock) {
        IOLockLock(sc->sc_awdl_lock);
        if (!sc->sc_awdl_active && !sc->sc_awdl_held && !sc->sc_awdl_latched &&
            !(sc->sc_flags & IWM_FLAG_SHUTDOWN)) {
            sc->sc_awdl_want_ch = want;
            sc->sc_awdl_want_multi = wantMulti;
            const int err = iwm_awdl_mac_add(sc);
            /* v54: nothing else would try again soon, and a visit must not leave the listener out. */
            if (err && !sc->sc_awdl_active && !sc->sc_awdl_held && !sc->sc_awdl_latched &&
                !(sc->sc_flags & IWM_FLAG_SHUTDOWN) &&
                IwmAwdl::isTransientCmdErr(err, ENOSPC, EBUSY, ECANCELED, ENXIO)) {
                sc->sc_awdl_add_retries++;
                timeout_add_msec(&sc->sc_awdl_tx_to, IwmAwdl::kAddRetryMs);
            }
        }
        IOLockUnlock(sc->sc_awdl_lock);
    }
    iwm_awdl_publish(sc);
}

/* Around chan_ctxt_task's PHY update (systq): the listener out first, back after. */
void ItlIwm::
iwm_awdl_hold(struct iwm_softc *sc, bool on, const char *why)
{
    if (!sc->sc_awdl_enabled)
        return;
    if (on) {
        if (getMainWorkLoop() && getMainWorkLoop()->inGate()) {
            sc->sc_awdl_held = 1;
        } else if (getMainCommandGate()) {
            getMainCommandGate()->runAction(
                [](OSObject *, void *a0, void *, void *, void *) -> IOReturn {
                    static_cast<struct iwm_softc *>(a0)->sc_awdl_held = 1;
                    return kIOReturnSuccess;
                }, sc);
        } else {
            sc->sc_awdl_held = 1;
        }
        iwm_awdl_mac_remove(sc, why);
    } else {
        sc->sc_awdl_held = 0;
        iwm_add_task(sc, sc->sc_nswq, &sc->awdl_task);
    }
}

void ItlIwm::
iwm_awdl_task(void *arg)
{
    struct iwm_softc *sc = (struct iwm_softc *)arg;
    ItlIwm *that = container_of(sc, ItlIwm, com);
    int s = splnet();

    if (!(sc->sc_flags & IWM_FLAG_SHUTDOWN))
        that->iwm_awdl_mac_update(sc, "re-evaluated");
    splx(s);
}

/* Read-only: counts Apple AWDL action frames delivered to the host, listener or not. */
/* Count en0 station data frames whose far end is a LAN peer (AirDrop multipath), for the en0-bulk tier. */
void ItlIwm::
iwm_awdl_note_en0(struct iwm_softc *sc, mbuf_t m, bool rx, bool ccmpHdr)
{
    if (!sc->sc_awdl_active || !sc->sc_awdl_multi || !m)
        return;
    uint8_t peek[IwmAwdl::kEn0LanPeekLen];
    const size_t pkt = mbuf_pkthdr_len(m);
    const size_t n = pkt < sizeof(peek) ? pkt : sizeof(peek);
    if (n < 24 || mbuf_copydata(m, 0, n, peek) != 0)
        return;
    if (IwmAwdl::en0LanPeerFrame(peek, n, rx, ccmpHdr))
        sc->sc_awdl_en0_lan++;
}

/* One AWDL data frame to awdl0, with the four zero bytes it expects after it. In the gate. */
void ItlIwm::
iwm_awdl_deliver_data(struct iwm_softc *sc, const uint8_t *frame, size_t flen)
{
    if (flen + 4 > sizeof(iwm_awdl_data_buf))
        return;
    memcpy(iwm_awdl_data_buf, frame, flen);
    memset(iwm_awdl_data_buf + flen, 0, 4);
    itlAWDLObserveData(getController(), iwm_awdl_data_buf, flen + 4);
    sc->sc_awdl_data_rx++;
}

/* Frames waited long enough for a missing one. Timers run in the gate, as RX does. */
void ItlIwm::
iwm_awdl_order_timeout(void *arg)
{
    struct iwm_softc *sc = (struct iwm_softc *)arg;
    ItlIwm *that = container_of(sc, ItlIwm, com);
    if ((sc->sc_flags & IWM_FLAG_SHUTDOWN) || !sc->sc_awdl_active) {
        iwm_awdl_rx_order.clear();
        return;
    }
    const uint64_t left = iwm_awdl_rx_order.expire(iwm_awdl_uptime_us(), [that, sc](const uint8_t *f, size_t n) {
        that->iwm_awdl_deliver_data(sc, f, n);
    }, sc->sc_awdl_order_wait_us);
    if (left)
        timeout_add_msec(&sc->sc_awdl_order_to, int((left + 999) / 1000));
}

void ItlIwm::
iwm_awdl_note_bar(struct iwm_softc *sc, const uint8_t *frame, size_t flen, unsigned channel)
{
    uint8_t tid;
    uint16_t ssn;
    if (!sc->sc_awdl_order_enabled || !sc->sc_awdl_active || channel != sc->sc_awdl_channel ||
        !sc->sc_awdl_addr_known || !sc->sc_awdl_ba_peer_added ||
        !IwmAwdl::parseBar(frame, flen, sc->sc_awdl_addr, sc->sc_awdl_ba_peer, sc->sc_awdl_ba_tids, tid, ssn))
        return;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    iwm_awdl_rx_order.bar(tid, sc->sc_awdl_ba_tid_session[tid], ssn, iwm_awdl_uptime_us(),
                          [this, sc](const uint8_t *f, size_t n) { iwm_awdl_deliver_data(sc, f, n); });
}

void ItlIwm::
iwm_awdl_note_rx(struct iwm_softc *sc, mbuf_t m, int chanidx, int rssi, uint32_t rate_n_flags)
{
    const uint8_t *frame = mtod(m, const uint8_t *);
    const size_t flen = mbuf_len(m);
    /*
     * AWDL data (to the AWDL BSSID) heard by the active listener on its
     * channel: to awdl0 as iwx hands it, with four zero bytes after the frame.
     */
    if (flen >= 24 && (frame[0] == 0x08 || frame[0] == 0x88)) {
        ItlAWDL::DataFrameView view;
        if (sc->sc_awdl_active && sc->sc_awdl_addr_known && (unsigned)chanidx != sc->sc_awdl_channel &&
            !memcmp(frame + 4, sc->sc_awdl_addr, IEEE80211_ADDR_LEN) &&
            !memcmp(frame + 16, IwmAwdl::kAwdlBssid, IEEE80211_ADDR_LEN))
            sc->sc_awdl_rx_off_channel++;
        if (sc->sc_awdl_rx_forward && sc->sc_awdl_active && (unsigned)chanidx == sc->sc_awdl_channel &&
            !mbuf_next(m) && flen + 4 <= sizeof(iwm_awdl_data_buf)) {
            const auto res = ItlAWDL::parseDataFrame(frame, flen, false, &view);
            if (res == ItlAWDL::ParseResult::Valid) {
                const uint64_t now = iwm_awdl_uptime_us();
                const uint64_t prevDataUS = sc->sc_awdl_last_data_us;
                if (frame[4] & 1) {
                    sc->sc_awdl_d_rx_group++;
                } else if (sc->sc_awdl_addr_known && !memcmp(frame + 4, sc->sc_awdl_addr, IEEE80211_ADDR_LEN)) {
                    sc->sc_awdl_d_rx_uc_us++;
                    if (frame[1] & IEEE80211_FC1_RETRY)
                        sc->sc_awdl_d_rx_retry++;
                    const uint16_t seqCtrl = uint16_t(frame[22] | (uint16_t(frame[23]) << 8));
                    const uint8_t tid = (frame[0] == 0x88 && flen >= 26) ? uint8_t(frame[24] & 7u) : 8u;
                    if (iwm_awdl_rx_dups.isDuplicateAndNote(frame + 10, tid, seqCtrl,
                                                              (frame[1] & IEEE80211_FC1_RETRY) != 0, now)) {
                        sc->sc_awdl_d_rx_dup++;
                        return;
                    }
                    if (sc->sc_awdl_ba_peer_added && !memcmp(frame + 10, sc->sc_awdl_ba_peer, IEEE80211_ADDR_LEN))
                        sc->sc_awdl_ba_last_us = now;
                    sc->sc_awdl_last_uc_us = now;
                    sc->sc_awdl_contact_us = now;
                    iwm_awdl_search.dataFrom(now, sc->sc_awdl_channel, frame + 10);
                    if (!(frame[10] & 1) && !(sc->sc_awdl_addr_known && !memcmp(frame + 10, sc->sc_awdl_addr, IEEE80211_ADDR_LEN)))
                        iwm_awdl_af_keepalive.noteData(frame + 10, now);
                } else {
                    sc->sc_awdl_d_rx_uc_other++;
                }
                const auto rbucket = IwmAwdl::classifyRxRate(
                    (rate_n_flags & RATE_MCS_HT_MSK) != 0,
                    (rate_n_flags & RATE_MCS_VHT_MSK) != 0,
                    (rate_n_flags & RATE_MCS_CHAN_WIDTH_MSK) >> RATE_MCS_CHAN_WIDTH_POS);
                sc->sc_awdl_rx_rate[rbucket]++;
                sc->sc_awdl_d_last_rx_us = now;
                sc->sc_awdl_last_data_us = now;
                if (sc->sc_awdl_awsync && !(frame[10] & 1) &&
                    !(sc->sc_awdl_addr_known && !memcmp(frame + 10, sc->sc_awdl_addr, IEEE80211_ADDR_LEN)))
                    iwm_awdl_peer_schedules.noteDataFrame(frame + 10, now);
                const auto deliver = [this, sc](const uint8_t *f, size_t n) { iwm_awdl_deliver_data(sc, f, n); };
                const uint8_t otid = (frame[0] == 0x88 && flen >= 26) ? uint8_t(frame[24] & 0x0f) : 0xff;
                const uint16_t oseq = uint16_t((frame[22] | (frame[23] << 8)) >> 4);
                const bool ordered = sc->sc_awdl_order_enabled && otid < 8 && !(frame[4] & 1) && !(frame[22] & 0x0f) &&
                    sc->sc_awdl_addr_known && !memcmp(frame + 4, sc->sc_awdl_addr, IEEE80211_ADDR_LEN);
                if (ordered && sc->sc_awdl_ba_peer_added && !memcmp(frame + 10, sc->sc_awdl_ba_peer, IEEE80211_ADDR_LEN)) {
                    if (sc->sc_awdl_ba_tids & (1u << otid)) {
                        __atomic_thread_fence(__ATOMIC_ACQUIRE);
                        iwm_awdl_rx_order.frame(frame + 10, otid, sc->sc_awdl_ba_tid_session[otid],
                                                sc->sc_awdl_ba_tid_ssn[otid], sc->sc_awdl_ba_tid_window[otid], oseq,
                                                frame, flen, now, deliver);
                    } else {
                        iwm_awdl_rx_order.end(otid, now, deliver);
                        iwm_awdl_rx_order.noteBefore(frame + 10, otid, oseq);
                        deliver(frame, flen);
                    }
                    if (iwm_awdl_rx_order.used && !timeout_pending(&sc->sc_awdl_order_to))
                        timeout_add_msec(&sc->sc_awdl_order_to, int(sc->sc_awdl_order_wait_us / 1000));
                } else {
                    if (ordered)
                        iwm_awdl_rx_order.noteBefore(frame + 10, otid, oseq);
                    deliver(frame, flen);
                }
                /* Wake the TX pump immediately when transitioning out of idle or when quota boost / replies need action. */
                if (!(sc->sc_flags & IWM_FLAG_SHUTDOWN) && sc->sc_awdl_tx_enabled && sc->sc_awdl_sta_active &&
                    !sc->sc_awdl_held && !sc->sc_awdl_latched &&
                    (!prevDataUS || (now >= prevDataUS && now - prevDataUS >= 50000ULL) ||
                     (sc->sc_awdl_multi && sc->sc_awdl_quota_boost < (int)IwmAwdl::kQuotaLevelActive) ||
                     itlAWDLTransmitQueued(getController()) != 0)) {
                    iwm_add_task(sc, sc->sc_nswq, &sc->awdl_tx_task);
                }
            } else if (res != ItlAWDL::ParseResult::NotAWDL) {
                sc->sc_awdl_data_rx_bad++;
            }
        }
        return;
    }
    if (flen == IwmAwdl::kBarLength && frame[0] == 0x84) {
        iwm_awdl_note_bar(sc, frame, flen, (unsigned)chanidx);
        return;
    }
    /*
     * Stage 4 Block Ack management frames addressed to our AWDL MAC:
     * - DELBA from the RX BA peer tears down that TID in firmware.
     * - Immediate ADDBA Requests are accepted on kPeerStaId (3) unless BA setup
     *   failed in this generation, in which case we fall back to Status = 37 Decline.
     */
    if (flen >= 28 && frame[0] == 0xd0 && frame[24] == 3 && (frame[25] == 0 || frame[25] == 2) &&
        sc->sc_awdl_active && (unsigned)chanidx == sc->sc_awdl_channel &&
        sc->sc_awdl_addr_known && !memcmp(frame + 4, sc->sc_awdl_addr, IEEE80211_ADDR_LEN)) {
        if (frame[25] == 2) {
            bool peerWasSender = false;
            uint8_t tid = 0;
            if (ItlAWDL::parseDelba(frame, flen, sc->sc_awdl_addr, &peerWasSender, &tid) &&
                peerWasSender && tid < 8 && sc->sc_awdl_ba_peer_added &&
                !memcmp(frame + 10, sc->sc_awdl_ba_peer, IEEE80211_ADDR_LEN)) {
                sc->sc_awdl_ba_delbas++;
                sc->sc_awdl_ba_tid_teardown |= uint8_t(1u << tid);
                if (!(sc->sc_flags & IWM_FLAG_SHUTDOWN) && sc->sc_awdl_sta_active && sc->sc_awdl_tx_enabled &&
                    !sc->sc_awdl_held && !sc->sc_awdl_latched)
                    iwm_add_task(sc, sc->sc_nswq, &sc->awdl_tx_task);
            }
            return;
        }
        sc->sc_awdl_d_rx_addba++;
        ItlAWDL::AddbaRequest req{};
        if (sc->sc_awdl_ba_failed_gen != sc->sc_generation &&
            ItlAWDL::parseAddbaRequest(frame, flen, sc->sc_awdl_addr, &req) &&
            iwm_awdl_ba_pending.note(req)) {
            if (!(sc->sc_flags & IWM_FLAG_SHUTDOWN) && sc->sc_awdl_sta_active && sc->sc_awdl_tx_enabled &&
                !sc->sc_awdl_held && !sc->sc_awdl_latched)
                iwm_add_task(sc, sc->sc_nswq, &sc->awdl_tx_task);
            return;
        }
        uint8_t resp[IwmAwdl::kAddbaFrameLen];
        if (IwmAwdl::buildAddbaDecline(frame, flen, sc->sc_awdl_addr, resp) &&
            iwm_awdl_send_mgmt(sc, resp, sizeof(resp)) == 0) {
            sc->sc_awdl_d_tx_addba_decl++;
        }
        return;
    }
    if (!IwmAwdl::isAppleAwdlAction(frame, flen))
        return;
    sc->sc_awdl_rx_frames++;
    {
        /* Diagnostics only: what the peers' action frames carry. */
        IwmAwdl::ActionInfo ai;
        if (sc->sc_awdl_addr_known && !memcmp(frame + 10, sc->sc_awdl_addr, IEEE80211_ADDR_LEN)) {
            sc->sc_awdl_p_own++;
        } else if (!IwmAwdl::actionInfo(frame, flen, &ai)) {
            sc->sc_awdl_p_bad++;
        } else {
            ai.subtype == 0 ? sc->sc_awdl_p_psf++ : ai.subtype == 3 ? sc->sc_awdl_p_mif++ : sc->sc_awdl_p_other++;
            sc->sc_awdl_p_version = ai.version;
            if (ai.tlv6) sc->sc_awdl_p_tlv6++;
            if (ai.tlv2) sc->sc_awdl_p_tlv2++;
            const uint16_t tag = uint16_t(frame[14] << 8 | frame[15]);
            unsigned i;
            for (i = 0; i < sc->sc_awdl_p_npeers && sc->sc_awdl_p_peers[i] != tag; i++)
                ;
            if (i == sc->sc_awdl_p_npeers && i < nitems(sc->sc_awdl_p_peers))
                sc->sc_awdl_p_peers[sc->sc_awdl_p_npeers++] = tag;
            if (i < nitems(sc->sc_awdl_p_peers)) {
                sc->sc_awdl_p_peer_frames[i]++;
                if (ai.tlv2) sc->sc_awdl_p_peer_tlv2[i]++;
                ItlAWDL::ActionFrame probe;
                const size_t probeLen = ItlAWDL::trimZeroPadding(frame, flen);
                if (ItlAWDL::parseAction(frame, probeLen, &probe) != ItlAWDL::ParseResult::Valid)
                    sc->sc_awdl_p_peer_rej[i]++;
            }
        }
    }
    sc->sc_awdl_rx_last_channel = (unsigned)chanidx;
    sc->sc_awdl_rx_last_rssi = rssi;
    /*
     * 3d: hand it to awdl0 as iwx does, as a one-segment copy with four zero
     * bytes after the frame (the monitor-mode layout awdl0 expects). Only while
     * the listener is active on this channel; awdl0 refuses it when it isn't up.
     */
    const size_t rawLen = mbuf_len(m);
    const size_t len = !mbuf_next(m) ? ItlAWDL::trimZeroPadding(frame, rawLen) : rawLen;
    if (len != rawLen)
        sc->sc_awdl_zero_pad_trimmed++;
    if (sc->sc_awdl_rx_forward && sc->sc_awdl_active && (unsigned)chanidx == sc->sc_awdl_channel &&
        !mbuf_next(m)) {
        const bool fromOwn = sc->sc_awdl_addr_known && !memcmp(frame + 10, sc->sc_awdl_addr, IEEE80211_ADDR_LEN);
        bool handed = false;
        /*
         * awdl0 runs every frame through ItlAWDL::parseAction() and refuses what it
         * doesn't take (version 0x10, PSF/MIF, no DS/protected/order bits, no
         * fragments, well-formed TLVs). Checked here first: counted by reason and not
         * forwarded, so the service caches only see frames macOS will accept.
         */
        ItlAWDL::ActionFrame decoded;
        const ItlAWDL::ParseResult pr = ItlAWDL::parseAction(frame, len, &decoded);
        if (pr != ItlAWDL::ParseResult::Valid) {
            pr == ItlAWDL::ParseResult::NotAWDL ? sc->sc_awdl_rej_notawdl++ :
                pr == ItlAWDL::ParseResult::Unsupported ? sc->sc_awdl_rej_unsupported++ : sc->sc_awdl_rej_malformed++;
            sc->sc_awdl_rej_version = len > 29 ? frame[29] : 0;
            sc->sc_awdl_rej_subtype = len > 30 ? frame[30] : 0;
            sc->sc_awdl_rej_flags = frame[1];
            sc->sc_awdl_rej_len = (uint16_t)(len > 0xffffu ? 0xffffu : len);
            uint32_t tail = 0;
            for (size_t ti = len > 4 ? len - 4 : 0; ti < len; ti++)
                tail = (tail << 8) | frame[ti];
            sc->sc_awdl_rej_tail = tail;
            goto counted;
        }
        const uint64_t rxNow = iwm_awdl_uptime_us();
        if (!fromOwn && !(frame[10] & 1)) {
            sc->sc_awdl_last_peer_rx_us = rxNow;
            if (sc->sc_awdl_multi && sc->sc_awdl_quota_boost == (int)IwmAwdl::kQuotaLevelIdle &&
                !(sc->sc_flags & IWM_FLAG_SHUTDOWN) && sc->sc_awdl_tx_enabled && sc->sc_awdl_sta_active &&
                !sc->sc_awdl_held && !sc->sc_awdl_latched)
                iwm_add_task(sc, sc->sc_nswq, &sc->awdl_tx_task);
        }
        if (!fromOwn && !(frame[10] & 1)) {
            ItlAWDL::SyncParseDiag pd{};
            ItlAWDL::PeerSyncInfo pi{};
            const bool pok = ItlAWDL::peerSyncFromAction(frame, len, &pi, nullptr, &pd);
            const int dbm = rssi + IWM_MIN_DBM;
            iwm_awdl_peer_diag.noteSync(frame + 10, pok, pd, pi, uint8_t(sc->sc_awdl_channel));
            iwm_awdl_peer_diag.noteHeard(frame + 10, rxNow, dbm, uint8_t(sc->sc_awdl_channel),
                                         sc->sc_awdl_channel == sc->sc_awdl_main_ch);
            iwm_awdl_search.heard(rxNow, sc->sc_awdl_channel, frame + 10, dbm, pok,
                                  pok && IwmAwdl::scheduleHas(pi.channels, sizeof(pi.channels),
                                                              sc->sc_awdl_main_ch));
        }
        if (sc->sc_awdl_awsync && !fromOwn && !(frame[10] & 1)) {
            if (iwm_awdl_peer_schedules.noteAction(frame + 10, frame, len, rxNow,
                                                   uint8_t(sc->sc_awdl_channel)))
                sc->sc_awdl_awsync_heard++;
        }
        if (sc->sc_awdl_svcmerge && !fromOwn) {
            /* As iwx: note this frame's records, then hand up a copy with the peer's missing ones added. */
            ItlAWDL::PeerServiceCache &cache = iwm_awdl_service_caches.forPeer(frame + 10);
            const bool hadCache = cache.valid;
            const uint16_t prevSui = cache.sui;
            const unsigned prevRecords = cache.records;
            cache.note(frame + 10, frame, len);
            /* Boost two-channel quota to active tier when a peer publishes new/changed services. */
            if (sc->sc_awdl_multi && cache.valid && cache.records > 0 &&
                (!hadCache || cache.sui != prevSui || cache.records != prevRecords)) {
                sc->sc_awdl_last_peer_svc_us = rxNow;
                if (sc->sc_awdl_quota_boost < (int)IwmAwdl::kQuotaLevelSetup &&
                    !(sc->sc_flags & IWM_FLAG_SHUTDOWN) && sc->sc_awdl_tx_enabled && sc->sc_awdl_sta_active &&
                    !sc->sc_awdl_held && !sc->sc_awdl_latched)
                    iwm_add_task(sc, sc->sc_nswq, &sc->awdl_tx_task);
            }
            mbuf_t merged = NULL;
            if (!mbuf_getpacket(MBUF_DONTWAIT, &merged) && merged && mbuf_maxlen(merged) > len + 4) {
                unsigned added = 0;
                const size_t room = MIN((size_t)mbuf_maxlen(merged) - 4, ItlAWDL::kServiceMergeFrameMax);
                const size_t n = cache.merge(frame + 10, frame, len, (uint8_t *)mbuf_data(merged), room, &added);
                if (n) {
                    memset((uint8_t *)mbuf_data(merged) + n, 0, 4);
                    mbuf_setlen(merged, n + 4);
                    mbuf_pkthdr_setlen(merged, n + 4);
                    const int32_t reportRssi = IwmAwdl::reportedActionRssiDbm((unsigned)chanidx, rssi + IWM_MIN_DBM);
                    const IOReturn sent = itlAWDLReceiveAction(getController(), merged, n, (uint32_t)chanidx,
                                                               reportRssi);
                    if (sent == kIOReturnSuccess) {
                        handed = true;
                        sc->sc_awdl_rx_forwarded++;
                        sc->sc_awdl_svc_merged++;
                        sc->sc_awdl_svc_records += added;
                        if (!(frame[10] & 1))
                            iwm_awdl_af_keepalive.noteAction(frame + 10, (const uint8_t *)mbuf_data(merged), n,
                                                             (uint32_t)chanidx, reportRssi, rxNow);
                    } else {
                        sc->sc_awdl_svc_refused++;
                        sc->sc_awdl_svc_last_err = (uint32_t)sent;
                    }
                }
            }
            if (merged)
                mbuf_freem(merged);
        }
        mbuf_t copy = NULL;
        if (!handed && !mbuf_getpacket(MBUF_DONTWAIT, &copy) && copy && mbuf_maxlen(copy) >= len + 4) {
            memcpy(mbuf_data(copy), frame, len);
            memset((uint8_t *)mbuf_data(copy) + len, 0, 4);
            mbuf_setlen(copy, len + 4);
            mbuf_pkthdr_setlen(copy, len + 4);
            const int32_t reportRssi = IwmAwdl::reportedActionRssiDbm((unsigned)chanidx, rssi + IWM_MIN_DBM);
            if (itlAWDLReceiveAction(getController(), copy, len, (uint32_t)chanidx, reportRssi) ==
                kIOReturnSuccess) {
                sc->sc_awdl_rx_forwarded++;
                if (!fromOwn && !(frame[10] & 1))
                    iwm_awdl_af_keepalive.noteAction(frame + 10, frame, len, (uint32_t)chanidx, reportRssi, rxNow);
            } else {
                sc->sc_awdl_rx_refused++;
            }
        }
        if (copy)
            mbuf_freem(copy);
    }
counted:
    /* Published from the task (not here, in the RX path): on the first frame and every 32nd. */
    if (sc->sc_awdl_rx_frames == 1 || (sc->sc_awdl_rx_frames & 31) == 0)
        iwm_add_task(sc, sc->sc_nswq, &sc->awdl_task);
}

/* 3c: one of macOS's AWDL sync frames every kTxIntervalMs while the listener and its station are up. */
void ItlIwm::
iwm_awdl_tx_timeout(void *arg)
{
    struct iwm_softc *sc = (struct iwm_softc *)arg;
    ItlIwm *that = container_of(sc, ItlIwm, com);
    /* Not active: the retry of an add (iwm_awdl_mac_update). */
    if (!(sc->sc_flags & IWM_FLAG_SHUTDOWN))
        that->iwm_add_task(sc, sc->sc_nswq, sc->sc_awdl_active ? &sc->awdl_tx_task : &sc->awdl_task);
}

void ItlIwm::
iwm_awdl_tx_task(void *arg)
{
    struct iwm_softc *sc = (struct iwm_softc *)arg;
    ItlIwm *that = container_of(sc, ItlIwm, com);
    int s = splnet();
    that->iwm_awdl_tx_one(sc);
    splx(s);
}

void ItlIwm::
iwm_awdl_tx_one(struct iwm_softc *sc)
{
    mbuf_t p = NULL;
    IOReturn r;
    int err;
    unsigned want = 0;
    bool wantMulti = false;
    int moved = 0;

    if ((sc->sc_flags & IWM_FLAG_SHUTDOWN) || !sc->sc_awdl_active || !sc->sc_awdl_sta_active ||
        sc->sc_awdl_held || sc->sc_awdl_latched || !sc->sc_awdl_tx_enabled)
        return;
    /* The firmware's regulatory decision stands: checked before every tick. */
    iwm_awdl_place(sc, &want, &wantMulti);
    if (!want || want != sc->sc_awdl_channel || wantMulti != (sc->sc_awdl_multi != 0)) {
        /* v54: the tick goes on, should the listener stay after all. A removal stops it, an add starts it again. */
        timeout_add_msec(&sc->sc_awdl_tx_to, IwmAwdl::kIdleTickMs);
        iwm_add_task(sc, sc->sc_nswq, &sc->awdl_task);
        return;
    }
    /* macOS's data first, every tick; a sync frame at most every syncIntervalMs, or at a peer's AW start. */
    moved = iwm_awdl_data_pump(sc);
    const uint64_t afterPump = iwm_awdl_uptime_us();
    if (moved == 2)
        sc->sc_awdl_last_data_us = afterPump;
    if (sc->sc_awdl_multi && !(sc->sc_flags & (IWM_FLAG_SCANNING | IWM_FLAG_BGSCAN))) {
        const uint32_t totalData = sc->sc_awdl_data_rx + sc->sc_awdl_data_tx;
        /* LAN-peer en0 frames only: internet bulk on en0 must not starve awdl0 (v44). */
        const uint32_t en0Frames = sc->sc_awdl_en0_lan;
        const bool awdlBulk = iwm_awdl_bulk.note(afterPump, totalData, en0Frames);
        const bool en0Heavy = iwm_awdl_bulk.en0Heavy(afterPump);
        const bool guard = IwmAwdl::timeWithinUS(afterPump, sc->sc_awdl_infra_miss_us, IwmAwdl::kQuotaInfraGuardUS);
        /* v54: macOS is searching: more time for the listener, and visits to channel 6 (IwmAwdl::ChannelSearch). */
        struct SearchStep { uint64_t now; unsigned channel; bool searching, contact, mayVisit, started; } step = {
            afterPump, sc->sc_awdl_channel,
            IwmAwdl::searching(afterPump, sc->sc_awdl_last_mc_us, sc->sc_awdl_contact_us, iwm_awdl_bulk.en0Bulk,
                               en0Heavy),
            awdlBulk || IwmAwdl::timeWithinUS(afterPump, sc->sc_awdl_contact_us, IwmAwdl::kVisitContactUS),
            /* A device with a Block Ack session would keep sending under it after the session is gone here. */
            sc->sc_awdl_visits_enabled && !guard && !sc->sc_awdl_ba_peer_added &&
                !iwm_lar_awdl_refusal(sc, IwmAwdl::kVisitChannel, NULL),
            false
        };
        if (step.searching || iwm_awdl_search.isSearching || iwm_awdl_search.visitChannel)
            getMainCommandGate()->runAction(
                [](OSObject *, void *a0, void *, void *, void *) -> IOReturn {
                    auto *s = static_cast<SearchStep *>(a0);
                    s->started = iwm_awdl_search.tick(s->now, s->searching, s->contact, s->mayVisit, s->channel);
                    return kIOReturnSuccess;
                }, &step);
        if (step.started) {
            timeout_add_msec(&sc->sc_awdl_tx_to, IwmAwdl::kIdleTickMs);
            iwm_add_task(sc, sc->sc_nswq, &sc->awdl_task);
            return;
        }
        const uint8_t wantLevel = IwmAwdl::quotaLevelWanted(afterPump, awdlBulk,
                                                            sc->sc_awdl_last_peer_svc_us,
                                                            sc->sc_awdl_last_peer_rx_us,
                                                            sc->sc_awdl_last_data_us,
                                                            iwm_awdl_bulk.en0Bulk,
                                                            sc->sc_awdl_last_uc_us,
                                                            sc->sc_awdl_infra_miss_us,
                                                            iwm_awdl_search.searchFloor(afterPump),
                                                            sc->sc_awdl_bulk_quota_enabled && !en0Heavy);
        const uint8_t level = iwm_awdl_settle.settle(afterPump, (uint8_t)sc->sc_awdl_quota_boost, wantLevel,
                                                     guard || en0Heavy);
        if ((sc->sc_awdl_quota_lost_row || IwmAwdl::quotaWorthSending((uint8_t)sc->sc_awdl_quota_boost, level)) &&
            afterPump >= sc->sc_awdl_quota_retry_us)
            iwm_awdl_set_quota_boost(sc, level);
    }
    iwm_awdl_ba_handle(sc);
    const bool dataActive = moved == 2 ||
        IwmAwdl::timeWithinUS(afterPump, sc->sc_awdl_last_data_us, IwmAwdl::kDataActiveMs * 1000ULL);
    const bool fastTick = dataActive || moved != 0;
    bool awTimed = false;
    uint64_t untilAwUS = 0;
    if (sc->sc_awdl_awsync && !dataActive) {
        struct AwQuery { uint64_t now; bool inStart; uint64_t until; } q{afterPump, false, 0};
        getMainCommandGate()->runAction(
            [](OSObject *, void *a0, void *, void *, void *) -> IOReturn {
                auto *q = static_cast<AwQuery *>(a0);
                q->inStart = iwm_awdl_peer_schedules.anyInPresentAwStart(q->now, IwmAwdl::kAwSyncWindowUS);
                q->until = iwm_awdl_peer_schedules.minUsUntilPresentAw(q->now);
                return kIOReturnSuccess;
            }, &q);
        awTimed = q.inStart;
        untilAwUS = q.until;
    }
    /* iwx's pacing: every 45 ms idle (or at a peer's AW start with -itlawdlawsync), every 100 ms while data flows. */
    const uint64_t sinceSync = afterPump >= sc->sc_awdl_last_sync_us ? afterPump - sc->sc_awdl_last_sync_us : 0ULL;
    if (!IwmAwdl::syncDue(sinceSync, dataActive, awTimed))
        goto rearm;
    sc->sc_awdl_last_sync_us = afterPump;
    if (!IwmAwdl::txRoom(sc->txq[IwmAwdl::kQueue].queued)) {
        sc->sc_awdl_tx_noroom++;
        goto rearm;
    }
    /*
     * The Airport layer builds only inside its workloop's gate (it returns
     * kIOReturnNotReady, ItlwmAWDLSyncProbeStage "outside-gate", otherwise),
     * as iwx's TX task runs entirely in getMainCommandGate(). Only the build
     * goes in here; the address MODIFY below stays outside, so sc_awdl_lock is
     * never taken while holding the gate.
     */
    r = getMainCommandGate()->runAction(
        [](OSObject *, void *a0, void *a1, void *, void *) -> IOReturn {
            auto *that = static_cast<ItlIwm *>(a0);
            return itlAWDLBuildSyncProbe(that->getController(), static_cast<mbuf_t *>(a1), iwm_awdl_uptime_us());
        }, this, &p);
    if (r != kIOReturnSuccess || !p || mbuf_len(p) < 24 || mbuf_next(p)) {
        if (r == kIOReturnNotReady)
            sc->sc_awdl_tx_notready++;
        else
            sc->sc_awdl_tx_err++;
        if (p)
            mbuf_freem(p);
        goto rearm;
    }
    sc->sc_awdl_tx_built++;
    {
        /* The firmware ACKs only its context's address: make it the one macOS sends from. */
        const uint8_t *src = (const uint8_t *)mbuf_data(p) + 10;
        if (!sc->sc_awdl_addr_known || memcmp(sc->sc_awdl_addr, src, IEEE80211_ADDR_LEN)) {
            const int gen = sc->sc_generation;
            memcpy(sc->sc_awdl_addr, src, IEEE80211_ADDR_LEN);
            sc->sc_awdl_addr_known = 1;
            IOLockLock(sc->sc_awdl_lock);
            sc->sc_awdl_last_op = "mac-modify";
            err = (sc->sc_awdl_active && !(sc->sc_flags & IWM_FLAG_SHUTDOWN)) ?
                iwm_awdl_mac_cmd(sc, IWM_FW_CTXT_ACTION_MODIFY) : ECANCELED;
            sc->sc_awdl_last_op = NULL;
            IOLockUnlock(sc->sc_awdl_lock);
            if (err || gen != sc->sc_generation) {
                mbuf_freem(p);
                if (err && gen == sc->sc_generation) {
                    sc->sc_awdl_last_err = err;
                    if (IwmAwdl::isTransientCmdErr(err, ENOSPC, EBUSY, ECANCELED, ENXIO)) {
                        sc->sc_awdl_addr_known = 0;
                        goto rearm;
                    }
                    iwm_awdl_latch(sc, "MAC_CONTEXT MODIFY (address) failed");
                }
                return;
            }
            sc->sc_awdl_addr_changes++;
        }
    }
    {
        const uint8_t validAnt = iwm_fw_valid_tx_ant(sc);
        const bool availA = iwm_coex_is_ant_avail(sc, 1);
        const bool availB = iwm_coex_is_ant_avail(sc, 2);
        sc->sc_awdl_tx_ant = IwmAwdl::pickTxAnt(validAnt, availA, availB);
        sc->sc_awdl_tx_two_ant = IwmAwdl::allowTwoAntTx(sc->sc_awdl_channel, validAnt, availA, availB) ? 1 : 0;
    }
    if (!sc->sc_awdl_tx_ant) {
        mbuf_freem(p);
        sc->sc_awdl_tx_err++;
        goto rearm;
    }
    err = getMainCommandGate()->runAction(
        [](OSObject *, void *a0, void *a1, void *a2, void *) -> IOReturn {
            auto *that = static_cast<ItlIwm *>(a0);
            auto *sc = static_cast<struct iwm_softc *>(a1);
            struct ieee80211com *ic = &sc->sc_ic;
            if (!sc->sc_awdl_active || !sc->sc_awdl_sta_active || sc->sc_awdl_held || !ic->ic_bss) {
                mbuf_freem(static_cast<mbuf_t>(a2));
                return kIOReturnNotReady;
            }
            struct ieee80211_node *ni = ieee80211_ref_node(ic->ic_bss);
            sc->sc_awdl_slot_kind[sc->txq[IwmAwdl::kQueue].cur] = IwmAwdl::kKindSync;
            sc->sc_awdl_tx_override = 1;
            int e = that->iwm_tx(sc, static_cast<mbuf_t>(a2), ni, EDCA_AC_BE);
            sc->sc_awdl_tx_override = 0;
            if (e)
                ieee80211_release_node(ic, ni);
            else if (sc->sc_awdl_awsync)
                iwm_awdl_peer_schedules.noteSyncSent(iwm_awdl_uptime_us(), IwmAwdl::kAwSyncWindowUS);
            return e ? kIOReturnError : kIOReturnSuccess;
        }, this, sc, p);
    if (err) {
        sc->sc_awdl_tx_err++;
    } else {
        sc->sc_awdl_tx_sent++;
        if (awTimed)
            sc->sc_awdl_awsync_sent++;
    }
rearm:
    if (afterPump >= sc->sc_awdl_last_publish_us + 2000000ULL) {
        sc->sc_awdl_last_publish_us = afterPump;
        iwm_awdl_publish(sc);
    }
    if (!(sc->sc_flags & IWM_FLAG_SHUTDOWN) && sc->sc_awdl_active && sc->sc_awdl_sta_active &&
        !sc->sc_awdl_held && sc->sc_awdl_tx_enabled && !sc->sc_awdl_latched) {
        if (sc->sc_awdl_awsync && !dataActive && awTimed) {
            uint64_t nextAw = 0;
            getMainCommandGate()->runAction(
                [](OSObject *, void *a0, void *, void *, void *) -> IOReturn {
                    *static_cast<uint64_t *>(a0) = iwm_awdl_peer_schedules.minUsUntilPresentAw(iwm_awdl_uptime_us());
                    return kIOReturnSuccess;
                }, &nextAw);
            untilAwUS = nextAw;
        }
        timeout_add_msec(&sc->sc_awdl_tx_to,
                         IwmAwdl::nextTickMs(fastTick, sc->sc_awdl_awsync != 0, untilAwUS, moved != 0));
    }
}

/*
 * Two-channel demand-driven TIME_QUOTA shift (iwlmvm quota.c equivalent of
 * CAPA_DYNAMIC_QUOTA): 64/128 idle, 88/128 while a peer is heard on our channel,
 * 104/128 during active AirDrop transfers / service discovery.
 * Called on sc_nswq only on actual level transitions.
 */
void ItlIwm::
iwm_awdl_set_quota_boost(struct iwm_softc *sc, uint8_t level)
{
    if (!sc->sc_awdl_lock)
        return;
    IOLockLock(sc->sc_awdl_lock);
    const int gen = sc->sc_generation;
    if (!sc->sc_awdl_active || !sc->sc_awdl_multi || sc->sc_awdl_held ||
        sc->sc_awdl_latched || (sc->sc_flags & IWM_FLAG_SHUTDOWN) ||
        ((int)level == sc->sc_awdl_quota_boost && !sc->sc_awdl_quota_lost_row)) {
        IOLockUnlock(sc->sc_awdl_lock);
        return;
    }
    const int prev = sc->sc_awdl_quota_boost;
    sc->sc_awdl_quota_boost = (int)level;
    sc->sc_awdl_last_op = "quota-boost";
    const int err = iwm_update_quotas(sc, (struct iwm_node *)sc->sc_ic.ic_bss, 1);
    sc->sc_awdl_last_op = NULL;
    sc->sc_awdl_quota_sends++;
    if (err) {
        sc->sc_awdl_quota_boost = prev;
        if (gen == sc->sc_generation) {
            sc->sc_awdl_quota_err++;
            sc->sc_awdl_last_err = err;
            IOLog("itlwm: AWDL: TIME_QUOTA level=%u failed: %d\n", (unsigned)level, err);
            if (IwmAwdl::isTransientCmdErr(err, ENOSPC, EBUSY, ECANCELED, ENXIO)) {
                /* Host command ring was temporarily busy (nothing sent to firmware): back off and retry later. */
                sc->sc_awdl_quota_retry_us = iwm_awdl_uptime_us() + IwmAwdl::kQuotaRetryBackoffUS;
            } else if (IwmAwdl::quotaReplyLost(err, EWOULDBLOCK, sc->sc_awdl_quota_lost_row)) {
                /* No reply, but no firmware error either: the split goes out again. */
                sc->sc_awdl_quota_lost_row++;
                sc->sc_awdl_quota_lost++;
                sc->sc_awdl_quota_retry_us = iwm_awdl_uptime_us() + IwmAwdl::kQuotaLostBackoffUS;
            } else {
                iwm_awdl_latch(sc, "TIME_QUOTA (boost) failed");
            }
        }
    } else {
        sc->sc_awdl_quota_retry_us = 0;
        sc->sc_awdl_quota_lost_row = 0;
        if ((int)level > prev)
            sc->sc_awdl_quota_boosts++;
    }
    IOLockUnlock(sc->sc_awdl_lock);
    iwm_awdl_publish(sc);
}

/* Send one pre-built AWDL management frame on queue 2 (safe in or outside main command gate). */
int ItlIwm::
iwm_awdl_send_mgmt(struct iwm_softc *sc, const uint8_t *frame, size_t len)
{
    if (!sc || !frame || !len)
        return EINVAL;
    auto sendInGate = [](OSObject *obj, void *a0, void *a1, void *a2, void *) -> IOReturn {
        auto *that = static_cast<ItlIwm *>(obj);
        auto *s = static_cast<struct iwm_softc *>(a0);
        const auto *bytes = static_cast<const uint8_t *>(a1);
        const size_t flen = (size_t)reinterpret_cast<uintptr_t>(a2);
        struct ieee80211com *ic = &s->sc_ic;
        if ((s->sc_flags & IWM_FLAG_SHUTDOWN) || !s->sc_awdl_active || !s->sc_awdl_sta_active ||
            s->sc_awdl_held || s->sc_awdl_latched || !s->sc_awdl_tx_enabled || !ic->ic_bss ||
            !IwmAwdl::txRoom(s->txq[IwmAwdl::kQueue].queued))
            return kIOReturnNotReady;
        if (!s->sc_awdl_tx_ant) {
            s->sc_awdl_tx_ant = IwmAwdl::pickTxAnt(
                that->iwm_fw_valid_tx_ant(s), that->iwm_coex_is_ant_avail(s, 1), that->iwm_coex_is_ant_avail(s, 2));
        }
        if (!s->sc_awdl_tx_ant)
            return kIOReturnNotReady;
        mbuf_t rm = NULL;
        if (mbuf_getpacket(MBUF_DONTWAIT, &rm) || !rm || mbuf_maxlen(rm) < flen) {
            if (rm)
                mbuf_freem(rm);
            return kIOReturnNoMemory;
        }
        memcpy(mbuf_data(rm), bytes, flen);
        mbuf_setlen(rm, flen);
        mbuf_pkthdr_setlen(rm, flen);
        const int slot = s->txq[IwmAwdl::kQueue].cur;
        s->sc_awdl_slot_kind[slot] = IwmAwdl::kKindOther;
        s->sc_awdl_slot_tx_us[slot] = iwm_awdl_uptime_us();
        struct ieee80211_node *ni = ieee80211_ref_node(ic->ic_bss);
        s->sc_awdl_tx_override = 1;
        int e = that->iwm_tx(s, rm, ni, EDCA_AC_BE);
        s->sc_awdl_tx_override = 0;
        if (e) {
            s->sc_awdl_slot_kind[slot] = IwmAwdl::kKindNone;
            s->sc_awdl_slot_tx_us[slot] = 0;
            ieee80211_release_node(ic, ni);
            return kIOReturnError;
        }
        return kIOReturnSuccess;
    };
    IOReturn r;
    if (getMainWorkLoop() && getMainWorkLoop()->inGate()) {
        r = sendInGate(this, sc, const_cast<uint8_t *>(frame), reinterpret_cast<void *>(uintptr_t(len)), NULL);
    } else if (getMainCommandGate()) {
        r = getMainCommandGate()->runAction(sendInGate, sc, const_cast<uint8_t *>(frame),
                                            reinterpret_cast<void *>(uintptr_t(len)));
    } else {
        return ENXIO;
    }
    return r == kIOReturnSuccess ? 0 : EIO;
}

/* Tear down the Stage 4 RX Block Ack peer station and optionally restore two-channel PROMISC filter.
 * Must be called with sc_awdl_lock held, outside the main command gate. */
void ItlIwm::
iwm_awdl_ba_remove_peer(struct iwm_softc *sc, bool restoreFilter)
{
    const int gen = sc->sc_generation;
    if (!sc->sc_awdl_ba_peer_added) {
        sc->sc_awdl_ba_tids = 0;
        sc->sc_awdl_ba_tid_teardown = 0;
        sc->sc_awdl_ba_filter_off = 0;
        return;
    }
    const uint32_t macColor = IWM_FW_CMD_ID_AND_COLOR(IwmAwdl::kListenerMacId, 0);
    const size_t cmdsize = isset(sc->sc_ucode_api, IWM_UCODE_TLV_API_STA_TYPE) ?
        sizeof(struct iwm_add_sta_cmd) : sizeof(struct iwm_add_sta_cmd_v7);
    for (unsigned tid = 0; tid < 8 && gen == sc->sc_generation; tid++) {
        if (!(sc->sc_awdl_ba_tids & (1u << tid)))
            continue;
        struct iwm_add_sta_cmd cmd;
        uint32_t status = IWM_ADD_STA_SUCCESS;
        memset(&cmd, 0, sizeof(cmd));
        cmd.sta_id = IwmAwdl::kPeerStaId;
        cmd.mac_id_n_color = htole32(macColor);
        cmd.add_modify = IWM_STA_MODE_MODIFY;
        cmd.remove_immediate_ba_tid = uint8_t(tid);
        cmd.modify_mask = IWM_STA_MODIFY_REMOVE_BA_TID;
        sc->sc_awdl_last_op = "ba-tid-rm";
        (void)iwm_send_cmd_pdu_status(sc, IWM_ADD_STA, cmdsize, &cmd, &status);
    }
    if (gen == sc->sc_generation) {
        struct iwm_rm_sta_cmd rm = {};
        rm.sta_id = IwmAwdl::kPeerStaId;
        sc->sc_awdl_last_op = "ba-peer-rm";
        (void)iwm_send_cmd_pdu(sc, IWM_REMOVE_STA, 0, sizeof(rm), &rm);
    }
    sc->sc_awdl_ba_peer_added = 0;
    sc->sc_awdl_ba_tids = 0;
    sc->sc_awdl_ba_tid_teardown = 0;
    sc->sc_awdl_ba_last_us = 0;
    if (sc->sc_awdl_ba_filter_off) {
        sc->sc_awdl_ba_filter_off = 0;
        if (restoreFilter && sc->sc_awdl_active && sc->sc_awdl_multi && gen == sc->sc_generation) {
            sc->sc_awdl_last_op = "ba-filter-on";
            (void)iwm_awdl_mac_cmd(sc, IWM_FW_CTXT_ACTION_MODIFY);
        }
    }
    sc->sc_awdl_last_op = NULL;
}

/* Stage 4 hardware RX Block Ack state machine: runs on sc_nswq from iwm_awdl_tx_one(), outside the gate. */
void ItlIwm::
iwm_awdl_ba_handle(struct iwm_softc *sc)
{
    if (!sc->sc_awdl_lock || (sc->sc_flags & IWM_FLAG_SHUTDOWN) || !sc->sc_awdl_active ||
        !sc->sc_awdl_sta_active || sc->sc_awdl_held || sc->sc_awdl_latched || !sc->sc_awdl_addr_known)
        return;
    const int gen = sc->sc_generation;
    struct GateWork {
        struct iwm_softc *sc;
        int gen;
        uint64_t now;
        uint8_t teardown;
        bool hasReq;
        bool idleExpired;
        bool peerSwitched;
        bool baActive;
        bool filterOff;
        uint64_t baLastUS;
        uint8_t retireTids;
        uint8_t retirePeer[IEEE80211_ADDR_LEN];
        ItlAWDL::AddbaRequest req;
    } work{sc, gen, iwm_awdl_uptime_us(), 0, false, false, false, false, false, 0, 0, {}, {}};
    if (!getMainCommandGate())
        return;
    getMainCommandGate()->runAction(
        [](OSObject *, void *a0, void *, void *, void *) -> IOReturn {
            auto *w = static_cast<GateWork *>(a0);
            struct iwm_softc *s = w->sc;
            w->teardown = s->sc_awdl_ba_tid_teardown & s->sc_awdl_ba_tids;
            s->sc_awdl_ba_tid_teardown = 0;
            if (s->sc_awdl_ba_failed_gen != w->gen)
                w->hasReq = iwm_awdl_ba_pending.take(0, w->req);
            w->idleExpired = !w->hasReq && s->sc_awdl_ba_peer_added && s->sc_awdl_ba_last_us &&
                w->now >= s->sc_awdl_ba_last_us && (w->now - s->sc_awdl_ba_last_us > IwmAwdl::kBaPeerIdleUS);
            const bool sameBaPeer = s->sc_awdl_ba_peer_added && s->sc_awdl_tx_peer_valid &&
                memcmp(s->sc_awdl_tx_peer, s->sc_awdl_ba_peer, IEEE80211_ADDR_LEN) == 0;
            w->peerSwitched = IwmAwdl::baPeerSwitchAllowed(w->hasReq, s->sc_awdl_ba_peer_added != 0,
                                                           s->sc_awdl_tx_peer_valid != 0, sameBaPeer,
                                                           w->now, s->sc_awdl_ba_last_us);
            if (w->hasReq && s->sc_awdl_ba_peer_added) {
                const bool same = !memcmp(s->sc_awdl_ba_peer, w->req.peer, IEEE80211_ADDR_LEN);
                w->peerSwitched = IwmAwdl::baRequest(true, same, w->now, s->sc_awdl_ba_last_us) ==
                    IwmAwdl::BaRequest::RetireFirst;
            }
            w->baActive = (s->sc_awdl_ba_peer_added != 0 && s->sc_awdl_ba_tids != 0);
            w->filterOff = (s->sc_awdl_ba_filter_off != 0);
            w->baLastUS = s->sc_awdl_ba_last_us;
            if (w->idleExpired || w->peerSwitched) {
                memcpy(w->retirePeer, s->sc_awdl_ba_peer, IEEE80211_ADDR_LEN);
                w->retireTids = s->sc_awdl_ba_tids;
            }
            return kIOReturnSuccess;
        }, &work);
    const bool ackAllowed = IwmAwdl::baAckAllowed(iwm_awdl_bulk.bulk, iwm_awdl_bulk.en0Bulk);
    const bool wantFilterOff = IwmAwdl::baFilterOffWanted(
        sc->sc_awdl_multi != 0, work.baActive && !work.idleExpired && !work.peerSwitched,
        work.now, work.baLastUS, ackAllowed);
    const bool filterToggle = !work.hasReq && (wantFilterOff != work.filterOff);
    if (!work.hasReq && !work.teardown && !work.idleExpired && !work.peerSwitched && !filterToggle)
        return;

    if ((work.idleExpired || work.peerSwitched) && work.retireTids) {
        for (unsigned tid = 0; tid < 8; tid++) {
            if (!(work.retireTids & (1u << tid)))
                continue;
            uint8_t delba[ItlAWDL::kDelbaLength];
            const size_t dlen = ItlAWDL::buildDelba(delba, sizeof(delba), work.retirePeer,
                                                    sc->sc_awdl_addr, IwmAwdl::kAwdlBssid,
                                                    uint8_t(tid), false, 39, ++sc->sc_awdl_ba_seq);
            if (!dlen || iwm_awdl_send_mgmt(sc, delba, dlen)) {
                /* Don't hand the station to a requester if a DELBA could
                 * not even be queued. The mismatch below declines it. */
                if (work.hasReq)
                    work.peerSwitched = false;
            }
        }
    }

    bool changed = false;
    bool sendAccept = false;
    bool sendDecline = false;
    IOLockLock(sc->sc_awdl_lock);
    if (gen != sc->sc_generation || !sc->sc_awdl_active || !sc->sc_awdl_sta_active ||
        sc->sc_awdl_held || sc->sc_awdl_latched) {
        IOLockUnlock(sc->sc_awdl_lock);
        return;
    }
    const size_t cmdsize = isset(sc->sc_ucode_api, IWM_UCODE_TLV_API_STA_TYPE) ?
        sizeof(struct iwm_add_sta_cmd) : sizeof(struct iwm_add_sta_cmd_v7);
    const uint32_t macColor = IWM_FW_CMD_ID_AND_COLOR(IwmAwdl::kListenerMacId, 0);

    if (work.idleExpired || work.peerSwitched) {
        iwm_awdl_ba_remove_peer(sc, true);
        changed = true;
    }
    if (work.teardown && sc->sc_awdl_ba_peer_added && gen == sc->sc_generation) {
        for (unsigned tid = 0; tid < 8 && gen == sc->sc_generation; tid++) {
            const uint8_t bit = uint8_t(1u << tid);
            if (!(work.teardown & bit) || !(sc->sc_awdl_ba_tids & bit))
                continue;
            struct iwm_add_sta_cmd cmd;
            uint32_t status = IWM_ADD_STA_SUCCESS;
            memset(&cmd, 0, sizeof(cmd));
            cmd.sta_id = IwmAwdl::kPeerStaId;
            cmd.mac_id_n_color = htole32(macColor);
            cmd.add_modify = IWM_STA_MODE_MODIFY;
            cmd.remove_immediate_ba_tid = uint8_t(tid);
            cmd.modify_mask = IWM_STA_MODIFY_REMOVE_BA_TID;
            sc->sc_awdl_last_op = "ba-delba";
            (void)iwm_send_cmd_pdu_status(sc, IWM_ADD_STA, cmdsize, &cmd, &status);
            sc->sc_awdl_last_op = NULL;
            sc->sc_awdl_ba_tids &= uint8_t(~bit);
            changed = true;
        }
        if (!sc->sc_awdl_ba_tids && sc->sc_awdl_ba_peer_added)
            iwm_awdl_ba_remove_peer(sc, true);
    }
    if (work.hasReq && gen == sc->sc_generation && sc->sc_awdl_ba_peer_added &&
        memcmp(sc->sc_awdl_ba_peer, work.req.peer, IEEE80211_ADDR_LEN)) {
        sc->sc_awdl_ba_busy++;
        sendDecline = true;
        changed = true;
    }
    if (work.hasReq && !sendDecline && gen == sc->sc_generation) {
        if (!sc->sc_awdl_ba_peer_added && gen == sc->sc_generation) {
            struct iwm_add_sta_cmd cmd;
            uint32_t status = IWM_ADD_STA_SUCCESS;
            memset(&cmd, 0, sizeof(cmd));
            cmd.sta_id = IwmAwdl::kPeerStaId;
            if (isset(sc->sc_ucode_api, IWM_UCODE_TLV_API_STA_TYPE))
                cmd.station_type = IWM_STA_LINK;
            cmd.mac_id_n_color = htole32(macColor);
            IEEE80211_ADDR_COPY(&cmd.addr, work.req.peer);
            cmd.tid_disable_tx = htole16(0xffff);
            const uint32_t sta_flags =
                (sc->sc_awdl_width == 80 ? IWM_STA_FLG_FAT_EN_80MHZ :
                 sc->sc_awdl_width == 40 ? IWM_STA_FLG_FAT_EN_40MHZ : IWM_STA_FLG_FAT_EN_20MHZ) |
                (iwm_mimo_enabled(sc) ? IWM_STA_FLG_MIMO_EN_MIMO2 : IWM_STA_FLG_MIMO_EN_SISO) |
                IWM_STA_FLG_MAX_AGG_SIZE_64K;
            cmd.station_flags = htole32(sta_flags);
            cmd.station_flags_msk = htole32(IWM_STA_FLG_FAT_EN_MSK | IWM_STA_FLG_MIMO_EN_MSK |
                                            IWM_STA_FLG_MAX_AGG_SIZE_MSK | IWM_STA_FLG_AGG_MPDU_DENS_MSK);
            sc->sc_awdl_last_op = "ba-peer-add";
            const int err = iwm_send_cmd_pdu_status(sc, IWM_ADD_STA, cmdsize, &cmd, &status);
            sc->sc_awdl_last_op = NULL;
            sc->sc_awdl_ba_status = err ? (0x80000000U | uint32_t(err)) : status;
            if (err || (status & IWM_ADD_STA_STATUS_MASK) != IWM_ADD_STA_SUCCESS) {
                sc->sc_awdl_ba_failed_gen = gen;
                sendDecline = true;
                changed = true;
            } else {
                sc->sc_awdl_ba_peer_added = 1;
                memcpy(sc->sc_awdl_ba_peer, work.req.peer, IEEE80211_ADDR_LEN);
                sc->sc_awdl_ba_tids = 0;
                sc->sc_awdl_ba_last_us = work.now;
                changed = true;
            }
        }
        const uint8_t tidBit = uint8_t(1u << work.req.tid);
        if (sc->sc_awdl_ba_peer_added && !sendDecline && gen == sc->sc_generation &&
            (sc->sc_awdl_ba_tids & tidBit) && sc->sc_awdl_ba_tid_token[work.req.tid] != work.req.token) {
            struct iwm_add_sta_cmd cmd;
            uint32_t status = IWM_ADD_STA_SUCCESS;
            memset(&cmd, 0, sizeof(cmd));
            cmd.sta_id = IwmAwdl::kPeerStaId;
            cmd.mac_id_n_color = htole32(macColor);
            cmd.add_modify = IWM_STA_MODE_MODIFY;
            cmd.remove_immediate_ba_tid = work.req.tid;
            cmd.modify_mask = IWM_STA_MODIFY_REMOVE_BA_TID;
            sc->sc_awdl_last_op = "ba-tid-reset";
            const int err = iwm_send_cmd_pdu_status(sc, IWM_ADD_STA, cmdsize, &cmd, &status);
            sc->sc_awdl_last_op = NULL;
            if (err || (status & IWM_ADD_STA_STATUS_MASK) != IWM_ADD_STA_SUCCESS) {
                sc->sc_awdl_ba_status = err ? (0x80000000U | uint32_t(err)) : status;
                iwm_awdl_ba_remove_peer(sc, true);
                sc->sc_awdl_ba_failed_gen = gen;
                sendDecline = true;
                changed = true;
            } else {
                sc->sc_awdl_ba_tids &= uint8_t(~tidBit);
            }
        }
        if (sc->sc_awdl_ba_peer_added && !sendDecline && gen == sc->sc_generation) {
            if (!(sc->sc_awdl_ba_tids & tidBit)) {
                struct iwm_add_sta_cmd cmd;
                uint32_t status = IWM_ADD_STA_SUCCESS;
                memset(&cmd, 0, sizeof(cmd));
                cmd.sta_id = IwmAwdl::kPeerStaId;
                cmd.mac_id_n_color = htole32(macColor);
                cmd.add_modify = IWM_STA_MODE_MODIFY;
                cmd.add_immediate_ba_tid = work.req.tid;
                cmd.add_immediate_ba_ssn = htole16(work.req.ssn);
                cmd.rx_ba_window = htole16(work.req.window);
                cmd.modify_mask = IWM_STA_MODIFY_ADD_BA_TID;
                sc->sc_awdl_last_op = "ba-tid-add";
                const int err = iwm_send_cmd_pdu_status(sc, IWM_ADD_STA, cmdsize, &cmd, &status);
                sc->sc_awdl_last_op = NULL;
                sc->sc_awdl_ba_status = err ? (0x80000000U | uint32_t(err)) : status;
                if (!IwmAwdl::addBaTidOk(err, status, IWM_ADD_STA_STATUS_MASK, IWM_ADD_STA_SUCCESS,
                                         sc->sc_mqrx_supported != 0, IWM_ADD_STA_BAID_VALID_MASK)) {
                    iwm_awdl_ba_remove_peer(sc, true);
                    sc->sc_awdl_ba_failed_gen = gen;
                    sendDecline = true;
                    changed = true;
                } else {
                    sc->sc_awdl_ba_tid_ssn[work.req.tid] = work.req.ssn;
                    sc->sc_awdl_ba_tid_window[work.req.tid] = work.req.window;
                    sc->sc_awdl_ba_tid_session[work.req.tid]++;
                    __atomic_thread_fence(__ATOMIC_RELEASE);
                    sc->sc_awdl_ba_tids |= tidBit;
                    sc->sc_awdl_ba_tid_token[work.req.tid] = work.req.token;
                    sc->sc_awdl_ba_sessions++;
                    sc->sc_awdl_ba_last_us = work.now;
                    sendAccept = true;
                    changed = true;
                }
            } else {
                sc->sc_awdl_ba_last_us = work.now;
                sendAccept = true;
            }
        }
    }
    if (sc->sc_awdl_ba_peer_added && sc->sc_awdl_ba_tids && sc->sc_awdl_multi && gen == sc->sc_generation) {
        const int wantOff = IwmAwdl::baFilterOffWanted(true, true, work.now, sc->sc_awdl_ba_last_us,
                                                       ackAllowed) ? 1 : 0;
        if (wantOff != sc->sc_awdl_ba_filter_off) {
            const int prevFilterOff = sc->sc_awdl_ba_filter_off;
            sc->sc_awdl_ba_filter_off = wantOff;
            sc->sc_awdl_last_op = wantOff ? "ba-filter-off" : "ba-filter-on";
            const int ferr = iwm_awdl_mac_cmd(sc, IWM_FW_CTXT_ACTION_MODIFY);
            sc->sc_awdl_last_op = NULL;
            if (ferr)
                sc->sc_awdl_ba_filter_off = prevFilterOff;
            changed = true;
        }
    }
    IOLockUnlock(sc->sc_awdl_lock);

    if (sendAccept) {
        uint8_t resp[ItlAWDL::kAddbaResponseLength];
        const size_t rlen = ItlAWDL::buildAddbaResponse(resp, sizeof(resp), work.req, sc->sc_awdl_addr,
                                                        ++sc->sc_awdl_ba_seq);
        if (rlen && iwm_awdl_send_mgmt(sc, resp, rlen) == 0)
            sc->sc_awdl_ba_answers++;
    } else if (sendDecline) {
        uint8_t resp[IwmAwdl::kAddbaFrameLen];
        if (IwmAwdl::buildAddbaDeclineFields(work.req.peer, sc->sc_awdl_addr, work.req.bssid,
                                             work.req.token, work.req.tid, work.req.immediate, resp) &&
            iwm_awdl_send_mgmt(sc, resp, sizeof(resp)) == 0) {
            sc->sc_awdl_d_tx_addba_decl++;
        }
    }
    if (changed)
        iwm_awdl_publish(sc);
}

/*
 * macOS's queued AWDL frames (data and the rest of awdl0's TX) out on queue 2.
 * Must be called with the main command gate held. Never touches sc_awdl_lock or
 * sends firmware host commands. Returns 2 if frames were sent, 1 if frames
 * remain queued, 0 otherwise.
 */
int ItlIwm::
iwm_awdl_data_pump_in_gate(struct iwm_softc *sc, bool serviceSkywalk)
{
    struct ieee80211com *ic = &sc->sc_ic;
    if ((sc->sc_flags & IWM_FLAG_SHUTDOWN) || !sc->sc_awdl_active || !sc->sc_awdl_sta_active ||
        sc->sc_awdl_held || sc->sc_awdl_latched || !sc->sc_awdl_tx_enabled || !sc->sc_awdl_addr_known ||
        !ic->ic_bss)
        return 0;
    const uint8_t validAnt = iwm_fw_valid_tx_ant(sc);
    const bool availA = iwm_coex_is_ant_avail(sc, 1);
    const bool availB = iwm_coex_is_ant_avail(sc, 2);
    sc->sc_awdl_tx_ant = IwmAwdl::pickTxAnt(validAnt, availA, availB);
    sc->sc_awdl_tx_two_ant = IwmAwdl::allowTwoAntTx(sc->sc_awdl_channel, validAnt, availA, availB) ? 1 : 0;
    if (!sc->sc_awdl_tx_ant)
        return 0;
    if (sc->sc_awdl_multi && sc->sc_awdl_rx_forward) {
        const uint64_t kaNow = iwm_awdl_uptime_us();
        size_t kaLen = 0;
        int32_t kaRssi = 0;
        if (iwm_awdl_af_keepalive.takeKeepalive(kaNow, (uint32_t)sc->sc_awdl_channel,
                                                iwm_awdl_ka_buf, sizeof(iwm_awdl_ka_buf),
                                                &kaLen, &kaRssi,
                                                sc->sc_awdl_quota_boost == (int)IwmAwdl::kQuotaLevelEn0Bulk)) {
            mbuf_t kam = NULL;
            if (!mbuf_getpacket(MBUF_DONTWAIT, &kam) && kam && mbuf_maxlen(kam) >= kaLen + 4) {
                memcpy(mbuf_data(kam), iwm_awdl_ka_buf, kaLen);
                memset((uint8_t *)mbuf_data(kam) + kaLen, 0, 4);
                mbuf_setlen(kam, kaLen + 4);
                mbuf_pkthdr_setlen(kam, kaLen + 4);
                if (itlAWDLReceiveAction(getController(), kam, kaLen, (uint32_t)sc->sc_awdl_channel, kaRssi) ==
                    kIOReturnSuccess)
                    sc->sc_awdl_af_keepalives++;
            }
            if (kam)
                mbuf_freem(kam);
        }
    }
    unsigned sent = 0;
    if (serviceSkywalk)
        (void)itlAWDLServiceTransmit(getController());
    /*
     * Gate each queued frame against ITS OWN target peer's schedule by peeking the
     * head Ethernet frame (unicast DA or IPv6 Neighbor Solicitation EUI-64 target):
     *   - Never gates against a stale previous peer or a random bystander in the room.
     *   - Holds sparse 1-in-16 ch-6 schedules (up to 1.1 s) until the peer enters ch 6.
     *   - Mirrors IPv6 Neighbor Solicitations as 802.11 unicast so the peer HW-ACKs them.
     */
    while (sc->sc_awdl_active && sc->sc_awdl_sta_active && !sc->sc_awdl_held && ic->ic_bss &&
           sc->txq[IwmAwdl::kQueue].queued < (int)IwmAwdl::kDataTxQueued) {
        if (sc->sc_awdl_gate_enabled || iwm_awdl_search.visitChannel) {
            uint8_t headBuf[96];
            size_t headLen = 0;
            uint8_t targetMac[6];
            if (itlAWDLPeekTransmitHead(getController(), headBuf, sizeof(headBuf), &headLen) &&
                IwmAwdl::extractEthTxTarget(headBuf, headLen, targetMac)) {
                const uint64_t gateNow = iwm_awdl_uptime_us();
                /* v54: on a visit to channel 6, and this device is on the main channel: the frame waits for the return. */
                const auto *known = iwm_awdl_peer_diag.find(targetMac);
                if (iwm_awdl_search.holdFor(gateNow, sc->sc_awdl_channel, targetMac, known ? known->onMainUS : 0))
                    break;
                if (sc->sc_awdl_gate_enabled) {
                    IwmAwdl::GateCounters gc{};
                    const bool closed = iwm_awdl_peer_schedules.gateClosedFor(targetMac, gateNow, &gc, !sc->sc_awdl_multi);
                    sc->sc_awdl_gate_holds += gc.holds;
                    sc->sc_awdl_gate_away += gc.awayTicks;
                    sc->sc_awdl_gate_doze += gc.dozeTicks;
                    sc->sc_awdl_gate_forced += gc.forced;
                    sc->sc_awdl_gate_last_pres = gc.lastPresent;
                    if (closed)
                        break;
                }
            }
        }
        mbuf_t m = NULL;
        if (itlAWDLBuildTransmit(getController(), &m) != kIOReturnSuccess || !m)
            break;
        const size_t flen = mbuf_len(m);
        if (flen < 24 || mbuf_next(m)) {
            mbuf_freem(m);
            sc->sc_awdl_data_tx_err++;
            continue;
        }
        const uint8_t *hdr = static_cast<const uint8_t *>(mbuf_data(m));
        IwmAwdl::FrameKind kind = IwmAwdl::classify(hdr, flen, false);
        const bool isUcastData = (kind == IwmAwdl::kKindDataUcast);
        if (isUcastData && flen <= IwmAwdl::kShortControlTxMaxBytes)
            kind = IwmAwdl::kKindDataUcastShort;
        /* Build unicast mirror of ICMPv6 Neighbor Solicitation before iwm_tx() consumes m. */
        mbuf_t ndpUc = NULL;
        uint8_t ndpMac[6];
        if (kind == IwmAwdl::kKindDataGroup &&
            sc->txq[IwmAwdl::kQueue].queued + 1 < (int)IwmAwdl::kDataTxQueued &&
            IwmAwdl::extractFrameNdpTargetMac(hdr, flen, ndpMac)) {
            if (!mbuf_getpacket(MBUF_DONTWAIT, &ndpUc) && ndpUc && mbuf_maxlen(ndpUc) >= flen) {
                uint8_t *dst = static_cast<uint8_t *>(mbuf_data(ndpUc));
                memcpy(dst, hdr, flen);
                memcpy(dst + 4, ndpMac, IEEE80211_ADDR_LEN);
                mbuf_setlen(ndpUc, flen);
                mbuf_pkthdr_setlen(ndpUc, flen);
            } else if (ndpUc) {
                mbuf_freem(ndpUc);
                ndpUc = NULL;
            }
        }
        const int slot = sc->txq[IwmAwdl::kQueue].cur;
        const uint64_t txNow = iwm_awdl_uptime_us();
        sc->sc_awdl_slot_kind[slot] = kind;
        sc->sc_awdl_slot_tx_us[slot] = txNow;
        if (isUcastData) {
            memcpy(sc->sc_awdl_slot_peer[slot], hdr + 4, IEEE80211_ADDR_LEN);
            memcpy(sc->sc_awdl_tx_peer, hdr + 4, IEEE80211_ADDR_LEN);
            sc->sc_awdl_tx_peer_valid = 1;
            sc->sc_awdl_d_last_uc_dst[0] = hdr[8];
            sc->sc_awdl_d_last_uc_dst[1] = hdr[9];
            sc->sc_awdl_d_last_uc_tx_us = txNow;
            sc->sc_awdl_last_uc_us = txNow;
        }
        struct ieee80211_node *ni = ieee80211_ref_node(ic->ic_bss);
        sc->sc_awdl_tx_override = 1;
        int e = iwm_tx(sc, m, ni, EDCA_AC_BE);
        sc->sc_awdl_tx_override = 0;
        if (e) {
            sc->sc_awdl_slot_kind[slot] = IwmAwdl::kKindNone;
            sc->sc_awdl_slot_tx_us[slot] = 0;
            ieee80211_release_node(ic, ni);
            if (ndpUc)
                mbuf_freem(ndpUc);
            sc->sc_awdl_data_tx_err++;
            break;
        }
        sc->sc_awdl_data_tx++;
        sent++;
        if (kind == IwmAwdl::kKindDataGroup)
            sc->sc_awdl_last_mc_us = txNow;
        if (ndpUc) {
            const int ucSlot = sc->txq[IwmAwdl::kQueue].cur;
            sc->sc_awdl_slot_kind[ucSlot] = IwmAwdl::kKindDataUcastShort;
            sc->sc_awdl_slot_tx_us[ucSlot] = txNow;
            memcpy(sc->sc_awdl_slot_peer[ucSlot], ndpMac, IEEE80211_ADDR_LEN);
            memcpy(sc->sc_awdl_tx_peer, ndpMac, IEEE80211_ADDR_LEN);
            sc->sc_awdl_tx_peer_valid = 1;
            sc->sc_awdl_d_last_uc_dst[0] = ndpMac[4];
            sc->sc_awdl_d_last_uc_dst[1] = ndpMac[5];
            sc->sc_awdl_d_last_uc_tx_us = txNow;
            struct ieee80211_node *ucNi = ieee80211_ref_node(ic->ic_bss);
            sc->sc_awdl_tx_override = 1;
            int ue = iwm_tx(sc, ndpUc, ucNi, EDCA_AC_BE);
            sc->sc_awdl_tx_override = 0;
            if (ue) {
                sc->sc_awdl_slot_kind[ucSlot] = IwmAwdl::kKindNone;
                sc->sc_awdl_slot_tx_us[ucSlot] = 0;
                ieee80211_release_node(ic, ucNi);
                sc->sc_awdl_data_tx_err++;
                break;
            }
            sc->sc_awdl_ndp_ucast++;
            sc->sc_awdl_data_tx++;
            sent++;
        }
    }
    /* Hand finished Skywalk packets back to awdl0 immediately so its ring keeps moving. */
    if (serviceSkywalk)
        (void)itlAWDLServiceTransmit(getController());
    if (sent)
        sc->sc_awdl_last_data_us = iwm_awdl_uptime_us();
    const bool more = itlAWDLTransmitQueued(getController()) != 0;
    return sent ? 2 : more ? 1 : 0;
}

int ItlIwm::
iwm_awdl_data_pump(struct iwm_softc *sc)
{
    if (!sc->sc_awdl_addr_known)
        return 0;
    return (int)getMainCommandGate()->runAction(
        [](OSObject *, void *a0, void *a1, void *, void *) -> IOReturn {
            return (IOReturn)static_cast<ItlIwm *>(a0)->iwm_awdl_data_pump_in_gate(
                static_cast<struct iwm_softc *>(a1), true);
        }, this, sc);
}

/*
 * Immediate TX kick from ItlAWDLInterface::rejectTransmit() (already inside the
 * main workloop gate): submits newly accepted TCP SYNs / requests straight to
 * queue 2 without waiting for the 20 ms idle timer, without touching Skywalk's
 * completion queue while rejectTransmit() is still on the stack.
 */
void ItlIwm::
kickAWDLTransmit()
{
    struct iwm_softc *sc = &com;
    if ((sc->sc_flags & IWM_FLAG_SHUTDOWN) || !sc->sc_awdl_active || !sc->sc_awdl_sta_active ||
        sc->sc_awdl_held || sc->sc_awdl_latched || !sc->sc_awdl_tx_enabled || !sc->sc_awdl_addr_known)
        return;
    int moved = 0;
    if (getMainWorkLoop() && getMainWorkLoop()->inGate())
        moved = iwm_awdl_data_pump_in_gate(sc, false);
    /* Only wake sc_nswq when quota boost needs to turn on or frames remain queued/gated
     * (Skywalk TX completions are drained directly in iwm_awdl_tx_refill_in_gate()). */
    if ((sc->sc_awdl_multi && sc->sc_awdl_quota_boost < (int)IwmAwdl::kQuotaLevelActive) || moved != 2)
        iwm_add_task(sc, sc->sc_nswq, &sc->awdl_tx_task);
}

/*
 * From iwm_tx_fill_cmd() while sc_awdl_tx_override: explicit rate_n_flags, no
 * rate table, never CCK on either band. 6 Mbit/s OFDM for management and group
 * frames; 1SS OFDM 24 Mbit/s on the BT-free antenna for short unicast control/ACK
 * frames (<= 256 B); adaptive MIMO ladder for bulk unicast data (> 256 B).
 */
void ItlIwm::
iwm_awdl_tx_fill(struct iwm_softc *sc, struct iwm_tx_cmd *tx, const struct ieee80211_frame *wh, size_t frameLen)
{
    const bool isData = (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA;
    const bool isGroup = IEEE80211_IS_MULTICAST(wh->i_addr1);
    tx->rts_retry_limit = IWM_RTS_DFAULT_RETRY_LIMIT;
    tx->data_retry_limit = isData && !isGroup ? IWM_DEFAULT_TX_RETRY : IWM_MGMT_DFAULT_RETRY_LIMIT;
    tx->tx_flags &= ~htole32(IWM_TX_CMD_FLG_STA_RATE);
    if (isData && !isGroup) {
        tx->rate_n_flags = htole32(IwmAwdl::unicastDataRateNFlags(frameLen, sc->sc_awdl_tx_rate_step, sc->sc_awdl_tx_ant,
                                                                  sc->sc_awdl_width, sc->sc_awdl_tx_two_ant != 0));
    } else {
        tx->rate_n_flags = htole32(IwmAwdl::ofdmRateNFlags(IwmAwdl::listenerPlcp(isData, isGroup),
                                                           sc->sc_awdl_tx_ant, RATE_MCS_ANT_POS));
    }
}

/* TX completion on queue 2, counted per frame kind (the slot was tagged before iwm_tx()). */
void ItlIwm::
iwm_awdl_tx_done(struct iwm_softc *sc, uint32_t status, int slot, uint8_t retries, uint8_t bt_kills,
                 uint16_t media_time_us)
{
    const bool ok = IwmAwdl::txAcked(status);
    const uint8_t kind = (slot >= 0 && slot < IWM_TX_RING_COUNT) ? sc->sc_awdl_slot_kind[slot] : 0;
    const uint64_t txUS = (slot >= 0 && slot < IWM_TX_RING_COUNT) ? sc->sc_awdl_slot_tx_us[slot] : 0;
    uint8_t slotPeer[IEEE80211_ADDR_LEN] = {};
    const bool hasPeer = (slot >= 0 && slot < IWM_TX_RING_COUNT) &&
        (kind == IwmAwdl::kKindDataUcast || kind == IwmAwdl::kKindDataUcastShort);
    if (hasPeer)
        memcpy(slotPeer, sc->sc_awdl_slot_peer[slot], IEEE80211_ADDR_LEN);
    if (slot >= 0 && slot < IWM_TX_RING_COUNT) {
        sc->sc_awdl_slot_kind[slot] = IwmAwdl::kKindNone;
        sc->sc_awdl_slot_tx_us[slot] = 0;
    }
    if (ok)
        sc->sc_awdl_tx_ok++;
    else
        sc->sc_awdl_tx_fail++;
    switch (kind) {
        case IwmAwdl::kKindSync:
            ok ? sc->sc_awdl_d_sync_ok++ : sc->sc_awdl_d_sync_fail++;
            break;
        case IwmAwdl::kKindDataUcast:
        case IwmAwdl::kKindDataUcastShort: {
            const uint64_t now = iwm_awdl_uptime_us();
            if (ok) {
                sc->sc_awdl_d_uc_ok++;
                sc->sc_awdl_d_last_uc_ack_us = now;
                sc->sc_awdl_contact_us = now;
                if (hasPeer && sc->sc_awdl_awsync)
                    iwm_awdl_peer_schedules.noteTxAck(slotPeer, now);
                if (hasPeer && sc->sc_awdl_ba_peer_added && !memcmp(slotPeer, sc->sc_awdl_ba_peer, IEEE80211_ADDR_LEN))
                    sc->sc_awdl_ba_last_us = now;
                if (hasPeer) {
                    iwm_awdl_af_keepalive.noteData(slotPeer, now);
                    iwm_awdl_peer_diag.noteTx(slotPeer, true, false);
                }
            } else {
                if (hasPeer)
                    iwm_awdl_peer_diag.noteTx(slotPeer, false, IwmAwdl::txNoAck(status));
                IwmAwdl::txNoAck(status) ? sc->sc_awdl_d_uc_noack++ : sc->sc_awdl_d_uc_otherfail++;
                sc->sc_awdl_d_last_uc_fail_status = status & 0xff;
            }
            if (retries || media_time_us >= IwmAwdl::kTxHeavyAirUS) {
                sc->sc_awdl_d_uc_retried++;
                sc->sc_awdl_d_uc_retry_sum += retries ? retries : 1u;
            }
            if (bt_kills)
                sc->sc_awdl_d_uc_bt_kills += bt_kills;
            sc->sc_awdl_d_uc_air_us += media_time_us;
            if (media_time_us > sc->sc_awdl_d_uc_air_max_us)
                sc->sc_awdl_d_uc_air_max_us = media_time_us;
            if (txUS && now >= txUS) {
                const uint64_t flight = now - txUS;
                sc->sc_awdl_d_uc_flight_us += flight;
                if (flight > sc->sc_awdl_d_uc_flight_max_us)
                    sc->sc_awdl_d_uc_flight_max_us = flight > 0xffffffffULL ? 0xffffffffu : (uint32_t)flight;
            }
            if (kind == IwmAwdl::kKindDataUcast) {
                IwmAwdl::stepTxRate(sc->sc_awdl_tx_rate_step, sc->sc_awdl_tx_rate_win_ok, sc->sc_awdl_tx_rate_win_fail,
                                    sc->sc_awdl_tx_rate_ups, sc->sc_awdl_tx_rate_downs, ok,
                                    IwmAwdl::maxTxRateStep(sc->sc_awdl_width, sc->sc_awdl_tx_two_ant != 0),
                                    retries, media_time_us);
            }
            break;
        }
        case IwmAwdl::kKindDataGroup:
            ok ? sc->sc_awdl_d_gr_ok++ : sc->sc_awdl_d_gr_fail++;
            break;
        default:
            ok ? sc->sc_awdl_d_other_ok++ : sc->sc_awdl_d_other_fail++;
            break;
    }
}

/*
 * Direct in-gate queue-2 refill called right after iwm_rx_tx_cmd_single()
 * finishes decrementing ring->queued, avoiding a thread bounce to sc_nswq.
 */
void ItlIwm::
iwm_awdl_tx_refill_in_gate(struct iwm_softc *sc)
{
    if ((sc->sc_flags & IWM_FLAG_SHUTDOWN) || !sc->sc_awdl_active || !sc->sc_awdl_sta_active ||
        sc->sc_awdl_held || sc->sc_awdl_latched || !sc->sc_awdl_tx_enabled ||
        !getMainWorkLoop() || !getMainWorkLoop()->inGate())
        return;
    if (sc->txq[IwmAwdl::kQueue].queued <= (int)IwmAwdl::kDataTxRefillMark &&
        itlAWDLTransmitQueued(getController()) != 0) {
        const int moved = iwm_awdl_data_pump_in_gate(sc, true);
        if (moved && sc->sc_awdl_multi && sc->sc_awdl_quota_boost < (int)IwmAwdl::kQuotaLevelActive)
            iwm_add_task(sc, sc->sc_nswq, &sc->awdl_tx_task);
    } else {
        /* Hand finished Skywalk TX packets back immediately on TX-done without waiting for sc_nswq. */
        (void)itlAWDLServiceTransmit(getController());
    }
}

void ItlIwm::
iwm_awdl_publish(struct iwm_softc *sc)
{
    IORegistryEntry *root = IORegistryEntry::getRegistryRoot();
    char buf[128];

    if (!root)
        return;
    root->setProperty("ITLIwmAwdlMacEnabled", sc->sc_awdl_enabled != 0);
    root->setProperty("ITLIwmAwdlMacActive", sc->sc_awdl_active != 0);
    root->setProperty("ITLIwmAwdlMacChannel", (unsigned long long)(sc->sc_awdl_active ? sc->sc_awdl_channel : 0), 32);
    root->setProperty("ITLIwmAwdlMacLastErr", (unsigned long long)(uint32_t)sc->sc_awdl_last_err, 32);
    root->setProperty("ITLIwmAwdlMacLatched", sc->sc_awdl_latched != 0);
    root->setProperty("ITLIwmAwdlMacLatchReason", sc->sc_awdl_latched && sc->sc_awdl_latch_reason ?
                      sc->sc_awdl_latch_reason : "-");
    snprintf(buf, sizeof(buf), "0x%02x", sc->sc_awdl_skip);
    root->setProperty("ITLIwmAwdlMacSkip", buf);
    root->setProperty("ITLIwmAwdlMacAdds", (unsigned long long)sc->sc_awdl_adds, 32);
    root->setProperty("ITLIwmAwdlMacRemoves", (unsigned long long)sc->sc_awdl_removes, 32);
    root->setProperty("ITLIwmAwdlRxFrames", (unsigned long long)sc->sc_awdl_rx_frames, 32);
    root->setProperty("ITLIwmAwdlRxForwarded", (unsigned long long)sc->sc_awdl_rx_forwarded, 32);
    root->setProperty("ITLIwmAwdlRxRefused", (unsigned long long)sc->sc_awdl_rx_refused, 32);
    root->setProperty("ITLIwmAwdlStaEnabled", sc->sc_awdl_sta_enabled != 0);
    root->setProperty("ITLIwmAwdlStaActive", sc->sc_awdl_sta_active != 0);
    root->setProperty("ITLIwmAwdlTxEnabled", sc->sc_awdl_tx_enabled != 0);
    snprintf(buf, sizeof(buf), "built %u sent %u ok %u fail %u notready %u err %u noroom %u queued %d ant %u",
             sc->sc_awdl_tx_built, sc->sc_awdl_tx_sent, sc->sc_awdl_tx_ok, sc->sc_awdl_tx_fail,
             sc->sc_awdl_tx_notready, sc->sc_awdl_tx_err, sc->sc_awdl_tx_noroom,
             sc->txq[IwmAwdl::kQueue].queued, sc->sc_awdl_tx_ant);
    root->setProperty("ITLIwmAwdlTx", buf);
    root->setProperty("ITLIwmAwdlAddrChanges", (unsigned long long)sc->sc_awdl_addr_changes, 32);
    root->setProperty("ITLIwmAwdlMultiEnabled", sc->sc_awdl_multi_enabled != 0);
    root->setProperty("ITLIwmAwdlMode", !sc->sc_awdl_active ? "off" : sc->sc_awdl_multi ? "two-channel" : "same-channel");
    root->setProperty("ITLIwmAwdlWidth", (unsigned long long)(sc->sc_awdl_active ? sc->sc_awdl_width : 0), 32);
    snprintf(buf, sizeof(buf), "rx %u rx-bad %u tx %u tx-err %u", sc->sc_awdl_data_rx, sc->sc_awdl_data_rx_bad,
             sc->sc_awdl_data_tx, sc->sc_awdl_data_tx_err);
    root->setProperty("ITLIwmAwdlData", buf);
    snprintf(buf, sizeof(buf), "leg %u ht20 %u ht40 %u vht20 %u vht40 %u vht80 %u",
             sc->sc_awdl_rx_rate[IwmAwdl::kRxRateLegacy], sc->sc_awdl_rx_rate[IwmAwdl::kRxRateHt20],
             sc->sc_awdl_rx_rate[IwmAwdl::kRxRateHt40], sc->sc_awdl_rx_rate[IwmAwdl::kRxRateVht20],
             sc->sc_awdl_rx_rate[IwmAwdl::kRxRateVht40], sc->sc_awdl_rx_rate[IwmAwdl::kRxRateVht80]);
    root->setProperty("ITLIwmAwdlRxRate", buf);
    {
        const unsigned cap = IwmAwdl::maxTxRateStep(sc->sc_awdl_width, sc->sc_awdl_tx_two_ant != 0);
        const unsigned eff = sc->sc_awdl_tx_rate_step <= cap ? sc->sc_awdl_tx_rate_step : cap;
        snprintf(buf, sizeof(buf), "step %u/%u (%s) up %u down %u two-ant %u",
                 eff, cap, IwmAwdl::txRateLabel(eff), sc->sc_awdl_tx_rate_ups,
                 sc->sc_awdl_tx_rate_downs, sc->sc_awdl_tx_two_ant ? 1u : 0u);
        root->setProperty("ITLIwmAwdlTxRate", buf);
    }
    const unsigned liveShare = sc->sc_awdl_multi ?
        IwmAwdl::twoChannelQuota((uint8_t)sc->sc_awdl_quota_boost).listener : 0;
    snprintf(buf, sizeof(buf), "sends %u err %u lost %u phy-err %u share %u/%u boost %s (%u) bgscan-def %u en0-lan %u",
             sc->sc_awdl_quota_sends, sc->sc_awdl_quota_err, sc->sc_awdl_quota_lost, sc->sc_awdl_phy_err, liveShare,
             IwmAwdl::kMaxQuota, IwmAwdl::quotaLevelLabel((uint8_t)sc->sc_awdl_quota_boost),
             sc->sc_awdl_quota_boosts, sc->sc_awdl_bgscan_deferred, sc->sc_awdl_en0_lan);
    root->setProperty("ITLIwmAwdlQuota", buf);
    {
        const uint64_t nowUS = iwm_awdl_uptime_us();
        const auto ago = [nowUS](uint64_t t) -> unsigned {
            return (t && nowUS >= t) ? (unsigned)((nowUS - t) / 1000) : 0xffffffffu;
        };
        snprintf(buf, sizeof(buf), "bmiss %u max %u guards %u probes %u last-miss %ums ago | drops %u last %ums ago tier %s to %d miss-before %ums",
                 sc->sc_awdl_infra_bmiss, sc->sc_awdl_infra_bmiss_max, sc->sc_awdl_infra_guards,
                 sc->sc_awdl_infra_probes, ago(sc->sc_awdl_infra_miss_us), sc->sc_awdl_infra_drops,
                 ago(sc->sc_awdl_infra_drop_us), IwmAwdl::quotaLevelLabel((uint8_t)sc->sc_awdl_infra_drop_tier),
                 sc->sc_awdl_infra_drop_to, sc->sc_awdl_infra_drop_miss_ms);
        root->setProperty("ITLIwmAwdlInfra", buf);
    }
    {
        /* The home network's receive path: where its frames go when they don't arrive. */
        const struct ieee80211_stats &st = sc->sc_ic.ic_stats;
        char sbuf[224];
        snprintf(sbuf, sizeof(sbuf), "kept-out awdl %u other %u | window below %u above %u jump %u slide %u lost %u no-buf %u | "
                 "ccmp err %u replay %u | wrong-bss %u wrong-dir %u",
                 sc->sc_awdl_rx_kept_awdl, sc->sc_awdl_rx_kept_other, st.is_ht_rx_frame_below_ba_winstart,
                 st.is_ht_rx_frame_above_ba_winend, st.is_ht_rx_ba_window_jump, st.is_ht_rx_ba_window_slide,
                 st.is_ht_rx_ba_frame_lost, st.is_ht_rx_ba_no_buf, st.is_ccmp_dec_errs, st.is_ccmp_replays,
                 st.is_rx_wrongbss, st.is_rx_wrongdir);
        root->setProperty("ITLIwmStationRx", sbuf);
    }
    snprintf(buf, sizeof(buf), "peer %d tids 0x%02x sess %u ans %u decl %u delba %u filt-off %d fail-gen %d status 0x%x",
             sc->sc_awdl_ba_peer_added, sc->sc_awdl_ba_tids, sc->sc_awdl_ba_sessions, sc->sc_awdl_ba_answers,
             sc->sc_awdl_d_tx_addba_decl, sc->sc_awdl_ba_delbas, sc->sc_awdl_ba_filter_off,
             sc->sc_awdl_ba_failed_gen, sc->sc_awdl_ba_status);
    root->setProperty("ITLIwmAwdlBa", buf);
    {
        const IwmAwdl::RxOrder &o = iwm_awdl_rx_order;
        char obuf[224];
        snprintf(obuf, sizeof(obuf), "%s waiting %u | in-order %u held %u late %u | gave-up %u skipped %u resync %u dup %u full %u | "
                 "max-held %u max-wait %ums", sc->sc_awdl_order_enabled ? "on" : "off", o.waiting(), o.nInOrder, o.nHeld,
                 o.nLate, o.nExpired, o.nSkipped, o.nResync, o.nDup, o.nFull, o.maxHeld, unsigned(o.maxWaitUS / 1000));
        root->setProperty("ITLIwmAwdlOrder", obuf);
        snprintf(obuf, sizeof(obuf), "wait %ums | bar %u moved %u released %u | skipped bar %u timeout %u window %u | busy %u",
                 sc->sc_awdl_order_wait_us / 1000, o.nBar, o.nBarMoved, o.nBarReleased,
                 o.nBarSkipped, o.nTimeoutSkipped, o.nSkipped - o.nBarSkipped - o.nTimeoutSkipped, sc->sc_awdl_ba_busy);
        root->setProperty("ITLIwmAwdlGaps", obuf);
        snprintf(obuf, sizeof(obuf), "dma %u record %u | phy %u crc %u overrun %u | awdl-off-channel %u",
                 sc->sc_rx_dma_fail, sc->sc_rx_bad_record, sc->sc_rx_bad_phy, sc->sc_rx_crc,
                 sc->sc_rx_overrun, sc->sc_awdl_rx_off_channel);
        root->setProperty("ITLIwmRxDrops", obuf);
    }
    root->setProperty("ITLIwmAwdlCmdRetries", (unsigned long long)sc->sc_awdl_cmd_retries, 32);
    {
        const struct iwm_tx_ring *cring = &sc->txq[sc->cmdqid];
        unsigned pending = 0;
        uint32_t firstCode = 0;
        int firstIdx = -1;
#ifdef AIRPORT_VTD
        for (int ci = 0; ci < IWM_TX_RING_COUNT; ci++) {
            if (cring->data[ci].commandPending) {
                if (!pending) {
                    firstCode = cring->data[ci].commandCode;
                    firstIdx = ci;
                }
                pending++;
            }
        }
#endif
        char cbuf[192];
        snprintf(cbuf, sizeof(cbuf),
                 "queued %d cur %d pending %u (p0=0x%x@%d) unhand %u(0x%x/0x%x) recl %u(0x%x@%d) tout %u(0x%x) kept %u",
                 cring->queued, cring->cur, pending, firstCode, firstIdx,
                 sc->sc_cmd_unhandled_resp, sc->sc_cmd_unhandled_code, sc->sc_cmd_unhandled_flags,
                 sc->sc_cmd_reclaimed, sc->sc_cmd_reclaimed_code, sc->sc_cmd_reclaimed_idx,
                 sc->sc_cmd_timeouts, sc->sc_cmd_timeout_code, sc->sc_rx_kept_replies);
        root->setProperty("ITLIwmCmdRing", cbuf);
    }
    {
        const uint32_t ucTot = sc->sc_awdl_d_uc_ok + sc->sc_awdl_d_uc_noack + sc->sc_awdl_d_uc_otherfail;
        const unsigned long long avgAir = ucTot ? (unsigned long long)(sc->sc_awdl_d_uc_air_us / ucTot) : 0ULL;
        const unsigned long long avgFlight = ucTot ? (unsigned long long)(sc->sc_awdl_d_uc_flight_us / ucTot) : 0ULL;
        char pbuf[160];
        snprintf(pbuf, sizeof(pbuf),
                 "ucast %u retried %u retries %u bt-kill %u avg-air %lluus max-air %uus avg-flight %lluus max-flight %uus",
                 ucTot, sc->sc_awdl_d_uc_retried, sc->sc_awdl_d_uc_retry_sum, sc->sc_awdl_d_uc_bt_kills,
                 avgAir, sc->sc_awdl_d_uc_air_max_us, avgFlight, sc->sc_awdl_d_uc_flight_max_us);
        root->setProperty("ITLIwmAwdlTxPerf", pbuf);
    }
    snprintf(buf, sizeof(buf), "%s merged %u records %u refused %u last-err 0x%x cache %u resets %u",
             sc->sc_awdl_svcmerge ? "on" : "off", sc->sc_awdl_svc_merged, sc->sc_awdl_svc_records,
             sc->sc_awdl_svc_refused, sc->sc_awdl_svc_last_err, iwm_awdl_service_caches.records(),
             iwm_awdl_service_caches.resets());
    root->setProperty("ITLIwmAwdlSvcMerge", buf);
    snprintf(buf, sizeof(buf), "peers %u evictions %u", iwm_awdl_service_caches.peers(),
             iwm_awdl_service_caches.evictions);
    root->setProperty("ITLIwmAwdlSvcPeers", buf);
    snprintf(buf, sizeof(buf), "%s heard %u sent %u ka %u", sc->sc_awdl_awsync ? "on" : "off",
             sc->sc_awdl_awsync_heard, sc->sc_awdl_awsync_sent, sc->sc_awdl_af_keepalives);
    root->setProperty("ITLIwmAwdlAwSync", buf);
    snprintf(buf, sizeof(buf), "%s holds %u away %u doze %u forced %u ndp-uc %u pres %u",
             sc->sc_awdl_gate_enabled ? "on" : "off", sc->sc_awdl_gate_holds, sc->sc_awdl_gate_away,
             sc->sc_awdl_gate_doze, sc->sc_awdl_gate_forced, sc->sc_awdl_ndp_ucast, sc->sc_awdl_gate_last_pres);
    root->setProperty("ITLIwmAwdlGateHold", buf);
    {
        char rbuf[160];
        snprintf(rbuf, sizeof(rbuf),
                 "notawdl %u unsupported %u malformed %u trimmed %u | last v 0x%02x sub %u fc1 0x%02x len %u tail 0x%08x",
                 sc->sc_awdl_rej_notawdl, sc->sc_awdl_rej_unsupported, sc->sc_awdl_rej_malformed,
                 sc->sc_awdl_zero_pad_trimmed, sc->sc_awdl_rej_version, sc->sc_awdl_rej_subtype,
                 sc->sc_awdl_rej_flags, sc->sc_awdl_rej_len, sc->sc_awdl_rej_tail);
        root->setProperty("ITLIwmAwdlRxReject", rbuf);
    }
    {
        char p[512];
        int o = snprintf(p, sizeof(p), "own %u bad %u | psf %u mif %u other %u | tlv6 %u tlv2 %u | version %u | peers %u:",
                         sc->sc_awdl_p_own, sc->sc_awdl_p_bad, sc->sc_awdl_p_psf, sc->sc_awdl_p_mif,
                         sc->sc_awdl_p_other, sc->sc_awdl_p_tlv6, sc->sc_awdl_p_tlv2, sc->sc_awdl_p_version,
                         sc->sc_awdl_p_npeers);
        for (unsigned i = 0; i < sc->sc_awdl_p_npeers && o > 0 && (size_t)o < sizeof(p); i++)
            o += snprintf(p + o, sizeof(p) - o, " ..:%02x:%02x frames %u tlv2 %u rej %u;", sc->sc_awdl_p_peers[i] >> 8,
                          sc->sc_awdl_p_peers[i] & 0xff, sc->sc_awdl_p_peer_frames[i], sc->sc_awdl_p_peer_tlv2[i],
                          sc->sc_awdl_p_peer_rej[i]);
        root->setProperty("ITLIwmAwdlPeerFrames", p);
    }
    {
        /* Per peer: sync ok/refused, last refusal reason and raw TLV 18 header, the parsed
         * sequence (our channel as '#', others as their number), and unicast TX ok/noack/other. */
        char p[1024];
        int o = 0;
        for (unsigned i = 0; i < 8 && o >= 0 && (size_t)o < sizeof(p) - 1; i++) {
            const auto &e = iwm_awdl_peer_diag.entries[i];
            if (!e.used)
                continue;
            const auto &r = e.lastRefused;
            o += snprintf(p + o, sizeof(p) - o,
                          "..:%02x:%02x sync %u/%u why %u hdr %02x%02x%02x%02x%02x%02x len %u v27 %u aw %u "
                          "on%u %u/16 [",
                          e.peer[4], e.peer[5], e.syncOk, e.syncRefused, e.lastWhy, r.seqHeader[0], r.seqHeader[1],
                          r.seqHeader[2], r.seqHeader[3], r.seqHeader[4], r.seqHeader[5], r.seqLength, r.syncV27,
                          e.awPeriodTU, e.ourChannel, IwmAwdl::PeerDiag<8>::presentOn(e));
            for (unsigned k = 0; k < ItlAWDL::kPeerSeqEntries && o >= 0 && (size_t)o < sizeof(p) - 1; k++)
                o += snprintf(p + o, sizeof(p) - o, k ? " %u" : "%u", (unsigned)e.channels[k]);
            if (o >= 0 && (size_t)o < sizeof(p) - 1)
                o += snprintf(p + o, sizeof(p) - o, "] tx %u/%u/%u; ", e.txOk, e.txNoAck, e.txOther);
        }
        if (o <= 0) {
            p[0] = '-';
            p[1] = 0;
        }
        p[sizeof(p) - 1] = 0;
        root->setProperty("ITLIwmAwdlPeerSched", p);
    }
    {
        /* v54: when, how loud (dBm) and where each peer was heard, and what the search for one does. */
        const uint64_t now = iwm_awdl_uptime_us();
        auto ago = [now](uint64_t t) -> unsigned { return t && now > t ? (unsigned)((now - t) / 1000000ULL) : 0U; };
        char h[640];
        int o = snprintf(h, sizeof(h), "-");
        for (unsigned i = 0, n = 0; i < 8 && o >= 0 && (size_t)o < sizeof(h) - 1; i++) {
            const auto &e = iwm_awdl_peer_diag.entries[i];
            if (!e.used || !e.firstUS)
                continue;
            if (!n++)
                o = 0;
            o += snprintf(h + o, sizeof(h) - o, "..:%02x:%02x best %d last %d on ch%u, first %us last %us ago, ch6 %u; ",
                          e.peer[4], e.peer[5], e.bestDbm, e.lastDbm, e.lastChannel, ago(e.firstUS), ago(e.lastUS),
                          e.onVisitChannel);
        }
        h[sizeof(h) - 1] = 0;
        root->setProperty("ITLIwmAwdlPeerHeard", h);
        const IwmAwdl::ChannelSearch &c = iwm_awdl_search;
        snprintf(h, sizeof(h), "%s now %u last-mcast %us ago | searches %u visits %u (%u in vain, %s, now ch%u, main ch%u) sent-back %u | "
                 "frames nearby %u both %u only-ch6 %u | add-retries %u",
                 sc->sc_awdl_last_mc_us ? "used" : "unused", c.isSearching, ago(sc->sc_awdl_last_mc_us), c.searches,
                 c.visits, c.inVain, sc->sc_awdl_visits_enabled ? "on" : "off", sc->sc_awdl_active ? sc->sc_awdl_channel : 0,
                 sc->sc_awdl_main_ch, c.sentBack, c.nearbyFrames, c.metFrames, c.onlyFrames, sc->sc_awdl_add_retries);
        root->setProperty("ITLIwmAwdlSearch", h);
    }
    {
        const uint64_t now = iwm_awdl_uptime_us();
        auto ago = [now](uint64_t t) -> unsigned long long { return t ? (now - t) / 1000ULL : 0ULL; };
        char d[320];
        snprintf(d, sizeof(d),
                 "sync ok %u fail %u | tx-ucast ack %u noack %u otherfail %u last-fail 0x%02x to ..:%02x:%02x "
                 "last-tx %llums last-ack %llums ago | tx-group ok %u fail %u | other ok %u fail %u | "
                 "rx-ucast-to-us %u rx-retry %u rx-dup %u rx-ucast-other %u rx-group %u addba-req %u/%u last-rx %llums ago",
                 sc->sc_awdl_d_sync_ok, sc->sc_awdl_d_sync_fail, sc->sc_awdl_d_uc_ok, sc->sc_awdl_d_uc_noack,
                 sc->sc_awdl_d_uc_otherfail, sc->sc_awdl_d_last_uc_fail_status, sc->sc_awdl_d_last_uc_dst[0],
                 sc->sc_awdl_d_last_uc_dst[1], ago(sc->sc_awdl_d_last_uc_tx_us), ago(sc->sc_awdl_d_last_uc_ack_us),
                 sc->sc_awdl_d_gr_ok, sc->sc_awdl_d_gr_fail, sc->sc_awdl_d_other_ok, sc->sc_awdl_d_other_fail,
                 sc->sc_awdl_d_rx_uc_us, sc->sc_awdl_d_rx_retry, sc->sc_awdl_d_rx_dup,
                 sc->sc_awdl_d_rx_uc_other, sc->sc_awdl_d_rx_group, sc->sc_awdl_d_rx_addba,
                 sc->sc_awdl_d_tx_addba_decl, ago(sc->sc_awdl_d_last_rx_us));
        root->setProperty("ITLIwmAwdlDiag", d);
    }
    root->setProperty("ITLIwmAwdlRxLastChannel", (unsigned long long)sc->sc_awdl_rx_last_channel, 32);
    snprintf(buf, sizeof(buf), "%d", sc->sc_awdl_rx_last_rssi);
    root->setProperty("ITLIwmAwdlRxLastRssi", buf);
}

/* From iwm_init_task, after the interrupt captured an error (iwm_fw_error_capture). */
void ItlIwm::
iwm_fw_error_publish(struct iwm_softc *sc)
{
    IORegistryEntry *root = IORegistryEntry::getRegistryRoot();
    const char *name = iwm_desc_lookup(sc->sc_fw_err_id);
    char buf[128];

    sc->sc_fw_err_publish = 0;
    IOLog("itlwm: FW: error #%u id 0x%08x (%s) blink2 0x%08x ilink1 0x%08x ilink2 0x%08x data1 0x%08x "
          "fw-hcmd 0x%08x host-last-cmd 0x%x umac 0x%08x blink1 0x%08x blink2 0x%08x cmd 0x%08x%s\n",
          sc->sc_fw_errors, sc->sc_fw_err_id, name, sc->sc_fw_err_blink2, sc->sc_fw_err_ilink1,
          sc->sc_fw_err_ilink2, sc->sc_fw_err_data1, sc->sc_fw_err_hcmd, sc->sc_host_last_cmd,
          sc->sc_fw_umac_err_id, sc->sc_fw_umac_blink1, sc->sc_fw_umac_blink2, sc->sc_fw_umac_cmd,
          sc->sc_fw_err_awdl ? " [listener active]" : "");
    if (sc->sc_fw_err_awdl && sc->sc_awdl_latched)
        IOLog("itlwm: AWDL: listener latched off until the next boot: %s\n", sc->sc_awdl_latch_reason);
    if (!root)
        return;
    root->setProperty("ITLIwmFwErrors", (unsigned long long)sc->sc_fw_errors, 32);
    snprintf(buf, sizeof(buf), "0x%08x %s", sc->sc_fw_err_id, name);
    root->setProperty("ITLIwmFwLastError", buf);
    snprintf(buf, sizeof(buf), "blink2 0x%08x ilink1 0x%08x ilink2 0x%08x data1 0x%08x",
             sc->sc_fw_err_blink2, sc->sc_fw_err_ilink1, sc->sc_fw_err_ilink2, sc->sc_fw_err_data1);
    root->setProperty("ITLIwmFwLastErrorPc", buf);
    snprintf(buf, sizeof(buf), "fw 0x%08x host 0x%x", sc->sc_fw_err_hcmd, sc->sc_host_last_cmd);
    root->setProperty("ITLIwmFwLastErrorCmd", buf);
    snprintf(buf, sizeof(buf), "0x%08x blink1 0x%08x blink2 0x%08x cmd 0x%08x", sc->sc_fw_umac_err_id,
             sc->sc_fw_umac_blink1, sc->sc_fw_umac_blink2, sc->sc_fw_umac_cmd);
    root->setProperty("ITLIwmFwLastUmacError", buf);
    root->setProperty("ITLIwmFwLastErrorDuringAwdl", sc->sc_fw_err_awdl != 0);
    iwm_awdl_publish(sc);
}
