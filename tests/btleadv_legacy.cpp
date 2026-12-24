// Host tests for the extended-to-legacy advertising translator (BTLEAdvLegacy.hpp).
#include <BTLEAdvLegacy.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
using namespace BTLEAdv::Legacy;
typedef std::vector<uint8_t> Bytes;

static Core c;
static uint16_t opOf(const std::vector<uint8_t> &v, int line) { if (v.size() < 3) { fprintf(stderr, "empty own command at line %d\n", line); assert(false); } return uint16_t(v[0] | v[1] << 8); }
#define OP(v) opOf(v, __LINE__)

static size_t host(Bytes cmd, uint8_t *out, bool &replaced) { return c.onHostCommand(cmd.data(), cmd.size(), out, replaced); }

// The controller's Command Complete for opcode op with the given return parameters.
static Bytes complete(uint16_t op, Bytes ret) {
    Bytes e = {0x0e, uint8_t(3 + ret.size()), 1, uint8_t(op), uint8_t(op >> 8)};
    e.insert(e.end(), ret.begin(), ret.end());
    return e;
}

// Sends a translated host command and answers the harmless read; returns the event bluetoothd sees.
static Bytes translated(Bytes cmd) {
    uint8_t out[kMaxCommand]; bool replaced = false;
    size_t n = host(cmd, out, replaced);
    assert(replaced && n == 3 && out[2] == 0);
    const uint16_t sent = rd16(out);
    Bytes ev = sent == kOpLeReadBufferSize ? complete(sent, {0x00, 0xfb, 0x00, 0x0f}) : complete(sent, {0x00, 0x09});
    bool matched = false;
    assert(c.onEvent(ev.data(), ev.size(), matched) && matched);
    return ev;
}

// Takes the next own command and answers it with status.
static Bytes own(uint8_t status = 0) {
    uint8_t out[kMaxCommand];
    size_t n = c.nextOwn(out);
    if (!n) return {};
    Bytes cmd(out, out + n);
    Bytes ev = complete(rd16(out), {status});
    bool matched = false;
    assert(c.onEvent(ev.data(), ev.size(), matched) && matched);
    assert(ev[3] == 0 && ev[4] == 0);          // hidden from bluetoothd as a no-op
    return cmd;
}

static Bytes params(uint8_t handle, uint16_t props, uint32_t interval, uint8_t ownType) {
    Bytes p = {0x36, 0x20, 25, handle, uint8_t(props), uint8_t(props >> 8),
               uint8_t(interval), uint8_t(interval >> 8), 0, uint8_t(interval), uint8_t(interval >> 8), 0,
               7, ownType, 0, 0, 0, 0, 0, 0, 0, 0, 0x7f, 1, 0, 1, 0, 0};
    assert(p.size() == 28);
    return p;
}
static Bytes data(uint8_t handle, Bytes d, uint8_t op = 3, uint16_t opcode = 0x2037) {
    Bytes p = {uint8_t(opcode), uint8_t(opcode >> 8), uint8_t(4 + d.size()), handle, op, 1, uint8_t(d.size())};
    p.insert(p.end(), d.begin(), d.end());
    return p;
}
static Bytes enable(bool on, Bytes handles) {
    Bytes p = {0x39, 0x20, uint8_t(2 + 4 * handles.size()), uint8_t(on), uint8_t(handles.size())};
    for (auto h : handles) { p.push_back(h); p.push_back(0); p.push_back(0); p.push_back(0); }
    return p;
}

