<!-- Working notes written during the port, kept as they were at each step; later sections supersede earlier ones. -->

# AWDL coex port: iwx HAL → iwm HAL (Intel AC 8265, `iwlwifi-8265-36`)

Reference source: `retropineaple/ForbiddenItlwm` @ `d9f31c0` (0.6.0-beta.3), the base of this branch.
Paths below are relative to `itlwm/`.

## 0. Starting point

| | `hal_iwx/ItlIwx.cpp` | `hal_iwm/*.cpp` |
|---|---|---|
| AWDL code | ~3,700 lines with AWDL/coex references in one 21k-line file | **none** (0 matches for `awdl`) |
| Coex listener | MAC id 1 (`kAwdlCoexMacId`), PHY id 1 (`kAwdlCoexPhyId`), monitor STA + TVQM queue | n/a |

So this is a new feature on iwm, not a port of existing iwm code. The iwx code is the design reference.
Most of its protocol layer (`include/AWDL*.hpp`, `ForbiddenItlwm/AirportAWDL*.cpp`) does not depend on the HAL
and can be shared.

## 1. What the stock 8265-36 firmware actually offers

I parsed the TLVs of `firmware/iwm-8265-36` read-only (sha256 `d7d84c9b…7e5f`, `release/core33::ca7b901d`, API ver 0x24):

| Capability / API | Bit | Present | Consequence |
|---|---|---|---|
| `CAPA_LAR_SUPPORT` | 1 | yes | firmware owns the regulatory domain |
| `CAPA_LAR_SUPPORT_V3` | 73 | yes | MCC_UPDATE resp v3 |
| `CAPA_LAR_MULTI_MCC` | 29 | no | |
| `API_WIFI_MCC_UPDATE` | 9 | yes | `source_id = GET_CURRENT` valid |
| `CAPA_DQA_SUPPORT` | 12 | yes | host picks queue ids (SCD_QUEUE_CFG), not TVQM |
| `API_STA_TYPE` | 30 | yes | ADD_STA has `station_type` |
| `API_QUOTA_LOW_LATENCY` | 38 | yes | TIME_QUOTA_CMD v2 layout |
| **`CAPA_DYNAMIC_QUOTA`** | 44 | **no** | **firmware will not split airtime between bindings by itself** |
| `CAPA_CDB_SUPPORT` / `BINDING_CDB` | 40 / 39 | no | single LMAC: both channels time-share one radio |
| TLC offload | 43 | no | host rate scaling (`rs.cpp` + LQ_CMD), no firmware TLC |
| CMD_VERSIONS TLV | – | no | no `iwx_lookup_cmd_ver`-style negotiation, fixed layouts |

**Effect on the design:** iwx's own-channel ("multi") listener mode refuses to start without `DYNAMIC_QUOTA`
(`awdlCoexMultiState = "no-dynamic-quota"`, ItlIwx.cpp:15976). The MAC_CONF low-latency command (0x3) is gated
on the same bit. On 8265-36, the host has to schedule airtime between the station's binding and the listener's
binding itself, through TIME_QUOTA_CMD and/or TIME_EVENT_CMD. That is the one real architectural difference.

## 2. MAC_CONTEXT_CMD

| Aspect | iwx `awdlCoexMacSend` (15390) | iwm `iwm_mac_ctxt_cmd` (mac80211.cpp:2189) | Port work |
|---|---|---|---|
| Instances | separate MAC id 1 next to the station's | **one MAC only**; `IWM_FLAG_MAC_ACTIVE` is a single flag, `in` is always `ic_bss` | new `iwm_awdl_mac_send()`; don't reuse the guarded function |
| `mac_type` | `LISTENER` (2) | `LISTENER` only in monitor opmode, else `BSS_STA` | same constant exists (`if_iwmreg.h:3836`) |
| `tsf_id` | `TSF_ID_B` | always `TSF_ID_A` | listener must take B; `IWM_TSF_ID_B` exists |
| `node_addr` | macOS's AWDL address from the first built frame; before that a locally administered derived address | `ic_myaddr` | same logic, MODIFY when the address changes |
| `bssid_addr` | `00:25:00:ff:94:73` (AWDL BSSID) for filters 1/3, else broadcast | AP BSSID / broadcast | same |
| ACK rates | own band: OFDM 6/12/24 (`0x15`), CCK `0x0f` only on 2.4 GHz | `iwm_ack_rates` of the BSS | must follow the listener's band. Using BSS rates on a 5 GHz listener while the AP is on 2.4 GHz is wrong |
| `filter_flags` | `ACCEPT_GRP`, plus `PROMISC|CTL_AND_MGMT` only when the listener is on a different channel than the station | monitor: everything incl. `CRC32` | same rule. Promiscuous on the station's channel steals station frames (iwx note "iface108") |
| EDCA / `ac[]` | zeroed | filled from BSS EDCA | zero is fine for a listener |

