// SPDX-License-Identifier: GPL-3.0-only
// Keeps macOS from rejecting bluetoothd and BlueTool because of the pages BTLEAdvFixup and BlueToolFixup
// patched.
//
// Both programs are compressed files on the sealed volume. macOS checks them in 16 KB blocks when pages
// are read in, but an Intel Mac pages in 4 KB units. The kexts patch pages in place, after that check.
// When macOS later drops an unpatched page and needs it again, it reads that page back and checks the
// whole block, patched neighbour included. The block no longer matches the seal, the read fails with
// EBADMSG ("decmpfs: Verification failed with error 94") and the program dies with SIGBUS.
//
// So the original of every page about to be patched is kept here. A check that covers a patched page is
// made on a private copy, with the originals in place of the patched pages. The file system's own check
// still decides. A page counts as patched only when it is its original plus the known edits and nothing
// else; a page that differs in any other way is checked, and rejected, as before.
//
// Passing that check is not enough. When the page that was read back is handed over (upl_commit_range), the
// kernel forgets that it had validated the code signature of the others in the block, and checks each one
// again the next time it is used. A patched page fails that: it is marked as tainted and whoever uses it is
// killed ("CODE SIGNING: ... rejecting invalid page"). A tainted page of code is thrown away after the kill,
// but BlueTool's patched page is data and stays, so BlueTool dies at every start and Bluetooth can't be
// turned on until a reboot. That check gets the page's original too, under the same condition.
//
// The seal check is an entry in the file system's table of vnode operations, which is where it is hooked:
// decmpfs calls it from there. VNOP_VERIFY, the function around it, is compiled into its callers, so
// hooking that one does nothing.
//
// Kept free of kernel types so it can be tested on the host (tests/btleadv_verify.cpp).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace BTLEAdv {
namespace Verify {

static constexpr size_t kPage = 4096;
static constexpr size_t kMaxBlock = 32 * 1024;     // macOS uses 16 KB
static constexpr unsigned kMaxPages = 16;          // on 26.7.3: 8 of bluetoothd's and 2 of BlueTool's
static constexpr int kMismatch = 94;               // EBADMSG: the bytes don't match the seal

enum File : uint32_t { kNoFile, kBluetoothd, kBlueTool, kFiles };

struct Edit { const uint8_t *find, *replace; size_t size; };

// What BlueToolFixup 2.7.3 changes (acidanthera/BrcmPatchRAM): the last one in BlueTool, the others in
// bluetoothd. Its optional patches (-btlfxallowanyaddr, -btlfxnvramcheck, -btlfxboardid) are not covered.
static const uint8_t btfVendorFind[] = { 0x81,0xfa,0x5c,0x0a,0x00,0x00,0x74 };
static const uint8_t btfVendorReplace[] = { 0x81,0xfa,0x5c,0x0a,0x00,0x00,0xeb };
static const uint8_t btfChipsetFind[] = { 0x81,0xf9,0xcf,0x07,0x00,0x00,0x72 };
static const uint8_t btfChipsetReplace[] = { 0x81,0xf9,0xcf,0x07,0x00,0x00,0xeb };
static const uint8_t btfChipsetFind13_3[] = { 0x81,0xf9,0x9e,0x0f,0x00,0x00,0x77,0x1a };
static const uint8_t btfChipsetFind15_4[] = { 0x81,0xf9,0x6f,0x17,0x00,0x00,0x77,0x30 };
static const uint8_t btfNops[] = { 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90 };
// It writes the new path and its end only: the rest of the old one stays behind it.
static const uint8_t btfPathFind[] = "/etc/bluetool/SkipBluetoothAutomaticFirmwareUpdate";
static const uint8_t btfPathReplace[] = "/System/Library/CoreServices/boot.efi\0rmwareUpdate";
static_assert(sizeof(btfVendorFind) == sizeof(btfVendorReplace) && sizeof(btfChipsetFind) == sizeof(btfChipsetReplace) &&
              sizeof(btfChipsetFind13_3) == sizeof(btfNops) && sizeof(btfChipsetFind15_4) == sizeof(btfNops) &&
              sizeof(btfPathFind) == 51 && sizeof(btfPathReplace) == 51, "edit size");
static const Edit kBlueToolFixup[] = {
    { btfVendorFind, btfVendorReplace, sizeof(btfVendorFind) },
    { btfChipsetFind, btfChipsetReplace, sizeof(btfChipsetFind) },
    { btfChipsetFind13_3, btfNops, sizeof(btfChipsetFind13_3) },
    { btfChipsetFind15_4, btfNops, sizeof(btfChipsetFind15_4) },
    { btfPathFind, btfPathReplace, sizeof(btfPathFind) },
};

inline bool contains(const uint8_t *page, const uint8_t *find, size_t size) {
    if (!size || size > kPage) return false;
    for (size_t i = 0; i + size <= kPage; ++i)
        if (page[i] == find[0] && page[i + size - 1] == find[size - 1] && memcmp(page + i, find, size) == 0) return true;
    return false;
}
// True when one of the edits is about to change this page.
inline bool willBeEdited(const uint8_t *page, const Edit *edits, size_t count) {
    for (size_t i = 0; i < count; ++i) if (contains(page, edits[i].find, edits[i].size)) return true;
    return false;
}
// True when live is original with these edits applied, each one whole and in its place, and nothing else.
inline bool onlyEdits(const uint8_t *original, const uint8_t *live, const Edit *edits, size_t count) {
    for (size_t i = 0; i < kPage;) {
        if (original[i] == live[i]) { ++i; continue; }
        size_t next = 0;
        for (size_t e = 0; e < count && !next; ++e) {
            const size_t size = edits[e].size;
            for (size_t s = i + 1 >= size ? i + 1 - size : 0; s <= i && s + size <= kPage; ++s)
                if (memcmp(original + s, edits[e].find, size) == 0 && memcmp(live + s, edits[e].replace, size) == 0) { next = s + size; break; }
        }
        if (!next) return false;
        i = next;
    }
    return true;
}

// Pages are recorded while they are validated, where nothing may block or allocate, and read during a
// check, on any thread. A slot is claimed once, published once and never changed afterwards.
struct Originals {
    enum : uint32_t { kFree, kWriting, kReady };
    struct Slot { uint32_t state, file; uint64_t offset; uint8_t bytes[kPage]; };
    Slot slots[kMaxPages];
    uint32_t count, dropped;

