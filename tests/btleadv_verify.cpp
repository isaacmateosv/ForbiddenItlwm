// Host tests for the seal and signature checks of bluetoothd and BlueTool (BTLEAdvVerify.hpp).
// With arguments, also runs against copies of the sealed programs: a plain read of the installed files
// can return the patched pages, so they must be the decompressed originals. bluetoothd first, then BlueTool.
#include <BTLEAdvPatches.hpp>
#include <BTLEAdvVerify.hpp>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <thread>
#include <vector>
#if defined(__x86_64__)
#include <sys/mman.h>
#endif
using namespace BTLEAdv::Verify;
typedef std::vector<uint8_t> Bytes;
static constexpr size_t kBlock = 16384;
static constexpr int32_t kEntry = 70;                // the number of the check's entry, any will do
static constexpr uint32_t kTable = 0xd0;

struct Vnode { uint8_t before[kTable]; Op *operations; const Bytes *sealed; };
static_assert(offsetof(Vnode, operations) == kTable, "vnode");
struct Description { int32_t entry; } static description {kEntry};

// Stands in for the file system: passes only when every block equals the sealed file. Like APFS it
// reports the volume as damaged when one doesn't.
static unsigned calls, reports;
static int fileSystemCheck(Args *a) {
    ++calls;
    const auto *vnode = static_cast<const Vnode *>(a->vnode);
    if (a->blockSize) *a->blockSize = kBlock;
    if (!a->bytes) return 0;
    if (a->offset % int64_t(kBlock)) return 22;
    assert(size_t(a->offset) + a->size <= vnode->sealed->size());
    if (memcmp(vnode->sealed->data() + a->offset, a->bytes, a->size) == 0) return 0;
    ++reports;
    return kMismatch;
}
static int otherCheck(Args *) { return 7; }

static std::vector<Edit> allEdits() {
    std::vector<Edit> edits;
    for (const auto &p : BTLEAdv::kPatches) edits.push_back({p.find, p.replace, p.size});
    for (const auto &e : kBlueToolFixup) edits.push_back(e);
    return edits;
}
// What Lilu's findAndReplace does to one page: every whole match inside it.
static bool apply(uint8_t *page, const Edit &e) {
    bool any = false;
    for (uint8_t *at = page, *end = page + kPage; (at = static_cast<uint8_t *>(memmem(at, size_t(end - at), e.find, e.size))); at += e.size, any = true)
        memcpy(at, e.replace, e.size);
    return any;
}

// The kext's side, as in kern_start.cpp.
struct Kext {
    std::vector<Edit> edits = allEdits();
    std::unique_ptr<Originals> originals {new Originals()};
    Hook hook {nullptr, &description.entry, kTable, 0, {}};
    unsigned fixed = 0, refused = 0, signFixed = 0, signRefused = 0;
};
static Kext *kext;
static bool oursFirst = true;                        // which of the two kexts' hooks of cs_validate_page runs first
enum Fix { kNone, kSealOnly, kBoth };                // kSealOnly: 0.9.4 and 0.9.5
static constexpr int kKilled = 9;                    // SIGKILL: a page that doesn't match its signature was used
static int hooked(Args *a) {
    const uint32_t file = kext->hook.file(a->vnode);
    if (!needsOriginals(*kext->originals, file, *a)) return kext->hook.original(a);
    static uint8_t scratch[kMaxBlock];
    int error = checkOriginals(*kext->originals, file, kext->edits.data(), kext->edits.size(), *a, kext->hook.original, scratch, sizeof(scratch));
    if (!error) { ++kext->fixed; return 0; }
    error = kext->hook.original(a);
    if (error) ++kext->refused;
    return error;
}

