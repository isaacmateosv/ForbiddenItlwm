// SPDX-License-Identifier: GPL-3.0-only
// The HCI hook follows IntelBTPatcher (OpenIntelWireless/IntelBluetoothFirmware, GPLv3),
// the page hook follows BlueToolFixup (acidanthera/BrcmPatchRAM).
//
// Separate Lilu plugin: lets bluetoothd use extended LE advertising on a third-party
// controller. It only patches a process in memory, and does nothing without its boot
// flag. See docs/HOW-IT-WORKS.md. Nothing on disk changes.
#include <Headers/kern_api.hpp>
#include <Headers/kern_user.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/usb/IOUSBHostDevice.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include "BTLEAdvPatches.hpp"
#include "BTLEAdvHci.hpp"
#include "BTLEAdvLegacy.hpp"
#include "BTLEAdvVerify.hpp"

// Patches bluetoothd's pages as they're validated, the same way BlueToolFixup does.
// Lilu's onProcLoad route was tried first and didn't apply to this process.
static mach_vm_address_t orig_cs_validate {};
static bool patchScanning {};
static bool scanDupFilterOff {};
static uint32_t scanDupOff {};
static uint32_t scanDutyUp {};
// -btleadvlegacy: Bluetooth 4.x controllers (8260/8265, ...). bluetoothd's advertising set commands are
// translated to legacy advertising (BTLEAdvLegacy.hpp, from Amossella/continuity-latitude-5580), and the
// extended scanning and extended connection patches stay off.
static bool legacyMode {};
static bool patchExtendedConnection {true};
// Keep looking for the controller after a failed start. Legacy mode only: not tried on other controllers.
static bool patchDongleFailed {};
static uint32_t dongleFailedPatched {};
// Start bluetoothd again when the controller it has open is gone, as after a wake. Legacy mode only, too.
static bool patchRemoved {};
static uint32_t removedPatched {};
static uint32_t bumpCounter(uint32_t &counter) { return __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED); }

static bool patchEnabled(const BTLEAdv::Patch &patch) {
    return (!patch.scanningOnly || patchScanning) && (!patch.connectionOnly || patchExtendedConnection) &&
           (!patch.dongleOnly || patchDongleFailed) && (!patch.removedOnly || patchRemoved);
}

// The seal and signature checks (BTLEAdvVerify.hpp). originals: the pages this kext and BlueToolFixup patch,
// before they did. edits: what they change. verifyLock guards verifyScratch, one block for the copy whose
// seal is checked, and pageLock guards pageScratch, one page for the copy whose signature is checked. Two
// locks, because a seal check can wait for the disk and a signature check runs inside a page fault.
namespace Verify = BTLEAdv::Verify;
static Verify::Hook seal {};
static Verify::Originals originals {};
static Verify::Edit edits[arrsize(BTLEAdv::kPatches) + arrsize(Verify::kBlueToolFixup)] {};
static size_t editCount {};
static IOLock *verifyLock {};
static uint8_t verifyScratch[Verify::kMaxBlock] {};
static uint32_t verifyFixed {}, verifyRefused {};
static IOLock *pageLock {};
static uint8_t pageScratch[Verify::kPage] {};
static uint32_t signFixed {}, signRefused {};

// Not inlined: the path buffer must not stay on the stack below the kernel's own checks.
static __attribute__((noinline)) uint32_t patchedFile(vnode_t vp) {
    static constexpr char kDirectory[] = "/usr/sbin/";
    char path[PATH_MAX];
    int pathlen = PATH_MAX;
    if (vn_getpath(vp, path, &pathlen) != 0 || strncmp(path, kDirectory, sizeof(kDirectory) - 1) != 0)
        return Verify::kNoFile;
    const char *name = path + sizeof(kDirectory) - 1;
    return strcmp(name, "bluetoothd") == 0 ? Verify::kBluetoothd : strcmp(name, "BlueTool") == 0 ? Verify::kBlueTool : Verify::kNoFile;
}

// Every seal check on the file system the two programs are on comes through here.
static int patched_vnop_verify(Verify::Args *args) {
    const uint32_t file = seal.file(args->vnode);
    if (LIKELY(!Verify::needsOriginals(originals, file, *args)))
        return seal.original(args);
    IOLockLock(verifyLock);
    int error = Verify::checkOriginals(originals, file, edits, editCount, *args, seal.original, verifyScratch, sizeof(verifyScratch));
    IOLockUnlock(verifyLock);
    if (!error) {
        bumpCounter(verifyFixed);
        return 0;
    }
    // More than the known edits: checked as it is, like without this hook.
    error = seal.original(args);
    if (error)
        bumpCounter(verifyRefused);
    return error;
}

static void patched_cs_validate_page(vnode_t vp, memory_object_t pager, memory_object_offset_t page_offset,
                                     const void *data, int *validated_p, int *tainted_p, int *nx_p) {
    const uint32_t file = patchedFile(vp);
    const uint8_t *original = nullptr;
    // A page fresh from the file hasn't been changed by anyone yet, whichever of this and BlueToolFixup's
    // hook of the same function runs first. A page that is checked again may be patched already.
    if (file && seal.table && data) {
        const auto *page = static_cast<const uint8_t *>(data);
        seal.see(file, vp, patched_vnop_verify);
        original = Verify::originalOf(originals, file, page_offset, page, edits, editCount);
        if (!original && Verify::willBeEdited(page, edits, editCount))
            originals.record(file, page_offset, page);
    }
    if (LIKELY(!original)) {
        FunctionCast(patched_cs_validate_page, orig_cs_validate)(vp, pager, page_offset, data, validated_p, tainted_p, nx_p);
    } else {
        // The kernel still decides, on the original. A copy of it, thrown away afterwards: BlueToolFixup
        // patches whatever page it's given. The real one stays as it is, patched.
        IOLockLock(pageLock);
        lilu_os_memcpy(pageScratch, original, sizeof(pageScratch));
        FunctionCast(patched_cs_validate_page, orig_cs_validate)(vp, pager, page_offset, pageScratch, validated_p, tainted_p, nx_p);
        IOLockUnlock(pageLock);
        bumpCounter(*validated_p && !*tainted_p ? signFixed : signRefused);
    }
    if (LIKELY(file != Verify::kBluetoothd))
        return;
    // Each set only matches its own bluetoothd build; on any other build nothing changes.
    for (const auto &patch : BTLEAdv::kPatches) {
        if (!patchEnabled(patch) || !KernelPatcher::findAndReplace(const_cast<void *>(data), PAGE_SIZE, patch.find, patch.size,
                                                                   patch.replace, patch.size))
            continue;
        if (patch.dongleOnly)
            bumpCounter(dongleFailedPatched);
        if (patch.removedOnly)
            bumpCounter(removedPatched);
    }
}