## 3. TIME_EVENT_CMD / airtime scheduling

| Aspect | iwx | iwm | Port work |
|---|---|---|---|
| Used for AWDL? | **No.** Firmware schedules the two bindings via dynamic quota; optional low-latency cmd | n/a | iwm has to do this itself |
| TE plumbing | `iwx_send_time_event_cmd` (3997), session-protection cmd on newer fw | `iwm_send_time_event_cmd` (phy.cpp:303), `iwm_protect_session` | single TE only: `IWM_FLAG_TE_ACTIVE` plus one `sc_time_event_uid`. Must become a per-MAC TE table |
| Quotas | dynamic (not sent by host) | `iwm_update_quotas` (mac80211.cpp:2230) sends TIME_QUOTA v2, **one binding only** (`PHY id == binding id`, station only) | extend to two bindings: station PHY 0 and listener PHY 1, `IWM_MAX_QUOTA = 128` fragments split |

Options for iwm, simplest first:

1. **Same-channel mode (no scheduling needed).** The listener MAC goes into the station's binding (`macs[1]`), which iwx
   already supports (the `multi == false` path, ItlIwx.cpp:~16020). This works only when the associated AP is itself on
   6, 44 or 149, non-DFS, at 20/40/80 MHz without overlap issues. No TE, no quota change. **Recommended first milestone.**
2. **Static quota split.** Listener on PHY 1, its own binding, `iwm_update_quotas` gives it N of 128 fragments. This is how
   iwlmvm runs P2P plus BSS on pre-dynamic-quota firmware. Limitation: the quota session isn't phase-locked to the
   peer's AWDL availability windows, so expect poor discovery until (3).
3. **Periodic TIME_EVENT on the listener MAC.** `TE_P2P_DEVICE_DISCOVERABLE` type (already `IWM_ROC_TE_TYPE_NORMAL`), with
   `apply_time` in GP2 aligned to the peer's AW schedule (`AWDLPeerSchedule`/`AWDLSyncPrefix` give the timing),
   `interval`/`repeat` for the cadence. Most work, best fit to AWDL.

## 4. ADD_STA (listener's station)

| Aspect | iwx `awdlCoexTxSetup` (16207) | iwm `iwm_add_sta_cmd` (power.cpp:258) | Port work |
|---|---|---|---|
| sta_id | `IWX_MONITOR_STA_ID` | 0 station, 1 aux, 2 monitor (`if_iwmvar.h:726`), chosen by **opmode** | new function. In station mode, id 2 is free for the listener |
| `station_type` | `GENERAL_PURPOSE` | same when `API_STA_TYPE` | ✓ supported by fw |
| `mac_id_n_color` | listener MAC id 1 | `in->in_id` | listener MAC |
| addr | `etheranyaddr` | any/AP | any |
| Queue | **TVQM**: firmware assigns the queue after ADD_STA (`iwx_tvqm_enable_txq`) | **DQA**: host picks `qid`, enables via `iwm_enable_txq` (SCD_QUEUE_CFG), then sets `tfd_queue_msk` in ADD_STA | pick a free DQA data queue (10–31). Enable it **before** ADD_STA, as `iwm_add_aux_sta` does |
| Flags | `FAT_EN_20MHZ | MIMO_EN_SISO`, `tid_disable_tx = 0xffff` | | same |
| Teardown | flush TIDs, REMOVE_STA, reset ring; orphan ring on failure | `iwm_rm_sta_cmd` tied to `IWM_FLAG_STA_ACTIVE` | separate path, keep iwx's orphan-ring handling |
| Struct size | single layout | `sizeof(cmd)` vs `iwm_add_sta_cmd_v7` by `API_STA_TYPE` | full size on 8265-36 |

## 5. Host-side TX rate selection

