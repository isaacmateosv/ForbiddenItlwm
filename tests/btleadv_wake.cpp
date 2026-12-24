// A wake from sleep, as in the logs of December 22: the controller comes back empty, its firmware loader
// (IntelBluetoothFirmware) starts sending the firmware, and bluetoothd waits until that is done.
// The loader sends one command at a time and takes the first event that arrives as its answer. Any command
// of ours in between breaks the load: the loader then waits out 10 s and bluetoothd finds a controller
// without firmware.
//
// Run twice: with the translator told about the new controller, as kern_start.cpp does, the load must be
// undisturbed. Without that the fault must show up, or this test couldn't catch it.
#include <BTLEAdvLegacy.hpp>
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>
using namespace BTLEAdv::Legacy;
typedef std::vector<uint8_t> Bytes;

static Bytes params(uint8_t h) { return {0x36,0x20,25,h,0x13,0,0xa0,0,0,0xa0,0,0,7,1,0,0,0,0,0,0,0,0,0x7f,1,0,1,0,0}; }
static Bytes address(uint8_t h) { return {0x35,0x20,7,h,7,1,2,3,4,0x4c}; }
static Bytes data(uint8_t h) { return {0x37,0x20,9,h,3,1,5,4,0xff,0x4c,0,0x10}; }
static Bytes enable(uint8_t h) { return {0x39,0x20,6,1,1,h,0,0,0}; }
static const Bytes kReset {0x03,0x0c,0}, kReadVersion {0x05,0xfc,0}, kBootParams {0x0d,0xfc,0}, kIntelReset {0x01,0xfc,8,0,1,0,1,0,8,4,0};

struct Bench {
    Core c;
    uint64_t t = 0, nextTick = 0;
    unsigned own = 0;                // commands of ours that reached the controller
    std::mt19937 g;
    explicit Bench(unsigned seed) : g(seed) { c.init(); }

    // The answer to a command, as its sender sees it: the opcode it reads.
    uint16_t answer(uint16_t op) {
        uint8_t ev[8] = {0x0e, 4, 1, uint8_t(op), uint8_t(op >> 8), 0};
        bool matched = false;
        c.now = t;
        c.onEvent(ev, 6, matched);
        return rd16(ev + 3);
    }
    // Lets time pass with the 20 ms timer running. Ours are answered at once, or fail on USB when it's gone.
    void pass(uint64_t ms, bool present) {
        for (const uint64_t end = t + ms; t < end; ++t) {
            c.now = t;
            if (t >= nextTick) { c.tick(t); nextTick = t + 20; }
            uint8_t out[kMaxCommand];
            while (c.nextOwn(out)) {
                if (!present) { c.ownSendFailed(); break; }
                ++own;
                assert(answer(rd16(out)) == kOpNop);
            }
        }
    }
    // A command from the loader or bluetoothd. True when nothing of ours came before its answer.
    bool command(const Bytes &b, unsigned ms) {
        const unsigned before = own;
        uint8_t out[kMaxCommand];
        bool replaced = false;
        while (!c.hostTurn()) pass(1, true);
        c.now = t;
        c.onHostCommand(b.data(), b.size(), out, replaced);
        pass(ms, true);
        const uint16_t op = rd16(b.data());
        assert(answer(replaced ? rd16(out) : op) == op);
        return own == before;
    }
    void bluetoothdStarts() {
        command(kReset, 2);
        for (uint8_t h : {0, 2}) for (const Bytes &b : {params(h), address(h), data(h), enable(h)}) command(b, 2);
    }
    // The loader: two commands, then 1.2 s of firmware over the bulk pipe, which this kext doesn't see.
    bool load() {
        const unsigned before = own;
        bool clean = command(kReadVersion, 2);
        clean &= command(kBootParams, 2);
        pass(1200, true);
        clean &= command(kIntelReset, 300);
        return clean && own == before;
    }
};

int main() {
    unsigned disturbed[2] {}, commands[2] {};
    const unsigned seeds = 200;
    for (bool told : {true, false}) for (unsigned seed = 0; seed < seeds; ++seed) {
        Bench b(seed);
        b.c.newController();                         // the boot
        assert(b.load());
        b.bluetoothdStarts();
        b.pass(300 + b.g() % 3000, true);
        assert(b.own > 6 && b.c.enabledCount() == 2);

        for (unsigned wake = 0; wake < 3; ++wake) {
            b.pass(b.g() % 700, false);              // asleep, then the old device is still there but dead
            if (told) b.c.newController();
            const unsigned before = b.own;
            const bool clean = b.load();
            disturbed[told] += !clean;
            commands[told] += b.own - before;
            if (told) {
                assert(clean && !b.c.enabledCount() && !b.c.dirty && !b.c.inflight);
                assert(b.c.st.controllers == wake + 2 && b.c.st.setsLeft == wake + 1);
            }
            // bluetoothd sets everything up again, and both sets are back on air.
            const unsigned enabled = b.c.st.enableOk;
            b.bluetoothdStarts();
            b.pass(1500, true);
            assert(b.c.enabledCount() == 2 && b.c.st.enableOk >= enabled + 4);
        }
        assert(!b.c.st.stuck && !b.c.st.unmatched);
    }
    printf("btleadv_wake: told about the new controller: %u of %u firmware loads disturbed, %u commands of ours during them\n", disturbed[1], seeds * 3, commands[1]);
    printf("btleadv_wake: not told (control): %u of %u disturbed, %u commands of ours\n", disturbed[0], seeds * 3, commands[0]);
    assert(!disturbed[1] && !commands[1]);
    assert(disturbed[0] == seeds * 3);
    puts("btleadv_wake: ok");
}