// bluetoothd talks to the controller over USB control requests. Commands it doesn't send in
// the required order are added here, after the command they depend on. Their completion
// events reach bluetoothd as unmatched, as they already do for IntelBTPatcher's command.
static mach_vm_address_t orig_device_request {};
// deviceRequest runs on many threads at once. hciState is only read or changed with hciLock held,
// never across a USB call, and belongs to the one controller in hciOwner.
static BTLEAdv::State hciState {};
static IOLock *hciLock {};
static void *hciOwner {};
// An added command never waits longer than this, even when the caller's request had no timeout.
static constexpr uint32_t kExtraTimeoutMS = 1000;

// The LE Data Length Change fix (OpenIntelWireless#514) needs the controller's interrupt IN pipe,
// which is only reachable through IOUSBHostPipe: the pipe is remembered when it's created.
static mach_vm_address_t orig_pipe_io {};
static mach_vm_address_t orig_init_pipe {};
static mach_vm_address_t orig_init_pipe_config {};
static void *interruptPipe {};
// Written when a command goes out (any thread) and read when an interrupt read is submitted or completes
// (the USB workloop). lengthLock is a spinlock held only around the table itself: never across a USB
// call, an allocation or a registry write. Taken after hciLock when both are needed, never before.
// Entries are per connection handle and expire after 2 s (audit BT03; this also bounds BT02's window).
static BTLEAdv::DataLengthState lengthState {};
static IOSimpleLock *lengthLock {};
static uint32_t lengthRewrites {}, lengthFailures {}, lengthExpiredSeen {}, lengthAbortsSeen {};
static uint64_t nowNanoseconds() {
    uint64_t now = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &now);
    return now;
}
// Asynchronous originals the added commands were sent beside (audit P-R06), so testers' reports show
// whether that case happens before anything is changed for it.
static uint32_t asyncSeen {};
// Interrupt IN pipes of the Intel controller seen being created.
static uint32_t eventPipes {};

static IOReturn patched_device_request(void *that, IOService *provider, StandardUSB::DeviceRequest &request, void *data,
                                       IOMemoryDescriptor *descriptor, unsigned int &length,
                                       IOUSBHostCompletion *completion, uint32_t timeout);

// Evidence for tests, in the I/O Registry root. Set only on rare events, in thread context.
static uint32_t extraCommands {}, setAddresses {}, extraFailures {};
static void noteHook(const char *key, uint32_t value) {
    IORegistryEntry::getRegistryRoot()->setProperty(key, value, 32);
}

// Intel's vendor ID is also on hubs and other devices. Without the controller's product name, it
// must at least be a wireless controller (USB class 0xE0).
static bool isIntelBluetooth(void *that) {
    auto *device = static_cast<IORegistryEntry *>(that);
    auto *vendor = OSDynamicCast(OSNumber, device->getProperty("idVendor"));
    if (!vendor || vendor->unsigned32BitValue() != 0x8087)
        return false;
    if (auto *name = OSDynamicCast(OSString, device->getProperty("USB Product Name")))
        return name->isEqualTo("Bluetooth USB Host Controller");
    auto *deviceClass = OSDynamicCast(OSNumber, device->getProperty("bDeviceClass"));
    return deviceClass && deviceClass->unsigned32BitValue() == 0xE0;
}

static IOReturn sendExtra(void *that, IOService *provider, const StandardUSB::DeviceRequest &request,
                          const uint8_t *bytes, size_t size, uint32_t timeout) {
    auto *extra = IOBufferMemoryDescriptor::withBytes(bytes, size, kIODirectionOut);
    if (!extra)
        return kIOReturnNoMemory;
    StandardUSB::DeviceRequest extraRequest = request;
    extraRequest.wLength = uint16_t(size);
    unsigned int extraLength = uint32_t(size);
    // Synchronous (no completion), so bounded: a stalled controller can't hold the thread forever.
    const uint32_t extraTimeout = timeout == 0 || timeout > kExtraTimeoutMS ? kExtraTimeoutMS : timeout;
    IOReturn result = extra->prepare(kIODirectionOut);
    if (result == kIOReturnSuccess) {
        result = FunctionCast(patched_device_request, orig_device_request)(that, provider, extraRequest, nullptr, extra,
                                                                           extraLength, nullptr, extraTimeout);
        extra->complete(kIODirectionOut);
    }
    extra->release();
    return result;
}

// ---------------------------------------------------------------------------------------------
// Legacy translator glue (-btleadvlegacy). Ported from Amossella/continuity-latitude-5580 @ 38a1239
// (GPL-3.0-only); event pipe from this file's own capture (interruptPipe) instead of
// getEndpointDescriptor, and the async io hook shared with the LE data length fix below.
//
// Commands: bluetoothd's deviceRequest is intercepted as before. Advertising set commands are
// swapped for the translator's harmless read, and the translator's own legacy commands go out
// from a thread call, one at a time.
// Events: HCI events come back on the controller's interrupt IN pipe. Its transfers are wrapped
// so the translator can rewrite each event in place before bluetoothd's completion runs.
// ---------------------------------------------------------------------------------------------
namespace Legacy = BTLEAdv::Legacy;

static IOSimpleLock *legacyLock {};
static Legacy::Core legacyCore;
static void *legacyDevice {};                      // IOUSBHostDevice of the Intel controller, retained
static IOService *legacyProvider {};               // bluetoothd's client, retained
static StandardUSB::DeviceRequest legacyTemplate {};
static bool legacyHaveTemplate {};
static thread_call_t legacyWork {}, legacyTimer {};

static uint32_t ioAsync {}, ioSync {}, ioWrapped {}, poolEmpty {}, eventsMatched {}, eventsChanged {};
static uint32_t replacedSync {}, replacedAsync {}, ownUsbFail {}, waitedForOwn {}, prepareFail {};
static uint32_t turnWaits {}, hostOverlap {};
static bool routedPipeSync {};

static uint64_t nowMs() { return nowNanoseconds() / 1000000ULL; }

// The translator's state is touched from bluetoothd's threads, USB completions and the thread
// calls. Held only around translator calls, never across a USB call.
struct Locked {
    IOInterruptState state;
    Locked() { state = IOSimpleLockLockDisableInterrupt(legacyLock); legacyCore.now = nowMs(); }
    ~Locked() { IOSimpleLockUnlockEnableInterrupt(legacyLock, state); }
};