// One program: its pages in memory, patched in place, and macOS reading them in.
struct Program {
    const Bytes sealed;
    Bytes cache;
    std::vector<bool> resident, validated, tainted;  // a whole block is read in, each page is validated when it's used
    Vnode vnode {};
    const uint32_t file;
    const Fix fix;
    unsigned patchedPages = 0;
    Program(Bytes bytes, uint32_t which, Op *table, Fix f = kBoth)
        : sealed(std::move(bytes)), cache(sealed.size()), resident(sealed.size() / kPage), validated(resident), tainted(resident), file(which), fix(f) {
        vnode.operations = table; vnode.sealed = &sealed;
    }
    int check(size_t offset, const uint8_t *bytes, size_t size) {     // as decmpfs calls it
        size_t block = kBlock;
        Args a {&description, &vnode, int64_t(offset), bytes, size, &block, nullptr, 0, nullptr, nullptr};
        const int error = vnode.operations[description.entry](&a);
        assert(block == kBlock);
        return error;
    }
    // cs_validate_page. True when the bytes aren't the signed ones. Both kexts hook it, let the kernel check
    // first, and then patch the page they were given.
    bool validate(size_t page) {
        uint8_t *live = cache.data() + page * kPage;
        const Bytes before(live, live + kPage);
        const uint8_t *original = nullptr;
        const auto kernel = [&](uint8_t *bytes) { return memcmp(bytes, &sealed[page * kPage], kPage) != 0; };
        const auto blueToolFixup = [&](uint8_t *bytes, auto next) {
            const bool bad = next(bytes);
            for (const auto &e : kBlueToolFixup) apply(bytes, e);
            return bad;
        };
        const auto ours = [&](uint8_t *bytes, auto next) {
            const auto &edits = kext->edits;
            bool bad;
            if (fix != kNone) {
                kext->hook.see(file, &vnode, hooked);
                if (fix == kBoth) original = originalOf(*kext->originals, file, page * kPage, bytes, edits.data(), edits.size());
                if (!original && willBeEdited(bytes, edits.data(), edits.size())) kext->originals->record(file, page * kPage, bytes);
            }
            if (!original) {
                bad = next(bytes);
            } else {
                static uint8_t scratch[kPage];
                memcpy(scratch, original, kPage);
                bad = next(scratch);
                ++(bad ? kext->signRefused : kext->signFixed);
            }
            for (const auto &e : edits) apply(bytes, e);
            return bad;
        };
        const bool bad = oursFirst ? ours(live, [&](uint8_t *b) { return blueToolFixup(b, kernel); })
                                   : blueToolFixup(live, [&](uint8_t *b) { return ours(b, kernel); });
        const bool changed = memcmp(before.data(), live, kPage) != 0;
        assert(!original || !changed);               // checked again: it stays exactly as it was
        patchedPages += changed;
        return bad;
    }
    // A page fault. An error here is the SIGBUS, and kKilled the SIGKILL. A page once found bad stays so.
    int touch(size_t page) {
        if (!resident[page]) if (const int error = readIn(page)) return error;
        if (!validated[page] && !tainted[page]) { tainted[page] = validate(page); validated[page] = true; }
        return tainted[page] ? kKilled : 0;
    }
    void drop(size_t page) { resident[page] = validated[page] = tainted[page] = false; }
    int readIn(size_t page) {
        const size_t first = page * kPage / kBlock * kBlock, last = std::min(first + kBlock, cache.size());
        std::vector<size_t> absent;
        for (size_t at = first; at < last; at += kPage)
            if (!resident[at / kPage]) { memcpy(&cache[at], &sealed[at], kPage); absent.push_back(at / kPage); }
        const Bytes before(cache.begin() + long(first), cache.begin() + long(last));
        const int error = check(first, &cache[first], last - first);
        assert(memcmp(before.data(), &cache[first], last - first) == 0);   // live pages are never written
        if (error) return error;
        for (size_t p : absent) resident[p] = true;
        // upl_commit_range: every page of the block has to be validated again when it's next used.
        for (size_t at = first; at < last; at += kPage) if (!tainted[at / kPage]) validated[at / kPage] = false;
        return 0;
    }
    int touchAll() { for (size_t p = 0; p < resident.size(); ++p) if (const int e = touch(p)) return e; return 0; }
    // Pages that share a block with the page, are resident and were not patched.
    std::vector<size_t> neighbours(size_t page) {
        std::vector<size_t> r;
        for (size_t p = page / 4 * 4; p < page / 4 * 4 + 4 && p < resident.size(); ++p)
            if (p != page && memcmp(&cache[p * kPage], &sealed[p * kPage], kPage) == 0) r.push_back(p);
        return r;
    }
};

