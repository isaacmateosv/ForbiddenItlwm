# AWDL / AirDrop on the iwm HAL: Intel AC 8265 (work in progress)

This branch ports the AWDL listener and coex logic of ForbiddenItlwm's **iwx** HAL to the **iwm** HAL, for the
Intel Dual Band Wireless-AC 8265 (`8086:24fd`) with the stock, signed `iwlwifi-8265-36` firmware.

- Base: `retropineaple/ForbiddenItlwm` @ `d9f31c0` (0.6.0-beta.3). GPL-2.0, as upstream.
- Test machine: macOS 26.7.3 (25G342), OpenCore, booted from a separate USB stick (the internal EFI was never changed).
- **Status** — earlier builds completed transfers both ways. On v57 a 39.4 MB receive over Wi-Fi took 18 s. Large receives can still stall, including
  after QUIC moves to the LAN. The iPhone 6s and Bluetooth recovery after sleep still need repeatable tests.
  v58 is a test build. See [hardware results](HISTORY.md).

## Hard constraints kept throughout

1. **No firmware modification.** Stock Intel `.ucode` only (`iwm-8265-36`, sha256 `d7d84c9b…7e5f`).
2. **Regulatory: the device decides.** No change to NO_IR, radar/DFS, TX power, SAR or country tables. AWDL may only
   start on 6, 44 or 149, and only where the gate (`itlwm/hal_iwm/iwm_lar.h`) allows it:
   - **LAR mode** (`iwl_mvm_is_lar_supported()`): the firmware's MCC_UPDATE map, a country learned from Wi-Fi,
     associated, and the AP's Country IE equal to that country.
   - **Static-NVM mode** (LAR off in the NVM of an `IWL_NVM_EXT` part, as on the test card): the factory NVM map, as
     Linux iwlwifi uses it; associated, AP Country IE present.
   - Both: radar (bit 4) refused, indoor-only refused, NO_IR (`!ACTIVE`; also `!IBSS` in the static map) relaxed only
     by cfg80211's GO-concurrent rule (same channel, or same U-NII band on 5 GHz, 165 exception).
   - The one extra exception since v45 is **static-NVM channel 149**. A recent U-NII-3 beacon with the same
     Country IE as the associated AP can satisfy the band requirement for GO-concurrent. Radar and indoor-only
     refusals still apply. No general beacon hint or peer-country override.
3. **Firmware errors latch the listener off until the next boot.** Transient command-ring contention can retry.
   Since v57 a missing `TIME_QUOTA` reply can also retry. Setup and removal retry once, and live quota changes
   allow four retries before latching. A firmware `EIO` is never treated as a missing reply.

## What changed (code)

| Area | Files |
|---|---|
| LAR map applied from every MCC_UPDATE reply; notices answered from a task | `hal_iwm/tx.cpp`, `scan.cpp`, `lar.cpp` |
| NVM flags: radar = bit 4 (bit 7 is `UNIFORM`); `!IBSS` → `NOADHOC` | `hal_iwm/mac80211.cpp`, `if_iwmreg.h` |
| Regulatory gate (pure, host-tested) | `hal_iwm/iwm_lar.h`, `tests/iwm_lar_gate.cpp` |
| Firmware error capture in release builds (LMAC/UMAC tables, last command) | `hal_iwm/mac80211.cpp`, `phy.cpp` |
| AWDL listener: MAC id 1 `LISTENER`, station 2 on queue 2, sync + data TX at explicit OFDM (6M / 24M unicast data), RX hand-off to `awdl0`, service-record merge, two-channel mode (PHY 1 + own binding + `TIME_QUOTA` split), diagnostics | `hal_iwm/awdl.cpp`, `iwm_awdl.h`, `tests/iwm_awdl_mac.cpp`, hooks in `mac80211.cpp`, `ctxt.cpp` |
| Channel exported to the Airport layer's frame builders while iwm's listener runs | `hal_iwx/ItlIwx.cpp` (2 functions) |
| Build/test registration | `tools/sources.txt`, `tools/test_awdl.py` |

## Boot-args added by this branch

| Flag | Effect |
|---|---|
| `-iwmawdlmac` | Listener MAC context (stage 3a). Off without it. |
| `-iwmawdlsta` | Its station and queue (3b). Implied by `-iwmawdltx`. |
| `-iwmawdltx` | macOS's AWDL sync and data frames sent from the listener (3c/3d). |
| `-iwmawdlmulti` | Two-channel mode when the station isn't on an allowed AWDL channel. |
| `-iwmawdlnovisit` | From v54: no visits to channel 6 in two-channel mode. Without it, the listener goes there for 2.3 s at a time, at most four times, while macOS looks for a device and nobody has answered. After eight visits in a row that found no device there, at most twice. |
| `-iwmawdlnoorder` | Disable AWDL receive reordering (v56 onwards). |
| `-iwmawdllongorder` | Use the v56–57 100 ms reorder timeout instead of v58’s 32 ms. |

Minimal production boot-args for Intel AC 8265 (no dead `hal_iwx`-only flags, plus OpenCore `Kernel > Quirks > PowerTimeoutKernelPanic = false` on Tahoe 26.x so `net.link.generic.system.enable_netagent = 1`):

```text
-btleadv -btleadvlegacy -itlawdliface -itlawdlnativeup -itlawdlcoexdata -itlawdlmitx -itlawdlelicit -itlawdlcaps itlawdltxqueue=4096 -itlawdlsvcmerge -itlawdlawsync -iwmawdlmac -iwmawdltx -iwmawdlmulti
```

`BTLEAdvFixup.kext` is enabled and `IntelBTPatcher.kext` disabled, as `docs/INSTALL.md` says.

## Diagnostics (IORegistry root, no logs needed)

`ioreg -l -w0 -d1 | grep ITLIwm`: `ITLIwmLar*` (map mode, flags, gate verdicts), `ITLIwmAwdl*` (listener state,
TX/RX counters, per-frame ACK diagnostics, quota, service merge), `ITLIwmFw*` (present only after a firmware error).
From v54, `ITLIwmAwdlPeerHeard` says when, how loud and on which channel each AWDL device nearby was heard, and
`ITLIwmAwdlSearch` what the listener did while macOS was looking for one.
From v55, `ITLIwmStationRx` counts the frames kept away from the home network's receive path, and where that path drops
frames: `window below` climbing while pings fail means the Block Ack window is out of step.
From v56, `ITLIwmAwdlOrder` shows the reordering of AWDL data: `held` frames waited for an earlier one, `gave-up` counts gaps
that never filled. `-iwmawdlnoorder` switches it off.
From v57, `lost` in `ITLIwmAwdlQuota` counts time-share commands that got no reply and were sent again, and `kept` in
`ITLIwmCmdRing` the RX buffers read to the end although a frame in them had to be dropped for want of memory.
From v58, `ITLIwmAwdlGaps` counts valid Block Ack Requests, how many advanced the receive window, frames
released, skipped sequence positions by cause, and competing peer requests declined. `ITLIwmRxDrops` counts
DMA read errors, malformed records, PHY and frame status errors across the radio, and AWDL data addressed
to the listener on another channel. Only the last of these is specific to AWDL. The counters are cumulative.

[`tools/collect-lar.sh`](tools/collect-lar.sh) writes a report; the test reports are in [`logs/`](logs/), redacted.

## Build

As `docs/INSTALL.md`: MacKernelSDK `3f75008`, `python3 tools/build.py --out build`. Host tests:
`python3 tools/test_awdl.py` (includes `iwm_lar_gate` and `iwm_awdl_mac`).
