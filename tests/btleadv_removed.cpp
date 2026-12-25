// The controller disappears while bluetoothd has it open: at every wake from sleep, where the PC cuts its
// power. bluetoothd must end then, so that launchd starts a new one, which finds the controller again.
//
// Given a 26.7.3 bluetoothd, on an Intel Mac, this runs bluetoothd's own code: the callback macOS calls when
// the controller is gone. Without the patch it must show the fault of December 24: the callback returns,
// nothing is open any more, and every command fails with 1205. The file must be an unpatched copy, as a
// plain read of the installed one can return pages that were patched in memory.
// Without a file only the patch's own bytes are run.
#include <BTLEAdvPatches.hpp>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <vector>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__x86_64__)
typedef std::vector<uint8_t> Bytes;
static constexpr size_t kPage = 4096;
static constexpr int kWentOn = 42;                  // the process didn't end by itself

// bluetoothd 26.7.3 (25G342), as far as it is used here. Offsets from the start of its x86_64 image.
enum : size_t {
    kGone = 0xeeca3,                                // DeviceNotificationCB(controller, service, message, argument)
    kDestroy = 0xeedcd,                             // BTDeviceDestroy(controller): closes and frees it
    kSend = 0xe9e7b,                                // sends to the open controller: (kind, data, length)
    kLog = 0x24fa53,                                // (format, ...)
    kOpen = 0xb236b8,                               // the controller that is open
    kFound = 0xb235c8, kFoundCount = 0xb23618,      // the ones that were found
    kStackGuard = 0xaa4608, kStackProbe = 0xaa45a0, // pointers to other libraries
    kFree = 0x87e9b2, kLock = 0x87ef10, kUnlock = 0x87ef1c, kSignal = 0x87eeda,     // and calls to them
};
static constexpr uint32_t kTerminated = 0xe0000010, kSignaledWakeup = 0xe0000350;
struct Controller { int32_t open, tried; const char *name; uint8_t rest[0x1100]; };

// Shared with the processes the code runs in.
struct Shared { Controller chip, other; int32_t locks, freed; uint32_t sent; bool stillOpen; char line[128]; };
static Shared *shared;
static uint64_t guard = 0x1122334455667788;
static void logged(const char *format) { strlcpy(shared->line, format, sizeof(shared->line)); }
static void released(const void *memory) { shared->freed += memory == &shared->chip; }
static int locked(void *) { ++shared->locks; return 0; }
static int unlocked(void *) { --shared->locks; return 0; }
static int nothing(void *) { return 0; }

// Runs something in a process of its own. Returns how that process ended.
template <class What> static int statusOf(What what) {
    *shared = Shared {};
    shared->chip.open = shared->other.open = 1;
    const pid_t child = fork();
    assert(child >= 0);
    if (!child) { what(); _exit(kWentOn); }
    int status = 0;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
    return WEXITSTATUS(status);
}

struct Image {
    uint8_t *base = nullptr;
    size_t size = 0;
    template <class T> T &at(size_t offset) { return *reinterpret_cast<T *>(base + offset); }
    template <class F> F *function(size_t offset) { return reinterpret_cast<F *>(base + offset); }
    // Points a call to another library here: "jmpq *slot(%rip)".
    void import(size_t stub, void *target) {
        int32_t distance;
        assert(base[stub] == 0xff && base[stub + 1] == 0x25);
        memcpy(&distance, base + stub + 2, 4);
        at<void *>(stub + 6 + size_t(distance)) = target;
    }
    explicit Image(const char *path) {
        FILE *f = fopen(path, "rb");
        if (!f) { perror(path); exit(1); }
        Bytes file; uint8_t buffer[65536];
        for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) file.insert(file.end(), buffer, buffer + n);
        fclose(f);
        const auto big = [&](size_t i) { return uint32_t(file[i]) << 24 | uint32_t(file[i + 1]) << 16 | uint32_t(file[i + 2]) << 8 | file[i + 3]; };
        size_t from = 0;
        if (big(0) == FAT_MAGIC) for (uint32_t i = 0; i < big(4); ++i) if (big(8 + 20 * i) == uint32_t(CPU_TYPE_X86_64)) from = big(16 + 20 * i);
        const auto *header = reinterpret_cast<const mach_header_64 *>(&file[from]);
        assert(header->magic == MH_MAGIC_64 && header->cputype == CPU_TYPE_X86_64);
        // Laid out the way dyld does it. The first round only adds up the size.
        for (const bool copy : {false, true}) {
            const uint8_t *next = &file[from + sizeof(*header)];
            for (uint32_t i = 0; i < header->ncmds; ++i) {
                const auto *segment = reinterpret_cast<const segment_command_64 *>(next);
                next += segment->cmdsize;
                if (segment->cmd != LC_SEGMENT_64 || !segment->vmaddr) continue;
                const size_t offset = segment->vmaddr - 0x100000000;
                if (copy) memcpy(base + offset, &file[from + segment->fileoff], segment->filesize);
                else size = std::max(size, offset + size_t(segment->vmsize));
            }
            if (copy) break;
            base = static_cast<uint8_t *>(mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0));
            assert(base != MAP_FAILED);
        }
    }
    // What Lilu's findAndReplace does: every whole match inside a page.
    unsigned apply(const BTLEAdv::Patch &p) {
        unsigned count = 0;
        for (uint8_t *page = base; page < base + size; page += kPage)
            for (uint8_t *at = page; (at = static_cast<uint8_t *>(memmem(at, size_t(page + kPage - at), p.find, p.size))); at += p.size, ++count)
                memcpy(at, p.replace, p.size);
        return count;
    }
    void connect() {
        uint8_t jump[] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};     // movabsq $logged, %rax; jmpq *%rax
        const uint64_t target = uint64_t(&logged);
        memcpy(jump + 2, &target, 8);
        memcpy(base + kLog, jump, sizeof(jump));
        import(kFree, reinterpret_cast<void *>(released)); import(kSignal, reinterpret_cast<void *>(nothing));
        import(kLock, reinterpret_cast<void *>(locked)); import(kUnlock, reinterpret_cast<void *>(unlocked));
        at<void *>(kStackGuard) = &guard; at<void *>(kStackProbe) = nullptr;
    }
    // Tells it that a controller is gone, while `open` is the one it has open.
    int gone(Controller *controller, Controller *open, uint32_t message = kTerminated) {
        return statusOf([&] {
            at<Controller *>(kOpen) = open;
            at<Controller *>(kFound) = controller; at<int32_t>(kFoundCount) = 1;
            function<void(Controller *, uint32_t, uint32_t, void *)>(kGone)(controller, 0, message, nullptr);
            shared->stillOpen = at<Controller *>(kOpen) != nullptr;
            const uint8_t reset[] = {0x03, 0x0c, 0x00};
            if (!shared->stillOpen) shared->sent = function<uint32_t(int, const uint8_t *, uint32_t)>(kSend)(1, reset, sizeof(reset));
        });
    }
    // Bluetooth is turned off: it forgets which one is open, and then closes it.
    int turnedOff(Controller *controller) {
        return statusOf([&] {
            at<Controller *>(kOpen) = nullptr;
            function<void(Controller *)>(kDestroy)(controller);
        });
    }
};

