# Test history (November–December 2026)

Hardware results below refer to the 8265 test machine (macOS 26.7.3, 25G342) booted from USB. The internal EFI
was never modified. The hashes identify the kext executables. The earliest builds share a source snapshot.
Later milestones have individual commits on this branch.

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
| v16 | `hal_iwm`: fix `iwm_update_sched()` hardcoding `IWM_STATION_ID` instead of `sta_id` (and reading `sec_ctl` from `cmd[0]` instead of `cmd[cur].data`), skip BSS `PROT_REQUIRE` on listener frames, close `sc_awdl_sta_active` inside the main command gate before teardown flush/remove (fixes TX-vs-teardown race with `iwm_chan_ctxt_task`), keep queue-2 caps below `IWM_FRAME_LIMIT` (`48`/`56` vs 64), port `-itlawdlawsync` multi-peer AW wake + 2 ms/20 ms tick pacing, and expand `collect-lar.sh` diagnostics (MI/Sync/DataDelivered/LinkQuality/bluetoothd advertisers). Staged with v14/v15's `BTLEAdvFixup` | **Bidirectional AirDrop verified (sent to 2 peers + received on the Yoga 920), including in `two-channel` ch 6 mode (`share 64/128`, AP ch 5) and ch 149:** `sharingd` `3/3` transfers completed, `firstDiscoveryMs = 29.84 ms`, `ITLIwmAwdlAwSync = "on heard 5140 sent 4157"`, `tx-ucast ack 3831 noack 35` (99.1%), `rx 4317 rx-bad 0`, `ItlwmAWDLDataDelivered = 4304` (confirmed `% 16` publish throttle, 0 failures), `ItlwmAWDLMiState = "on"`, `LinkQuality = 100`, **0 firmware asserts** across 3 MAC adds / 2 removes and 28,951+ TX OK | `ae91ba83ee8481c80c7052dab5508d5d6ebedc7e8a444b5aaec9fed13493d786` |
| v17 | `hal_iwm` stability hardening: don't arm Wi-Fi watchdog `sc_tx_timer[2]` on AWDL listener TX (and clear it + `sc_awdl_slot_kind` on `iwm_awdl_sta_remove`), isolate station antenna-toggle from queue-2 AWDL no-ACKs, immediately re-add in `iwm_awdl_mac_update()` after a channel/mode change instead of staying off until the next trigger, clear `sc_awdl_last_op` in `iwm_stop()`, guard `MAC MODIFY` and timer rearm with `!IWM_FLAG_SHUTDOWN`, and add `iwm_fw_error_capture()` to `iwm_intr_msix()`. USB `config.plist`: `PowerTimeoutKernelPanic = false` to restore Tahoe Skywalk QUIC pacing (`enable_netagent = 1`) and trimmed 8 dead `hal_iwx`-only boot-args | Booted cleanly: `enable_netagent = 1`, `net.filter_state` clear, `BTLEAdvLegacy EnableOk = 1994 / 0 fail / Rotations = 1915`, **0 firmware asserts**, 2 Apple peers decoded (`rej 0`). On 2.4 GHz AP ch 5 (`two-channel` ch 6), TCP+TLS+`POST /Discover 200 OK` succeeded, but unicast ACK rate dropped to 71% (`166/67`) because data TX fired outside peers' brief ch 6 AWs | `77c680a1111eff3bf9a4f617e9bcc8a9cb9895c90d16922c9feea2c670ee53a7` |
| v18 | `hal_iwm`: port `hal_iwx`'s `iface161` peer-schedule `sendGate` (`PeerSchedules<4>::gateClosedFor`, bounded 450 ms / AW ceiling, opt-out `-itlawdlcoexnogate`, `ITLIwmAwdlGateHold` telemetry) | **5 GHz `same-channel` ch 149 worked flawlessly:** `+2342` unicast ACKed vs `40` noack (**98.3% ACK**), `+1648` RX data, `+4039` peer frames (`rej 0`), `BTLEAdvLegacy EnableOk = 7481 / 0 fail`, **0 firmware asserts** across 7 channel/quota transitions. On 5 GHz `two-channel` (ch 161/149), `sendGate` collided with the 50/50 `TIME_QUOTA` split (`away 56823 / forced 126`) and stalled `ASK` TLS handshakes | `e19ce6c09f939762ac52e97f53e867f9bf58758482d32f4e0558e56ee35433e7` |
| v19 | `hal_iwm`: restrict `sendGate` to `same-channel` mode (`!sc->sc_awdl_multi`) with queued TX (`itlAWDLTransmitQueued() != 0`), and separate sent (`2`) vs held (`1`) returns from `iwm_awdl_data_pump()` so held frames never suppress AW-timed sync frames | Booted cleanly (`holds 0`, `0` firmware asserts, `LinkQuality = 100`). Live 10 ms gateway RTT measurement on 5 GHz `two-channel` (ch 161 → ch 149) revealed the real root cause: static `64/128` quota creates a 42 ms AP-channel blackout every 102 ms (exceeding ~5 ms 802.11 retry burst), while un-gated TX hit `23.7%` `0x83` no-ACK (`723/225`) and `sharingd` `DISCOVER` timed out at 5.0 s despite 5 ms on-channel RTT | `6da92ce238bb75cdc5233c7c3ea4f915e9541f0e9f4b55d136d47ce99518d461` |
| v20 | `hal_iwm`: demand-driven two-channel `TIME_QUOTA` boost (`64/128` idle → `104/128` AWDL / `24/128` station during active AirDrop data with 12 s hold, modeled on Linux `v5.15` `iwlwifi/mvm/quota.c`), `Away`-only `sendGate` in `two-channel` mode (`allowDoze = !sc_awdl_multi`), 2×2 MIMO RX chains (`chains, chains`) on PHY 1 matching PHY 0, and 2 s periodic IORegistry publish | Booted cleanly (`0` firmware asserts, `0` quota errors across 7 boost cycles, `BTLEAdvLegacy EnableOk = 4373 / 0 fail`). On `Archer_5G` (ch 161 → 149/20), TX ACK jumped to **93.9%** (`216/14`) and one 37.8 KB Mac → iPhone send succeeded, **but** iPhone → Mac stalled on TLS ClientHello (`C1`/`C5`/`C9`) and Mac → iPhone hit 7× `DISCOVER` timeouts (`C10` lost 5,158 bytes in RX while tiny 20 MHz SYNs arrived in 3–10 ms). Root-caused to `-itlawdlcaps` advertising **HT 40 MHz (`0x6f`) + VHT 80 MHz (`TLV 17`)** in both MI and PSF frames while `PHY 1` was tuned to **20 MHz** (mandatory on `149/20` beside `161/80` per upstream #26, and on `6/20` for 2.4 GHz), making 40/80 MHz peer packets invisible to the 20 MHz receiver | `49d9bc72ac8989559c8c812e5a92041e2d0d261f28354a941f5c0bdee87d4fd4` |
| v21 | Width-matched AWDL HT/VHT advertisement (`itlIwmAwdlWidth` + `itlAWDLForce20MHz()` + `force20MHz` in `AWDLPeerProbe.hpp`): when `hal_iwm`'s active AWDL PHY is 20 MHz (`two-channel` `149/20` or `6/20`, or 20 MHz `same-channel`), strip `TLV 17` (VHT 80 MHz) and clear HT 40 MHz/SGI40 bits in `TLV 7` (`0x2d` vs `0x6f`, keeping 2×2 MIMO) in both MI and PSF frames while preserving full 80 MHz VHT on `same-channel` `149/80`; trigger two-channel `TIME_QUOTA` `104/128` boost immediately on peer `TLV 2` (AirDrop service) action frames via `sc_awdl_last_peer_svc_us` without suppressing AW-timed sync frames; publish `ITLIwmAwdlWidth` and `ITLIwmAwdlRxRate` (`leg/ht20/ht40/vht20/vht40/vht80`) | Staged on USB, ready for `Archer_5G` (5 GHz `161 → 149/20`) and `Archer` (2.4 GHz `5 → 6/20`) verification | `7c0f73bec0da6358195e4b5e42583507082f4e6573948f17acffd54ec37f0181` |
| v22–v43 | See `git log` on this branch (per-version commit messages carry the change and test result) | | |
| v44 | `hal_iwm`: the two-channel `en0-bulk` quota tier (20/128 to the listener) is driven only by en0 data frames whose far end is a LAN peer (RFC1918/169.254 IPv4, IPv6 link-local/ULA), the shape of AirDrop's multipath en0 path; internet downloads on en0 no longer starve an awdl0-only transfer into `postPeerAbsence` (v43 stalled at 85 MB this way). Telemetry: `en0-lan` in `ITLIwmAwdlQuota` | Peer-to-Hackintosh 110 MB in ~24 s (peak ~10 MB/s on the LAN path), `en0-bulk` engaged only during real LAN frames and handed back in 2 s, 0 QUIC underflow, 0 firmware errors | `c568d0ce19c9b836778714946cbd3ee468ea00203dd6a5d1c30afed84c3bd0c4` |
| v45 | `hal_iwm`: user-chosen relaxation, U-NII-3 band beacon hint: in static-NVM mode ch 149 (`GO_CONCURRENT`, NO_IR only from the factory map) may be used while associated on any band when an AP beaconing in U-NII-3 advertised the same Country IE as the associated AP within 30 min. Radar, indoor-only (44) and LAR mode never relaxed. `ITLIwmLarBandHint` | Hint fresh from an AP on ch 161, gate `149=0x000`, transfer above ran on v45. Sending needed AirDrop "Everyone" until v46 | `b82f74536ea83b2b` (UUID `D2076F29-7382-30E6-955E-F777442E0794`) |
| v46 | BTLEAdvFixup: Intel 4.x controllers apply LE Set Scan Enable `Filter_Duplicates` for the whole scan (one report per device until a rescan), so sharingd kept logging `Lost BLE device` and stopping the Contacts Only AirDrop server mid-request. The filter is cleared on the way to the controller (bluetoothd de-duplicates in software); `-btlekeepdupfilter` opts out; counter `BTLEAdvScanDupOff`. Wi-Fi kext = v45 | Had no effect: bluetoothd's command buffer is a read-only descriptor, so the in-place write never happened (`BTLEAdvScanDupOff` absent). Logs confirmed the mechanism: 6–12 advertising events per 10 s scan, and the peer's AirDrop advertisement reached sharingd once in 25 min | BTLEAdvFixup `c45f9519861ac835fec9ca6dc0560ae8990752810b89dc74eab554735074c42b` |
| v47 | BTLEAdvFixup: (1) scan-enable rewrite sent as a copy through the translator's replacement path (same opcode, so its Command Complete still matches); (2) LE Set Scan Parameters with a window under 25% of the interval (bluetoothd's 300 ms / 30 ms) raised to 50%, higher-duty scans untouched (`BTLEAdvScanDutyUp`); (3) the AirDrop advertising set (Apple manufacturer data, Continuity TLV 0x05) gets every other rotation turn and at most a 100 ms legacy interval (`AirDropTurns`), approximating a Bluetooth 5 Mac's concurrent sets on a one-set 4.2 controller. `-btlekeepdupfilter` disables (1) and (2). Wi-Fi kext = v45 | All three counters moved (`BTLEAdvScanDupOff` 188, `BTLEAdvScanDutyUp` 191, `AirDropTurns` 222); sharingd's NearbyInfo now sees many nearby devices per minute. Yoga → iPhone 6s: discovered over AWDL in about 9 s, Ask accepted in 1 s, then the TCP upload over awdl0 crawled (about 3 MB in 47 s, repeated retransmits) until the 6s reset the connection. Bluetooth stayed off after the first dark wake: not BTLEAdvFixup but bluetoothd's USB discovery failing on the fingerprint sensor held exclusively by yogafpd (fixed in yoga-fp) | BTLEAdvFixup `0ce8680d7d77645d534886b31925d4766c534ebd443b53bae71ab4409346d824` |
| v48 | `hal_iwm` diagnostics only, no behaviour change: per nearby peer, `ITLIwmAwdlPeerSched` shows whether its sync (TLV 4) and channel sequence (TLV 18) parse, the reason and raw TLV 18 header when refused, the last parsed 16-entry sequence and how many entries are on our channel, and unicast data TX ok/noack/other. A refused schedule leaves the peer without a send gate (frames go out while it may be off our channel), the leading hypothesis for the iPhone 6s's crawling awdl0 upload | Every peer's schedule parsed (`sync N/0`); the 6s (`..:88:eb`) is on 149 in 3 of 16 entries and ACKed 305 of 340 unicast frames. Both sends failed at `Bonjour discovery timed out` (46 s): TCP SYN retransmitted, handshake 2.4 s, RTT 0.5 s, sharingd reconnecting every ~5 s, while the quota stayed at the 36/128 peer tier | ForbiddenItlwm `992d07da5a2c3c8389e0fabce591fd406d7141a9c19e7dc2d1891cf651474c23` (UUID `4CE3E0A4-C166-3BBE-9C3A-0B5263B8B158`) |
| v49 | `hal_iwm`: unicast AWDL data with a peer (TX to it, or RX addressed to us) within 2 s selects the active two-channel tier (84/128 on the listener), except while AirDrop's en0 LAN path carries the transfer (v44's en0-bulk split stays). A slow handshake with a sparse peer never reached the 6 frames/s bulk threshold, so it sat at 36/128 and overlapped the 6s's 3-of-16 presence too rarely to finish Discover | The 6s now discovers and accepts (Ask 1-3 s) and the upload starts (6s ACKed ~99% of 12,967 frames), but both uploads died after a few seconds with one TCP segment retransmitted 12 times: at 12:36:18.95 the station dropped off the home network (ch 157, involuntary link down) and AWDL stops with the station; the 12:29 stall had no visible trigger | ForbiddenItlwm `4213a737fd5df26866fb3b5ccb022d9179041dc8de81514eec9ecae9dcb0f46c` (UUID `8A1E3587-A3A4-3A03-993D-B96A3E9C0AF5`) |
| v50 | `hal_iwm`: station-link guard. A firmware missed-beacons report while AWDL is active drops the listener to the idle tier (75% station) for 3 s, over the bulk, unicast and setup tiers, so net80211's directed probe on beacon loss is answered on the AP's channel. New `ITLIwmAwdlInfra`: missed-beacon reports, max consecutive, guard activations, probes, and for each station drop the tier it happened at and how long after the last miss | On ch 149 (`same-channel`) the 6s acknowledged a whole 104.8 MB video in 34.4 s and 61.8 s; on ch 157 (`two-channel`) in about 95 s. A 1.2 MB photo on ch 124 was delivered. The videos were never confirmed (see December 22 and 23 below). The guard was never needed: 0 missed-beacon reports, and the network drops in these tests were voluntary switches | ForbiddenItlwm `ec4c65f405c7de33d191f987fd574ece0c0f57d65464a8583155f59c5a81feea` (UUID `81CA7050-F148-30F7-860B-186EE3A5E85D`) |
| v51 | BTLEAdvFixup 0.9.4: `bluetoothd` and `BlueTool` survive macOS re-reading a page next to a patched one (`SealHook`, `SealFixed`, `SealRefused` in `BTLEAdvLegacy`); `bluetoothd` keeps looking for the USB controller after a failed start; the translator and `bluetoothd` take turns (see December 22 and 23 below). Wi-Fi kext = v50 | Never booted: v52 replaced it on the stick first | BTLEAdvFixup `893064af233f65f4da2c0b2595509cd0bdc56cf3dd6c68934dbcc3322a9fb74c` (UUID `49C8E1B0-055E-3C3C-8B7D-F0889BA4EE7D`) |
| v52 | BTLEAdvFixup 0.9.5: the legacy translator starts empty with every controller it hasn't talked to before, so after a wake it no longer sends its commands into the firmware load; `Controllers` and `SetsLeft` in `BTLEAdvLegacy` count this. Two clock flaws of 0.9.4 fixed: an HCI Reset, or a command sent while the timer waited for the lock, could be forgotten early. Everything from v51. Wi-Fi kext = v50 | Booted on December 23. Pages next to a patched one can be read again: `BlueTool` 3 of 3, `bluetoothd` 63 of 63 (`SealFixed` 66, no error 94). But that same test then got `bluetoothd` killed five times and `BlueTool` once, over their code signatures, and Bluetooth stayed off (second half of cause 1 below). A wake was not tried | BTLEAdvFixup `bc38ed09e938da6fb68b80d4f2aeeddc950b51e08ddcd3bc53b746538e228b3a` (UUID `37D64849-4833-396B-9155-894F29C483FB`) |
| v53 | BTLEAdvFixup 0.9.6: when the kernel checks the code signature of a patched page again, it gets the page's original, so nobody is killed over it (`SignFixed`, `SignRefused` in `BTLEAdvLegacy`). The legacy translator stops after five failed sends in a row and waits for the next command, instead of trying 50 times a second while `bluetoothd` is gone (`OwnGaveUp`). Everything from v52. Wi-Fi kext = v50 | Cold boot on December 24: Bluetooth on, no crash. Crash test passed: 24 pages next to a patched one dropped and read again (`BlueTool` 3, `bluetoothd` 21), `SealFixed` 24, `SignFixed` 24, none refused, nothing killed, `bluetoothd` still the same process. First sleep, December 24, 01:33: the firmware loaded cleanly after the wake, but Bluetooth was off for 2 min 7 s (cause 5 below). The sends to the 6s are still open. The finished kexts' own hooks, run outside the kernel on the real programs: 0.9.3 couldn't read 21 of 21 pages again, 0.9.5 got the program killed 24 of 24 times, 0.9.6 neither | BTLEAdvFixup `faa5f441b4283935ec50bbb83ce2ff41d3e185b59d10a9942d6ea3d3c9e9d57c` (UUID `0CF76EF8-3769-3278-B063-3165413B9F6E`) |
| v54 | BTLEAdvFixup 0.9.7: `bluetoothd` always ends itself when the controller it has open disappears, as at every wake here, and launchd starts a new one, which finds it again. Before, that took a USB error, which doesn't come after some wakes (cause 5 below; `RemovedPatched` in `BTLEAdvLegacy`, `-btlenorestart`). Everything from v53. ForbiddenItlwm, `hal_iwm` (December 24 below): while macOS looks for a device over AWDL (it sends multicast on `awdl0`), the listener gets 64 of 128 instead of 20 or 32. In two-channel mode, if nobody answers, it also visits channel 6 for 2.3 s at a time, at most four times per search (twice after eight visits in vain), and stays for a nearby device that isn't on the main channel. A smaller share is sent only after 3 s, and a step of up to 4 of 128 not at all. A listener add that fails because the command ring is busy is tried again. `ITLIwmAwdlPeerHeard`, `ITLIwmAwdlSearch`, `-iwmawdlnovisit` | Cold boot on December 25: both halves loaded, no firmware error, not latched. 21 listener adds in 40 minutes with 10 visits to channel 6, all in vain, without an error. A send to a Mac worked; a large file from that Mac did not (December 25 below, an old bug, not v54's). iPhone 6s and wakes not tested. Wi-Fi: host tests (`iwm_awdl_mac`). Bluetooth: `bluetoothd`'s own code for a controller that disappears, run outside the system: without the patch it goes on, and the next command returns 1205; with it the process ends with status 1. When another controller disappears, nothing is open, some other message comes or Bluetooth is turned off, it does the same as before | ForbiddenItlwm `34c81afa3bbe9e3a518ee2eaf1174c9fec8ce314425a289a93ef1ae8471d2885` (UUID `8A6EA373-2B6F-3090-83A1-8C956BB4B09B`), BTLEAdvFixup `76cb883a13dbc73a2fceaa0c3d2fc616d18a9b1e9e9c28916e2cb296071b77a4` (UUID `E6FD96F0-A3A9-34A5-B74A-02BD842F221A`) |
| v55 | `hal_iwm`: only frames from the access point to this station reach net80211 (`IwmAwdl::stationRx`). AWDL peers' data used to move the access point's Block Ack window, which cut ordinary home network traffic off for minutes (December 25 below). New `ITLIwmStationRx`: frames kept out, and where the home network's frames are dropped. Everything from v54 | Cold boot on December 25: loaded, no firmware error, not latched. An iPhone 15 Pro and a Mac sent the same 1.28 GB file: 4 min 14 s and 3 min 7 s, and the router answered pings throughout (`window below` stayed 0). Both began with a slow phase on `awdl0` (December 25, later). iPhone 6s and wakes not tested. Host tests: `iwm_station_rx_window` runs net80211's own window code beside an AWDL transfer. Without the filter 0 of 300 frames from the access point arrive afterwards, with it all 300 | ForbiddenItlwm `b5c439ae4324f187edde3e3dd5b6837cd39951cf97d048e5109cd1ec490ffd1f` (UUID `750F2348-CFD2-3282-A206-A3F8CFD59F5E`), BTLEAdvFixup = v54 |
| v56 | `hal_iwm`: the Block Ack peer's AWDL data goes to `awdl0` in order (`IwmAwdl::RxOrder`): retried subframes used to arrive after their successors. A gap is waited for 100 ms at most, late frames still go up. New `ITLIwmAwdlOrder`; boot argument `-iwmawdlnoorder` switches it off. Everything from v55 | Cold boot on December 25: loaded, no firmware error. Its effect on speed isn't measured: no transfer began (December 25, later still), and 18 minutes after the boot a `TIME_QUOTA` without a reply latched the listener off. Host tests (`iwm_awdl_mac`): 60000 frames with 8% retried, 4328 look lost to the sender before, 0 after, none missing | ForbiddenItlwm `f4238fde002269a726c3f9958ff1181d411c36d65c3f376d6350caa544ddb36e` (UUID `ABE7DF86-A0BC-3564-80AC-81E544E1A8F6`), BTLEAdvFixup = v55 |
| v57 | `hal_iwm`: a `TIME_QUOTA` whose reply doesn't come within 2 s is sent again instead of latching the listener off until the next boot (live changes allow four retries, setup and removal one, and a firmware error still latches). When there is no memory for a new RX buffer, only the frames in the old one are dropped, not the command replies behind them. New: `lost` in `ITLIwmAwdlQuota`, `kept` in `ITLIwmCmdRing`. Everything from v56 | Cold boot on December 26. Both loaded UUIDs and USB binary hashes match. Three wired receives completed, two starting on AWDL. The first stalled on the LAN until USB took over. A separate 39.4 MB receive completed over Wi-Fi. No latch, quota timeout or RX allocation failure recorded. The retry and wake fixes still need hardware evidence. Host tests passed all 44 parts. | ForbiddenItlwm `c26dad3dd3d2fc2e8e0bd6e758a644be43178ce548cadc970e8404184493c608` (UUID `1A88448E-F04F-3E0B-9847-DC6E7BDADD05`), BTLEAdvFixup = v56 |
| v58 | `hal_iwm` accepts valid 20-byte single-TID Block Ack Requests from the active AWDL peer. Reordering waits 32 ms for a gap by default. A second peer cannot silently replace a busy Block Ack session. New `ITLIwmAwdlGaps` and `ITLIwmRxDrops` diagnostics | Cold boot on December 26: 10/10 wireless transfers passed across Mac B, iPhone 15 Pro, and iPhone 6s (4/4 pre-sleep, 6/6 post-wake after 3 Clamshell sleeps). Mac B 1.28 GB finished in 2 min 18 s (9.24 MB/s, 49 s faster than v55); iPhone 15 Pro 284.7 MB post-wake in 44.9 s (6.43 MB/s). v57 TIME_QUOTA retry proven (lost 1, recovered cleanly); v58 BAR handling proven (bar 1076, moved 815, released 1900, busy 46). 0 HW RX drops, 0 beacon misses, window below 0. Direct awdl0-only TCP (iPhone 6s) stayed ~100–220 KB/s due to two-channel 84/128 hop stalls. | ForbiddenItlwm `f82bf0de74fc10b72f7f632397943ef7f6ef7eecb847e0ae737f4f0c7159341e` (UUID `1B95ED20-1102-3DB7-8EB1-22030794D38A`), BTLEAdvFixup = v57 |
| v59 | `hal_iwm`: guarded `104/128` two-channel `bulk` quota tier (`kQuotaLevelBulk`, 81.25% AWDL / 18.75% station) during sustained `awdl0` bulk when `en0` is quiet (`!en0Bulk && !en0Heavy`). Caps at `84/128` for 30 s after any missed station beacon (`kQuotaBulkCoolUS`), drops immediately on `kQuotaInfraGuardUS` or heavy `en0` LAN traffic, keeps low-latency preemption off the listener, and adds `-iwmawdlnobulkquota` escape hatch | Cold boot on December 28: same-SSID iPhone 15 Pro 16.3 MB in 3.4 s (5.24 MB/s, `en0`) and wired 16.3 MB in 1.1 s (15.5 MB/s); `104/128` `bulk` tier ran with 0 quota errors and 0 beacon misses. Cross-SSID pure-`awdl0` uncovered pre-existing v40 bug: 48/63 ADDBA sessions accepted with `filt-off=0` (`PROMISC` on, HW Block ACK off) during sparse handshakes; fixed in v60. | ForbiddenItlwm `5d0fa15f531b559f5fd5e5fdc6d33392868d5bc76c31c8b859478682d45231a9` (UUID `F615D316-5566-3088-AAB2-C9A8F1DBCC21`), BTLEAdvFixup = v58 |
| v60 | `hal_iwm`: add `baAckAllowed(awdlBulk, en0Bulk)` (`awdlBulk \|\| !en0Bulk`) and pass it to both `baFilterOffWanted()` sites in `iwm_awdl_ba_handle()` so hardware Block ACK (`filt-off=1`) stays active during sparse `awdl0` handshakes (Rapport `PairVerify` / QUIC Initial) while still restoring `PROMISC` after 5 s idle or during `en0`-only multipath. Everything from v59 | Cold boot on December 28: `filt-off=1` activated immediately on ADDBA; a 6.2 MB video completed 100% over pure `awdl0` in 8.8 s (~740 KB/s payload, 1.2 MB/s peak) with `104/128` `bulk` tier, 0 quota errors, and 0 latches — even while forced onto 2.4 GHz ch 6. Uncovered v45 single-slot band-hint clobber: a differently-configured neighbor AP's Country IE on U-NII-3 overwrote the matching-country hint and kicked AWDL off ch 149 onto ch 6 (fixed in v61). | ForbiddenItlwm `27987abf6973d9b960fb7b478dc8d5fde55133548af81a9b68c37d601e4a906a` (UUID `CD4F6F4E-9F75-3C42-A96D-2C7FB5336D7F`), BTLEAdvFixup = v59 |
| v61 | `hal_iwm`: per-country U-NII-3 band-hint cache (`IwmLar::BandHintCache`, 4 slots, 30 min TTL) so a differently-configured neighbor AP on U-NII-3 cannot overwrite a fresh hint matching the associated AP's Country IE and force AWDL onto ch 6. Everything from v60 | Cold boot on December 28: band-hint cache verified (`ch 149`, 2–3 distinct AP Country IEs heard, gate `149=0x000`, `0` beacon misses, `0` HW RX drops). Same-SSID iPhone 15 Pro receives completed: 113 MB in 60.8 s (`awdl0` → `en0`) and 178 MB in 54.6 s (49.3 MB in 35 s = 1.4 MB/s sustained on ch 149 `awdl0`, then migrated to `en0`). Cross-SSID pure `awdl0`: outbound hit up to 1.29 MB/s in bursts (99.4–99.8% ACKed) then stalled/failed at ~19 MB when RTS timeouts triggered QUIC PTO backoffs > 2 s (dropping quota to 36/128) and > 5 s (`filt-off=0`); inbound `rapportd` TLS handshakes timed out at 5.15–9.9 s with `filt-off=0` and 64–84/128 quota. One rare post-wake `0x3421` assert during a ch 149 → ch 6 search visit on the first boot; 0 asserts on the second boot. | ForbiddenItlwm `6cfb115b930948e31d880ea5baf6067a18215351c0db2c875b1e5b09551eaecc` (UUID `9A5A431A-25AA-3E32-BF99-EE6A75B38754`), BTLEAdvFixup = v60 |
| v62 | `hal_iwm`: extend `kQuotaUnicastHoldUS` 2 s → 8 s (`< kQuotaPeerHoldUS`), promote recent unicast activity in `quotaLevelWanted()` to the guarded `104/128` `kQuotaLevelBulk` tier when `allowBulk` is true and no beacon miss occurred within `kQuotaBulkCoolUS`, and extend `kBaFilterIdleUS` 5 s → 15 s so hardware Block ACK (`filt-off=1`) and `104/128` quota survive QUIC PTO backoffs and slow `rapportd` TLS handshakes during cross-SSID transfers. Everything from v61 | Built for testing. No hardware result yet | ForbiddenItlwm `8cde1ef8f51631cdbaa5807a642b8d2a65665bdede376c67176f63a88b4aa644` (UUID `81AD0C09-D00F-330C-8F51-FBB6092750A6`), BTLEAdvFixup = v61 |

## December 22 and 23, 2026: Bluetooth dying, and videos the 6s never confirms

**Bluetooth: five separate causes.** The fixes are in BTLEAdvFixup 0.9.7 and pass the host tests (`btleadv_wake`,
`btleadv_turns`, `btleadv_verify`, `btleadv_removed`, `btleadv_legacy`, `btleadv_patterns.py`). On hardware both halves
of cause 1 are fixed (December 24). Cause 2 did not come up in the first sleep after that, but cause 5 did. Its fix has
not been on hardware yet.

1. *`bluetoothd` crashes.* BlueToolFixup and BTLEAdvFixup patch `bluetoothd`'s pages in memory. The file is compressed on
   the sealed volume and checked in 16 KB blocks, but Intel pages are 4 KB. When macOS drops an unpatched page and reads
   it back, it checks the whole block, patched neighbours included, and the check fails with error 94 (`EBADMSG`):
   SIGBUS. The disk and the file are fine: the hash the kernel logged as expected is that of the block on disk, and the
   one it got is that of the same block with BlueToolFixup's patch. `BlueTool`, which BlueToolFixup patches too, has the
   same problem (seen when XProtect read it). Fix: a check that covers a patched page is made on a copy with the original
   bytes put back, and the page is accepted only if every block passes. `-btlenosealfix` turns it off.
   The first build hooked `VNOP_VERIFY` and would have done nothing: the kernel's callers have that function compiled
   in. The check is now replaced in the file system's table of vnode operations, where all of them look it up.
   On 0.9.3 the crash condition can be made on demand: of 18 pages dropped next to a patched one, 18 could not be
   read back. On 0.9.5, 66 of 66 were.

   *The second half (0.9.6).* On 0.9.5 the programs were then killed instead ("CODE SIGNING: ... rejecting invalid
   page"). When a page that was read back is handed over, the kernel (`upl_commit_range`) forgets that it had validated
   the code signatures of the other pages in the block, and checks each one again when it is next used. A patched page
   doesn't match its signature. It is marked as tainted, is never checked again, and whoever uses it is killed. After a
   kill the kernel throws away the page that was being executed, so `bluetoothd` lost one patched page per kill and came
   back. `BlueTool`'s patched page holds a path, which is data: it stays, and `BlueTool` dies at every start.
   `bluetoothd` needs `BlueTool` to start the controller, so Bluetooth can't be turned on until a reboot. The crash test
   did this on December 23, but macOS running short of memory would do the same. Here it does drop such pages: six
   minutes after a boot, one of the patched pages had already been read in a second time. Fix: when a patched page is
   checked again, the kernel gets a copy of its original, and the page is accepted only if that passes and the page is
   its original plus the known edits. To recover on 0.9.4 or 0.9.5 without a reboot, drop the page's whole 16 KB block
   from memory (`msync` with `MS_INVALIDATE` on a mapping of the file): it comes back clean.
2. *After a wake the controller's firmware doesn't load.* A wake brings the controller back empty. IntelBluetoothFirmware
   sends the firmware again while `bluetoothd` waits. The legacy translator still held the advertising sets from before
   the sleep and went on sending its commands, now in between the loader's. The loader takes the first event as the
   answer to its command. On December 22 three loads in a row started this way: two hung for 10 s on a bulk read (a
   clean load takes 1.6 s), and after the third `bluetoothd` found a controller that refused its first command. The
   commands were the translator's: two control requests timed out 1.09 s apart while only the loader had the device
   open, and the loader's own timeouts are 2 s and 10 s, the translator's 1 s. The four loads after a wake with no sets
   left over were clean. Fix: a controller that hasn't been talked to before starts with an empty translator.
3. *Bluetooth stays off until a reboot.* After one failed start `bluetoothd` sets `bluetoothExternalDongleFailed` in
   NVRAM, and later starts skip the USB controller. On December 23 it was skipped for hours although a sleep had
   brought it back in working order. Fix: always look for the controller (26.7.3 only). `-btlekeepdonglefailed` turns
   it off.
4. *10-second advertising and scanning stalls.* When `bluetoothd` changes its private address while the legacy
   translator has the same command (0x2005) outstanding, one answer goes missing and `bluetoothd` waits 10 s. 2 of 26
   address changes on December 22 did this, both during AirDrop tests. Fix: the translator and `bluetoothd` take turns.
5. *Bluetooth stays off after a wake although the controller is fine* (December 24, fixed in 0.9.7). The Yoga cuts the
   controller's power in sleep. 0.45 s after the wake it disappeared from USB, 5 ms later it was back, and 1.4 s after
   that its firmware was loaded. `bluetoothd` closed the old one (`BTDeviceDestroy`), noticed the new one
   (`DeviceFoundCB`) and never opened it: it only does that when it starts. Every command failed with status 1205,
   32,696 times in the first 42 s. After the next wake a watchdog ended the process, and the new one had the controller
   open 0.15 s after its start. Fix: it always ends itself when the controller it has open is gone (26.7.3 only).
   launchd starts a new one at once, which waits until the firmware is loaded. `-btlenorestart` turns it off. Both failed
   sends with the 6s that night came after the restart, with Bluetooth working, so this cause doesn't explain them.

   *Why it isn't every wake.* macOS counts on `bluetoothd` ending itself after a USB error. It always keeps two reads
   waiting, and when one of them or a command fails with a transaction error (0xe00002ed), it exits with status 0. A
   cancelled read (0xe00002eb) it ignores. The error comes from the USB hardware, so it only comes if the reads are
   running again before the kernel notices that the controller is gone. If the kernel notices first, it only cancels
   them, and `resumePipes` fails with 0xe00002c2. All wakes from December 22 to 24 with a controller open:

   | Wake | Setup | First USB port handled after | What ended `bluetoothd` |
   |---|---|---|---|
   | December 24, 18:00 to 21:07, seven wakes | internal drive, none of our kexts | 569 to 579 ms | the errors of both reads, every time; controller open again 1.6 to 3.3 s after it was gone |
   | December 22, 16:58 | USB stick | 275 ms | a command that happened to fail |
   | December 24, 01:34 | USB stick | 375 ms | nothing |

   What makes a wake faster is not known. So far only the stick's setup had such wakes: 3 of 7 on December 22 and 24,
   one of them with no controller open. Neither the reason for the wake nor the power supply decides it, and nothing
   points to BTLEAdvFixup: that night none of its commands failed, was lost or overlapped with one of `bluetoothd`'s.

   *Why exit status 1.* After status 0 launchd waits until another program asks for `bluetoothd`. In the seven wakes
   above one did within 43 ms, but nothing guarantees it. Crashes launchd counts: from the eleventh in 24 hours on,
   `bluetoothd` has to have run for 20 s, 40 s and so on up to 20 minutes, sleep not included, before it is started
   again without a delay. Status 1 isn't counted. Tried on 26.7.3 with two test jobs that have this rule from the fourth
   crash on: 24 ends with the patch's own bytes were all followed by a new start at once, nine aborts by delays that grew
   to 15 s. What remains is launchd's 10 s rule: if the controller disappears twice within 10 s of use, the second start
   waits for the rest of them.

Also fixed in 0.9.6: while `bluetoothd` is gone the translator can't send, but it went on trying every 20 ms (69,243
failed sends in 24 minutes on December 23). It now stops after five in a row, until the next command arrives.

Open: when `bluetoothd` crashed on December 23, a device was just connecting. The restarted `bluetoothd` sent an HCI
Reset, and the controller stopped answering altogether, on its control endpoint too. Re-enumerating it over USB did not
help; the next sleep did. Without the crash this shouldn't come up, and no other trigger is known.

**Videos to the iPhone 6s.** All three 104.8 MB sends delivered the same number of bytes, all acknowledged, with 42 KB
resent in the first. Then nothing was sent for 20 to 24 s and the 6s closed the connection without an HTTP answer. The
Mac's HTTP log has `outbound_duration_ms=-1` for these three: it never recorded the end of the request. Requests that
merely time out do record it, and so did the photo (931 ms). So the driver carried everything it was given, and the end
of the upload is what's missing. Why is open. Uploads built from the same Network.framework calls (HTTP/1 messaging, TLS,
connection reuse, 128 KB and 3 MB sends, slow receivers, up to 104.6 MB, idle timer exceeded) all ended correctly, both
locally and over the in-process TCP. Without TLS that code does stop partway ("frame is too small to fit chunk header"),
but AirDrop always uses TLS and that line is not in its logs. Next: a debug-level log of `sharingd` during one send.