// Completion contexts: one per wrapped transfer, from a fixed pool.
struct IoCtx {
    volatile UInt32 busy;
    IOUSBHostCompletion mine, orig;
    IOMemoryDescriptor *desc;
    void *pipe;
    IOBufferMemoryDescriptor *own;
    uint32_t origLength;
};
static IoCtx ctxPool[64];
static IoCtx *ctxAlloc() {
    for (auto &c : ctxPool)
        if (OSCompareAndSwap(0, 1, &c.busy)) return &c;
    return nullptr;
}
static void ctxFree(IoCtx *c) { OSCompareAndSwap(1, 0, &c->busy); }

// The Intel controller's HCI event pipe, as captured at its creation.
static bool legacyEventPipe(void *pipe) { return pipe && pipe == interruptPipe; }

static void kickWork() { if (legacyWork) thread_call_enter(legacyWork); }

// An HCI event just arrived from the controller: let the translator rewrite it in place.
static void processEvent(IOMemoryDescriptor *desc, uint32_t bytes) {
    uint8_t buf[300];
    if (!desc || bytes < 3 || bytes > sizeof(buf)) return;
    // The completion runs after IOUSBHostFamily unwired the caller's buffer; readBytes on an
    // unwired descriptor panics ("IOGMD: not wired for the IODMACommand"), so wire it around the access.
    if (desc->prepare() != kIOReturnSuccess) { ++prepareFail; return; }
    bool matched = false, changed = false, work = false;
    if (desc->readBytes(0, buf, bytes) == bytes) {
        Locked l;
        changed = legacyCore.onEvent(buf, bytes, matched);
        work = legacyCore.wantsWork();
    }
    if (changed && desc->writeBytes(0, buf, bytes) == bytes) ++eventsChanged;
    desc->complete();
    if (matched) ++eventsMatched;
    if (work) kickWork();
}

static void eventComplete(void *, void *parameter, IOReturn status, uint32_t bytes) {
    auto *c = static_cast<IoCtx *>(parameter);
    const IOUSBHostCompletion orig = c->orig;
    if (status == kIOReturnSuccess) processEvent(c->desc, bytes);
    ctxFree(c);
    if (orig.action) orig.action(orig.owner, orig.parameter, status, bytes);
}

static void requestComplete(void *, void *parameter, IOReturn status, uint32_t bytes) {
    auto *c = static_cast<IoCtx *>(parameter);
    const IOUSBHostCompletion orig = c->orig;
    const uint32_t origLength = c->origLength;
    c->own->complete(kIODirectionOut);
    c->own->release();
    ctxFree(c);
    // bluetoothd sent a longer command than went out; report its own length back.
    if (orig.action) orig.action(orig.owner, orig.parameter, status, status == kIOReturnSuccess ? origLength : bytes);
}

// Sends the translator's replacement in place of bluetoothd's command.
static IOReturn sendReplacement(void *that, IOService *provider, StandardUSB::DeviceRequest &request, const uint8_t *bytes,
                                size_t size, unsigned int &length, IOUSBHostCompletion *completion, uint32_t timeout) {
    auto *md = IOBufferMemoryDescriptor::withBytes(bytes, size, kIODirectionOut);
    if (!md) return kIOReturnNoMemory;
    if (md->prepare(kIODirectionOut) != kIOReturnSuccess) { md->release(); return kIOReturnNoMemory; }
    StandardUSB::DeviceRequest replacement = request;
    replacement.wLength = uint16_t(size);
    unsigned int replacementLength = uint32_t(size);
    const uint32_t origLength = request.wLength;
    if (!completion) {
        const IOReturn result = FunctionCast(patched_device_request, orig_device_request)(that, provider, replacement, nullptr, md, replacementLength, nullptr, timeout);
        md->complete(kIODirectionOut);
        md->release();
        if (result == kIOReturnSuccess) length = origLength;
        ++replacedSync;
        return result;
    }
    auto *c = ctxAlloc();
    if (!c) { md->complete(kIODirectionOut); md->release(); ++poolEmpty; return kIOReturnNoResources; }
    c->orig = *completion;
    c->own = md;
    c->origLength = origLength;
    c->mine.owner = completion->owner;
    c->mine.action = requestComplete;
    c->mine.parameter = c;
    const IOReturn result = FunctionCast(patched_device_request, orig_device_request)(that, provider, replacement, nullptr, md, replacementLength, &c->mine, timeout);
    if (result != kIOReturnSuccess) { md->complete(kIODirectionOut); md->release(); ctxFree(c); }
    ++replacedAsync;
    return result;
}

// Sends the next of the translator's own commands, the way bluetoothd does. The command and the controller
// it is for are taken together: after a wake there is a new one, and a command meant for the old one must
// not reach it.
static void legacyWorkFn(thread_call_param_t, thread_call_param_t) {
    uint8_t out[Legacy::kMaxCommand];
    size_t n = 0;
    void *device = nullptr;
    IOService *provider = nullptr;
    StandardUSB::DeviceRequest request {};
    {
        Locked l;
        if (legacyHaveTemplate && legacyDevice && legacyProvider) n = legacyCore.nextOwn(out);
        if (n) {
            device = legacyDevice;
            provider = legacyProvider;
            request = legacyTemplate;
            static_cast<OSObject *>(device)->retain();
            provider->retain();
        }
    }
    if (!n) return;
    if (sendExtra(device, provider, request, out, n, kExtraTimeoutMS) != kIOReturnSuccess) {
        ++ownUsbFail;
        Locked l;
        if (device == legacyDevice) legacyCore.ownSendFailed();
    }
    provider->release();
    static_cast<OSObject *>(device)->release();
}

static void setNumber(OSDictionary *d, const char *key, uint64_t value) {
    if (auto *n = OSNumber::withNumber(value, 64)) { d->setObject(key, n); n->release(); }
}