| Aspect | iwx `iwx_tx_fill_cmd` (11388) | iwm `iwm_tx_fill_cmd` (mac80211.cpp:1628) | Port work |
|---|---|---|---|
| Listener frames | `awdlCoexSending` → `TX_FLAGS_CMD_RATE`, OFDM 6M for mgmt/group, 24M for unicast; HT MCS / VHT80 2SS steps when stable | mgmt/multicast → `min_ridx` from the **BSS** basic rate (can be CCK 1M) | force OFDM 6M. CCK on a 5 GHz listener is invalid |
| Unicast data | fixed HT/VHT `rate_n_flags`, new or v1 format by cmd version | `IWM_TX_CMD_FLG_STA_RATE`, which uses the station's LQ table | listener sta has **no LQ table**: always explicit `rate_n_flags`, never `STA_RATE` (or send an LQ_CMD for sta 2) |
| Rate format | v1 vs v2 negotiated (`cmdver > 8`) | **v1 only** (`RATE_MCS_HT_MSK`, `RATE_MCS_VHT_MSK`, `rs.h`) | drop the v2 branches |
| Antennas | `iwx_get_tx_ant`, 2SS only if A+B valid | `iwm_get_tx_ant` + BT coex helpers (`coex.cpp`) | use `iwm_coex_is_ant_avail` so AWDL doesn't TX on the BT-shared chain during BT activity |
| `sta_id` in TX cmd | per queue | **hard-coded `IWM_STATION_ID`** (mac80211.cpp:1852) | parameterise |
| Queue select | `monitorQueue` argument to `iwx_tx` | by AC (`IWM_DQA_MIN_MGMT_QUEUE + ac`) | add queue/sta override |
| TX power | not touched anywhere in the AWDL paths | n/a | keep it that way |

## 6. Regulatory / LAR: gaps that block the compliance constraints

These need fixing **before** any AWDL TX on iwm, and some apply to the iwx reference too.

| # | Finding | Where | Required action |
|---|---|---|---|
| R1 | **iwm never applies the LAR map after boot.** `iwm_mcc_update` only logs ("TODO: Schedule a task to send MCC_UPDATE_CMD?"). `iwm_send_update_mcc_cmd` validates the response's channel list and discards it. So the host's `ic_channels` never reflects the learned country. | scan.cpp:825, tx.cpp:452 | On `MCC_CHUB_UPDATE` notif: send MCC_UPDATE_CMD with the notified mcc + source (as iwlmvm and iwx do), feed the resp's channel flags to `iwm_init_channel_map`. Withdrawals must apply immediately. |
| R2 | **Radar is bit 4, not bit 7.** iwm/iwx call bit 7 `DFS` and map it to `IEEE80211_CHAN_DFS`; Linux names it `NVM_CHANNEL_UNIFORM` (iwl-nvm-parse.h) and uses only bit 4 (`RADAR`). | iwm mac80211.cpp:290, iwx 4194 | **Done in iwm:** bit 4 only. iwx still maps bit 7 (not touched) |
| R3 | **NVM `IBSS` bit never maps to `IEEE80211_CHAN_NOADHOC`**, so every `NOADHOC` check in the iwx AWDL code is dead. In Linux's static-NVM path (`iwl_get_channel_flags`) a clear IBSS bit means `NO_IR`, which GO-concurrent can relax; the LAR path ignores it. | both | **Done in iwm:** `NOADHOC` set on `ic_channels`; the gate treats it as `NO_IR` in static mode only |
| R4 | **Beacon hints lift `PASSIVE`** for any non-DFS channel where an ESS beacon was heard, including all of 149–161 / 36–48 from an AP's VHT80 IE. That is a host-side relaxation the firmware didn't grant. | `itl80211/openbsd/net80211/ieee80211_input.c:1936`; consumed at ItlIwx.cpp:7347 | **Don't port.** AWDL eligibility must use the firmware's `ACTIVE` flag only |
| R5 | **`-itlawdlpeercctest`** sends MCC_UPDATE with a country read from a *phone's AWDL frames*, labelled `source = WIFI`. That injects a country LAR didn't learn from an AP. | ItlIwx.cpp:8862–8876 | **Don't port** |
| R6 | "IR-concurrent": lifts NO_IR when the station is associated on the same channel or same UNII sub-band, based on the firmware's `GO_CONCURRENT` NVM bit (6). iwlmvm sets `REGULATORY_ENABLE_RELAX_NO_IR` in both LAR and non-LAR mode; cfg80211's `cfg80211_ir_permissive_check_wdev` is the rule. | ItlIwx.cpp:7344, 4208 | **Done in iwm:** decided to keep, exactly as cfg80211 (same channel or same U-NII, 165 caveat), never on radar or indoor-only |
| R7 | TX eligibility (`awdlCoexChannelEligible`) checks channel/NO_IR/DFS/active, but **not** whether a country was learned. Channel 6 can be used in world domain `ZZ`. | ItlIwx.cpp:7385 | **Done in iwm** (`iwm_lar.h`). LAR mode: Wi-Fi-learned country, associated, AP Country IE equal to it. Static-NVM mode (LAR off in NVM, as `!iwl_mvm_is_lar_supported()`): factory NVM map, associated, AP Country IE present |
| R8 | Channel set: the reference allows 6, 44, 149 at 20 MHz and 80 MHz blocks 36–48 / 149–161 (every sub-channel checked), plus whatever `fixedScheduleChannel` allows (1–13, 36–48, 149–165). | AWDLChannels.hpp:9 | Restrict the listener's own channel to exactly {6, 44, 149}. If you want 80 MHz, keep iwx's whole-block check |

