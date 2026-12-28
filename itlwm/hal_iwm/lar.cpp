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
 * LAR for iwm: the firmware's MCC_UPDATE reply applied to ic_channels, the
 * associated AP's Country element, and the read-only gate AWDL will consult
 * before starting on 6, 44 or 149. Nothing here asks the firmware for a
 * country it didn't report, and nothing widens a channel's permissions
 * beyond its reply. Every line logged starts with "itlwm: LAR:".
 */

#include "ItlIwm.hpp"
#include "iwm_lar.h"

static const char *
iwm_lar_source_name(uint8_t source)
{
    switch (source) {
        case IWM_MCC_SOURCE_OLD_FW: return "old-fw";
        case IWM_MCC_SOURCE_ME: return "ME";
        case IWM_MCC_SOURCE_BIOS: return "BIOS";
        case IWM_MCC_SOURCE_3G_LTE_HOST: return "3G-LTE-host";
        case IWM_MCC_SOURCE_3G_LTE_DEVICE: return "3G-LTE-device";
        case IWM_MCC_SOURCE_WIFI: return "Wi-Fi";
        case IWM_MCC_SOURCE_RESERVED: return "reserved";
        case IWM_MCC_SOURCE_DEFAULT: return "default";
        case IWM_MCC_SOURCE_UNINITIALIZED: return "uninitialized";
        case IWM_MCC_SOURCE_MCC_API: return "MCC-API";
        case IWM_MCC_SOURCE_GET_CURRENT: return "get-current";
        default: return "?";
    }
}

static inline char
iwm_lar_printable(uint8_t c)
{
    return (c >= 0x20 && c < 0x7f) ? (char)c : '?';
}

static void
iwm_lar_reasons(uint32_t why, char *buf, size_t len)
{
    static const struct { uint32_t bit; const char *name; } names[] = {
        { IwmLar::kRefuseNotCandidate, "not-candidate" },
        { IwmLar::kRefuseNoMap, "no-lar-map" },
        { IwmLar::kRefuseNoCountry, "no-wifi-country" },
        { IwmLar::kRefuseNotAssociated, "not-associated" },
        { IwmLar::kRefuseApCountryUnknown, "ap-country-unknown" },
        { IwmLar::kRefuseApCountryDiffers, "ap-country-differs" },
        { IwmLar::kRefuseInvalid, "invalid" },
        { IwmLar::kRefuseRadar, "radar" },
        { IwmLar::kRefuseIndoorOnly, "indoor-only" },
        { IwmLar::kRefuseNoIr, "no-ir" },
    };
    size_t used = 0;
    buf[0] = '\0';
    for (size_t i = 0; i < nitems(names); i++) {
        if (!(why & names[i].bit))
            continue;
        int n = snprintf(buf + used, len - used, "%s%s", used ? "," : "", names[i].name);
        if (n < 0 || (size_t)n >= len - used)
            break;
        used += n;
    }
}

/*
 * The reply's channel list becomes ic_channels and sc_reg_chflags. Channels
 * of the NVM table the reply doesn't cover are cleared, as iwlwifi gives them
 * no regulatory rule.
 */