    const uint8_t *find(uint32_t file, uint64_t offset) const {
        for (const auto &s : slots)
            if (__atomic_load_n(&s.state, __ATOMIC_ACQUIRE) == kReady && s.file == file && s.offset == offset) return s.bytes;
        return nullptr;
    }
    // Keeps the page at this file offset. The first copy stays: it is the one read from the sealed file.
    void record(uint32_t file, uint64_t offset, const uint8_t *page) {
        if (find(file, offset)) return;
        for (auto &s : slots) {
            uint32_t expected = kFree;
            if (!__atomic_compare_exchange_n(&s.state, &expected, uint32_t(kWriting), false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) continue;
            s.file = file;
            s.offset = offset;
            memcpy(s.bytes, page, kPage);
            __atomic_store_n(&s.state, uint32_t(kReady), __ATOMIC_RELEASE);
            __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);
            return;
        }
        __atomic_add_fetch(&dropped, 1, __ATOMIC_RELAXED);
    }
    // True when a recorded page inside [offset, offset + size) is no longer its original.
    bool changed(uint32_t file, uint64_t offset, const uint8_t *live, size_t size) const {
        for (const auto &s : slots)
            if (__atomic_load_n(&s.state, __ATOMIC_ACQUIRE) == kReady && s.file == file && s.offset >= offset &&
                s.offset - offset < size && size - (s.offset - offset) >= kPage && memcmp(live + (s.offset - offset), s.bytes, kPage) != 0)
                return true;
        return false;
    }
};

// struct vnop_verify_args, as the 26.7.3 kernel fills it in and APFS reads it.
struct Args {
    const void *desc;
    void *vnode;
    int64_t offset;
    const uint8_t *bytes;
    size_t size;
    size_t *blockSize;
    void **hashes;
    uint32_t flags;
    void *context;
    uint32_t *kind;
};
static_assert(sizeof(void *) == 8 && offsetof(Args, vnode) == 0x08 && offsetof(Args, offset) == 0x10 && offsetof(Args, bytes) == 0x18 &&
              offsetof(Args, size) == 0x20 && offsetof(Args, blockSize) == 0x28 && offsetof(Args, hashes) == 0x30 &&
              offsetof(Args, flags) == 0x38 && offsetof(Args, context) == 0x40 && offsetof(Args, kind) == 0x48 && sizeof(Args) == 0x50,
              "vnop_verify_args");
typedef int (*Op)(Args *);                         // 0 when the bytes match the seal

// The start of VNOP_VERIFY in the 26.7.3 kernel, up to its call of the operation. -1: an address or
// offset that is read or ignored. It holds everything the hook relies on: where each argument goes in
// Args, where a vnode keeps its table, and how the entry is found.
static const int16_t kVnopVerify[] = {
    0x55, 0x48,0x89,0xe5, 0x41,0x57, 0x41,0x56, 0x53, 0x48,0x83,0xec,0x58,
    0x4c,0x89,0xc3, 0x49,0x89,0xd6, 0x49,0x89,0xff, 0x48,0x8b,0x45,0x20, 0x8b,0x55,0x10, 0x4c,0x8b,0x45,0x18, 0x4d,0x85,0xc0,
    0x4c,0x8d,0x15,-1,-1,-1,-1, 0x4d,0x0f,0x45,0xd0, 0x48,0xc7,0x45,0xd0,0,0,0,0,
    0x4c,0x8d,0x05,-1,-1,-1,-1, 0x4c,0x89,0x45,0x98,                        // 0x37: the operation's description
    0x48,0x89,0x7d,0xa0, 0x48,0x89,0x75,0xa8, 0x4c,0x89,0x75,0xb0, 0x48,0x89,0x4d,0xb8, 0x48,0x89,0x5d,0xc0,
    0x89,0x55,0xd0, 0x4c,0x89,0x4d,0xc8, 0x4c,0x89,0x55,0xd8, 0x48,0x85,0xc0, 0x74,0x06, 0xc7,0,0,0,0,0, 0x48,0x89,0x45,0xe0,
    0x49,0x8b,0x8f,-1,-1,-1,-1,                                             // 0x70: the vnode's table
    0x48,0x63,0x15,-1,-1,-1,-1,                                             // 0x77: the entry's number
    0x48,0x8d,0x7d,0x98, 0xff,0x14,0xd1,
};
static constexpr size_t kVnopVerifySize = sizeof(kVnopVerify) / sizeof(kVnopVerify[0]);
static_assert(kVnopVerifySize == 0x85, "VNOP_VERIFY");

// Where a vnode keeps its table of operations, read from the running kernel's own VNOP_VERIFY at
// `address`. 0 when that function isn't exactly the one above: then nothing is hooked.
inline uint32_t vnodeTableOffset(const uint8_t *code, uint64_t address, uint64_t description) {
    for (size_t i = 0; i < kVnopVerifySize; ++i) if (kVnopVerify[i] >= 0 && code[i] != kVnopVerify[i]) return 0;
    int32_t first, second; uint32_t table;
    memcpy(&first, code + 0x3a, 4); memcpy(&second, code + 0x7a, 4); memcpy(&table, code + 0x73, 4);
    if (address + 0x3e + uint64_t(int64_t(first)) != description || address + 0x7e + uint64_t(int64_t(second)) != description) return 0;
    return table % 8 == 0 && table >= 0x40 && table < 0x200 ? table : 0;
}

// The hook itself, and which vnodes it is about.
struct Hook {
    Op original;                // the file system's check
    const int32_t *entry;       // the check's entry number, which vnop_verify_desc starts with
    uint32_t table;             // vnodeTableOffset(). 0: nothing is hooked, and nothing needs recording
    uint32_t installed;
    void *vnodes[kFiles];       // the two programs, as last seen when one of their pages was validated