static Bytes noise(size_t size, unsigned seed) {
    std::mt19937 g(seed);
    Bytes b(size);
    for (auto &x : b) x = uint8_t(g());
    return b;
}
static void put(Bytes &file, size_t at, const uint8_t *bytes, size_t size) { memcpy(file.data() + at, bytes, size); }
static std::vector<Op> table() { std::vector<Op> t(100, otherCheck); t[kEntry] = fileSystemCheck; return t; }
static void fresh() { delete kext; kext = new Kext(); calls = reports = 0; }

static Bytes sample() {
    Bytes file = noise(6 * kBlock + 3 * kPage, 1);   // the last block is short, as at the end of a file
    put(file, 0x0d1e, btfVendorFind, sizeof(btfVendorFind));
    put(file, kBlock + kPage + 0x5f1, btfChipsetFind, sizeof(btfChipsetFind));
    put(file, kBlock + kPage + 0x80d, btfChipsetFind, sizeof(btfChipsetFind));      // two edits in one page
    put(file, kBlock + 3 * kPage, btfChipsetFind15_4, sizeof(btfChipsetFind15_4));  // two pages in one block
    put(file, 4 * kBlock + 0x40, BTLEAdv::kPatches[0].find, BTLEAdv::kPatches[0].size);
    put(file, 6 * kBlock + 2 * kPage + 9, btfVendorFind, sizeof(btfVendorFind));    // in the short block
    return file;
}

static void readBack() {
    // Without the fix: the page beside a patched one can't be read again, and the volume is reported.
    fresh();
    auto plain = table();
    Program before(sample(), kBluetoothd, plain.data(), kNone);
    assert(before.touchAll() == 0 && before.patchedPages == 5 && reports == 0);
    before.drop(1);
    assert(before.touch(1) == kMismatch && reports == 1);
    // With it: read again, no report, and the patched page is still patched.
    fresh();
    auto operations = table();
    Program p(sample(), kBluetoothd, operations.data());
    assert(p.touchAll() == 0 && p.patchedPages == 5 && kext->originals->count == 5 && kext->originals->dropped == 0);
    assert(kext->hook.installed && operations[kEntry] == hooked && kext->hook.original == fileSystemCheck);
    for (size_t i = 0; i < operations.size(); ++i) assert(i == size_t(kEntry) || operations[i] == otherCheck);
    p.drop(1);
    assert(p.touch(1) == 0 && kext->fixed == 1 && memcmp(&p.cache[0x0d1e], btfVendorReplace, sizeof(btfVendorReplace)) == 0);
    // A patched page that is dropped comes back clean, is patched again, and its first copy is kept.
    p.drop(0);
    assert(p.touch(0) == 0 && p.patchedPages == 6 && kext->originals->count == 5);
    // Any order of dropping and reading, for a while. Never an error, never a report.
    std::mt19937 g(5);
    for (unsigned i = 0; i < 20000; ++i) { const size_t page = g() % p.resident.size(); if (g() & 1) p.drop(page); else assert(p.touch(page) == 0); }
    assert(reports == 0 && kext->refused == 0 && kext->fixed > 100 && kext->originals->count == 5);
    assert(kext->signRefused == 0 && kext->signFixed > 100);
}