// Everything worth knowing after a test boot, in the I/O Registry root as "BTLEAdvLegacy".
static void publishStats() {
    Legacy::Stats s;
    { Locked l; s = legacyCore.st; }
    auto *d = OSDictionary::withCapacity(48);
    if (!d) return;
    setNumber(d, "HostCommands", s.hostCommands); setNumber(d, "Translated", s.translated);
    setNumber(d, "Rewritten", s.rewritten); setNumber(d, "Unmatched", s.unmatched);
    setNumber(d, "OwnSent", s.ownSent); setNumber(d, "OwnDone", s.ownDone); setNumber(d, "NopEvents", s.nopEvents);
    setNumber(d, "LastOwnOp", s.lastOwnOp); setNumber(d, "LastOwnStatus", s.lastOwnStatus);
    setNumber(d, "AddrFail", s.addrFail); setNumber(d, "ParamFail", s.paramFail); setNumber(d, "DataFail", s.dataFail);
    setNumber(d, "EnableOk", s.enableOk); setNumber(d, "EnableFail", s.enableFail); setNumber(d, "DisableOk", s.disableOk);
    setNumber(d, "Rotations", s.rotations); setNumber(d, "AirDropTurns", s.airdropTurns); setNumber(d, "Stuck", s.stuck); setNumber(d, "Truncated", s.truncated);
    setNumber(d, "Connections", s.connections); setNumber(d, "SupportedPatched", s.supportedPatched);
    setNumber(d, "EnabledSets", s.enabledSets); setNumber(d, "CurrentHandle", s.currentHandle);
    setNumber(d, "IoAsync", ioAsync); setNumber(d, "IoSync", ioSync); setNumber(d, "IoWrapped", ioWrapped);
    setNumber(d, "PoolEmpty", poolEmpty); setNumber(d, "EventsMatched", eventsMatched); setNumber(d, "EventsChanged", eventsChanged);
    setNumber(d, "ReplacedSync", replacedSync); setNumber(d, "ReplacedAsync", replacedAsync);
    // OwnGaveUp: how often our own commands stopped after failing on USB, until bluetoothd's next one.
    setNumber(d, "OwnUsbFail", ownUsbFail); setNumber(d, "OwnGaveUp", s.gaveUp); setNumber(d, "WaitedForOwn", waitedForOwn); setNumber(d, "PrepareFail", prepareFail);
    setNumber(d, "RoutedPipeSync", routedPipeSync); setNumber(d, "HaveTemplate", legacyHaveTemplate);
    setNumber(d, "EventPipeKnown", interruptPipe != nullptr);
    // Waits for our own command's answer in 1 ms sleeps, and how often one ran out (HostOverlap).
    // Forgotten: bluetoothd's commands the controller never answered.
    setNumber(d, "TurnWaits", turnWaits); setNumber(d, "HostOverlap", hostOverlap); setNumber(d, "Forgotten", s.forgotten);
    // Controllers: 1 after a boot, and at least one more for every wake. SetsLeft: how many of those came while
    // advertising from before was still set up here, which used to break the firmware load.
    setNumber(d, "Controllers", s.controllers); setNumber(d, "SetsLeft", s.setsLeft);
    // SealHook: 0 for an unknown kernel or switched off, 1 while waiting for bluetoothd, 2 in place.
    // SealFixed: checks of the two programs that would have failed. SealRefused: failed for another reason.
    // SignFixed, SignRefused: the same for the signature checks of patched pages that follow.
    setNumber(d, "SealHook", seal.table ? 1 + seal.installed : 0); setNumber(d, "SealPages", originals.count); setNumber(d, "SealDropped", originals.dropped);
    setNumber(d, "SealFixed", verifyFixed); setNumber(d, "SealRefused", verifyRefused);
    setNumber(d, "SignFixed", signFixed); setNumber(d, "SignRefused", signRefused);
    // How often a page with these two patches was read in and patched: 0 when it's off or an unknown bluetoothd.
    setNumber(d, "DongleFailedPatched", dongleFailedPatched); setNumber(d, "RemovedPatched", removedPatched);
    IORegistryEntry::getRegistryRoot()->setProperty("BTLEAdvLegacy", d);
    d->release();
}

static void armTimer() {
    uint64_t deadline = 0;
    clock_interval_to_deadline(20, kMillisecondScale, &deadline);
    thread_call_enter_delayed(legacyTimer, deadline);
}

// Every 20 ms: rotation, stuck commands, pending work; statistics every 2 s.
static void legacyTimerFn(thread_call_param_t, thread_call_param_t) {
    static uint64_t lastPublish;
    uint64_t t;
    bool work;
    {
        Locked l;
        t = legacyCore.now;
        legacyCore.tick(t);
        work = legacyCore.wantsWork();
    }
    if (work) legacyWorkFn(nullptr, nullptr);
    if (t - lastPublish >= 2000) {
        lastPublish = t;
        publishStats();
    }
    armTimer();
}

// Commands go to the controller one at a time. Waits for the answer to the translator's own command and
// then holds the next one back until bluetoothd's is queued. Bounded: a controller that stopped
// answering must not hold bluetoothd's thread.
static constexpr uint32_t kMaxTurnWaits = 200;
static void waitForTurn() {
    for (uint32_t i = 0;; ++i) {
        { Locked l; if (legacyCore.hostTurn()) return; }
        if (i == 0) bumpCounter(waitedForOwn);
        if (i == kMaxTurnWaits) { bumpCounter(hostOverlap); return; }
        bumpCounter(turnWaits);
        IOSleep(1);
    }
}