**Ch 157 (`two-channel`).** In the stalled upload of 10:50 the 6s had received all 15.5 KB the Mac had sent (its FIN
acknowledges it), but none of its acknowledgements reached the Mac for 22 s, over three retransmissions. The loss is in
the direction iPhone → Mac. macOS advertises 8 of its 16 slots on 157 there (7 on 149), and the driver receives AWDL frames only on
149, so frames the 6s sends in the shared 157 slots cannot arrive. Whether that explains the stall is not proven: it
needs per-second driver counters from a bad run.

Other inputs: BTLEAdvFixup built from this tree against the Lilu 1.7.2 DEBUG SDK, sha256
`cda1a4ccfe6d704c9755a5859b7902b4e8ef7b625941c69134bdd8e14dde1412`; MacKernelSDK `3f75008`; firmware
`iwm-8265-36` sha256 `d7d84c9b6a3b1976acb97a2bec7102e24a6b5d794110c0dcbd107ab5d9877e5f`.

## December 24, 2026: the iPhone 6s isn't heard on 149

After the first sleep with v53, the 6s didn't list the Yoga, and a send from the Yoga to it ended with "Bonjour discovery
timed out" after 45 s. Home network on 161, listener on 149 (`two-channel`).

- **Both stopped at the same step: no AWDL contact.** The Yoga received about 25 AWDL frames a minute on 149, all from one
  device at -80 dBm, and none from the 6s next to it. 191 received, 191 handed to `awdl0`, none refused. A phone that close,
  on 149 in 2 or 3 of 16 slots, should have added 75 to 110 in those three minutes.
