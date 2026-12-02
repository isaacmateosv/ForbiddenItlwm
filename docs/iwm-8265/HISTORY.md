# Test history (2026-11-21 to 2026-11-22)

Every version (except the last, until tested) was booted from a USB stick on the 8265 test machine (macOS 26.7.3, 25G342). The internal EFI was never
modified. "sha256" is the kext binary (`Contents/MacOS/ForbiddenItlwm`) that was on the stick for that test. The
source for every version is the final code on this branch minus the later changes listed below; intermediate
source trees were not kept separately, so only the final tree is committed.

| Ver | Change | Result on hardware | sha256 |
|---|---|---|---|
| v1 | LAR map from MCC replies, radar/IBSS flags, learned-country gate, `IOLog` lines | Booted. No LAR lines at all; country `ZZ` | `48e96f7f942b0c3a4f9247d2931cd48217c673999b06d128d404474aedf1701f` |
| v2 | LAR state in the IORegistry; log on the "LAR disabled in NVM" path | `ITLIwmLarNvmEnabled = No`: the card's NVM has LAR off (Linux would not use LAR either) | `8de6ca91dda3c4c3f2cfc554451f3130fbc14a677b97d1a495f373b5064cf9f1` |
| v3 | Static-NVM gate mode; bit 7 is `UNIFORM`, not radar; `!IBSS` is NO_IR | Gate `6=0x000 44=0x600 149=0x000`, as predicted (6 allowed, 149 via GO-concurrent, 44 indoor-only) | `3811307117b7012d3a50b26f7a5c5d9895a2893c071f681db60916eebcdf89c1` |
| v4 | Firmware error capture; stage 3a: `LISTENER` MAC in the station's binding (`-iwmawdlmac`); AWDL RX counter | Listener active on 149 beside the station, no firmware error; Wi-Fi off/on teardown clean (adds 2, removes 1); thousands of AWDL action frames heard | `9d92ff09009460b8911374506ccca4d68d6c28793dfb345e8e4aaabfb98546d2` |
| v5 | 3b station/queue 2, 3c sync TX at OFDM 6M, 3d RX hand-off; BTLEAdvFixup and the tested boot-args on the stick | **Kernel panic** `nic locks counter 0`: `iwm_enable_txq()` called without the NIC lock | `7a017511004b52bb2300d6abee45f6ca28fa6d2cae4e3924b923b3b31106c922` |
| v6 | NIC lock around `iwm_enable_txq()` | Booted, no panic; `awdl0` up, peer created, RX forwarded; TX `notready` on every tick | `2453aa1124804e6299e4c1ee150f5e3cc30ee68d13bdbeecc7462e3f2bd67264` |
| v7 | Sync frame built inside the command gate (the Airport layer refuses outside it) | TX working: built = sent = ok 2065, fail 0; no firmware error | `f232f31215ec05599d427486cd5a8c8bdc6ecd9f1b2bcf53caa646744775af71` |
| v8 | Data path (ServiceTransmit/BuildTransmit, ObserveData); two-channel mode (PHY 1 at 20 MHz, own binding, `TIME_QUOTA` 64/128); PHY 1 never inherits the station's width | Both modes run without errors (quota sends, err 0). The iPhone does not list the Mac | `53cca8da4e01570aaf62e0bb8b141d11c74a406f89bdff4ac0162a3b55c55d9d` |
| v9 | Per-frame diagnostics: TX ACK/no-ACK per kind, RX unicast/group split | No unicast in either direction; only group data | `8a1d814e3803d8214268528d6c26f368ae82b71d66b90750c5b40baa5ce6b947` |
| v10 | Listener commands retry `ENOSPC` (command slot busy) instead of latching off | Same-channel A/B on 149: iPhone heard (action + 18 group data frames), macOS answers with group frames, no unicast ever; not a presence/timing problem | `cf043c8d5ee6096415536e70df5ac689f78c2aad1f4496ffbce0fea4bfd67101` |
| v11 | iwx's service-record merge (`-itlawdlsvcmerge`) ported to iwm RX | First run: nothing to merge. **Second run, all three devices on one ch-149 network (same-channel): Finder on the Hackintosh listed an iPhone 6s and sent it 2 files**; data rx 205 / tx 355, unicast ACKed 259, unicast to us 194, merge 784 frames / 2352 records, no firmware error. Still not working: the iPhone and a newer Mac don't list the Hackintosh, and it doesn't list the newer Mac | `342ece7d91e776a9e9887323f81e783451bf772fb40c2771e139b0a038d6485f` |
| v12 | Peer action-frame diagnostics (`ITLIwmAwdlPeerFrames`): PSF/MIF subtypes, TLV 6/2 presence, AWDL version, distinct senders | Not booted (v11's milestone came first) | `34e2e692bcf1ad7e7661bcb47ac34f575829e8bc1ea3aa6c3dbbb518549c474a` |
| v13 | Service cache per peer (iwx's single cache reset on every frame with two devices); frames `awdl0`'s parser refuses are counted (`ITLIwmAwdlRxReject`, per sender) and not forwarded; sync every 45 ms idle / 100 ms with data (iwx pacing); queue-2 caps 96 data / 112 sync | Not tested yet | `e37cc18a7000c75ec24502ca3a1e21b08a7e721d968a7ffcaea013f9cbc4872a` |
| v14 | BTLEAdvFixup: Amossella/continuity-latitude-5580's extended-to-legacy advertising translator (`-btleadvlegacy`) for the 8265's Bluetooth 4.2 controller, merged with this tree's LE data length fix in one `IOUSBHostPipe::io` hook; extended scanning/connection `bluetoothd` patches off in legacy mode. Wi-Fi kext = v13 | Not tested yet | BTLEAdvFixup `ff142750fd5dec67077450c96e093a979394abc498ce2a22b68959a7d52bb74c` |
| v15 | net80211 block-ack fix: `ieee80211_input_ba_gap_timeout()` returns when the session's reorder buffer is gone (checked before and under splnet), and `ieee80211_addba_req_refuse()` cancels `ba_to`/`ba_gap_to` before freeing the buffer, as the DELBA paths do. Found by symbolicating two identical panics of the stock AirportItlwm 2.4 (UUID `D55ACF5B…`) at `ieee80211_input_ba_gap_timeout + 87` (`cmpq $0, (ba_buf + head*24)` with `ba_buf` NULL), during heavy RX with Bluetooth on. Same code in this tree. Staged with v14's BTLEAdvFixup | Booted cleanly: `ITLIwmAwdlRxRefused = 0`, `noroom = 0`, 4 peers decoded (`rej 0`), `BTLEAdvLegacy` active on ch 149 (`EnableOk = 3103`, `Rotations = 2751`, `EnabledSets = 3`, 0 failures). Hit LMAC assert `0x00000edc ADVANCED_SYSASSERT` (`data1 0x200`, `host 0x4e` `IWM_LQ_CMD`) after ch 40 → 149 transition and latched AWDL off; peers still did not list the Mac | `573b33eba589748471289aaba8ebdd64f1905bc7cc49f2d0096c7a82f971ee2c` |
| v16 | `hal_iwm`: fix `iwm_update_sched()` hardcoding `IWM_STATION_ID` instead of `sta_id` (and reading `sec_ctl` from `cmd[0]` instead of `cmd[cur].data`), skip BSS `PROT_REQUIRE` on listener frames, close `sc_awdl_sta_active` inside the main command gate before teardown flush/remove (fixes TX-vs-teardown race with `iwm_chan_ctxt_task`), keep queue-2 caps below `IWM_FRAME_LIMIT` (`48`/`56` vs 64), port `-itlawdlawsync` multi-peer AW wake + 2 ms/20 ms tick pacing, and expand `collect-lar.sh` diagnostics (MI/Sync/DataDelivered/LinkQuality/bluetoothd advertisers). Staged with v14/v15's `BTLEAdvFixup` | Staged on USB, not tested yet | `ae91ba83ee8481c80c7052dab5508d5d6ebedc7e8a444b5aaec9fed13493d786` |

Other inputs: BTLEAdvFixup built from this tree against the Lilu 1.7.2 DEBUG SDK, sha256
`cda1a4ccfe6d704c9755a5859b7902b4e8ef7b625941c69134bdd8e14dde1412`; MacKernelSDK `3f75008`; firmware
`iwm-8265-36` sha256 `d7d84c9b6a3b1976acb97a2bec7102e24a6b5d794110c0dcbd107ab5d9877e5f`.

## Findings worth keeping

- The 8265-36 firmware has no `DYNAMIC_QUOTA` (capability 44), so two channels need host `TIME_QUOTA` splits.
- A `LISTENER` MAC can share a binding with a `BSS_STA`, and transmit through its own general-purpose station on queue 2,
  on this firmware without asserting (v4–v10). Linux never runs this combination.
- Queues 18–30 have no DMA ring in iwm (`iwm_alloc_tx_ring` stops at 17); queue 2 has one.
- The Airport layer's AWDL entry points (`itlAWDLBuildSyncProbe`, `BuildTransmit`, `ServiceTransmit`, `ObserveData`)
  return "not ready" outside the controller's command gate.
- With full-time presence on the iPhone's channel the iPhone still never sends unicast: the open question is what it
  needs to treat the Mac as an AirDrop peer (v11's service merge found no service records to merge; v12 shows what the peers' frames do carry).

Reports for each test: [`logs/`](logs/) (MAC/IPv6 addresses, partial BSSIDs and the AP's country redacted).