static IOReturn legacyDeviceRequest(void *that, IOService *provider, StandardUSB::DeviceRequest &request, void *data,
                                    IOMemoryDescriptor *descriptor, unsigned int &length, IOUSBHostCompletion *completion,
                                    uint32_t timeout, const uint8_t *hci, size_t hciLength) {
    // Remember how to reach the controller, for the translator's own commands.
    if (provider != legacyProvider || that != legacyDevice) {
        IOService *oldProvider = nullptr;
        void *oldDevice = nullptr;
        provider->retain();
        static_cast<OSObject *>(that)->retain();
        {
            Locked l;
            oldProvider = legacyProvider; oldDevice = legacyDevice;
            // After a wake the first to talk to the controller is its firmware loader, not bluetoothd.
            if (that != oldDevice) legacyCore.newController();
            legacyProvider = provider; legacyDevice = that;
            legacyTemplate = request;
            legacyHaveTemplate = true;
        }
        if (oldProvider) oldProvider->release();
        if (oldDevice) static_cast<OSObject *>(oldDevice)->release();
    }
    waitForTurn();
    bool legacyScanAddress = false;
    IOLockLock(hciLock);
    if (hciOwner != that) { hciState = BTLEAdv::State{}; hciOwner = that; }
    legacyScanAddress = BTLEAdv::wantsLegacyScanAddress(hciState, hci, hciLength);
    IOLockUnlock(hciLock);
    if (legacyScanAddress) {
        // IntelBTPatcher's workaround, sent before the scan command like the original. Its
        // answer is hidden from bluetoothd too.
        uint8_t fixed[9] = {0x05, 0x20, 0x06};
        lilu_os_memcpy(fixed + 3, BTLEAdv::kFixedPatcherAddress, 6);
        { Locked l; legacyCore.noteSilent(Legacy::kOpLeSetRandomAddress); }
        if (sendExtra(that, provider, request, fixed, sizeof(fixed), timeout) != kIOReturnSuccess) {
            Locked l;
            legacyCore.hostSendFailed(Legacy::kOpLeSetRandomAddress);
        }
        waitForTurn();
    }
    uint8_t out[Legacy::kMaxCommand];
    bool replaced = false, work = false;
    size_t n;
    {
        Locked l;
        n = legacyCore.onHostCommand(hci, hciLength, out, replaced);
        work = legacyCore.wantsWork();
    }
    // Same opcode and length, only Filter_Duplicates cleared: its Command Complete still matches
    // the pass-through the translator queued for it.
    bool dupOff = false;
    if (!replaced && scanDupFilterOff && hciLength <= sizeof(out) && BTLEAdv::wantsScanDupFilterOff(hci, hciLength)) {
        lilu_os_memcpy(out, hci, hciLength);
        out[4] = 0;
        n = hciLength;
        replaced = true;
        dupOff = true;
    }
    bool dutyUp = false;
    if (!replaced && scanDupFilterOff && hciLength <= sizeof(out) && BTLEAdv::scanParamsBoost(hci, hciLength, out)) {
        n = hciLength;
        replaced = true;
        dutyUp = true;
    }
    IOReturn result;
    if (replaced)
        result = sendReplacement(that, provider, request, out, n, length, completion, timeout);
    else
        result = FunctionCast(patched_device_request, orig_device_request)(that, provider, request, data, descriptor, length, completion, timeout);
    if (result != kIOReturnSuccess) {
        Locked l;
        legacyCore.hostSendFailed(Legacy::rd16(replaced ? out : hci));
    }
    if (dupOff && result == kIOReturnSuccess)
        noteHook("BTLEAdvScanDupOff", bumpCounter(scanDupOff));
    if (dutyUp && result == kIOReturnSuccess)
        noteHook("BTLEAdvScanDutyUp", bumpCounter(scanDutyUp));
    if (work) kickWork();
    return result;
}
// ---------------------------------------------------------------------------------------------

static IOReturn patched_device_request(void *that, IOService *provider, StandardUSB::DeviceRequest &request, void *data,
                                       IOMemoryDescriptor *descriptor, unsigned int &length,
                                       IOUSBHostCompletion *completion, uint32_t timeout) {
    // 260 covers the longest advertising data command (0x2037: 3 + 4 + 251), read in legacy mode only.
    uint8_t hci[260] = {};
    const size_t limit = legacyMode ? sizeof(hci) : 32;
    size_t hciLength = 0;
    // Every USB device comes through here, so only look at the Intel Bluetooth controller.
    // Class requests to the device carry HCI commands; bRequest isn't reliable for this.
    // HCI commands are class requests, host to device, addressed to the device (or its interface).
    if (hciLock && (request.bmRequestType == 0x20 || request.bmRequestType == 0x21) && isIntelBluetooth(that)) {
        if (data) {
            hciLength = min(size_t(request.wLength), limit);
            lilu_os_memcpy(hci, data, hciLength);
        } else if (descriptor && descriptor->prepare(kIODirectionOut) == kIOReturnSuccess) {
            hciLength = min(min(size_t(descriptor->getLength()), size_t(request.wLength)), limit);
            descriptor->readBytes(0, hci, hciLength);
            descriptor->complete(kIODirectionOut);
        }
        // Keep the controller reporting nearby devices for the whole scan (see BTLEAdvHci.hpp).
        // bluetoothd's buffer is a read-only descriptor, so legacy mode sends a rewritten copy
        // (legacyDeviceRequest); a kernel caller's plain buffer is rewritten here.
        if (scanDupFilterOff && data && !legacyMode && BTLEAdv::wantsScanDupFilterOff(hci, hciLength)) {
            static_cast<uint8_t *>(data)[4] = 0;
            hci[4] = 0;
            noteHook("BTLEAdvScanDupOff", bumpCounter(scanDupOff));
        }
    }
    if (legacyMode && hciLength >= 3 && provider) {
        static bool sawLegacyCommand {};
        if (!sawLegacyCommand) {
            sawLegacyCommand = true;
            noteHook("BTLEAdvFirstRequest", request.bRequest);
        }
        return legacyDeviceRequest(that, provider, request, data, descriptor, length, completion, timeout, hci, hciLength);
    }
    bool legacyScanAddress = false;
    unsigned remoteReads = 0;
    BTLEAdv::Action action {};
    if (hciLength) {
        IOLockLock(hciLock);
        // A different controller than last time starts from nothing.
        if (hciOwner != that) {
            hciState = BTLEAdv::State{};
            hciOwner = that;
            // A different controller object (re-enumerated, or a second one): any pending duplicates
            // belonged to the old one (audit BT02). The pipe is kept: it's created before the controller's
            // first command, so forgetting it here left the data-length fix off for good (#71). A new
            // controller's pipe replaces it when that pipe is created.
            if (lengthLock) {
                IOSimpleLockLock(lengthLock);
                const uint32_t expired = lengthState.expired, aborts = lengthState.aborts;
                lengthState = BTLEAdv::DataLengthState{};
                lengthState.expired = expired;
                lengthState.aborts = aborts;
                IOSimpleLockUnlock(lengthLock);
            }
        }
        legacyScanAddress = BTLEAdv::wantsLegacyScanAddress(hciState, hci, hciLength);
        action = BTLEAdv::onCommand(hciState, hci, hciLength, patchScanning);
        IOLockUnlock(hciLock);
        if (lengthLock) {
            const uint64_t now = nowNanoseconds();
            IOSimpleLockLock(lengthLock);
            remoteReads = BTLEAdv::extraRemoteReads(lengthState, hci, hciLength, now);
            IOSimpleLockUnlock(lengthLock);
        }
    }
    if (completion && (remoteReads || legacyScanAddress || action.sendSetAddress || action.sendEventMask))
        noteHook("BTLEAdvAsyncSeen", bumpCounter(asyncSeen));
    for (unsigned i = 0; i < remoteReads; ++i) {
        // Sent before the real command, as IntelBTPatcher does: the three completions carry the
        // same features, so the first one reaches bluetoothd unchanged and the other two are
        // rewritten into the events it's missing.
        if (sendExtra(that, provider, request, hci, hciLength, timeout) != kIOReturnSuccess) {
            IOSimpleLockLock(lengthLock);
            BTLEAdv::forgetRemoteRead(lengthState, hci, hciLength);
            IOSimpleLockUnlock(lengthLock);
            noteHook("BTLEAdvLengthFailures", bumpCounter(lengthFailures));
        }
    }
    if (legacyScanAddress) {
        // IntelBTPatcher's workaround, sent before the scan command like the original.
        uint8_t fixed[9] = {0x05, 0x20, 0x06};
        lilu_os_memcpy(fixed + 3, BTLEAdv::kFixedPatcherAddress, 6);
        sendExtra(that, provider, request, fixed, sizeof(fixed), timeout);
    }
    static bool sawCommand {};
    if (hciLength >= 3 && !sawCommand) {
        sawCommand = true;
        noteHook("BTLEAdvFirstRequest", request.bRequest);
    }
    const IOReturn result = FunctionCast(patched_device_request, orig_device_request)(that, provider, request, data, descriptor, length, completion, timeout);
    if (action.sendSetAddress || action.sendEventMask) {
        // Only after the command it depends on was accepted. A set address that didn't go out is
        // forgotten, so the next parameters command for that set tries again.
        const IOReturn extra = result == kIOReturnSuccess ?
            sendExtra(that, provider, request, action.output, action.outputLength, timeout) : result;
        if (action.sendSetAddress && extra != kIOReturnSuccess) {
            IOLockLock(hciLock);
            if (hciOwner == that)
                hciState.addressedSets &= ~(1U << action.output[3]);
            IOLockUnlock(hciLock);
        }
        if (extra == kIOReturnSuccess) {
            noteHook("BTLEAdvExtraCommands", ++extraCommands);
            if (action.sendSetAddress)
                noteHook("BTLEAdvSetAddresses", ++setAddresses);
        } else {
            noteHook("BTLEAdvExtraFailures", ++extraFailures);
        }
    }
    return result;
}