static int realCode(const char *path) {
    Image without(path), with(path);
    unsigned found = 0;
    for (const auto &p : BTLEAdv::kPatches) if (p.removedOnly) found += with.apply(p);
    if (found != 1) { printf("btleadv_removed: %s: the pattern matches %u times, not an unpatched 26.7.3 bluetoothd\n", path, found); return 1; }
    without.connect(); with.connect();
    Controller *const chip = &shared->chip, *const other = &shared->other;

    // The fault: it goes on, with nothing open, and that is what commands get from then on.
    assert(without.gone(chip, chip) == kWentOn && !chip->open && shared->freed == 1 && !shared->stillOpen && shared->sent == 1205);
    printf("without the patch: bluetoothd goes on with no controller, and a command returns %u\n", shared->sent);
    // The fix: closed, no lock held, and the process has ended with the status that makes launchd start it again.
    const int status = with.gone(chip, chip);
    assert(status == 1 && !chip->open && !shared->freed && !shared->locks && strstr(shared->line, "[BTDeviceDestroy] active device"));
    printf("with it: bluetoothd closes the controller and ends with status %d\n", status);
    // Only then. Everything else goes on exactly as before: another controller is gone, nothing was open, the
    // controller wants to wake the Mac up, some other message, and Bluetooth is turned off.
    for (Image *image : {&without, &with}) {
        assert(image->gone(other, chip) == kWentOn && shared->stillOpen && chip->open && !other->open && !shared->freed);
        assert(image->gone(chip, nullptr) == kWentOn && chip->open && strstr(shared->line, "Already removed"));
        assert(image->gone(chip, chip, kSignaledWakeup) == kWentOn && shared->stillOpen && chip->open);
        assert(image->gone(chip, chip, 0xe0000280) == kWentOn && shared->stillOpen && chip->open);
        assert(image->turnedOff(chip) == kWentOn && !chip->open && shared->freed == 1 && !shared->locks);
    }
    return 0;
}

int main(int argc, char **argv) {
    shared = static_cast<Shared *>(mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0));
    assert(shared != MAP_FAILED);
    // The patch's own bytes: what isn't the same before and after it ends a process.
    unsigned patches = 0;
    for (const auto &p : BTLEAdv::kPatches) if (p.removedOnly) {
        size_t first = 0, last = p.size;
        while (first < last && p.find[first] == p.replace[first]) ++first;
        while (first < last && p.find[last - 1] == p.replace[last - 1]) --last;
        assert(last - first == 11 && p.find[first] == 0x48 && p.find[first + 1] == 0xc7);      // "movq $0, open(%rip)"
        auto *code = static_cast<uint8_t *>(mmap(nullptr, kPage, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0));
        assert(code != MAP_FAILED);
        memset(code, 0xc3, kPage);
        memcpy(code, p.replace + first, last - first);
        assert(statusOf([&] { reinterpret_cast<void (*)()>(code)(); }) == 1);
        munmap(code, kPage);
        ++patches;
    }
    assert(patches == 1);
    if (argc > 1) { if (realCode(argv[1])) return 1; }
    else puts("btleadv_removed: no bluetoothd given, only the patch's own bytes were run");
    puts("btleadv_removed: ok");
}
#else
int main() { puts("btleadv_removed: skipped, it runs Intel code"); }
#endif