- **Wake did not leave the radio completely down.** The radio changed between the two channels as before the sleep, and `bluetoothd` was back 19 s
  before the first attempt. The 6s had Wi-Fi on and was connected to the Yoga over the home network.
- **Open: why the 6s was not heard on 149.** Its AWDL may have been off or on other channels. Missed reception is also possible. Its own log can tell
  (`log collect --device`, soon, as most entries expire quickly). If AWDL was off, no change here can help.
- **What was missing here either way.** Beside 161, macOS plans
  `[149 149 149 149 149 149 161 161 6 149 149 149 149 149 161 161]` for this Mac, and other devices keep a slot on channel 6
  as well. The driver only ever listened on 149. During both attempts it also had its smallest share, 20 of 128, because
  small talk with devices on the home network counted as a transfer. v54 changes both.
- **Calculated for v54, not measured:** a phone on 149 in 2 of 16 slots is heard within 3 s in 95% of cases, instead of 13 s.
  One that is only on channel 6 is heard within 13 s, instead of never.
- **The risk** is up to 8 channel changes per search, 4 once eight visits in a row have found nobody. Four in one boot are
  the most on record (December 2), without a firmware error since v16. After a firmware error AWDL stays off until the next boot;
  `-iwmawdlnovisit` is the way back.

## December 25, 2026: AWDL data cuts off the home network