void ItlIwm::
iwm_lar_apply(struct iwm_softc *sc, uint32_t status, uint16_t mcc, uint8_t source,
              const uint32_t *channels, uint32_t n_channels)
{
    struct ieee80211com *ic = &sc->sc_ic;
    const uint8_t *table;
    size_t table_count, count, i;
    uint16_t flags16[nitems(iwm_nvm_channels_8000)];
    unsigned bss = 0;
    unsigned valid2 = 0, active2 = 0, valid5 = 0, active5 = 0, radar5 = 0;

    _Static_assert(nitems(iwm_nvm_channels) <= nitems(iwm_nvm_channels_8000),
                   "flags16 holds either table");
    if (sc->sc_device_family == IWM_DEVICE_FAMILY_7000) {
        table = iwm_nvm_channels;
        table_count = nitems(iwm_nvm_channels);
    } else {
        table = iwm_nvm_channels_8000;
        table_count = nitems(iwm_nvm_channels_8000);
    }
    /* iwlmvm: the firmware may report the world domain as 0. */
    if (mcc == 0)
        mcc = 0x3030;
    if (channels == NULL || n_channels == 0) {
        IOLog("itlwm: LAR: reply %c%c source %u (%s) status %u has no channels; map unchanged\n",
              iwm_lar_printable(mcc >> 8), iwm_lar_printable(mcc & 0xff), source,
              iwm_lar_source_name(source), status);
        return;
    }
    count = MIN((size_t)n_channels, table_count);
    for (i = 0; i < count; i++)
        flags16[i] = htole16((uint16_t)(le32toh(channels[i]) & 0xffff));

    if ((ic->ic_state == IEEE80211_S_RUN || ic->ic_state == IEEE80211_S_ASSOC) && ic->ic_bss &&
        ic->ic_bss->ni_chan && ic->ic_bss->ni_chan != IEEE80211_CHAN_ANYC)
        bss = ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan);

    iwm_init_channel_map(sc, flags16, table, count);
    for (i = count; i < table_count; i++) {
        ic->ic_channels[table[i]].ic_freq = 0;
        ic->ic_channels[table[i]].ic_flags = 0;
        sc->sc_reg_chflags[table[i]] = 0;
    }

    sc->sc_lar_applied = 1;
    sc->sc_lar_mcc = mcc;
    sc->sc_lar_src = source;
    sc->sc_lar_status = status;

    for (i = 0; i < table_count; i++) {
        uint16_t f = sc->sc_reg_chflags[table[i]];
        if (!(f & IWM_NVM_CHANNEL_VALID))
            continue;
        if (i < IWM_NUM_2GHZ_CHANNELS) {
            valid2++;
            active2 += (f & IWM_NVM_CHANNEL_ACTIVE) ? 1 : 0;
        } else {
            valid5++;
            active5 += (f & IWM_NVM_CHANNEL_ACTIVE) ? 1 : 0;
            radar5 += (f & IWM_NVM_CHANNEL_RADAR) ? 1 : 0;
        }
    }
    IOLog("itlwm: LAR: applied %c%c source %u (%s) status %u, %u of %u channels; "
          "2.4 GHz %u valid %u active; 5 GHz %u valid %u active %u radar; wifi-learned %d\n",
          iwm_lar_printable(mcc >> 8), iwm_lar_printable(mcc & 0xff), source,
          iwm_lar_source_name(source), status, (unsigned)count, (unsigned)n_channels,
          valid2, active2, valid5, active5, radar5,
          IwmLar::countryLearned(mcc, source) ? 1 : 0);
    if (bss && !(sc->sc_reg_chflags[bss] & IWM_NVM_CHANNEL_VALID))
        IOLog("itlwm: LAR: the firmware withdrew the station's channel %u\n", bss);

    static const unsigned shown[] = { 1, 6, 11, 36, 44, 48, 149, 157, 165 };
    for (i = 0; i < nitems(shown); i++) {
        unsigned ch = shown[i];
        uint16_t f = sc->sc_reg_chflags[ch];
        IOLog("itlwm: LAR:   ch %3u fw 0x%04x valid %d active %d ibss %d radar %d uniform %d "
              "indoor %d go-conc %d -> ic_flags 0x%08x\n", ch, f,
              !!(f & IWM_NVM_CHANNEL_VALID), !!(f & IWM_NVM_CHANNEL_ACTIVE),
              !!(f & IWM_NVM_CHANNEL_IBSS), !!(f & IWM_NVM_CHANNEL_RADAR),
              !!(f & IWM_NVM_CHANNEL_UNIFORM), !!(f & IWM_NVM_CHANNEL_INDOOR_ONLY),
              !!(f & IWM_NVM_CHANNEL_GO_CONCURRENT), ic->ic_channels[ch].ic_flags);
    }
    iwm_lar_log_gate(sc, "map", true);
    /* A new map can allow or withdraw the station's channel for the listener. */
    if (sc->sc_awdl_enabled)
        iwm_add_task(sc, sc->sc_nswq, &sc->awdl_task);
}

void ItlIwm::
iwm_mcc_task(void *arg)
{
    struct iwm_softc *sc = (struct iwm_softc *)arg;
    ItlIwm *that = container_of(sc, ItlIwm, com);
    int s = splnet();

    if (sc->sc_flags & IWM_FLAG_SHUTDOWN) {
        splx(s);
        return;
    }
    that->iwm_mcc_request(sc, sc->sc_mcc_notif_mcc, sc->sc_mcc_notif_src);
    splx(s);
}