    // A vnode that was reused for another file since does no harm: that file's pages aren't a recorded
    // page plus the known edits.
    uint32_t file(const void *vnode) const {
        for (uint32_t i = kNoFile + 1; i < kFiles; ++i) if (vnode == __atomic_load_n(&vnodes[i], __ATOMIC_RELAXED)) return i;
        return kNoFile;
    }
    // Called with one of the two programs' vnodes, on any thread. The first call puts `ours` in the table
    // that vnode uses. The table is ordinary kernel memory and one pointer is exchanged in one step: no
    // code is changed, and every other file still gets the original check, through `ours`.
    void see(uint32_t which, void *vnode, Op ours) {
        if (__atomic_load_n(&vnodes[which], __ATOMIC_RELAXED) != vnode) {
            // The other program's vnode can have been reused for this one.
            for (auto &other : vnodes) { void *same = vnode; __atomic_compare_exchange_n(&other, &same, nullptr, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED); }
            __atomic_store_n(&vnodes[which], vnode, __ATOMIC_RELAXED);
        }
        if (__atomic_load_n(&installed, __ATOMIC_ACQUIRE)) return;
        Op *operations;
        memcpy(&operations, static_cast<const uint8_t *>(vnode) + table, sizeof(operations));
        const int32_t number = *entry;
        if (!operations || number <= 0 || number >= 256) return;
        Op current = __atomic_load_n(&operations[number], __ATOMIC_ACQUIRE), saved = nullptr;
        if (!current || current == ours) return;
        // The original first: another thread can come through the new entry at once.
        if (!__atomic_compare_exchange_n(&original, &saved, current, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) && saved != current) return;
        if (__atomic_compare_exchange_n(&operations[number], &current, ours, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            __atomic_store_n(&installed, 1, __ATOMIC_RELEASE);
    }
};

// True for a plain check of data that covers a patched page. Everything else goes to the file system
// untouched: other files, size queries, and calls that hand over or collect hashes.
inline bool needsOriginals(const Originals &originals, uint32_t file, const Args &a) {
    return file && a.bytes && a.size && a.blockSize && *a.blockSize && !a.hashes && !a.flags && !a.kind && a.offset >= 0 &&
           originals.changed(file, uint64_t(a.offset), a.bytes, a.size);
}

// For a signature check: the original of this page, when the page is that original plus known edits and
// nothing else. nullptr when it isn't, or isn't patched: then the page is checked as it is.
inline const uint8_t *originalOf(const Originals &originals, uint32_t file, uint64_t offset, const uint8_t *live,
                                 const Edit *edits, size_t editCount) {
    const uint8_t *original = originals.find(file, offset);
    return original && memcmp(live, original, kPage) != 0 && onlyEdits(original, live, edits, editCount) ? original : nullptr;
}

// Makes the check block by block, on a copy with the originals in place of the patched pages. Returns 0
// only when the file system accepts every block. scratch holds one block.
inline int checkOriginals(const Originals &originals, uint32_t file, const Edit *edits, size_t editCount, const Args &a, Op check,
                          uint8_t *scratch, size_t scratchSize) {
    const uint64_t offset = uint64_t(a.offset);
    const size_t block = *a.blockSize;
    if (a.size % kPage || block < kPage || block > scratchSize || (block & (block - 1)) || (offset & (block - 1))) return kMismatch;
    for (size_t at = 0; at < a.size; at += block) {
        const size_t n = a.size - at < block ? a.size - at : block;
        Args one = a;
        size_t blockSize = block;
        one.offset = int64_t(offset + at); one.bytes = a.bytes + at; one.size = n; one.blockSize = &blockSize;
        for (size_t page = 0; page < n; page += kPage) {
            const uint8_t *original = originals.find(file, offset + at + page);
            if (!original || memcmp(a.bytes + at + page, original, kPage) == 0) continue;
            if (!onlyEdits(original, a.bytes + at + page, edits, editCount)) return kMismatch;
            if (one.bytes != scratch) { memcpy(scratch, a.bytes + at, n); one.bytes = scratch; }
            memcpy(scratch + page, original, kPage);
        }
        if (const int error = check(&one)) return error;
    }
    return 0;
}

} // namespace Verify
} // namespace BTLEAdv