// Once a page is read back, the others in its block are checked against the signature again when they're used.
static void signatures() {
    // Without that part of the fix, as in 0.9.5: the page beside the patched one comes back, and then the
    // patched one kills whoever uses it. Every time, for a page that stays in memory: BlueTool never starts again.
    fresh();
    auto old = table();
    Program before(sample(), kBlueTool, old.data(), kSealOnly);
    assert(before.touchAll() == 0);
    before.drop(1);
    assert(before.touch(1) == 0 && kext->fixed == 1 && reports == 0);
    for (int start = 0; start < 3; ++start) assert(before.touch(0) == kKilled);
    assert(before.touch(1) == 0 && before.touch(5) == 0);      // the pages that aren't patched, or not in that block
    // With it: accepted, still patched, and the original that is kept hasn't changed.
    fresh();
    auto operations = table();
    Program p(sample(), kBluetoothd, operations.data());
    assert(p.touchAll() == 0 && kext->signFixed == 0);         // the first time it is the page itself that is checked
    const Bytes patched = p.cache;
    const auto again = [&](size_t page) { p.validated[page] = p.tainted[page] = false; return p.touch(page); };
    p.drop(1);
    assert(p.touch(1) == 0 && !p.validated[0] && p.touch(0) == 0 && p.touch(0) == 0 && kext->signFixed == 1);
    p.drop(4);                                                 // two patched pages in this block
    assert(p.touch(4) == 0 && p.touch(5) == 0 && p.touch(7) == 0 && kext->signFixed == 3 && p.cache == patched);
    assert(memcmp(kext->originals->find(kBluetoothd, 0), &p.sealed[0], kPage) == 0);
    // Anything else in a patched page is refused as before: next to the edit, inside it, or another edit's
    // bytes where the original has no such edit...
    for (size_t at : {size_t(0), size_t(0x0d1d), size_t(0x0d1e), size_t(0x0d1e + 6), size_t(0x0d1e + 7), size_t(kPage - 1)}) {
        p.cache[at] ^= 1; assert(again(0) == kKilled); p.cache[at] ^= 1; assert(again(0) == 0);
    }
    memcpy(&p.cache[0x200], btfNops, sizeof(btfNops));
    assert(again(0) == kKilled);
    p.cache = patched;
    // ...and so is a change in a page that isn't patched, or a patched page's bytes at another place.
    p.cache[kPage + 7] ^= 1; assert(again(1) == kKilled);
    memcpy(&p.cache[kPage], &patched[0], kPage); assert(again(1) == kKilled);
    p.cache = patched;
    assert(again(1) == 0 && again(0) == 0 && kext->signRefused == 0);
    // An original that isn't what was signed: the kernel still decides, and refuses it.
    fresh();
    auto lateTable = table();
    Program late(sample(), kBluetoothd, lateTable.data());
    Bytes damaged(late.sealed.begin(), late.sealed.begin() + long(kPage));
    damaged[0x100] ^= 1;
    kext->originals->record(kBluetoothd, 0, damaged.data());
    for (const auto &e : kext->edits) apply(damaged.data(), e);
    memcpy(late.cache.data(), damaged.data(), kPage);
    late.resident[0] = true;
    assert(late.touch(0) == kKilled && kext->signRefused == 1 && kext->signFixed == 0);
}