The rest of the reference regulatory handling looks right: echoing the firmware's own notice back, as iwlmvm does
(`awdlCoexCountryAnswer`); the read-only `AWDLRegulatory.hpp` helpers; and dropping hints on a country change.

## 7. Single-instance state in iwm to generalise

`IWM_FLAG_MAC_ACTIVE`, `IWM_FLAG_BINDING_ACTIVE`, `IWM_FLAG_STA_ACTIVE`, `IWM_FLAG_TE_ACTIVE` (if_iwmvar.h:338–341),
`sc_time_event_uid`, `iwm_binding_cmd`'s one-MAC `macs[]`, `iwm_update_quotas`'s one binding, `tx->sta_id`.
All 3 PHY contexts are already added at init (mac80211.cpp:3442), so PHY 1 is available.

## 7a. Verified bounds for the listener (read from `hal_iwm`, no code yet)

- **Station id 2:** no host array is indexed by station id; firmware has `IWM_STATION_COUNT = 16`. Id 2 is `IWM_MONITOR_STA_ID`,
  and in station mode nothing else uses it.
- **TX queues:** `sc->txq[IWM_MAX_QUEUES]` holds **31** rings (0–30), but `IWM_DQA_MAX_DATA_QUEUE` is **31** (Linux:
  `IWL_MVM_DQA_MAX_DATA_QUEUE = 30`). Nothing uses the constant today; the listener must not. Aggregation uses 10–17
  (`IWM_FIRST_AGG_TX_QUEUE` + 8 TIDs). **Revised in section 9:** the listener uses queue 2 (`IWM_DQA_INJECT_MONITOR_QUEUE`), as
  Linux's snif station does; it's free in station mode. **18–30 is not a fallback:** `iwm_alloc_tx_ring` returns early for
  `qid > IWM_LAST_AGG_TX_QUEUE` (17), so those rings have no DMA memory. `iwm_tx` already bounds-checks `qid`.
- **TIME_QUOTA_CMD with `API_QUOTA_LOW_LATENCY` (38):** `struct iwm_time_quota_cmd` = 4 × {`id_and_color`, `quota`,
  `max_duration`, `low_latency`} (u32 each, 16 bytes) = **64 bytes**, the same as Linux `iwl_time_quota_cmd` (`TIME_QUOTA_ALLOCATION_CMD_API_S_VER_2`).
  `iwm_update_quotas` already sends this layout with `low_latency = 0`. On non-CDB firmware the 4th slot is the aux MAC, so
  station + listener fit in two slots. The quotas must sum to ≤ `IWM_MAX_QUOTA` (128). Only name a binding that has
  already been added.

## 6a. Test stick result (8265, 2026-11-21)

`ITLIwmLarNvmEnabled = No`: this card's NVM has LAR off, so Linux wouldn't use LAR either (`nvm_type == IWL_NVM_EXT`
needs `nvm_lar && tlv_lar`). Static NVM flags: 6 = `0x034b` (active, IBSS), 44 = `0x07e1` (passive, indoor-only,
GO-concurrent), 149 = `0x07c1` (passive, GO-concurrent). AP (country code redacted) on channel 161. With the static-NVM gate (v3 build)
the expected result is 6 allowed, 149 allowed via GO-concurrent (161 is in U-NII-3), 44 refused (indoor-only).

