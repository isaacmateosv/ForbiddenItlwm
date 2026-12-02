#!/bin/bash
# Run after booting from this USB stick, once Wi-Fi has joined your network:
#   bash "/Volumes/NEW VOLUME/iwm-lar-test/collect-lar.sh"
# Read-only: it only reads the system state and writes one report file next to this script.
here="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$here/logs"
out="$here/logs/lar-$(date +%Y%m%d-%H%M%S).txt"
reg() { ioreg -l -w0 | grep -E "$1" | sed -E 's/^[ |]+//' | sort -u; }
{
  echo "== macOS"; sw_vers; uname -r
  echo "boot-args: $(nvram boot-args 2>/dev/null | cut -f2-)"
  echo
  echo "== Kexts (expect ForbiddenItlwm and BTLEAdvFixup; no AirportItlwm, no IntelBTPatcher)"
  kmutil showloaded --list-only 2>/dev/null | grep -iE 'itlwm|btleadv|IntelBTPatcher|BlueToolFixup|IntelBluetooth' \
    || kextstat 2>/dev/null | grep -iE 'itlwm|btleadv|IntelBTPatcher'
  echo
  echo "== Wi-Fi state"
  system_profiler SPAirPortDataType 2>/dev/null | grep -E 'Country Code|Channel|PHY Mode|Status|Firmware Version|Card Type' | head -12
  printf 'show State:/Network/Interface/en0/LinkQuality\n' | scutil 2>/dev/null | grep -E 'LinkQuality' || true
  echo
  echo "== awdl0"
  ifconfig awdl0 2>&1 | head -8
  echo
  echo "== BTLEAdvFixup (BTLEAdvHookRouted should be Yes)"
  reg '"BTLEAdv(HookRouted|PipeHooks|SetAddresses|FirstRequest|ExtraFailures|LegacyMode)"' || echo "(none)"
  echo "-- legacy advertising translator (-btleadvlegacy): EnableOk, Rotations and OwnDone should rise"
  ioreg -l -w0 -d1 | grep -E '"BTLEAdvLegacy"' | sed -E 's/,"/,\n  "/g' || echo "(translator off)"
  echo "-- bluetoothd recent advertisers (type 5 = AirDrop)"
  /usr/bin/log show --last 2m --style compact \
    --predicate 'process == "bluetoothd" AND eventMessage CONTAINS "current advertisers"' 2>/dev/null | tail -n 10 || true
  echo
  echo "== AWDL interface (Airport layer)"
  reg '"ItlwmAWDL(BuildCheck|InterfaceBuild|InterfaceTestEnabled|CreateResult|ActivationBlocked|SyncProbeStage|MiState|MiUpdates|MiLength|MiRejected|MiBuildFailed|SyncMIBuilt|SyncPSFBuilt|SyncFallbackBuilt|SyncMIMissing|SyncPeerTLVsRefused|SyncFailed|DataDelivered|DataDeliverFailed|DataDeliverLastError|ManagementSubmissions|ManagementLastError)"' || echo "(none)"
  echo
  echo "== LAR gate (ITLIwmLar*, ITLIwmAp*, ITLIwmAwdlGate)"
  ioreg -l -w0 -d1 | grep -E '"ITLIwm(Lar(Mode|NvmEnabled|ChannelFlags)|ApCountry|AwdlGate)"' || echo "(none)"
  echo
  echo "== iwm listener, station, TX and RX (ITLIwmAwdl*)"
  ioreg -l -w0 -d1 | grep -E '"ITLIwmAwdl' || echo "(none)"
  echo
  echo "== Firmware asserts (ITLIwmFw*; absent means none since boot)"
  ioreg -l -w0 -d1 | grep -E '"ITLIwmFw' || echo "(no firmware error since boot)"
  echo
  echo "== Log lines since boot"
  /usr/bin/log show --last boot --style compact \
    --predicate 'eventMessage CONTAINS "itlwm: LAR:" OR eventMessage CONTAINS "itlwm: AWDL:" OR eventMessage CONTAINS "itlwm: FW:"' 2>&1 | tail -n 200
} > "$out" 2>&1
echo "Saved $out"
grep -E 'HookRouted|LegacyMode|"EnableOk"|"Rotations"|"EnableFail"|awdl0:|status:|LinkQuality|ItlwmAWDL(MiState|SyncMIBuilt|SyncPSFBuilt|DataDelivered|DataDeliverFailed)|"ITLIwm(LarMode|ApCountry|AwdlGate|AwdlMac(Active|Channel|Latched|LatchReason|LastErr)|AwdlSta|AwdlTx|AwdlRx(Frames|Forwarded|Refused)|AwdlMode|AwdlMultiEnabled|AwdlData|AwdlDiag|AwdlSvcMerge|AwdlPeerFrames|AwdlRxReject|AwdlSvcPeers|AwdlAwSync|AwdlQuota|Fw)' "$out" | tail -n 50