static void refusals() {
    fresh();
    auto operations = table();
    Program p(sample(), kBluetoothd, operations.data());
    assert(p.touchAll() == 0);
    const auto whole = [&](size_t offset, size_t size) { return p.check(offset, &p.cache[offset], size); };
    unsigned was = calls;
    assert(whole(2 * kBlock, kBlock) == 0 && calls == was + 1 && kext->fixed == 0);     // nothing patched there: one plain check
    assert(whole(0, kBlock) == 0 && whole(kBlock, kBlock) == 0 && whole(6 * kBlock, 3 * kPage) == 0 && kext->fixed == 3);
    assert(whole(0, p.cache.size()) == 0 && kext->fixed == 4 && reports == 0);
    // One changed byte anywhere else is refused: beside a patched page...
    for (size_t at : {size_t(kPage + 7), size_t(3 * kPage), size_t(kBlock - 1)}) { p.cache[at] ^= 1; assert(whole(0, kBlock) == kMismatch); p.cache[at] ^= 1; }
    // ...in the patched page itself, next to the edit, and inside the edited bytes...
    for (size_t at : {size_t(0), size_t(0x0d1d), size_t(0x0d1e + 6), size_t(0x0d1e + 7), size_t(kPage - 1)}) { p.cache[at] ^= 1; assert(whole(0, kBlock) == kMismatch); p.cache[at] ^= 1; }
    // ...in another block of the same request, and in a block with nothing patched.
    p.cache[2 * kBlock + 5] ^= 1;
    assert(whole(0, 3 * kBlock) == kMismatch && whole(2 * kBlock, kBlock) == kMismatch);
    p.cache[2 * kBlock + 5] ^= 1;
    assert(kext->refused == 9);                      // the last one never needed the originals
    // An edit's replacement bytes where the original has no such edit are a change like any other.
    const Bytes saved(p.cache.begin(), p.cache.begin() + long(kPage));
    memcpy(&p.cache[0x200], btfNops, sizeof(btfNops));
    assert(whole(0, kBlock) == kMismatch);
    memcpy(&p.cache[0], saved.data(), kPage);
    assert(whole(0, kBlock) == 0);
    // Another file with the vnode's address: checked as it is, whether it is intact or not.
    const Bytes other = noise(p.sealed.size(), 9);
    p.vnode.sealed = &other;
    assert(p.check(0, other.data(), kBlock) == 0 && whole(0, kBlock) == kMismatch);
    p.vnode.sealed = &p.sealed;
    // Other vnodes, size queries and calls that involve hashes, flags or a kind go straight through.
    Program stranger(sample(), kBluetoothd, operations.data(), kNone);
    stranger.cache = p.cache;
    unsigned fixed = kext->fixed;
    assert(stranger.check(0, stranger.cache.data(), kBlock) == kMismatch);
    size_t block = kBlock; void *hashes = nullptr; uint32_t kind = 0;
    const auto direct = [&](Args a) { return operations[kEntry](&a); };
    assert(direct({&description, &p.vnode, 0, nullptr, 0, &block, nullptr, 0, nullptr, nullptr}) == 0 && block == kBlock);
    assert(direct({&description, &p.vnode, 0, p.cache.data(), kBlock, nullptr, nullptr, 0, nullptr, nullptr}) == kMismatch);
    assert(direct({&description, &p.vnode, 0, p.cache.data(), kBlock, &block, &hashes, 0, nullptr, nullptr}) == kMismatch);
    assert(direct({&description, &p.vnode, 0, p.cache.data(), kBlock, &block, nullptr, 1, nullptr, nullptr}) == kMismatch);
    assert(direct({&description, &p.vnode, 0, p.cache.data(), kBlock, &block, nullptr, 0, nullptr, &kind}) == kMismatch);
    // So do sizes and offsets a page-in never uses, and blocks larger than the copy's buffer.
    assert(direct({&description, &p.vnode, int64_t(kPage), &p.cache[kPage], kBlock, &block, nullptr, 0, nullptr, nullptr}) == 22);
    assert(direct({&description, &p.vnode, 0, p.cache.data(), kBlock - 100, &block, nullptr, 0, nullptr, nullptr}) == kMismatch);
    for (size_t odd : {size_t(1), 3 * kPage, 2 * kMaxBlock}) { block = odd; assert(direct({&description, &p.vnode, 0, p.cache.data(), kBlock, &block, nullptr, 0, nullptr, nullptr}) == kMismatch); }
    assert(kext->fixed == fixed);
    // A page patched without its original being kept fails as it always did.
    fresh();
    auto lateTable = table();
    Program late(sample(), kBluetoothd, lateTable.data(), kNone);
    assert(late.touchAll() == 0);
    kext->hook.see(kBluetoothd, &late.vnode, hooked);
    assert(late.check(0, late.cache.data(), kBlock) == kMismatch && kext->fixed == 0);
    // An original read from a damaged copy doesn't help either: the file system still decides.
    late.cache[0x100] ^= 1;
    kext->originals->record(kBluetoothd, 0, late.cache.data());
    memcpy(&late.cache[0x0d1e], btfVendorFind, sizeof(btfVendorFind));
    assert(late.check(0, late.cache.data(), kBlock) == kMismatch);
    // More pages than slots: the extra ones are counted and fail as before, nothing is overwritten.
    fresh();
    Bytes many = noise((kMaxPages + 4) * kPage, 2);
    for (unsigned i = 0; i < kMaxPages + 3; ++i) put(many, i * kPage + 64, btfVendorFind, sizeof(btfVendorFind));
    auto fullTable = table();
    Program full(many, kBluetoothd, fullTable.data());
    for (size_t i = 0; i < full.resident.size(); ++i) { memcpy(&full.cache[i * kPage], &full.sealed[i * kPage], kPage); full.validate(i); }
    assert(kext->originals->count == kMaxPages && kext->originals->dropped == 3);
    assert(full.check(0, full.cache.data(), kBlock) == 0 && full.check(kMaxPages * kPage, &full.cache[kMaxPages * kPage], kBlock) == kMismatch);
}