int main() {
    c.init();
    c.tick(1000);

    // Capability reads answer as Bluetooth 5 would.
    Bytes ev = translated({0x3b, 0x20, 0});
    assert(ev[3] == 0x3b && ev[4] == 0x20 && ev[5] == 0 && ev[6] == kNumSetsReported);
    ev = translated({0x3a, 0x20, 0});
    assert(ev[3] == 0x3a && ev[5] == 0 && ev[6] == 31 && ev[7] == 0);

    // Supported commands: the set command bits are added, the rest untouched.
    uint8_t out[kMaxCommand]; bool replaced = true;
    assert(host({0x02, 0x10, 0}, out, replaced) == 3 && !replaced);
    Bytes ret(65, 0x11); ret[0] = 0; ev = complete(0x1002, ret);
    bool matched = false;
    assert(c.onEvent(ev.data(), ev.size(), matched) && matched);
    assert(ev[6 + 36] == (0x11 | 0xfe) && ev[6 + 37] == (0x11 | 0x03) && ev[6 + 35] == 0x11);

    // An unrelated pass-through command is left alone, and so is its answer.
    assert(host({0x0b, 0x20, 7, 1, 0x30, 0, 0x30, 0, 0, 0}, out, replaced) == 10 && !replaced);
    ev = complete(0x200b, {0});
    assert(!c.onEvent(ev.data(), ev.size(), matched) && matched);

    // Nothing to program yet.
    assert(c.nextOwn(out) == 0);

    // One set: address, connectable+scannable legacy params, data, enable.
    const uint8_t addr[6] = {1, 2, 3, 4, 5, 0xc6};
    Bytes ra = {0x35, 0x20, 7, 0}; ra.insert(ra.end(), addr, addr + 6);
    ev = translated(ra); assert(ev[3] == 0x35 && ev[5] == 0);
    ev = translated(params(0, 0x13, 0x30, 1)); assert(ev[3] == 0x36 && ev[5] == 0 && ev[6] == 9);
    Bytes adv = {0x02, 0x01, 0x1a, 0x09, 0xff, 0x4c, 0x00, 0x10, 0x05, 0x01, 0x18, 0x41, 0x0a};
    translated(data(0, adv));
    translated(data(0, {0x03, 0x09, 'M', 'a'}, 3, 0x2038));
    assert(c.nextOwn(out) == 0);                  // not enabled yet
    translated(enable(true, {0}));

    Bytes cmd = own();                            // controller not advertising: no disable
    assert(OP(cmd) == 0x2005 && !memcmp(cmd.data() + 3, addr, 6));
    cmd = own();
    assert(OP(cmd) == 0x2006 && cmd.size() == 18);
    assert(rd16(cmd.data() + 3) == 0x30 && cmd[7] == 0x00 && cmd[8] == 1 && cmd[16] == 7);
    cmd = own();
    assert(OP(cmd) == 0x2008 && cmd.size() == 35 && cmd[3] == adv.size() && !memcmp(cmd.data() + 4, adv.data(), adv.size()));
    cmd = own();
    assert(OP(cmd) == 0x2009 && cmd[3] == 4 && cmd[5] == 0x09);
    cmd = own();
    assert(OP(cmd) == 0x200a && cmd[3] == 1);
    assert(c.ctrlEnabled && c.current == 0 && c.st.enableOk == 1);
    assert(own().empty());

    // Rotation needs two sets; one alone stays put.
    c.tick(2000); assert(own().empty());

    // Second set, non-connectable, short interval clamped to 100 ms, no address set: own type kept.
    translated(params(1, 0x10, 0x20, 1));
    translated(data(1, {0x07, 0xff, 0x4c, 0x00, 0x12, 0x02, 0x00, 0x03}));
    translated(enable(true, {1}));
    // Enabling marks dirty: the current set is reprogrammed (disable first).
    cmd = own(); assert(OP(cmd) == 0x200a && cmd[3] == 0);
    cmd = own(); assert(OP(cmd) == 0x2005);
    cmd = own(); assert(OP(cmd) == 0x2006);
    own(); own(); cmd = own(); assert(OP(cmd) == 0x200a && cmd[3] == 1);
    assert(c.current == 0);
    // Time to rotate: set 1 goes on air.
    c.tick(2300);
    cmd = own(); assert(OP(cmd) == 0x200a && cmd[3] == 0);
    cmd = own(); assert(OP(cmd) == 0x2006);          // no address for set 1
    assert(rd16(cmd.data() + 3) == 0xa0 && cmd[7] == 0x03 && cmd[8] == 1);
    own(); own(); cmd = own(); assert(OP(cmd) == 0x200a && cmd[3] == 1);
    assert(c.current == 1 && c.st.rotations == 1);
    // Next turn goes back to set 0.
    c.tick(2400); assert(own().empty());                       // too soon
    c.tick(2600); own(); own(); own(); own(); own(); own();
    assert(c.current == 0 && c.st.rotations == 2);

    // Third turn: set 1 again, straight to parameters since it has no address.
    c.tick(2900);
    cmd = own(); assert(OP(cmd) == 0x200a && cmd[3] == 0);
    cmd = own(); assert(OP(cmd) == 0x2006);
    while (!own().empty()) {}
    assert(c.current == 1 && c.st.rotations == 3 && c.ctrlEnabled);

    // Bad parameters: the set isn't enabled and isn't retried until bluetoothd changes it.
    c.init(); c.tick(5000);
    translated(params(2, 0x13, 0x30, 0));
    translated(enable(true, {2}));
    cmd = own(0x12); assert(OP(cmd) == 0x2006 && cmd[8] == 0);   // public: no address step
    assert(c.st.paramFail == 1);
    assert(own().empty() && !c.ctrlEnabled);
    translated(params(2, 0x13, 0x40, 0));                      // changed: tried again
    cmd = own(); assert(OP(cmd) == 0x2006 && rd16(cmd.data() + 3) == 0x40);

    // Address failure path, from scratch.
    c.init(); c.tick(6000);
    translated(ra);
    translated(params(0, 0x13, 0x30, 1));
    translated(enable(true, {0}));
    cmd = own(0x0c); assert(OP(cmd) == 0x2005);
    cmd = own(); assert(OP(cmd) == 0x2006 && cmd[8] == 0 && c.st.addrFail == 1);
    while (!own().empty()) {}
    assert(c.ctrlEnabled);

    // A central connects: advertising stopped, so it is turned back on.
    Bytes conn = {0x3e, 19, 0x01, 0x00, 0x40, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(!c.onEvent(conn.data(), conn.size(), matched) && !c.ctrlEnabled);
    cmd = own(); assert(OP(cmd) == 0x2005);          // no disable needed
    while (!own().empty()) {}
    assert(c.ctrlEnabled);

    // Disabling all: one disable, then idle.
    translated(enable(false, {}));
    cmd = own(); assert(OP(cmd) == 0x200a && cmd[3] == 0);
    assert(own().empty() && !c.ctrlEnabled && c.current == -1);

    // Data fragments are joined; long data keeps only whole AD structures that fit.
    c.init(); c.tick(7000);
    translated(params(3, 0x10, 0xa0, 0));
    Bytes a1 = {0x10, 0xff}; a1.resize(17, 0x41);             // 17 bytes
    Bytes a2 = {0x10, 0xff}; a2.resize(17, 0x42);             // 17 more: only the first fits
    translated(data(3, a1, 1)); translated(data(3, a2, 2));
    assert(c.find(3)->dataLen == 34);
    translated(enable(true, {3}));
    own(); cmd = own();
    assert(OP(cmd) == 0x2008 && cmd[3] == 17 && cmd[4 + 16] == 0x41 && c.st.truncated == 1);

    // Stuck own command is dropped after kStuckMs and the turn restarts.
    c.init(); c.tick(8000);
    translated(params(4, 0x10, 0xa0, 0)); translated(enable(true, {4}));
    assert(c.nextOwn(out) == 18 && c.inflight);
    c.tick(8500); assert(c.inflight);
    c.tick(9100); assert(!c.inflight && c.st.stuck == 1 && c.dirty);
    assert(c.nextOwn(out) == 18);

    // A busy host command holds own commands back.
    c.init(); c.tick(10000);
    translated(params(5, 0x10, 0xa0, 0)); translated(enable(true, {5}));
    assert(host({0x0c, 0x20, 2, 1, 0}, out, replaced) == 5);  // scan enable, unanswered
    assert(c.nextOwn(out) == 0);
    c.tick(10300); assert(c.nextOwn(out) == 18);               // old enough to ignore

    // Silent commands (IntelBTPatcher's scan address) are hidden too.
    c.noteSilent(0x2005);
    ev = complete(0x2005, {0});
    assert(c.onEvent(ev.data(), ev.size(), matched) && matched && ev[3] == 0);

    // Unknown Command Complete with no tracked command: untouched.
    ev = complete(0x0c14, {0, 'x'});
    assert(!c.onEvent(ev.data(), ev.size(), matched) && !matched);

    // Truncated event buffers are ignored.
    Bytes shortEv = {0x0e, 10, 1, 0x07};
    assert(!c.onEvent(shortEv.data(), shortEv.size(), matched));

    // HCI Reset forgets sets and controller state but keeps statistics.
    const uint32_t before = c.st.hostCommands;
    host({0x03, 0x0c, 0}, out, replaced);
    assert(!c.find(5) && !c.ctrlEnabled && c.st.hostCommands == before + 1);

    // AirDrop priority (this tree): Apple manufacturer data with TLV 0x05 is detected...
    {
        const uint8_t airdrop[] = {0x02, 0x01, 0x1a, 0x17, 0xff, 0x4c, 0x00, 0x05, 0x12,
                                   0x40, 0x3b, 0x78, 0x49, 0, 0, 0, 0, 0x03, 0x69, 0x45, 0x4f, 0x9a, 0x00, 0x48, 0x9b, 0x2b, 0x00};
        const uint8_t nearby[] = {0x0a, 0xff, 0x4c, 0x00, 0x10, 0x06, 0x45, 0x1d, 0x19, 0xe3, 0x21};
        const uint8_t multi[] = {0x0e, 0xff, 0x4c, 0x00, 0x10, 0x02, 0x00, 0x01, 0x05, 0x05, 1, 2, 3, 4, 5};
        const uint8_t other[] = {0x07, 0xff, 0x06, 0x00, 0x05, 0x02, 0x00, 0x00};   // not Apple
        const uint8_t bad[] = {0x20, 0xff, 0x4c, 0x00, 0x05};                     // overruns
        assert(hasAppleAirDrop(airdrop, sizeof(airdrop)));
        assert(!hasAppleAirDrop(nearby, sizeof(nearby)));
        assert(hasAppleAirDrop(multi, sizeof(multi)));
        assert(!hasAppleAirDrop(other, sizeof(other)));
        assert(!hasAppleAirDrop(bad, sizeof(bad)));
        assert(!hasAppleAirDrop(nullptr, 0));
        // ...and gets every other turn among three sets: A, X, A, Y, A, X ...
        static Core r;
        r.init();
        for (int i = 0; i < 3; ++i) { r.sets[i].used = r.sets[i].enabled = r.sets[i].haveParams = true; r.sets[i].handle = uint8_t(i); }
        memcpy(r.sets[1].data, airdrop, sizeof(airdrop)); r.sets[1].dataLen = sizeof(airdrop);
        memcpy(r.sets[0].data, nearby, sizeof(nearby)); r.sets[0].dataLen = sizeof(nearby);
        memcpy(r.sets[2].data, nearby, sizeof(nearby)); r.sets[2].dataLen = sizeof(nearby);
        int order[6]; r.current = 0;
        for (int k = 0; k < 6; ++k) { r.rotationDue = true; r.plan(); order[k] = r.target; r.current = r.target; }
        assert(order[0] == 1 && order[1] == 2 && order[2] == 1 && order[3] == 0 && order[4] == 1 && order[5] == 2);
        assert(r.st.airdropTurns == 3);
        // Without an AirDrop set, plain round robin is unchanged.
        r.sets[1].dataLen = 0; r.current = 0; r.rotationDue = true; r.plan(); assert(r.target == 1);
    }
    // One command at a time: bluetoothd's thread waits for ours, and ours for bluetoothd's.
    {
        static Core t;
        t.init(); t.tick(1000);
        uint8_t o[kMaxCommand]; bool rep = false, m = false;
        auto send = [&](Bytes cmd) { return t.onHostCommand(cmd.data(), cmd.size(), o, rep); };
        auto answer = [&](uint16_t op, Bytes ret) { Bytes e = complete(op, ret); m = false; t.onEvent(e.data(), e.size(), m); return e; };
        const Bytes address = {0x05, 0x20, 6, 1, 2, 3, 4, 5, 0x46};
        t.sets[0].used = t.sets[0].enabled = t.sets[0].haveParams = t.sets[0].haveAddr = true; t.sets[0].ownType = 1; t.dirty = true;
        // Ours is out: not bluetoothd's turn until it is answered.
        assert(t.nextOwn(o) == 9 && rd16(o) == kOpLeSetRandomAddress && !t.hostTurn());
        answer(kOpLeSetRandomAddress, {0});
        assert(m && t.hostTurn());
        // From here until bluetoothd's command is queued, and then until it is answered, ours wait.
        assert(t.wantsWork() && t.nextOwn(o) == 0);
        send(address);
        assert(!rep && t.hostTurnUntil == 0 && t.nextOwn(o) == 0);
        Bytes e = answer(kOpLeSetRandomAddress, {0});
        assert(m && e[3] == 0x05 && e[4] == 0x20);          // its own answer, not hidden
        assert(t.nextOwn(o) == 18 && rd16(o) == kOpLeSetAdvParams);
        answer(kOpLeSetAdvParams, {0});
        // A turn that isn't used runs out.
        assert(t.hostTurn() && t.nextOwn(o) == 0);
        t.tick(1000 + kHostTurnMs);
        assert(t.nextOwn(o) == 35);
        answer(kOpLeSetAdvData, {0});
        // A command that failed on USB is forgotten, so ours go on.
        send(address);
        assert(t.nextOwn(o) == 0);
        t.hostSendFailed(kOpLeSetRandomAddress);
        assert(t.fifoCount == 0 && t.nextOwn(o) == 35);
        answer(kOpLeSetScanRsp, {0});
        // Same for the one sent for bluetoothd, which also has to be answered before the next.
        t.noteSilent(kOpLeSetRandomAddress);
        assert(!t.hostTurn() && t.nextOwn(o) == 0);
        t.hostSendFailed(kOpLeSetRandomAddress);
        assert(t.hostTurn());
        // Host Number Of Completed Packets is never answered: it must not hold anything up.
        send({0x35, 0x0c, 5, 1, 0x01, 0x00, 0x01, 0x00});
        assert(!rep && t.fifoCount == 0 && t.nextOwn(o) == 4 && rd16(o) == kOpLeSetAdvEnable);
        answer(kOpLeSetAdvEnable, {0});
        assert(t.ctrlEnabled && t.step == kIdle);
        // A lost answer: the next one with that opcode belongs to whoever asked then.
        send(address);
        t.tick(t.now + kForgetMs); assert(t.fifoCount == 1);
        t.tick(t.now + 1); assert(t.fifoCount == 0 && t.st.forgotten == 1);
        t.dirty = true;
        assert(t.nextOwn(o) == 4); answer(kOpLeSetAdvEnable, {0});
        assert(t.nextOwn(o) == 9);
        e = answer(kOpLeSetRandomAddress, {0});
        assert(m && e[3] == 0 && e[4] == 0 && !t.inflight);  // ours, so hidden
        // An HCI Reset takes a while. It is as old as it is, not as old as the clock.
        t.tick(50000);
        send({0x03, 0x0c, 0});
        assert(t.now == 50000 && t.hostBusy());
        t.tick(50020);
        answer(kOpReset, {0});
        assert(m && t.st.forgotten == 1 && t.st.unmatched == 0);
        // The timer read the clock just before a command was queued on another thread: nothing is dropped.
        t.now = 50101;
        send({0x3b, 0x20, 0});                               // Read Number of Advertising Sets
        assert(rep && t.fifoCount == 1);
        t.tick(50100);
        assert(t.fifoCount == 1 && t.hostBusy());
        e = answer(kOpLeReadAdvTxPower, {0, 0});
        assert(m && e[3] == 0x3b && e[4] == 0x20 && t.st.forgotten == 1);
        t.ctrlEnabled = t.dirty = true;
        t.now = 50201;
        assert(t.nextOwn(o) == 4);
        t.tick(50200);
        assert(t.inflight && t.st.stuck == 0);
    }
    // A send that fails on USB is tried again. When bluetoothd is gone they all fail, so after a few in a row
    // ours wait for the next command. Two sets are on: a rotation is due every 250 ms all along.
    {
        static Core f;
        f.init();
        uint8_t o[kMaxCommand]; bool rep = false;
        uint64_t now = 1000;
        unsigned sent = 0, failed = 0;
        for (unsigned i = 0; i < 2; ++i) { f.sets[i].used = f.sets[i].enabled = f.sets[i].haveParams = true; f.sets[i].handle = uint8_t(i); }
        f.dirty = true;
        const auto answer = [&](uint16_t op) { Bytes e = complete(op, {0}); bool m = false; f.onEvent(e.data(), e.size(), m); assert(m); };
        // The 20 ms timer for a while. works() says whether a send goes through; it is then answered at once.
        const auto run = [&](uint64_t ms, auto works) {
            for (const uint64_t end = now + ms; now < end; now += 20) {
                f.tick(now);
                while (f.wantsWork() && f.nextOwn(o)) {
                    if (!works()) { ++failed; f.ownSendFailed(); break; }
                    ++sent; answer(rd16(o));
                }
            }
        };
        const auto up = [] { return true; };
        const auto down = [] { return false; };
        run(3000, up);
        assert(sent > 20 && f.st.enableOk > 5 && f.st.rotations > 5 && !failed);
        // Ten minutes without bluetoothd.
        run(600000, down);
        assert(failed == kMaxSendFailures && f.st.gaveUp == 1 && !f.wantsWork() && !f.nextOwn(o) && f.fifoCount == 0);
        // It's back, with a command that says nothing about advertising: ours go on once that is answered.
        const Bytes readAddress = {0x09, 0x10, 0};
        unsigned was = f.st.enableOk, sends = sent;
        f.onHostCommand(readAddress.data(), readAddress.size(), o, rep);
        run(100, up);
        assert(sent == sends);
        answer(0x1009);
        run(3000, up);
        assert(f.st.enableOk > was + 5 && failed == kMaxSendFailures && f.st.gaveUp == 1);
        // Still gone: the same few tries again, once for each command that comes.
        for (unsigned i = 2; i < 5; ++i) {
            f.onHostCommand(readAddress.data(), readAddress.size(), o, rep);
            answer(0x1009);
            run(60000, down);
            assert(failed == i * kMaxSendFailures && f.st.gaveUp == i);
        }
        f.onHostCommand(readAddress.data(), readAddress.size(), o, rep);
        answer(0x1009);
        // Failures that pass by themselves never add up: one short of the limit, then one that works.
        was = f.st.gaveUp; sends = sent;
        unsigned n = 0;
        run(60000, [&n] { return ++n % kMaxSendFailures == 0; });
        assert(f.st.gaveUp == was && sent > sends + 100);
        was = f.st.enableOk;
        run(3000, up);
        assert(f.st.enableOk > was + 5);
    }
    puts("btleadv_legacy: ok");
    return 0;
}