// The controller's events arrive on its interrupt IN pipe, and only the pipe object can be used
// to wrap them, so it's remembered when it's created. Anything else on the bus is left alone.
static void captureInterruptPipe(void *that, StandardUSB::EndpointDescriptor const *descriptor, IOUSBHostDevice *device) {
    if (!descriptor || !device || !isIntelBluetooth(device))
        return;
    // The endpoint is picked apart by hand: StandardUSB::getEndpointType/getEndpointDirection are
    // exports of IOUSBHostFamily, and OpenCore's prelinker resolves them to 0 (RIP-relative
    // overflow), which makes injection fail. The descriptor is the 7-byte USB layout:
    // bEndpointAddress (offset 2, bit 7 = direction in), bmAttributes (offset 3, bits 0-1 = type).
    auto *bytes = reinterpret_cast<const uint8_t *>(descriptor);
    if (bytes[2] & 0x80 && (bytes[3] & 0x03) == 0x03) {
        interruptPipe = that;
        // Shows in reports that the fix has a pipe to work with (#71).
        noteHook("BTLEAdvEventPipes", bumpCounter(eventPipes));
    }
}

// The pipe is created through one of two overloads, depending on the macOS version.
static int patched_init_pipe(void *that, StandardUSB::EndpointDescriptor const *descriptor,
                             StandardUSB::SuperSpeedEndpointCompanionDescriptor const *companion, void *controller,
                             IOUSBHostDevice *device, void *interface, unsigned char a7, unsigned short a8) {
    const int result = FunctionCast(patched_init_pipe, orig_init_pipe)(that, descriptor, companion, controller, device,
                                                                       interface, a7, a8);
    captureInterruptPipe(that, descriptor, device);
    return result;
}

static int patched_init_pipe_config(void *that, StandardUSB::EndpointDescriptor const *descriptor,
                                    StandardUSB::ConfigurationDescriptor const *config, void *controller,
                                    IOUSBHostDevice *device, void *interface, unsigned char a7, unsigned short a8) {
    const int result = FunctionCast(patched_init_pipe_config, orig_init_pipe_config)(that, descriptor, config, controller,
                                                                                     device, interface, a7, a8);
    captureInterruptPipe(that, descriptor, device);
    return result;
}

// A completion owns the caller's closure, so the original one is kept here while ours runs.
struct DelayedCompletion {
    IOUSBHostCompletion original;
    IOMemoryDescriptor *buffer;
    IOUSBHostCompletion wrapped;    // what the USB stack is given (audit BT01)
};

// Publishes a counter that changed, outside the spinlock (a registry write allocates).
static void noteChanged(const char *key, uint32_t value, uint32_t &seen) {
    if (value != __atomic_load_n(&seen, __ATOMIC_RELAXED)) {
        __atomic_store_n(&seen, value, __ATOMIC_RELAXED);
        noteHook(key, value);
    }
}

static void rewriteCompletion(void *owner, void *parameter, IOReturn status, uint32_t bytesTransferred) {
    auto *delayed = static_cast<DelayedCompletion *>(owner);
    IOMemoryDescriptor *buffer = delayed->buffer;
    // readBytes() and writeBytes() need the descriptor wired, and only a hold this call took is known to
    // be there: touching a buffer this call couldn't prepare panics with "IOGMD: not wired for the
    // IODMACommand" (PR #61). Before, a refused prepare() was assumed to mean "already prepared on
    // Tahoe", which was never tested; PR #61's Tahoe test shows prepare() succeeds. A hold taken here is
    // also the only one released here.
    const bool held = status == kIOReturnSuccess && buffer &&
        buffer->getLength() >= BTLEAdv::kDataLengthEventLength &&
        buffer->prepare(kIODirectionInOut) == kIOReturnSuccess;
    bool abort = !held;
    if (held) {
        // Events shorter than 6 bytes can't be the one rewritten; they pass through untouched.
        if (bytesTransferred >= 6) {
            uint8_t event[32] = {};
            const size_t size = min(size_t(bytesTransferred), sizeof(event));
            buffer->readBytes(0, event, size);
            IOSimpleLockLock(lengthLock);
            const size_t rewritten = BTLEAdv::rewriteEvent(lengthState, event, size);
            IOSimpleLockUnlock(lengthLock);
            // writeBytes returns the number of bytes written, not an IOReturn. The shrunk size may only
            // be claimed when every rewritten byte is really in the buffer: forwarding the original
            // size leaves stale feature bytes behind, which the stack parses as garbage events and
            // bluetoothd takes the parser desync as fatal (reason 607).
            if (rewritten != size) {
                if (buffer->writeBytes(0, event, rewritten) == rewritten) {
                    bytesTransferred = uint32_t(rewritten);
                    noteHook("BTLEAdvLengthRewrites", bumpCounter(lengthRewrites));
                } else {
                    noteHook("BTLEAdvLengthFailures", bumpCounter(lengthFailures));
                    abort = true;   // a duplicate that can't be rewritten can't be waited for either
                }
            }
        }
        buffer->complete(kIODirectionInOut);
    }
    if (abort) {
        // Nothing could be rewritten into this read (failed transfer, no hold of our own, short write):
        // drop the pending round so no further read is wrapped for it (PR #61).
        IOSimpleLockLock(lengthLock);
        BTLEAdv::abortLinks(lengthState);
        const uint32_t aborts = lengthState.aborts;
        IOSimpleLockUnlock(lengthLock);
        noteChanged("BTLEAdvLengthAborts", aborts, lengthAbortsSeen);
    }
    const IOUSBHostCompletion original = delayed->original;
    IOFree(delayed, sizeof(*delayed));
    if (original.action)
        original.action(original.owner, parameter, status, bytesTransferred);
}