static void bothPrograms() {
    // The same offsets in both files, so a mix-up of the two would be caught.
    fresh();
    auto operations = table();
    Bytes daemon = noise(2 * kBlock, 3), tool = noise(2 * kBlock, 4);
    put(daemon, 100, btfVendorFind, sizeof(btfVendorFind));
    put(tool, 100, btfPathFind, sizeof(btfPathFind));
    Program d(daemon, kBluetoothd, operations.data()), t(tool, kBlueTool, operations.data());
    assert(d.touchAll() == 0 && t.touchAll() == 0 && kext->originals->count == 2);
    assert(!strcmp(reinterpret_cast<char *>(&t.cache[100]), "/System/Library/CoreServices/boot.efi"));
    // The new path is shorter: what BlueToolFixup leaves of the old one is part of the known edit.
    assert(memcmp(&t.cache[100 + 38], &tool[100 + 38], 13) == 0);
    d.drop(2); t.drop(2);
    assert(d.touch(2) == 0 && t.touch(2) == 0 && kext->fixed == 2 && reports == 0);
    // macOS can reuse the vnode of one for the other: it then counts as the new one only.
    for (const bool swapped : {false, true}) {
        const uint32_t was = swapped ? kBlueTool : kBluetoothd, now = swapped ? kBluetoothd : kBlueTool;
        fresh();
        auto again = table();
        Program first(swapped ? tool : daemon, was, again.data());
        assert(first.touchAll() == 0 && kext->hook.file(&first.vnode) == was);
        Program next(swapped ? daemon : tool, now, again.data());
        next.vnode.sealed = &next.sealed;
        kext->hook.vnodes[was] = &next.vnode;
        assert(next.touchAll() == 0 && kext->hook.file(&next.vnode) == now && kext->hook.vnodes[was] == nullptr);
        next.drop(1);
        assert(next.touch(1) == 0 && kext->fixed == 1 && reports == 0);
    }
}

static void installing() {
    // Many threads at once: the entry changes once, and nobody ever sees it without its original.
    for (unsigned round = 0; round < 200; ++round) {
        fresh();
        auto operations = table();
        const Bytes file = noise(kBlock, round);
        Program p(file, kBluetoothd, operations.data(), kNone);
        std::vector<std::thread> threads;
        for (unsigned i = 0; i < 4; ++i) threads.emplace_back([&] {
            kext->hook.see(kBluetoothd, &p.vnode, hooked);
            const Op now = __atomic_load_n(&operations[kEntry], __ATOMIC_ACQUIRE);
            assert(now == hooked && kext->hook.original == fileSystemCheck);
        });
        for (auto &t : threads) t.join();
        assert(kext->hook.installed == 1);
    }
    // Another file system's table, an empty entry or an impossible number: left alone.
    fresh();
    auto first = table(), second = table(), empty = table();
    second[kEntry] = otherCheck; empty[kEntry] = nullptr;
    Vnode a {{}, empty.data(), nullptr}, b {{}, nullptr, nullptr}, c {{}, first.data(), nullptr}, e {{}, second.data(), nullptr};
    kext->hook.see(kBluetoothd, &a, hooked); kext->hook.see(kBluetoothd, &b, hooked);
    for (int32_t bad : {0, -1, 256, 1 << 30}) { description.entry = bad; kext->hook.see(kBluetoothd, &c, hooked); }
    description.entry = kEntry;
    assert(!kext->hook.installed && !kext->hook.original && first[kEntry] == fileSystemCheck && !empty[kEntry]);
    kext->hook.see(kBluetoothd, &c, hooked);
    kext->hook.see(kBlueTool, &e, hooked);
    assert(kext->hook.installed && first[kEntry] == hooked && second[kEntry] == otherCheck && kext->hook.original == fileSystemCheck);
}