/*
 * Whether LAR is in use, as iwl_mvm_is_lar_supported(): the firmware supports
 * it and, on an IWL_NVM_EXT part (the 8000 family), the NVM enables it. The
 * same condition iwm_mcc_request() checks before asking the firmware.
 */
bool ItlIwm::
iwm_lar_supported(struct iwm_softc *sc)
{
    if (!isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_LAR_SUPPORT))
        return false;
    return !(sc->sc_device_family == IWM_DEVICE_FAMILY_8000 && !sc->sc_nvm.lar_enabled);
}

/* The gate for AWDL's own channel: 0 allows, otherwise IwmLar::kRefuse* bits. */
static uint64_t
iwm_lar_uptime_us(void)
{
    uint64_t abs = 0, ns = 0;
    clock_get_uptime(&abs);
    absolutetime_to_nanoseconds(abs, &ns);
    return ns / 1000ULL;
}

uint32_t ItlIwm::
iwm_lar_awdl_refusal(struct iwm_softc *sc, unsigned ch, bool *ir_concurrent, bool *band_hint)
{
    struct ieee80211com *ic = &sc->sc_ic;
    struct ieee80211_node *ni = ic->ic_bss;
    IwmLar::GateInput in = {};

    in.staticNvm = !iwm_lar_supported(sc);
    in.mapApplied = sc->sc_lar_applied != 0;
    in.fwMcc = sc->sc_lar_mcc;
    in.fwSource = sc->sc_lar_src;
    in.associated = ic->ic_state == IEEE80211_S_RUN && ni && ni->ni_chan &&
        ni->ni_chan != IEEE80211_CHAN_ANYC;
    in.bssChannel = in.associated ? ieee80211_chan2ieee(ic, ni->ni_chan) : 0;
    in.apCountryKnown = in.associated && sc->sc_ap_cc_valid &&
        IEEE80211_ADDR_EQ(sc->sc_ap_cc_bssid, ni->ni_bssid);
    in.apCountry[0] = sc->sc_ap_cc[0];
    in.apCountry[1] = sc->sc_ap_cc[1];
    in.channel = ch;
    in.flags = ch <= IEEE80211_CHAN_MAX ? sc->sc_reg_chflags[ch] : 0;
    const IwmLar::BandHintEntry *hint = IwmLar::bandHintFind(
        sc->sc_lar_hints, iwm_lar_uptime_us(), ch, in.apCountryKnown, in.apCountry);
    if (hint) {
        in.bandHint = true;
        in.bandHintCountry[0] = hint->cc[0];
        in.bandHintCountry[1] = hint->cc[1];
    }
    return IwmLar::awdlRefusal(in, ir_concurrent, band_hint);
}

/*
 * The LAR state as IORegistry root properties, readable without logs:
 *   ioreg -l -w0 -d1 | grep ITLIwm
 * Read-only diagnostics; nothing reads them back.
 */