static IOReturn patched_pipe_io(void *that, IOMemoryDescriptor *dataBuffer, uint32_t bytesTransferred,
                                IOUSBHostCompletion *completion, uint32_t completionTimeoutMs) {
    bool wrap = false;
    if (completion && dataBuffer && lengthLock && that == interruptPipe) {
        const uint64_t now = nowNanoseconds();
        const size_t bufferLength = dataBuffer->getLength();
        IOSimpleLockLock(lengthLock);
        // Only while a link waits, for a buffer that can hold the rewritten event, and at most
        // kMaxWrappedReads per round (PR #61). Entries expire after 2 s (audit BT03).
        wrap = BTLEAdv::wrapRead(lengthState, now, bufferLength);
        const uint32_t expired = lengthState.expired, aborts = lengthState.aborts;
        IOSimpleLockUnlock(lengthLock);
        // Their own counters: BTLEAdvLengthFailures counts copies that couldn't be sent or written back.
        noteChanged("BTLEAdvLengthExpired", expired, lengthExpiredSeen);
        noteChanged("BTLEAdvLengthAborts", aborts, lengthAbortsSeen);
    }
    // What the USB stack is given: the caller's completion, wrapped by the data length fix when it
    // waits for this read, and that wrapped again by the legacy translator, whose rewrite runs first.
    IOUSBHostCompletion *effective = completion;
    DelayedCompletion *delayed = nullptr;
    if (wrap) {
        delayed = static_cast<DelayedCompletion *>(IOMalloc(sizeof(DelayedCompletion)));
        if (delayed) {
            // The caller's completion is never modified: ours is a copy held in the same allocation, so
            // a caller that reuses its structure can't send a read pointing at a freed wrapper, and a
            // failed submit leaves the caller's structure as it was (audit BT01).
            delayed->original = *completion;
            delayed->buffer = dataBuffer;
            delayed->wrapped = *completion;
            delayed->wrapped.action = rewriteCompletion;
            delayed->wrapped.owner = delayed;
            effective = &delayed->wrapped;
        }
    }
    IoCtx *ctx = nullptr;
    if (legacyMode && completion && dataBuffer && legacyEventPipe(that)) {
        ++ioAsync;
        ctx = ctxAlloc();
        if (ctx) {
            ctx->orig = *effective;
            ctx->desc = dataBuffer;
            ctx->pipe = that;
            ctx->mine.owner = effective->owner;
            ctx->mine.action = eventComplete;
            ctx->mine.parameter = ctx;
            effective = &ctx->mine;
        } else {
            ++poolEmpty;
        }
    }
    const IOReturn result = FunctionCast(patched_pipe_io, orig_pipe_io)(that, dataBuffer, bytesTransferred, effective,
                                                                        completionTimeoutMs);
    // A refused submit never calls the completion, so nothing else would free these. That is the
    // documented contract: IOUSBHostIOSource::io (which IOUSBHostPipe::io refers to) returns
    // "kIOReturnSuccess if the completion will be called in the future, otherwise error" (audit V-2).
    if (result != kIOReturnSuccess) {
        if (ctx) ctxFree(ctx);
        if (delayed) IOFree(delayed, sizeof(*delayed));
    } else if (ctx) {
        ++ioWrapped;
    }
    return result;
}

// The synchronous read some builds use for the event pipe: rewritten after it returns.
static mach_vm_address_t orig_pipe_io_sync {};
static IOReturn patched_pipe_io_sync(void *pipe, IOMemoryDescriptor *desc, uint32_t length, uint32_t &transferred,
                                     uint32_t timeout) {
    const IOReturn result = FunctionCast(patched_pipe_io_sync, orig_pipe_io_sync)(pipe, desc, length, transferred, timeout);
    if (legacyMode && result == kIOReturnSuccess && desc && legacyEventPipe(pipe)) {
        ++ioSync;
        processEvent(desc, transferred);
    }
    return result;
}

static const char *usbHostPaths[] {"/System/Library/Extensions/IOUSBHostFamily.kext/Contents/MacOS/IOUSBHostFamily"};
static KernelPatcher::KextInfo usbHostInfo {"com.apple.iokit.IOUSBHostFamily", usbHostPaths, 1, {true}, {}, KernelPatcher::KextInfo::Unloaded};

static const char *bootargOff[] = {"-btleadvoff"};
static const char *bootargDebug[] = {"-btleadvdbg"};
static const char *bootargBeta[] = {"-btleadvbeta"};

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff, arrsize(bootargOff),
    bootargDebug, arrsize(bootargDebug),
    bootargBeta, arrsize(bootargBeta),
    // Lilu disables a plugin outside this range. Each build declares only its own macOS version:
    // before 0.8.3 the Sequoia build declared Tahoe here too, so Lilu never started it on Sequoia.
#if defined(BTLEADV_SONOMA)
    KernelVersion::Sonoma,
    KernelVersion::Sonoma,
#elif defined(BTLEADV_SEQUOIA)
    KernelVersion::Sequoia,
    KernelVersion::Sequoia,
#else
    KernelVersion::Tahoe,
    KernelVersion::Tahoe,
