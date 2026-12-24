// SPDX-License-Identifier: GPL-3.0-only
// Ported from Amossella/continuity-latitude-5580 @ 38a1239 (GPL-3.0-only, unchanged).
// Extended-to-legacy LE advertising translator, for Bluetooth 4.x Intel controllers (8260/8265,
// 7265, ...) that lack the Bluetooth 5 advertising set commands.
//
// With BTLEAdvFixup's advertising patch, bluetoothd drives advertising only through the
// Bluetooth 5 commands 0x2035-0x203D. A 4.x controller answers those with Unknown HCI Command,
// so advertising never starts. This translator sits on the HCI path, in both directions:
//
//  * Host commands 0x2035-0x203D never reach the controller. Their content is kept here, as
//    virtual advertising sets, and the command is swapped for a harmless legacy read
//    (0x2007, or 0x2002 for the one that needs three return bytes). When that read completes,
//    its Command Complete is rewritten to look like the answer to the original command.
//  * The controller is programmed here with legacy commands (0x2005, 0x2006, 0x2008, 0x2009,
//    0x200A), one at a time. Their Command Complete events are rewritten to opcode 0x0000, the
//    no-op the spec defines for flow control, so bluetoothd never sees an unexpected answer.
//  * A legacy controller advertises one set at a time. When bluetoothd enables more than one,
//    they take turns every kRotateMs.
//  * Read Local Supported Commands gets the advertising set command bits, so bluetoothd
//    believes it may use them.
//
// Kept free of kernel types so it can be tested on the host (tests/btleadv_legacy.cpp).
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace BTLEAdv {
namespace Legacy {

enum : uint16_t {
    kOpNop = 0x0000, kOpReset = 0x0c03, kOpHostCompletedPackets = 0x0c35, kOpReadSupportedCommands = 0x1002,
    kOpLeReadBufferSize = 0x2002, kOpLeSetRandomAddress = 0x2005, kOpLeSetAdvParams = 0x2006,
    kOpLeReadAdvTxPower = 0x2007, kOpLeSetAdvData = 0x2008, kOpLeSetScanRsp = 0x2009,
    kOpLeSetAdvEnable = 0x200a,
    kOpSetSetRandomAddress = 0x2035, kOpSetExtAdvParams = 0x2036, kOpSetExtAdvData = 0x2037,
    kOpSetExtScanRsp = 0x2038, kOpSetExtAdvEnable = 0x2039, kOpReadMaxAdvDataLen = 0x203a,
    kOpReadNumAdvSets = 0x203b, kOpRemoveAdvSet = 0x203c, kOpClearAdvSets = 0x203d,
};

static constexpr unsigned kMaxSets = 8;           // virtual sets kept here
static constexpr uint8_t kNumSetsReported = 6;    // what bluetoothd is told it may use
static constexpr unsigned kFifo = 32;             // outstanding commands tracked
static constexpr uint64_t kRotateMs = 250;        // turn length when several sets are enabled
static constexpr uint64_t kStuckMs = 1000;        // an own command with no answer is dropped
static constexpr uint64_t kHostBusyMs = 200;      // a host command younger than this is in flight
static constexpr uint64_t kHostTurnMs = 100;      // how long hostTurn() holds the controller for bluetoothd
static constexpr uint64_t kForgetMs = 5000;       // an answer that hasn't come by now isn't coming
static constexpr unsigned kMaxSendFailures = 5;   // in a row, 20 ms apart. Then ours wait for bluetoothd
static constexpr size_t kMaxCommand = 40;         // longest command built here (0x2008: 35)

struct Set {
    bool used, enabled, haveParams, haveAddr, bad;
    uint8_t handle;
    uint16_t props;
    uint32_t intervalMin, intervalMax;
    uint8_t channelMap, ownType, peerType, peer[6], filter;
    uint8_t addr[6];
    uint8_t data[251]; uint8_t dataLen;
    uint8_t rsp[251]; uint8_t rspLen;
};

enum Kind : uint8_t { kPass, kTranslated, kOwn, kSilent };
struct Pending { uint16_t sent, orig; uint8_t kind; uint64_t when; };

enum Step : uint8_t { kIdle, kDisable, kAddr, kParams, kData, kRsp, kEnable, kDone };

struct Stats {
    uint32_t hostCommands, translated, ownSent, ownDone, nopEvents, rewritten, unmatched;
    uint32_t addrFail, paramFail, dataFail, enableOk, enableFail, disableOk;
    uint32_t rotations, stuck, truncated, connections, supportedPatched, airdropTurns, forgotten;
    uint32_t controllers, setsLeft, gaveUp;
    uint8_t lastOwnStatus; uint16_t lastOwnOp; uint8_t enabledSets, currentHandle;
};

inline uint16_t rd16(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }
inline uint32_t rd24(const uint8_t *p) { return uint32_t(p[0] | p[1] << 8 | p[2] << 16); }
inline void copy(uint8_t *d, const uint8_t *s, size_t n) { for (size_t i = 0; i < n; ++i) d[i] = s[i]; }
inline void zero(void *d, size_t n) { auto *b = static_cast<uint8_t *>(d); for (size_t i = 0; i < n; ++i) b[i] = 0; }

// Copies whole AD structures while they fit in a legacy 31-byte payload. Returns the length.
inline uint8_t fitLegacy(const uint8_t *src, size_t len, uint8_t *dst, bool &truncated) {
    size_t in = 0, out = 0;
    truncated = false;
    while (in < len) {
        const size_t l = src[in];
        if (l == 0) break;
        if (in + 1 + l > len) { truncated = true; break; }
        if (out + 1 + l > 31) { truncated = true; break; }
        copy(dst + out, src + in, 1 + l);
        out += 1 + l; in += 1 + l;
    }
    for (size_t i = out; i < 31; ++i) dst[i] = 0;
    return uint8_t(out);
}

// Legacy advertising type from Bluetooth 5 event properties.
inline uint8_t legacyType(uint16_t props) {
    const bool connectable = props & 1, scannable = props & 2, directed = props & 4, highDuty = props & 8;
    if (directed) return highDuty ? 0x01 : 0x04;
    if (connectable) return 0x00;           // ADV_IND (legacy connectable is always scannable)
    if (scannable) return 0x02;             // ADV_SCAN_IND
    return 0x03;                            // ADV_NONCONN_IND
}

// True when advertising data carries Apple's AirDrop Continuity message (manufacturer data,
// company 0x004C, TLV type 0x05). Added in this tree, not in the Amossella original.
inline bool hasAppleAirDrop(const uint8_t *d, size_t len) {
    for (size_t i = 0; i + 1 < len;) {
        const size_t l = d[i];
        if (l == 0 || i + 1 + l > len) return false;
        if (d[i + 1] == 0xff && l >= 3 && d[i + 2] == 0x4c && d[i + 3] == 0x00) {
            for (size_t j = i + 4; j + 1 < i + 1 + l;) {
                if (d[j] == 0x05) return true;
                j += 2 + (d[j + 1] & 0x1f);
            }
        }
        i += 1 + l;
    }
    return false;
}
// The AirDrop set's turn uses at most this interval (100 ms, the Core 4.x floor for scannable and
// non-connectable advertising): a legacy controller airs one set at a time, so a native Mac's
// concurrent AirDrop advertising is approximated by a faster rate during its (more frequent) turns.
static constexpr uint32_t kAirDropIntervalMax = 0x00a0;

inline uint16_t legacyInterval(uint32_t v, uint8_t type) {
    // Core 4.x: scannable and non-connectable undirected advertising may not go below 100 ms.
    const uint32_t lo = (type == 0x02 || type == 0x03) ? 0x00a0 : 0x0020;
    if (v < lo) v = lo;
    if (v > 0x4000) v = 0x4000;
    return uint16_t(v);
}

struct Core {
    Set sets[kMaxSets];
    Pending fifo[kFifo];
    unsigned fifoCount;
    bool ctrlEnabled, dirty, rotationDue, inflight;
    int current;                 // index into sets, -1 for none
    int lastOther;               // last non-AirDrop set on air (AirDrop priority round robin)
    int target;                  // the set being programmed
    uint8_t step, ownTypeUsed, sendFailures;
    uint64_t inflightSince, lastRotate, now;
    uint64_t hostTurnUntil;      // bluetoothd is about to send: nothing of ours goes out before this
    Stats st;

    void init() { zero(this, sizeof(*this)); current = target = lastOther = -1; }

    // Forgets the controller state (HCI Reset) but keeps the statistics and the time: the reset itself is
    // queued next, and must not look as old as the clock.
    void resetState() {
        const Stats keep = st;
        const uint64_t time = now;
        init();
        st = keep;
        now = time;
    }
    // Two threads can read the clock in one order and get here in the other. A difference below zero would
    // look like an answer that is ages overdue, and drop a command that was only just sent.
    uint64_t since(uint64_t when) const { return now > when ? now - when : 0; }

    // A controller that hasn't been talked to before. Every wake is one: it lost power, so it comes back
    // empty and its firmware is loaded again. Sets kept from before would send commands into that, and the
    // load fails: bluetoothd then finds no usable controller, and Bluetooth stays off (docs/iwm-8265/HISTORY.md,
    // December 23). bluetoothd starts over with an HCI Reset and sets of its own.
    void newController() {
        ++st.controllers;
        if (enabledCount()) ++st.setsLeft;
        resetState();
    }

    Set *find(uint8_t handle) {
        for (auto &s : sets) if (s.used && s.handle == handle) return &s;
        return nullptr;
    }
    Set *get(uint8_t handle) {
        if (auto *s = find(handle)) return s;
        for (auto &s : sets) if (!s.used) { zero(&s, sizeof(s)); s.used = true; s.handle = handle; return &s; }
        return nullptr;
    }
    int indexOf(const Set *s) const { return s ? int(s - sets) : -1; }
    bool usable(int i) const { return i >= 0 && sets[i].used && sets[i].enabled && sets[i].haveParams && !sets[i].bad; }
    bool allAirDrop() const {
        for (int i = 0; i < int(kMaxSets); ++i) if (usable(i) && !hasAppleAirDrop(sets[i].data, sets[i].dataLen)) return false;
        return true;
    }
    unsigned enabledCount() const { unsigned n = 0; for (int i = 0; i < int(kMaxSets); ++i) n += usable(i); return n; }

    void push(uint16_t sent, uint16_t orig, uint8_t kind) {
        if (fifoCount == kFifo) {                  // drop the oldest
            for (unsigned i = 1; i < kFifo; ++i) fifo[i - 1] = fifo[i];
            --fifoCount;
        }
        fifo[fifoCount++] = Pending{sent, orig, kind, now};
    }
    bool take(uint16_t op, Pending &out) {
        for (unsigned i = 0; i < fifoCount; ++i) {
            if (fifo[i].sent != op) continue;
            out = fifo[i];
            for (unsigned j = i + 1; j < fifoCount; ++j) fifo[j - 1] = fifo[j];
            --fifoCount;
            return true;
        }
        return false;
    }
    void dropOwn() {
        for (unsigned i = 0; i < fifoCount; ++i)
            if (fifo[i].kind == kOwn) {
                for (unsigned j = i + 1; j < fifoCount; ++j) fifo[j - 1] = fifo[j];
                --fifoCount;
                return;
            }
    }
    // A command sent for bluetoothd failed on USB: no answer will come for it.
    void hostSendFailed(uint16_t op) {
        for (unsigned i = fifoCount; i-- > 0;)
            if (fifo[i].kind != kOwn && fifo[i].sent == op) {
                for (unsigned j = i + 1; j < fifoCount; ++j) fifo[j - 1] = fifo[j];
                --fifoCount;
                return;
            }
    }
    // One command at a time. When one of ours and one of bluetoothd's are out together an answer can go
    // missing, and with the same opcode (0x2005, at every private address change) the answer that does
    // come is matched to the wrong one. bluetoothd then waits out its 10 s timeout with advertising and
    // scanning stopped (docs/iwm-8265/HISTORY.md, December 22).
    // So bluetoothd's thread asks here first. True when nothing of ours is unanswered; from then on
    // nothing of ours starts until its command is queued (onHostCommand), or for kHostTurnMs.
    bool hostTurn() {
        if (inflight) return false;
        for (unsigned i = 0; i < fifoCount; ++i)
            if (fifo[i].kind == kSilent && since(fifo[i].when) < kHostBusyMs) return false;
        hostTurnUntil = now + kHostTurnMs;
        return true;
    }
    // A command sent for bluetoothd in the last kHostBusyMs that hasn't been answered yet.
    bool hostBusy() const {
        for (unsigned i = 0; i < fifoCount; ++i)
            if (fifo[i].kind != kOwn && since(fifo[i].when) < kHostBusyMs) return true;
        return false;
    }

    void touch(const Set *s) { if (s && s->enabled) dirty = true; }

    static void storeData(Set &s, bool rsp, const uint8_t *p, size_t pl) {
        // Handle(1) Operation(1) Fragment_Preference(1) Length(1) Data
        if (pl < 4) return;
        const uint8_t op = p[1];
        size_t n = p[3];
        if (n > pl - 4) n = pl - 4;
        uint8_t *buf = rsp ? s.rsp : s.data;
        uint8_t &len = rsp ? s.rspLen : s.dataLen;
        if (op == 0x04) return;                          // unchanged data, new DID only
        if (op == 0x01 || op == 0x03) len = 0;           // first fragment or complete data
        if (len + n > 251) n = 251 - len;
        copy(buf + len, p + 4, n);
        len = uint8_t(len + n);
    }

    // A command from bluetoothd. Returns the length to send. When replaced is set, out holds
    // the command to send instead (at most kMaxCommand bytes).
    size_t onHostCommand(const uint8_t *hci, size_t len, uint8_t *out, bool &replaced) {
        replaced = false;
        if (!hci || len < 3) return len;
        const uint16_t op = rd16(hci);
        const uint8_t *p = hci + 3;
        size_t pl = hci[2];
        if (pl > len - 3) pl = len - 3;
        ++st.hostCommands;
        hostTurnUntil = 0;                         // queued below, so hostBusy() covers it from here
        sendFailures = 0;
        uint16_t send = kOpLeReadAdvTxPower;
        switch (op) {
        case kOpReset:
            resetState();
            push(op, op, kPass);
            return len;
        case kOpHostCompletedPackets:              // the one command that is never answered
            return len;
        case kOpSetSetRandomAddress:
            if (pl >= 7) if (auto *s = get(p[0])) {
                copy(s->addr, p + 1, 6); s->haveAddr = true;
                if (indexOf(s) == current) touch(s);
            }
            break;
        case kOpSetExtAdvParams:
            if (pl >= 20) if (auto *s = get(p[0])) {
                s->props = rd16(p + 1);
                s->intervalMin = rd24(p + 3); s->intervalMax = rd24(p + 6);
                s->channelMap = p[9]; s->ownType = p[10]; s->peerType = p[11];
                copy(s->peer, p + 12, 6); s->filter = p[18];
                s->haveParams = true; s->bad = false;
                touch(s);
            }
            break;
        case kOpSetExtAdvData:
        case kOpSetExtScanRsp:
            if (pl >= 4) if (auto *s = get(p[0])) {
                storeData(*s, op == kOpSetExtScanRsp, p, pl);
                if (indexOf(s) == current) touch(s);
            }
            break;
        case kOpSetExtAdvEnable:
            if (pl >= 2) {
                const bool enable = p[0];
                const unsigned n = p[1];
                if (n == 0) {
                    if (!enable) for (auto &s : sets) s.enabled = false;
                } else {
                    for (unsigned i = 0; i < n && 2 + 4 * i < pl; ++i)
                        if (auto *s = enable ? get(p[2 + 4 * i]) : find(p[2 + 4 * i])) s->enabled = enable;
                }
                dirty = true;
            }
            break;
        case kOpReadMaxAdvDataLen:
            send = kOpLeReadBufferSize;
            break;
        case kOpReadNumAdvSets:
            break;
        case kOpRemoveAdvSet:
            if (pl >= 1) if (auto *s = find(p[0])) { s->used = false; s->enabled = false; dirty = true; }
            break;
        case kOpClearAdvSets:
            for (auto &s : sets) s.used = s.enabled = false;
            dirty = true;
            break;
        default:
            push(op, op, kPass);
            return len;
        }
        out[0] = uint8_t(send); out[1] = uint8_t(send >> 8); out[2] = 0;
        push(send, op, kTranslated);
        ++st.translated;
        replaced = true;
        return 3;
    }

    // A command this side sent outside the step machine (IntelBTPatcher's scan address).
    void noteSilent(uint16_t op) { push(op, op, kSilent); }

    void ownComplete(uint8_t status) {
        inflight = false;
        sendFailures = 0;
        ++st.ownDone;
        st.lastOwnStatus = status;
        switch (step) {
        case kDisable:
            ctrlEnabled = false;               // even an error means it isn't advertising now
            if (!status) ++st.disableOk;
            break;
        case kAddr:
            if (status) { ++st.addrFail; ownTypeUsed = 0; } else ownTypeUsed = 1;
            break;
        case kParams:
            if (status) {
                ++st.paramFail;
                if (target >= 0) sets[target].bad = true;
                step = kIdle;                   // don't enable with wrong parameters
                return;
            }
            break;
        case kData: case kRsp:
            if (status) ++st.dataFail;
            break;
        case kEnable:
            if (status) ++st.enableFail; else { ++st.enableOk; ctrlEnabled = true; current = target; }
            break;
        default: break;
        }
        if (++step >= kDone) step = kIdle;
    }

    // An event from the controller, rewritten in place. Returns true when it was changed.
    // matched is set when it answered a command tracked here.
    bool onEvent(uint8_t *ev, size_t len, bool &matched) {
        matched = false;
        if (!ev || len < 3 || size_t(ev[1]) + 2 > len) return false;
        if (ev[0] == 0x0e && ev[1] >= 3) {                       // Command Complete
            const uint16_t op = rd16(ev + 3);
            Pending pend;
            if (op == kOpNop || !take(op, pend)) { if (op != kOpNop) ++st.unmatched; return false; }
            matched = true;
            const bool hasStatus = ev[1] >= 4;
            switch (pend.kind) {
            case kPass:
                if (op == kOpReadSupportedCommands && hasStatus && ev[1] >= 4 + 38) {
                    // Octet 36 bits 1-7 and octet 37 bits 0-1: the advertising set commands.
                    ev[6 + 36] |= 0xfe; ev[6 + 37] |= 0x03;
                    ++st.supportedPatched;
                    return true;
                }
                return false;
            case kTranslated:
                ev[3] = uint8_t(pend.orig); ev[4] = uint8_t(pend.orig >> 8);
                if (hasStatus) ev[5] = 0;
                if (pend.orig == kOpReadMaxAdvDataLen && ev[1] >= 6) { ev[6] = 31; ev[7] = 0; }
                if (pend.orig == kOpReadNumAdvSets && ev[1] >= 5) ev[6] = kNumSetsReported;
                ++st.rewritten;
                return true;
            case kOwn:
                ev[3] = ev[4] = 0;
                ++st.nopEvents;
                ownComplete(hasStatus ? ev[5] : 0);
                return true;
            case kSilent:
                ev[3] = ev[4] = 0;
                ++st.nopEvents;
                return true;
            }
            return false;
        }
        if (ev[0] == 0x0f && ev[1] >= 4) {                       // Command Status
            const uint16_t op = rd16(ev + 4);
            Pending pend;
            if (op == kOpNop || !take(op, pend)) return false;
            matched = true;
            if (pend.kind == kOwn || pend.kind == kSilent) {
                ev[4] = ev[5] = 0;
                ++st.nopEvents;
                if (pend.kind == kOwn) ownComplete(ev[2]);
                return true;
            }
            if (pend.kind == kTranslated) {
                ev[4] = uint8_t(pend.orig); ev[5] = uint8_t(pend.orig >> 8); ev[2] = 0;
                ++st.rewritten;
                return true;
            }
            return false;
        }
        if (ev[0] == 0x3e && ev[1] >= 6 && (ev[2] == 0x01 || ev[2] == 0x0a) && ev[3] == 0 && ev[6] == 1) {
            // A central connected to our advertising: the controller stopped advertising.
            ctrlEnabled = false;
            ++st.connections;
            dirty = true;
        }
        return false;
    }

    bool isAirDrop(int i) const { return usable(i) && hasAppleAirDrop(sets[i].data, sets[i].dataLen); }

    void plan() {
        if (rotationDue) {
            rotationDue = false;
            // AirDrop gets every other turn: after any other set, go back to an AirDrop set.
            if (!isAirDrop(current))
                for (int i = 0; i < int(kMaxSets); ++i)
                    if (isAirDrop(i) && i != current) { target = i; ++st.rotations; ++st.airdropTurns; return; }
            // Other sets take turns among themselves, continuing after the last one aired.
            const int from = (isAirDrop(current) && lastOther >= 0) ? lastOther : current;
            for (int k = 1; k <= int(kMaxSets); ++k) {
                const int i = (from + k + int(kMaxSets)) % int(kMaxSets);
                if (usable(i) && (!isAirDrop(i) || allAirDrop())) {
                    target = i; ++st.rotations;
                    if (isAirDrop(i)) ++st.airdropTurns; else lastOther = i;
                    return;
                }
            }
        }
        if (usable(current)) { target = current; return; }
        target = -1;
        for (int i = 0; i < int(kMaxSets); ++i) if (usable(i)) { target = i; return; }
    }

    // The next command to program the controller with, or 0 when there's nothing to send now.
    // Waits for bluetoothd's command at every step, not only before the first.
    size_t nextOwn(uint8_t *out) {
        if (inflight || gaveUp() || hostBusy() || now < hostTurnUntil) return 0;
        if (step == kIdle) {
            if (!dirty) return 0;
            dirty = false;
            plan();
            step = kDisable;
        }
        for (;;) {
            const Set *s = target >= 0 ? &sets[target] : nullptr;
            if (!s && step > kDisable) {             // nothing to advertise: stay disabled
                step = kIdle;
                current = -1;
                return 0;
            }
            size_t n = 0;
            switch (step) {
            case kDisable:
                if (ctrlEnabled) { out[0] = 0x0a; out[1] = 0x20; out[2] = 1; out[3] = 0; n = 4; }
                break;
            case kAddr:
                ownTypeUsed = s->ownType;
                if (s->ownType == 1 && s->haveAddr) { out[0] = 0x05; out[1] = 0x20; out[2] = 6; copy(out + 3, s->addr, 6); n = 9; }
                break;
            case kParams: {
                const uint8_t type = legacyType(s->props);
                uint32_t imin = s->intervalMin, imax = s->intervalMax;
                if (hasAppleAirDrop(s->data, s->dataLen)) {
                    if (imin > kAirDropIntervalMax) imin = kAirDropIntervalMax;
                    if (imax > kAirDropIntervalMax) imax = kAirDropIntervalMax;
                }
                uint16_t lo = legacyInterval(imin, type), hi = legacyInterval(imax, type);
                if (hi < lo) hi = lo;
                out[0] = 0x06; out[1] = 0x20; out[2] = 15;
                out[3] = uint8_t(lo); out[4] = uint8_t(lo >> 8); out[5] = uint8_t(hi); out[6] = uint8_t(hi >> 8);
                out[7] = type; out[8] = ownTypeUsed; out[9] = s->peerType; copy(out + 10, s->peer, 6);
                out[16] = (s->channelMap & 7) ? (s->channelMap & 7) : 7; out[17] = s->filter;
                n = 18;
                break;
            }
            case kData: case kRsp: {
                const bool rsp = step == kRsp;
                bool cut = false;
                out[0] = rsp ? 0x09 : 0x08; out[1] = 0x20; out[2] = 32;
                out[3] = fitLegacy(rsp ? s->rsp : s->data, rsp ? s->rspLen : s->dataLen, out + 4, cut);
                if (cut) ++st.truncated;
                n = 35;
                break;
            }
            case kEnable:
                out[0] = 0x0a; out[1] = 0x20; out[2] = 1; out[3] = 1; n = 4;
                break;
            default:
                step = kIdle;
                return 0;
            }
            if (n) {
                inflight = true; inflightSince = now;
                st.lastOwnOp = rd16(out);
                ++st.ownSent;
                push(rd16(out), rd16(out), kOwn);
                return n;
            }
            ++step;
        }
    }

    // The send of the command nextOwn returned failed on USB. It is tried again, but only a few times. Ours go
    // out through bluetoothd's connection to the controller, so when bluetoothd is gone every one of them
    // fails: 50 times a second on December 23. The next command from outside starts them again (onHostCommand).
    void ownSendFailed() {
        inflight = false;
        dropOwn();
        step = kIdle;
        dirty = true;
        if (!gaveUp() && ++sendFailures == kMaxSendFailures) ++st.gaveUp;
    }
    bool gaveUp() const { return sendFailures >= kMaxSendFailures; }

    void tick(uint64_t nowMs) {
        now = nowMs;
        // A lost answer must not be made up for by the next one with the same opcode.
        while (fifoCount && fifo[0].kind != kOwn && since(fifo[0].when) > kForgetMs) {
            for (unsigned i = 1; i < fifoCount; ++i) fifo[i - 1] = fifo[i];
            --fifoCount;
            ++st.forgotten;
        }
        if (inflight && since(inflightSince) > kStuckMs) {
            ++st.stuck;
            inflight = false;
            dropOwn();
            step = kIdle;
            dirty = true;
        }
        st.enabledSets = uint8_t(enabledCount());
        st.currentHandle = current >= 0 ? sets[current].handle : 0xff;
        if (st.enabledSets > 1 && step == kIdle && !inflight && since(lastRotate) >= kRotateMs) {
            lastRotate = now;
            rotationDue = true;
            dirty = true;
        }
    }
    bool wantsWork() const { return !inflight && !gaveUp() && (dirty || step != kIdle); }
};

} // namespace Legacy
} // namespace BTLEAdv