void ItlIwm::
iwm_lar_publish(struct iwm_softc *sc)
{
    IORegistryEntry *root = IORegistryEntry::getRegistryRoot();
    char buf[64];

    if (!root)
        return;
    root->setProperty("ITLIwmLarNvmEnabled", sc->sc_nvm.lar_enabled != 0);
    root->setProperty("ITLIwmLarCapa", isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_LAR_SUPPORT) != 0);
    root->setProperty("ITLIwmLarApplied", sc->sc_lar_applied != 0);
    root->setProperty("ITLIwmLarMode", iwm_lar_supported(sc) ? "lar" : "static-nvm");
    snprintf(buf, sizeof(buf), "%c%c", iwm_lar_printable(sc->sc_lar_mcc >> 8),
             iwm_lar_printable(sc->sc_lar_mcc & 0xff));
    root->setProperty("ITLIwmLarCountry", sc->sc_lar_applied ? buf : "--");
    root->setProperty("ITLIwmLarSource", (unsigned long long)sc->sc_lar_src, 32);
    root->setProperty("ITLIwmLarStatus", (unsigned long long)sc->sc_lar_status, 32);
    root->setProperty("ITLIwmLarRequests", (unsigned long long)sc->sc_lar_requests, 32);
    root->setProperty("ITLIwmLarNotices", (unsigned long long)sc->sc_lar_notices, 32);
    root->setProperty("ITLIwmLarSkipped", (unsigned long long)sc->sc_lar_skipped, 32);
    root->setProperty("ITLIwmLarLastError", (unsigned long long)(uint32_t)sc->sc_lar_last_err, 32);
    snprintf(buf, sizeof(buf), "%c%c", iwm_lar_printable(sc->sc_ap_cc[0]), iwm_lar_printable(sc->sc_ap_cc[1]));
    root->setProperty("ITLIwmApCountry", sc->sc_ap_cc_valid ? buf : "--");
    struct ieee80211com *ic = &sc->sc_ic;
    const uint64_t now = iwm_lar_uptime_us();
    const bool apCcValid = sc->sc_ap_cc_valid && ic->ic_state == IEEE80211_S_RUN &&
        ic->ic_bss && IEEE80211_ADDR_EQ(sc->sc_ap_cc_bssid, ic->ic_bss->ni_bssid);
    unsigned freshCcs = 0;
    const IwmLar::BandHintEntry *hint =
        IwmLar::bandHintDisplay(sc->sc_lar_hints, now, apCcValid, sc->sc_ap_cc, &freshCcs);
    if (hint) {
        const uint64_t age = now >= hint->timeUs ? (now - hint->timeUs) / 1000000ULL : 0;
        const char *state = IwmLar::bandHintFresh(*hint, now) ? "fresh" : "stale";
        if (freshCcs > 1) {
            snprintf(buf, sizeof(buf), "ch %u cc %c%c age %llus %s (%u ccs)", hint->ch,
                     iwm_lar_printable(hint->cc[0]), iwm_lar_printable(hint->cc[1]),
                     (unsigned long long)age, state, freshCcs);
        } else {
            snprintf(buf, sizeof(buf), "ch %u cc %c%c age %llus %s", hint->ch,
                     iwm_lar_printable(hint->cc[0]), iwm_lar_printable(hint->cc[1]),
                     (unsigned long long)age, state);
        }
        root->setProperty("ITLIwmLarBandHint", buf);
    } else {
        root->setProperty("ITLIwmLarBandHint", "none");
    }
    snprintf(buf, sizeof(buf), "6=0x%04x 44=0x%04x 149=0x%04x", sc->sc_reg_chflags[6],
             sc->sc_reg_chflags[44], sc->sc_reg_chflags[149]);
    root->setProperty("ITLIwmLarChannelFlags", buf);
    if (sc->sc_lar_logged_valid) {
        snprintf(buf, sizeof(buf), "6=0x%03x 44=0x%03x 149=0x%03x", sc->sc_lar_logged[0],
                 sc->sc_lar_logged[1], sc->sc_lar_logged[2]);
        root->setProperty("ITLIwmAwdlGate", buf);
    }
}

/* Logs the gate for 6, 44 and 149 when a verdict changed, or always with force. */
void ItlIwm::
iwm_lar_log_gate(struct iwm_softc *sc, const char *why, bool force)
{
    struct ieee80211com *ic = &sc->sc_ic;
    static const unsigned candidates[3] = { 6, 44, 149 };
    uint32_t verdict[3];
    bool irc[3];
    bool bh[3] = {false, false, false};
    bool changed = !sc->sc_lar_logged_valid;
    char reasons[160];
    int i;

    for (i = 0; i < 3; i++) {
        verdict[i] = iwm_lar_awdl_refusal(sc, candidates[i], &irc[i], &bh[i]);
        if (verdict[i] != sc->sc_lar_logged[i])
            changed = true;
    }
    if (!changed && !force)
        return;
    for (i = 0; i < 3; i++)
        sc->sc_lar_logged[i] = verdict[i];
    sc->sc_lar_logged_valid = 1;
    iwm_lar_publish(sc);

    const bool assoc = ic->ic_state == IEEE80211_S_RUN && ic->ic_bss && ic->ic_bss->ni_chan &&
        ic->ic_bss->ni_chan != IEEE80211_CHAN_ANYC;
    IOLog("itlwm: LAR: AWDL gate (%s, %s): fw %c%c source %u (%s)%s, station %s ch %u, AP country %c%c%s\n",
          why, iwm_lar_supported(sc) ? "lar" : "static-nvm", iwm_lar_printable(sc->sc_lar_mcc >> 8), iwm_lar_printable(sc->sc_lar_mcc & 0xff),
          sc->sc_lar_src, iwm_lar_source_name(sc->sc_lar_src), sc->sc_lar_applied ? "" : " [no map]",
          assoc ? "associated" : "not associated",
          assoc ? ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan) : 0,
          sc->sc_ap_cc_valid ? iwm_lar_printable(sc->sc_ap_cc[0]) : '-',
          sc->sc_ap_cc_valid ? iwm_lar_printable(sc->sc_ap_cc[1]) : '-',
          (sc->sc_ap_cc_valid && assoc && !IEEE80211_ADDR_EQ(sc->sc_ap_cc_bssid, ic->ic_bss->ni_bssid)) ?
          " (other BSSID)" : "");
    for (i = 0; i < 3; i++) {
        iwm_lar_reasons(verdict[i], reasons, sizeof(reasons));
        IOLog("itlwm: LAR:   ch %3u %s%s%s\n", candidates[i],
              verdict[i] ? "refused: " : "allowed", reasons,
              irc[i] ? " (GO-concurrent relaxation)" : bh[i] ? " (U-NII-3 band beacon hint)" : "");
    }
}