#endif
    []() {
        // Off unless asked for, so this kext can sit in the EFI doing nothing.
        if (!checkKernelArgument("-btleadv"))
            return;
        legacyMode = checkKernelArgument("-btleadvlegacy");
        scanDupFilterOff = !checkKernelArgument("-btlekeepdupfilter");
        // Advertising alone, to compare with both. Legacy controllers have neither extended scanning
        // nor extended connections: only the advertising and random address patches.
        patchScanning = !legacyMode && !checkKernelArgument("-btlenoscan");
        patchExtendedConnection = !legacyMode;
        patchDongleFailed = legacyMode && !checkKernelArgument("-btlekeepdonglefailed");
        patchRemoved = legacyMode && !checkKernelArgument("-btlenorestart");
        for (const auto &patch : BTLEAdv::kPatches)
            if (patchEnabled(patch)) edits[editCount++] = {patch.find, patch.replace, patch.size};
        for (const auto &edit : Verify::kBlueToolFixup)
            edits[editCount++] = edit;
#if !defined(BTLEADV_SEQUOIA) && !defined(BTLEADV_SONOMA)
        // Tahoe only: the seal check was only looked at in that kernel.
        if (!checkKernelArgument("-btlenosealfix")) {
            verifyLock = IOLockAlloc();
            pageLock = IOLockAlloc();
        }
#endif
        lilu.onPatcherLoadForce([](void *, KernelPatcher &patcher) {
            // First, so that no page is patched before its original can be kept.
            if (verifyLock && pageLock) {
                const auto code = patcher.solveSymbol(KernelPatcher::KernelID, "_VNOP_VERIFY");
                const auto description = patcher.solveSymbol(KernelPatcher::KernelID, "_vnop_verify_desc");
                patcher.clearError();
                if (code && description) {
                    seal.entry = reinterpret_cast<const int32_t *>(description);
                    seal.table = Verify::vnodeTableOffset(reinterpret_cast<const uint8_t *>(code), code, description);
                }
                if (!seal.table)
                    SYSLOG("btleadv", "unknown seal check in this kernel, leaving it alone");
            }
            KernelPatcher::RouteRequest route("_cs_validate_page", patched_cs_validate_page, orig_cs_validate);
            if (!patcher.routeMultipleLong(KernelPatcher::KernelID, &route, 1))
                SYSLOG("btleadv", "failed to route cs validation");
        });
        hciLock = IOLockAlloc();
        if (legacyMode) {
            legacyLock = IOSimpleLockAlloc();
            legacyCore.init();
            legacyWork = thread_call_allocate(legacyWorkFn, nullptr);
            legacyTimer = thread_call_allocate(legacyTimerFn, nullptr);
            if (!legacyLock || !legacyWork || !legacyTimer) {
                SYSLOG("btleadv", "legacy translator: allocation failed, staying off");
                legacyMode = false;
            } else {
                SYSLOG("btleadv", "legacy translator on");
                armTimer();
            }
            noteHook("BTLEAdvLegacyMode", legacyMode ? 1 : 0);
        }
        lengthLock = IOSimpleLockAlloc();
        if (!lengthLock)
            SYSLOG("btleadv", "no lock for the data length fix, it stays off");
        lilu.onKextLoadForce(&usbHostInfo, 1, [](void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
            if (index != usbHostInfo.loadIndex || !hciLock)
                return;
            KernelPatcher::RouteRequest route(
                "__ZN15IOUSBHostDevice13deviceRequestEP9IOServiceRN11StandardUSB13DeviceRequestEPvP18IOMemoryDescriptorRjP19IOUSBHostCompletionj",
                patched_device_request, orig_device_request);
            const bool routed = patcher.routeMultiple(index, &route, 1, address, size);
            if (!routed) {
                SYSLOG("btleadv", "failed to route device request");
                patcher.clearError();
            }
            noteHook("BTLEAdvHookRouted", routed ? 1 : 0);
            // The LE Data Length Change fix also needs the pipe object and its completions.
            KernelPatcher::RouteRequest ioRoute("__ZN13IOUSBHostPipe2ioEP18IOMemoryDescriptorjP19IOUSBHostCompletionj",
                                                patched_pipe_io, orig_pipe_io);
            const bool ioRouted = patcher.routeMultiple(index, &ioRoute, 1, address, size);
            if (!ioRouted) {
                SYSLOG("btleadv", "failed to route pipe io");
                patcher.clearError();
            }
            // 26.5 and later take the configuration descriptor where older builds take the
            // endpoint companion one. Only one of the two exists, so a miss is not an error.
            KernelPatcher::RouteRequest configRoute("__ZN13IOUSBHostPipe28initWithDescriptorsAndOwnersEPKN11StandardUSB18EndpointDescriptorEPKNS0_23ConfigurationDescriptorEP22AppleUSBHostControllerP15IOUSBHostDeviceP18IOUSBHostInterfaceht",
                                                    patched_init_pipe_config, orig_init_pipe_config);
            const bool configRouted = patcher.routeMultiple(index, &configRoute, 1, address, size);
            if (!configRouted)
                patcher.clearError();
            KernelPatcher::RouteRequest initRoute("__ZN13IOUSBHostPipe28initWithDescriptorsAndOwnersEPKN11StandardUSB18EndpointDescriptorEPKNS0_37SuperSpeedEndpointCompanionDescriptorEP22AppleUSBHostControllerP15IOUSBHostDeviceP18IOUSBHostInterfaceht",
                                                  patched_init_pipe, orig_init_pipe);
            const bool initRouted = patcher.routeMultiple(index, &initRoute, 1, address, size);
            if (!initRouted)
                patcher.clearError();
            if (!configRouted && !initRouted)
                SYSLOG("btleadv", "failed to route pipe creation");
            noteHook("BTLEAdvPipeHooks", (configRouted ? 1U : 0U) | (initRouted ? 2U : 0U) | (ioRouted ? 4U : 0U));
            if (legacyMode) {
                KernelPatcher::RouteRequest syncRoute("__ZN13IOUSBHostPipe2ioEP18IOMemoryDescriptorjRjj",
                                                      patched_pipe_io_sync, orig_pipe_io_sync);
                routedPipeSync = patcher.routeMultiple(index, &syncRoute, 1, address, size);
                if (!routedPipeSync) {
                    SYSLOG("btleadv", "failed to route sync pipe io");
                    patcher.clearError();
                }
            }
        });
    }
};

// Match Xcode's kext lifecycle. The kernel runs C++ initializers; libkmod
// forwards the start/stop callbacks through _realmain and _antimain.
extern "C" {
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
extern kern_return_t BTLEAdvFixup_kern_start(kmod_info_t *, void *);
extern kern_return_t BTLEAdvFixup_kern_stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(org.forbiddenitlwm.BTLEAdvFixup, xStringify(MODULE_VERSION), _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = BTLEAdvFixup_kern_start;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = BTLEAdvFixup_kern_stop;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
}