A Mac sent the Yoga a file of more than 1.25 GB. After 11 minutes 21 MB had arrived, all over `awdl0`. Meanwhile the home
network looked connected, with the access point's beacons at -65 dBm, but the router answered no ping and no name lookup.

- **Cause.** In STA mode `ieee80211_find_rxnode()` returns the access point's node for every sender.
  `ieee80211_inputm()` puts QoS data through that node's Block Ack window first and compares the addresses only later.
  `iwm_rx_frame()` passed AWDL data on to it, after `awdl0` had its copy. So a peer's sequence numbers moved the access
  point's window, and the access point's own frames then counted as old. Those are dropped without an error count, until
  its numbers catch up or another AWDL connection moves the window again.
- **Measured.** Both the transfer and the access point's ordinary traffic use TID 0. During a second outage, pings with
  precedence 0 lost 100%, those with 1, 3, 4 and 7 lost none, and 5 lost 60% (not explained). It began in the second in which
  a peer's first 15 data frames arrived. Connections in other classes went on, so some programs stayed online.
- **It outlasts the transfer.** The first outage ended 85 s after the transfer was cancelled, one second after a new AWDL
  connection, and after 23 receive errors: the window jumping, as in the host test.
- **Signal too.** macOS logged the access point at -35 to -46 dBm six times during AWDL traffic. That was the peer.
- **Not new in v54.** The path is as old as handing AWDL data to `awdl0`. Earlier results that needed the home network
  beside AWDL, such as AirDrop's LAN path, may have suffered from it.