/*
 * Country element of a beacon or probe response from the BSS being joined or
 * joined (AUTH, ASSOC or RUN). Only read; the frame goes on unchanged.
 */
void ItlIwm::
iwm_lar_note_beacon(struct iwm_softc *sc, mbuf_t m, int chanidx)
{
    struct ieee80211com *ic = &sc->sc_ic;
    const struct ieee80211_frame *wh;
    const uint8_t *frame;
    size_t len;
    uint8_t cc[2];

    len = mbuf_len(m);
    if (len < sizeof(struct ieee80211_frame))
        return;
    frame = mtod(m, const uint8_t *);
    wh = (const struct ieee80211_frame *)frame;
    if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_MGT)
        return;
    /* v45/v61 band hint: cache any AP's U-NII-3 beacon/probe response Country IE per country. */
    if (chanidx > 0 && IwmLar::unii((unsigned)chanidx) == 4 && IwmLar::beaconCountry(frame, len, cc)) {
        const bool changed = IwmLar::bandHintRecord(
            sc->sc_lar_hints, iwm_lar_uptime_us(), (uint8_t)chanidx, cc, wh->i_addr3);
        if (changed) {
            IOLog("itlwm: LAR: U-NII-3 band hint ch %d Country IE %c%c\n", chanidx,
                  iwm_lar_printable(cc[0]), iwm_lar_printable(cc[1]));
            if (ic->ic_state == IEEE80211_S_RUN) {
                iwm_lar_log_gate(sc, "band hint", true);
                if (sc->sc_awdl_enabled)
                    iwm_add_task(sc, sc->sc_nswq, &sc->awdl_task);
            }
        }
    }
    if (ic->ic_state < IEEE80211_S_AUTH || ic->ic_bss == NULL)
        return;
    if (!IEEE80211_ADDR_EQ(wh->i_addr3, ic->ic_bss->ni_bssid))
        return;
    if (!IwmLar::beaconCountry(frame, len, cc))
        return;
    if (sc->sc_ap_cc_valid && IEEE80211_ADDR_EQ(sc->sc_ap_cc_bssid, wh->i_addr3) &&
        sc->sc_ap_cc[0] == cc[0] && sc->sc_ap_cc[1] == cc[1])
        return;
    sc->sc_ap_cc[0] = cc[0];
    sc->sc_ap_cc[1] = cc[1];
    IEEE80211_ADDR_COPY(sc->sc_ap_cc_bssid, wh->i_addr3);
    sc->sc_ap_cc_valid = 1;
    IOLog("itlwm: LAR: AP ..:%02x:%02x Country IE %c%c\n", wh->i_addr3[4], wh->i_addr3[5],
          iwm_lar_printable(cc[0]), iwm_lar_printable(cc[1]));
    iwm_lar_log_gate(sc, "AP country", true);
    /* The gate may now allow the station's channel: re-evaluate the listener on sc_nswq. */
    if (sc->sc_awdl_enabled)
        iwm_add_task(sc, sc->sc_nswq, &sc->awdl_task);
}
