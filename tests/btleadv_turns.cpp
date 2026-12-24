// Replays bluetoothd's private address change against the translator (BTLEAdvLegacy.hpp) with random
// timings, while two advertising sets take turns. Models the controller as one that handles a single
// command and drops another that arrives before it has answered. That is what the logs of December 22
// look like: bluetoothd's LE Set Random Address timed out after 10 s and an orphan answer followed.
//
// Run twice: with bluetoothd's thread asking for its turn, as kern_start.cpp does, nothing may collide
// or go missing. Without asking the fault must show up, or this test couldn't catch it.
#include <BTLEAdvLegacy.hpp>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>
using namespace BTLEAdv::Legacy;
typedef std::vector<uint8_t> Bytes;

static Bytes params(uint8_t h) { return {0x36,0x20,25,h,0x13,0,0xa0,0,0,0xa0,0,0,7,1,0,0,0,0,0,0,0,0,0x7f,1,0,1,0,0}; }
static Bytes data(uint8_t h) { return {0x37,0x20,9,h,3,1,5,4,0xff,0x4c,0,0x10}; }
static Bytes enable(bool on, uint8_t h) { return {0x39,0x20,6,uint8_t(on),1,h,0,0,0}; }
static Bytes setAddress(uint8_t h, uint8_t x) { return {0x35,0x20,7,h,x,1,2,3,4,0x4c}; }
static Bytes randomAddress(uint8_t x) { return {0x05,0x20,6,x,9,8,7,6,0x4c}; }
static Bytes scanParams() { return {0x0b,0x20,7,0,0x30,0,0x30,0,1,0}; }
static Bytes scan(bool on) { return {0x0c,0x20,2,uint8_t(on),0}; }

struct Result { unsigned host, own, collisions, timeouts, orphans, stuck, gaveUp; };

static Result run(unsigned seed, bool asks) {
    static Core c;
    c.init();
    Result r {};
    std::mt19937 g(seed);
    auto between = [&](double a, double b) { return a + (b - a) * (g() % 10000) / 10000.0; };
    std::vector<Bytes> script;                       // an empty entry is a pause
    for (uint8_t h : {0, 2}) for (const Bytes &b : {params(h), setAddress(h, 1), data(h), enable(true, h)}) script.push_back(b);
    for (uint8_t i = 0; i < 6; ++i) {
        script.push_back({});
        for (uint8_t h : {0, 2}) script.push_back(enable(false, h));
        script.push_back(scan(false)); script.push_back(randomAddress(i));
        for (uint8_t h : {0, 2}) { script.push_back(setAddress(h, i)); script.push_back(enable(true, h)); }
        script.push_back(scanParams()); script.push_back(scan(true));
    }
    enum { kReady, kAsking, kSending, kWaiting } host = kReady;
    double t = 0, hostAt = 1, sentAt = 0, ownAt = 0, workAt = 0, timerAt = 0, answerAt = 0;
    size_t at = 0;
    unsigned asked = 0;
    uint16_t wanted = 0, handling = 0;
    bool ownOut = false, busy = false;               // ours on its way to the controller; controller at work
    uint16_t ownOp = 0;
    auto arrive = [&](uint16_t op) {
        if (busy) { ++r.collisions; return; }
        busy = true; handling = op;
        answerAt = t + (g() % 100 ? between(0.3, 2.5) : between(35, 60));      // now and then a slow one
    };
    while (at < script.size()) {
        double next = std::min(timerAt, workAt);
        next = std::min(next, host == kWaiting ? sentAt + 10000 : hostAt);
        if (ownOut) next = std::min(next, ownAt);
        if (busy) next = std::min(next, answerAt);
        t = std::max(t, next);
        assert(t < 4e6);
        c.now = uint64_t(t);
        if (busy && answerAt <= t) {
            busy = false;
            uint8_t ev[16] = {0x0e, 4, 1, uint8_t(handling), uint8_t(handling >> 8)};
            bool matched = false;
            c.onEvent(ev, sizeof(ev), matched);
            const uint16_t op = rd16(ev + 3);
            if (op == wanted && host == kWaiting) { ++at; host = kReady; hostAt = t + between(0, 1.5); }
            else if (op != kOpNop) ++r.orphans;
            workAt = t + between(0, 0.3);
        } else if (ownOut && ownAt <= t) {
            ownOut = false;
            arrive(ownOp);
        } else if (host == kWaiting && sentAt + 10000 <= t) {
            ++r.timeouts; ++at; host = kReady; hostAt = t + between(0, 1);
        } else if (host != kWaiting && hostAt <= t) {
            const Bytes &cmd = script[at];
            if (host == kReady) {
                if (cmd.empty()) { ++at; hostAt = t + between(200, 900); continue; }
                host = asks ? kAsking : kSending; asked = 0;
            }
            if (host == kAsking) {
                if (!c.hostTurn() && asked++ < 200) { hostAt = t + between(1, 1.3); continue; }
                r.gaveUp += asked > 200;
                host = kSending; hostAt = t + between(0, 0.1);
                continue;
            }
            uint8_t out[kMaxCommand];
            bool replaced = false;
            c.onHostCommand(cmd.data(), cmd.size(), out, replaced);
            wanted = rd16(cmd.data());
            ++r.host; host = kWaiting; sentAt = t;
            arrive(replaced ? rd16(out) : wanted);
            if (c.wantsWork()) workAt = t + between(0, 0.3);
        } else {
            if (timerAt <= t) { c.tick(uint64_t(t)); timerAt = t + 20; }
            if (workAt <= t) workAt = 1e18;
            uint8_t out[kMaxCommand];
            if (!ownOut && c.nextOwn(out)) { ownOp = rd16(out); ownOut = true; ownAt = t + between(0, 0.4); ++r.own; }
        }
    }
    r.stuck = c.st.stuck;
    return r;
}

int main() {
    for (bool asks : {true, false}) {
        Result s {};
        const unsigned seeds = 80;
        for (unsigned i = 0; i < seeds; ++i) {
            const Result r = run(i, asks);
            s.host += r.host; s.own += r.own; s.collisions += r.collisions; s.timeouts += r.timeouts;
            s.orphans += r.orphans; s.stuck += r.stuck; s.gaveUp += r.gaveUp;
        }
        printf("btleadv_turns: %s: %u address changes, %u commands from bluetoothd, %u ours, %u collisions, %u timeouts, %u orphans\n",
               asks ? "taking turns" : "not taking turns (control)", seeds * 6, s.host, s.own, s.collisions, s.timeouts, s.orphans);
        if (asks) assert(!s.collisions && !s.timeouts && !s.orphans && !s.stuck && !s.gaveUp && s.own > s.host);
        else assert(s.collisions && s.timeouts);
    }
    puts("btleadv_turns: ok");
}