## 8. Suggested order

1. R1–R3 (LAR map applied, RADAR/IBSS mapped). Useful even without AWDL; verify with the MCC sample/IORegistry approach iwx uses.
2. Compliance gate (R7/R8), written once and shared by RX-channel choice and TX.
3. Same-channel listener: MAC id 1 (`TSF_B`, `LISTENER`) in the station's binding, sta 2 + DQA queue, fixed OFDM 6M TX. Testable when the AP is on 6/44/149.
4. Own-channel listener on PHY 1 with a two-binding TIME_QUOTA split.
5. AW-aligned periodic TIME_EVENT.

## 9. Step 3 design: same-channel listener on iwm (8265-36)

### Which firmware context

| | `LISTENER` (what the iwx reference uses) | `P2P_DEVICE` |
|---|---|---|
| Linux precedent on this generation | Monitor vif → `FW_MAC_TYPE_LISTENER` + "snif" station (`IWL_STA_GENERAL_PURPOSE`, queue `IWL_MVM_DQA_INJECT_MONITOR_QUEUE` = 2, BE FIFO, enabled before ADD_STA) with frame injection. **Only when the monitor is the sole interface:** `iwl_mvm_limits` has no monitor entry, so next to a station mac80211 keeps monitor in software and the firmware never sees a LISTENER beside a BSS_STA | In `iwl_mvm_limits` next to a station (2 channels, 3 interfaces), so Linux does run it concurrently with an associated station on 8000-series. TX is management frames only, on its broadcast station, inside a ROC time event (`TE_P2P_DEVICE_DISCOVERABLE`) |
| Fits AWDL | Continuous presence on the station's channel while bound to the same PHY; RX filter controllable; data frames possible | Present only during time events; mgmt only in Linux; data frames never exercised |
| Firmware-assert risk on 8265-36 | **Unverified.** No Linux path runs LISTENER + BSS_STA together on 8000-series firmware | Lower for action frames (Linux-exercised), unknown for data |

**Not provable from source:** whether 8265-36 accepts TX on a LISTENER that shares a binding with a BSS_STA. Plan: try
LISTENER first in small stages behind boot-args, detect asserts, and fall back to P2P_DEVICE + time events if it asserts.

### Stages (each off by default, each a separate boot-arg, each stops itself on any firmware error)

| Stage | Boot-arg | Firmware commands | Success check |
|---|---|---|---|
| 3a | `-iwmawdlmac` | MAC_CONTEXT_CMD ADD id 1: `LISTENER`, `TSF_ID_B`, `node_addr` locally administered (later macOS's AWDL address), `bssid` `00:25:00:ff:94:73`, `cck_rates 0`, `ofdm_rates 0x15` (6/12/24), `filter_flags = ACCEPT_GRP` (no promisc on the station's own channel). BINDING_CONTEXT_CMD MODIFY of the station's binding with `macs[1]` = listener. Quotas unchanged (still one binding) | Station keeps working, no firmware error, AWDL group frames counted in RX |
| 3b | `-iwmawdlsta` | `iwm_enable_txq(sta 2, qid 2, BE FIFO)`, then ADD_STA sta 2, `GENERAL_PURPOSE`, `mac_id_n_color` = listener, addr any, `tfd_queue_msk = BIT(2)`, `tid_disable_tx 0xffff`, `FAT_EN_20MHZ / MIMO_EN_SISO`. Same as Linux's snif station and iwm's own monitor-mode station. Queue 2 is free in station mode | ADD_STA status success, no error |
| 3c | `-iwmawdltx` | One AWDL action frame per sync period on qid 2 / sta 2 (see rate below), only while `iwm_lar_awdl_refusal(station channel) == 0` | TX status OK, no error; the iPhone's AWDL action frames name our address |
| 3d | (wiring) | Hand macOS's AWDL interface the RX frames and take its sync/probe frames (`itlAWDLBuildSyncProbe`, already used by iwx) | iPhone lists the Mac in AirDrop |

Same-channel means the listener runs on the **station's** channel. So the AP must be on 6, 44 or 149, and the gate must
allow that channel. **The test AP was on 161** (not a candidate). For 3a–3c, move it to 149, or join a 2.4 GHz network on 6.
On this NVM, 149 is then allowed through GO-concurrent (station on the same channel) and 6 outright.