- **Open.** Whether large files are fast again with v55. AirDrop can only use its LAN path if the home network works, but
  `awdl0` alone also slowed to about 0.4 MB a minute here, and the reason for that isn't proven.


## December 25, 2026, later: v55 measured, and AWDL data out of order

The same 1.28 GB file from an iPhone 15 Pro and a Mac ("Mac B"), one after the other:

| Sender | On `awdl0` first | Then on the home network | Frames lost there | Total |
|---|---|---|---|---|
| iPhone 15 Pro | 24 s, about 2 MB | 5.7 MB/s | 58 | 4 min 14 s |
| Mac B | 69 s, 44 MB | 10.6 MB/s | 12 | 3 min 7 s |

- **`awdl0` collapses.** Mac B sent about 2.5 MB/s for 15 s, then almost nothing until QUIC moved to the home network.
- **Some gaps closed quickly.** In that phase QUIC reported 98 gaps in the data; 88 closed within 5 ms, too soon for a new
  transmission. The driver accepts Block Ack sessions, but the 8265 firmware leaves the reordering to the host, and for
  AWDL nobody did it. That the sender takes this for loss and slows down is likely, but wasn't seen from this side.
- **Open: when the transfer moves.** The sender decides, after 24 s and 69 s here. v56 doesn't change that, so with a shared
  network the total may improve only a little. Without one, `awdl0` is all there is.