// VNOP_VERIFY from the 26.7.3 kernel (25G342), whole.
static const uint8_t kKernelCode[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x58,0x4c,0x89,0xc3,0x49,0x89,0xd6,0x49,0x89,0xff,0x48,0x8b,
    0x45,0x20,0x8b,0x55,0x10,0x4c,0x8b,0x45,0x18,0x4d,0x85,0xc0,0x4c,0x8d,0x15,0x05,0xca,0xa4,0x00,0x4d,0x0f,0x45,0xd0,0x48,
    0xc7,0x45,0xd0,0x00,0x00,0x00,0x00,0x4c,0x8d,0x05,0xba,0x31,0x7d,0x00,0x4c,0x89,0x45,0x98,0x48,0x89,0x7d,0xa0,0x48,0x89,
    0x75,0xa8,0x4c,0x89,0x75,0xb0,0x48,0x89,0x4d,0xb8,0x48,0x89,0x5d,0xc0,0x89,0x55,0xd0,0x4c,0x89,0x4d,0xc8,0x4c,0x89,0x55,
    0xd8,0x48,0x85,0xc0,0x74,0x06,0xc7,0x00,0x00,0x00,0x00,0x00,0x48,0x89,0x45,0xe0,0x49,0x8b,0x8f,0xd0,0x00,0x00,0x00,0x48,
    0x63,0x15,0x7a,0x31,0x7d,0x00,0x48,0x8d,0x7d,0x98,0xff,0x14,0xd1,0x4c,0x89,0xff,0x90,0x90,0x90,0x83,0xf8,0x2d,0x75,0x19,
    0x4d,0x85,0xf6,0x0f,0x95,0xc1,0x48,0x85,0xdb,0x0f,0x94,0xc2,0x31,0xc0,0x08,0xca,0x75,0x07,0x48,0xc7,0x03,0x00,0x00,0x00,
    0x00,0x48,0x83,0xc4,0x58,0x5b,0x41,0x5e,0x41,0x5f,0x5d,0xc3,
};
static_assert(sizeof(kKernelCode) == 0xb4, "VNOP_VERIFY");
static constexpr uint64_t kCodeAddress = 0xffffff80004b6300, kDescriptionAddress = 0xffffff8000c894f8;

static Args seen;
static int remember(Args *a) { seen = *a; return 5; }
static void kernelCode() {
    assert(vnodeTableOffset(kKernelCode, kCodeAddress, kDescriptionAddress) == 0xd0);
    assert(vnodeTableOffset(kKernelCode, kCodeAddress + 0x1234000, kDescriptionAddress + 0x1234000) == 0xd0);     // at any slide
    assert(vnodeTableOffset(kKernelCode, kCodeAddress, kDescriptionAddress + 8) == 0);
    // Any other function is left alone: every byte that isn't an address counts.
    unsigned ignored = 0;
    for (size_t i = 0; i < kVnopVerifySize; ++i) {
        Bytes changed(kKernelCode, kKernelCode + sizeof(kKernelCode));
        changed[i] ^= 0x04;
        const uint32_t offset = vnodeTableOffset(changed.data(), kCodeAddress, kDescriptionAddress);
        if (offset == 0xd0) ++ignored;               // the default context's address, which isn't used
        else assert(offset == 0);
    }
    assert(ignored == 4);
#if defined(__x86_64__)
    // Runs that code on a made-up vnode: the arguments must arrive where Args says they are.
    const size_t size = 8192;
    auto *page = static_cast<uint8_t *>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
    assert(page != MAP_FAILED);
    memcpy(page, kKernelCode, sizeof(kKernelCode));
    memcpy(page + 4096, &description, sizeof(description));
    const auto aim = [&](size_t at) { const int32_t distance = int32_t(4096 - (at + 4)); memcpy(page + at, &distance, 4); };
    aim(0x27); aim(0x3a); aim(0x7a);
    assert(mprotect(page, 4096, PROT_READ | PROT_EXEC) == 0);
    assert(vnodeTableOffset(page, uint64_t(page), uint64_t(page) + 4096) == 0xd0);
    auto operations = table();
    operations[kEntry] = remember;
    Vnode vnode {{}, operations.data(), nullptr};
    uint8_t bytes[16]; size_t block = 1; void *hashes = nullptr; int context = 0; uint32_t kind = 3;
    typedef int (*Function)(void *, int64_t, uint8_t *, size_t, size_t *, void **, uint32_t, void *, uint32_t *);
    const int result = reinterpret_cast<Function>(page)(&vnode, 0x123456789000, bytes, 0x4000, &block, &hashes, 6, &context, &kind);
    assert(result == 5 && kind == 0 && block == 1);
    assert(seen.desc == page + 4096 && seen.vnode == &vnode && seen.offset == 0x123456789000 && seen.bytes == bytes && seen.size == 0x4000);
    assert(seen.blockSize == &block && seen.hashes == &hashes && seen.flags == 6 && seen.context == &context && seen.kind == &kind);
    munmap(page, size);
    printf("seal check: the kernel's own VNOP_VERIFY hands over the arguments as expected\n");
#endif
}