### TX rate (no CCK on 5 GHz)

- Never `IWM_TX_CMD_FLG_STA_RATE`: sta 2 has no LQ table.
- `rate_n_flags = iwl_mvm_mac80211_idx_to_hwrate(IWL_RATE_6M_INDEX)` (OFDM 6M, PLCP 13) `| antenna`, **no `RATE_MCS_CCK_MSK`**,
  on both bands. Linux shifts every non-2.4 GHz frame past the CCK entries (`iwl_mvm_get_tx_rate`), and AWDL itself is OFDM-only.
  `iwm_tx_fill_cmd` today would use `min_ridx` from the BSS (CCK 1M on 2.4 GHz). The listener path won't go through that branch.
- Antenna: `iwm_get_tx_ant`, skipping the BT-shared chain via `iwm_coex_is_ant_avail` (the 8265 shares one antenna with BT).
- Group frames: no ACK expected; `data_retry_limit` = management default.

### Firmware-assert detection (needed before 3a)

`iwm_nic_error` / `iwm_nic_umac_error` print the error id only through `XYLog` (kprintf). Add: `IOLog` of `error_id` and
its name, plus `ITLIwmFwErrors` / `ITLIwmFwLastError` in the IORegistry, and the stage that was active. Any firmware
error while a listener stage is active disables all listener stages until the next boot (no retry loop).

### Kept from the gate

The listener is added only while the gate allows the station's channel. It's removed (MAC REMOVE after binding MODIFY,
sta 2 and queue 2 freed) on disassociation, on a channel the gate refuses, and on any map change that refuses it.

### Stage 3a as built (v4 test build)

- Boot-arg `-iwmawdlmac` (off without it). MAC id 1 `LISTENER`/`TSF_ID_B`, locally administered address, AWDL BSSID,
  ACK rates OFDM 6/12/24 (+CCK on 2.4 GHz), EDCA filled as for the station, `filter_flags = ACCEPT_GRP`. Added to the
  station's binding with BINDING MODIFY `macs = {station, listener}`; no station, queue or TX.
- Added only on `sc_nswq` (serialized with `iwm_newstate_task`) once RUN is committed and the gate allows the station's
  channel. Removed (unbind first, then MAC REMOVE) at the start of every state change, around `chan_ctxt_task`'s PHY
  update (lock + hold), on a gate refusal, and implicitly on `iwm_stop` (device reset).
- Firmware errors: the interrupt copies the LMAC/UMAC error tables (error id, blink2, ilink1/2, data1, firmware `hcmd`,
  UMAC id/blink1/blink2/cmd) and the driver's last command id; `iwm_init_task` logs and publishes them (`ITLIwmFw*`).
  Any error while the listener is active, or any listener command failure, latches it off until the next boot.
- `ITLIwmAwdlRxFrames` counts Apple AWDL action frames (category 127, OUI 00:17:f2, type 8) the firmware hands up,
  with or without the listener: compare a boot without `-iwmawdlmac` with one with it.

### Before 3b/3c

- **`txq[2]` DMA ring:** allocated at attach (`iwm_alloc_tx_ring` for qid 0–17). Still to verify at 3b: that SCD config
  for qid 2 (`iwm_enable_txq(sta 2, qid 2, BE FIFO)`) succeeds while the station's queues 5–8 are active, and that
  `iwm_rm_sta_cmd`/flush on teardown covers qid 2 (today it flushes only the station's AC queues).
- **TX antenna:** pick from `iwm_fw_valid_tx_ant()` (firmware mask ∩ `sc_nvm.valid_tx_ant`), then drop the
  BT-shared chain when `iwm_coex_is_ant_avail()` says so. Never a chain outside `valid_tx_ant`, and never 0.
- **`P2P_DEVICE` and data frames:** in Linux's `iwl_mvm_tx_skb_non_sta`, a P2P_DEVICE frame that is data goes to the
  vif's `mcast_sta`, which, as far as I can tell, is only set up for AP and IBSS. mac80211 never sends data on a P2P
  device. So data on `P2P_DEVICE` is unexercised in Linux; as a fallback it would cover AWDL action/sync frames only, and data
  would need a P2P_CLIENT/GO-style context instead. Worth confirming against `sta.c` before relying on it.