- **Open: an earlier iPhone connection.** Its connection and hello were answered, then no request to send came
  for 90 s, on a connection that stayed up. The hello alone means little: senders make it when their AirDrop list opens
  (see the next section). The sender's log is needed.
- **Open: the iPhone's lower speed** on the home network, with the same driver minutes apart.


## December 25, 2026, later still: no transfer on v56

Two separate things.

- **The listener latched off (retry added in v57).** At 21:31:56 a `TIME_QUOTA` got no reply for 2 s (error 35, `EWOULDBLOCK`) and
  AirDrop was gone until the next boot. The firmware was well: it answered about a hundred commands afterwards. A heavy
  LAN stream (screen sharing, about 5 MB/s) had begun seconds before. Why the reply was lost isn't known. Replies to
  `LQ_CMD` get lost too (31 in the v55 session), only nobody waits for those. One way to lose them is closed in v57: the RX
  loop left the rest of a buffer unread when there was no memory for the next one. `kept` counts how often that happens.
- **No send had begun before that.** Mac B connected three times (21:21, 21:22, 21:23) and this Mac answered each hello, but
  no request followed. Mac B's own log explains it: these were "Pre-warming Hello", made for every device as soon as the
  AirDrop list opens and dropped again after about a minute ("Expiring stale pre-warmed connection"). From 21:20:30 to
  21:25:40 it has no `Send StateMachine` and no `ASK`. **A hello without a request is not a failed send.** A send tried after
  21:31:56 could not work, with the listener off. When the user's tries were isn't known.