static Bytes load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); abort(); }
    Bytes file; uint8_t buffer[65536];
    for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) file.insert(file.end(), buffer, buffer + n);
    fclose(f);
    file.resize((file.size() + kBlock - 1) / kBlock * kBlock);
    return file;
}
// Every page beside a patched one is dropped and read again, and then the patched one is used: without any
// fix, with the one for the seal alone, and with both.
static void sealedFile(const char *path, uint32_t which) {
    const Bytes file = load(path);
    // Only the x86_64 slice is ever validated on an Intel Mac.
    size_t from = 0, to = 0;
    const auto big = [&](size_t at) { return size_t(file[at]) << 24 | size_t(file[at + 1]) << 16 | size_t(file[at + 2]) << 8 | file[at + 3]; };
    for (size_t i = 0; i < big(4); ++i) if (big(8 + 20 * i) == 0x1000007) { from = big(16 + 20 * i); to = from + big(20 + 20 * i); }
    assert(to > from);
    unsigned pages[3] {}, tried[3] {}, failed[3] {}, killed[3] {};
    Kext *const kept = kext;                         // the originals of both programs, for main()
    for (const Fix fix : {kNone, kSealOnly, kBoth}) {
        std::unique_ptr<Kext> alone(fix == kBoth ? nullptr : new Kext());
        kext = alone ? alone.get() : kept;
        const unsigned already = kext->originals->count;
        auto operations = table();
        Program p(file, which, operations.data(), fix);
        reports = 0;
        for (size_t page = from / kPage; page < (to + kPage - 1) / kPage; ++page) assert(p.touch(page) == 0);
        pages[fix] = p.patchedPages;
        for (size_t page = from / kPage; page < (to + kPage - 1) / kPage; ++page) {
            if (memcmp(&p.cache[page * kPage], &p.sealed[page * kPage], kPage) == 0) continue;
            for (size_t beside : p.neighbours(page)) {
                ++tried[fix];
                p.drop(beside);
                if (p.touch(beside)) { ++failed[fix]; memcpy(&p.cache[beside * kPage], &p.sealed[beside * kPage], kPage); p.resident[beside] = p.validated[beside] = true; }
                else if (p.touch(page)) { ++killed[fix]; p.drop(page); assert(p.touch(page) == 0); }
            }
        }
        if (fix == kBoth) assert(kext->originals->count - already == p.patchedPages && kext->originals->dropped == 0 && reports == 0);
    }
    kext = kept;
    printf("%s: %u pages patched, %u beside them read again\n", path, pages[kBoth], tried[kBoth]);
    printf("  without the fix %u can't be read; with the seal fix alone %u kill afterwards; with both %u and %u\n", failed[kNone], killed[kSealOnly], failed[kBoth], killed[kBoth]);
    assert(pages[kNone] == pages[kBoth] && pages[kSealOnly] == pages[kBoth] && tried[kNone] && tried[kSealOnly] == tried[kNone] && tried[kBoth] == tried[kNone]);
    assert(failed[kNone] == tried[kNone] && !failed[kSealOnly] && killed[kSealOnly] == tried[kNone] && !failed[kBoth] && !killed[kBoth]);
}

int main(int argc, char **argv) {
    kernelCode();
    for (const bool first : {false, true}) {
        oursFirst = first;
        readBack();
        signatures();
        refusals();
        bothPrograms();
        installing();
    }
    printf("seal check: made-up programs passed\n");
    fresh();
    for (int i = 1; i < argc && i < int(kFiles); ++i) { kext->hook.installed = 0; kext->hook.original = nullptr; sealedFile(argv[i], uint32_t(i)); }
    if (argc > 2) printf("both programs: %u pages kept, room for %u\n", kext->originals->count, kMaxPages);
    delete kext;
}