- One look-up of this Mac did fail: at 21:22:32, after 8.7 s ("DNS Error: Refused"). The next one, 6 s later, worked.
- On `awdl0` 144 sequence numbers were missing beside about 245 frames received, and v56 gave up on 26 gaps.

## December 26, 2026 — v57 on hardware

Three videos arrived with the iPhone 15 Pro connected by USB at the end. A fourth arrived over Wi-Fi.
The first recording started during the transfer. Its initial events come from the unified log and the first
driver snapshot includes earlier activity. Times below are from the receiver except where indicated.

- At 09:01:50.627 the receiver saw ASK. It accepted at 09:01:51.070. At 09:01:56.620 QUIC reported 15,665,004 bytes
  read on the upload stream. This was a real send.
- At 09:02:26.429 QUIC migrated from `awdl0` to `en0`, 35.4 s after acceptance. The receiver validated the path
  in 25 ms. Later per-flow samples showed 33,146,310 bytes in on the direct path. The sender log below explains the move.
  We do not have second-by-second driver counters for the initial slowdown.
- From 09:07:17.260 to 09:09:31.211 the active IPv4 QUIC path on `en0` gained only 97,512 bytes in 134 s
  (about 0.73 kB/s). The direct path stayed flat. The gateway still replied in 218 of 220 probe batches from
  09:04:37 through 09:09:12. The station's below-window counter stayed at zero.
- The initial snapshot showed 23,708 AWDL data frames, 1,119 held for ordering, 23 timer expirations, 867 skipped
  sequence numbers and one late arrival. Skipped numbers include window advances. They do not count missing file
  packets. Five command slots had been reclaimed, the last for opcode `0x4e`. No `TIME_QUOTA` timeout or firmware
  latch was recorded. The new retry path was not exercised.
- At 09:10:34 the same connection changed LAN paths, then moved to `en4` and `en6`. Both are children of
  the phone's USB network driver in IORegistry. The 102,916,674-byte file finished at 09:10:52 with HTTP 200
  and a successful AirDrop result, 541 s after acceptance.
- A 33,767,363-byte video accepted at 09:11:32.947 finished at 09:11:36.327. Only 115 kB of QUIC traffic came
  over AWDL before the move to `en6`. The sender marked both transfers `directWired`. A third file of 383,669,252
  bytes took 11.5 s after acceptance on USB, with the receiver reporting 33.5 MB/s.
- **Wireless only.** The next file of 39,389,352 bytes used `en0` from the start. The receiver accepted at
  09:15:41.970, finished decompression and returned HTTP 200 at 09:16:00.130, about 2.17 MB/s. The file appeared
  on disk. The `awdl0` byte count stayed flat, the listener received 20/128 of the quota during bulk traffic and
  every gateway probe batch got a reply. This is a different file and path from the earlier tests.
- The read-only boot check found zero seal failures, signature kills or tainted pages in the two Bluetooth
  programs. This observation covers startup only.

### What the sender recorded

- The first send started at 09:01:31.849. Two ASK attempts returned error 7 before one reached the receiver.
  The send state machine ended successfully at 09:10:52.353, **560.5 s** after it started. That includes setup.
- At 09:01:56.817 two LAN paths were already available but QUIC still considered AWDL usable. At 09:02:26.337
  the sender marked `awdl0` lossy and probed both LAN paths. It chose the first validated one at 09:02:26.458.
  This explains this migration. It does not establish a fixed timer or a particular cause of radio loss.
- At 09:02:26.577 and 09:02:28.287 the sender logged QUIC bytes-in-flight underflows. The counter was 1,200
  before subtracting 18,177 and 216,816 respectively. The sender then repeatedly reported 16,977 on the
  original path and 215,616 on the active LAN path with no acknowledgment-eliciting packets outstanding.
  The connection recorded 114 probe timeouts and 227 of 227 keepalives acknowledged. This is evidence of
  inconsistent sender accounting during the trickle. Its role in causing the slowdown is still unproven.
  The same warnings for the old paths continued during successful USB delivery.

### Why v58 changes Block Ack

The 8265 non-MQ receive path discarded frames shorter than 24 bytes before the v56 reorder code could see a
20-byte Block Ack Request (BAR). A valid BAR lets the sender advance the receive window past sequence numbers
it has abandoned. The new receive test exercises the actual length, frame status, channel and session checks.
The firmware may consume BARs itself. Check `ITLIwmAwdlGaps` on hardware before crediting this fix with any speedup.

In the 60,000-frame host simulation with 0.1% loss and retry rates of 8%, 15% and 30%, a 16 ms hold let
30, 183 and 775 frames respectively arrive behind at least three newer ones. Of the tested intervals
(8, 12, 16, 20, 24, 28, 32, 40, 48, 64 and 100 ms), 32 ms was the shortest with zero in all three runs.
Late frames still go up. The simulated retry pattern is not a hardware throughput measurement.

The firmware has one AWDL Block Ack peer slot. While its owner is active, a competing request is declined.
After five quiet seconds the driver queues DELBA for the previous sessions before changing peers. A queue
failure keeps the old peer. This closes a code path that could silently evict it. No failure in these
single-sender transfers has been attributed to that path.

## December 26, 2026, later — v58 on hardware (pre-sleep, 3 sleeps, post-wake)

Cold boot at `11:06:12` on December 26 (`after-boot.sh look`: matching kext UUIDs and SHA-256s, 0 seal failures,
0 signature kills, 0 tainted pages). All 10 wireless transfers across Mac B, iPhone 15 Pro, and iPhone 6s passed
(4/4 pre-sleep, 6/6 post-wake).

### Pre-sleep (4/4 wireless passes)

- **Mac B → Yoga (1.28 GB video):** **2 min 18 s** (138.3 s, avg 9.24 MB/s; 41 s / 40.6 MB on `awdl0`, migrated
  cleanly to `en0` at ~12.8 MB/s; **49 s faster** than v55's 3 min 7 s).
- **iPhone 15 Pro → Yoga (86.1 MB video):** **29.3 s** (avg 2.94 MB/s; migrated `awdl0 → en0` in 14.5 s).
- **iPhone 6s → Yoga (2.59 MB photo):** **24.1 s** (116.5 KB/s, `awdl0` only).
- **Yoga → iPhone 6s (photo):** **2.2 s** upload after `ASK` accept (`awdl0` only).

**Direct `awdl0` TCP bottleneck (iPhone 6s):** a large video from the iPhone 6s streamed ~200 MB over `awdl0` only for
~20 min at ~210 KB/s without disconnecting before `sharingd` cleaned up its placeholder at `11:40:17`. One-second
counters showed unobstructed bursts around 1.8 MB/s broken by 1–4 s TCP RTO stalls whenever two-channel `TIME_QUOTA`
(`84/128`, 65.6% ch 149 / 34.4% ch 161) hopped away for ~45 ms, dropping 25–53-frame A-MPDU bursts (~4.3% loss)
despite `-47 dBm` RSSI, `0` HW RX drops, and `0` AP beacon misses.

### Sleep/wake (3 real Clamshell Normal Sleeps: 39 s, 64 s, 60 s)

- `after-wake.sh`: **3 wakes: 3 good, 0 bad, 0 without an answer** (BT controller back in 1.7 s, 2.2 s, 1.7 s;
  `Stuck=0`, `SealRefused=0`, `SignRefused=0`, `failed-start flag: %00`, 90 commands answered in 5 s, 0 firmware
  timeouts/kills).
- macOS restarted `bluetoothd` itself on all 3 wakes (`0` needed 0.9.7's stuck-restart path — non-interference
  verified; the stuck-restart trigger remains unobserved).

### Post-wake (6/6 wireless passes)

| Direction | File | Time | Avg speed | Path |
|---|---|---|---|---|
| iPhone 6s → Yoga | 698 KB photo | 7.6 s | 94.8 KB/s | `awdl0` |
| Yoga → iPhone 6s | 276 KB photo | 50.6 s | `result=0` | `awdl0` |
| iPhone 15 Pro → Yoga | 284.7 MB video | 44.9 s | 6.43 MB/s | `awdl0 → en0` (18.6 s) |
| Mac B → Yoga | 29.6 MB video | 29.2 s | 1.02 MB/s | `awdl0 → en0` (24.6 s) |
| Yoga → Mac B (#1) | 15.5 MB video | 51.2 s | 340 KB/s | `awdl0 → en0` (28.8 s) |
| Yoga → Mac B (#2) | 17.5 MB video | 24.8 s | 918 KB/s | `awdl0 → en0` (7.0 s) |

### Driver fixes proven on hardware

- **v57 `TIME_QUOTA` retry:** `ITLIwmAwdlQuota: sends 165 err 1 lost 1` — single transient `0x2c` timeout recovered
  cleanly without latching AWDL off across the whole session and 3 sleeps.
- **v58 20-byte BAR handling & busy BA-peer guard:**
  `ITLIwmAwdlGaps: wait 32ms | bar 1076 moved 815 released 1900 | skipped bar 6914 timeout 3546 window 330 | busy 46`.
- **Clean home-network coexistence:** `ITLIwmRxDrops` all `0`, `ITLIwmStationRx` `window below 0` across 228,754
  AWDL frames, `ITLIwmAwdlInfra` `bmiss 0 max 0 guards 0`, `ITLIwmAwdlMacLatched = No`.

## Findings worth keeping

- A small macOS update fails while `bluetoothd` is patched in memory, because it checks the old file first
  (`MSU_ERR_FILESYSTEM_DOESNT_VERIFY`, "'./usr/sbin/bluetoothd' does not verify"). BlueToolFixup alone is enough for that. The
  file on the disk is fine. After the failure macOS offers the full version, which doesn't check old files.
- The 8265-36 firmware has no `DYNAMIC_QUOTA` (capability 44), so two channels need host `TIME_QUOTA` splits.
- A `LISTENER` MAC can share a binding with a `BSS_STA`, and transmit through its own general-purpose station on queue 2,
  on this firmware without asserting (v4–v10). Linux never runs this combination.
- Queues 18–30 have no DMA ring in iwm (`iwm_alloc_tx_ring` stops at 17); queue 2 has one.
- The Airport layer's AWDL entry points (`itlAWDLBuildSyncProbe`, `BuildTransmit`, `ServiceTransmit`, `ObserveData`)
  return "not ready" outside the controller's command gate.
- The lack of unicast in the first experiments was superseded by successful transfers beginning with v11.

Reports for each test: [`logs/`](logs/) (MAC/IPv6 addresses, partial BSSIDs and the AP's country redacted).
