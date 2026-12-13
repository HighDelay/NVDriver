//
// nvva_device.cpp
// NVVADriver
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include "nvva_device.hpp"

#include <dlfcn.h>
#include <string.h>

struct NVVAResourceArgs {
    uint32_t type, cache;
    uint16_t width, height;
    uint32_t pitch, reserved[4];
    uint8_t version, pad[3];
    uint32_t flags;
    uint64_t alignment, address, length;
    uint32_t surface, plane;
    uint64_t surfaceFlags, virtualSize, residentSize, extra;
};
static_assert(sizeof(NVVAResourceArgs) == 0x68);

struct NVVAToken {
    uint16_t tag, dwords;
    uint32_t offset;
};

struct NVVAStream {
    NVVAToken start, decode;
    NVVideoDecode request;
    NVVAToken end;
};
static_assert(sizeof(NVVAStream) == 48);

struct NVVAAccel {
    void *(*deviceCreate)(io_service_t);
    void *(*sharedCreate)(void *);
    void *(*contextCreate)(void *);
    void *(*resourceCreate)(void *, NVVAResourceArgs *, size_t);
    void *(*getBytes)(void *);
    uint64_t (*getSize)(void *);
    void (*addResource)(void *, void *, unsigned, uint32_t *);
    io_connect_t (*connect)(void *);
    IOReturn (*submit)(void *, uint32_t, uint32_t *, uint32_t *);
    IOReturn (*finish)(void *, unsigned);
    void (*releaseResource)(void *);
    void (*releaseContext)(void *);
    void (*releaseShared)(void *);
    void (*releaseDevice)(void *);

    bool load() {
        void *lib = dlopen("/System/Library/PrivateFrameworks/IOAccelerator.framework/Versions/A/IOAccelerator",
                           RTLD_NOW | RTLD_LOCAL);
        if (!lib)
            return false;
#define NVVA_BIND(fn, sym) (fn = reinterpret_cast<decltype(fn)>(dlsym(lib, "IOAccel" #sym)))
        return NVVA_BIND(deviceCreate, DeviceCreate) &&
               NVVA_BIND(sharedCreate, SharedCreate) &&
               NVVA_BIND(contextCreate, VideoContextCreate) &&
               NVVA_BIND(resourceCreate, ResourceCreate) &&
               NVVA_BIND(getBytes, ResourceGetDataBytes) &&
               NVVA_BIND(getSize, ResourceGetDataSize) &&
               NVVA_BIND(addResource, ContextAddResource) &&
               NVVA_BIND(connect, VideoContextGetConnect) &&
               NVVA_BIND(submit, VideoContextSubmitDataBuffers) &&
               NVVA_BIND(finish, VideoContextFinishFenceEvent) &&
               NVVA_BIND(releaseResource, ResourceRelease) &&
               NVVA_BIND(releaseContext, VideoContextRelease) &&
               NVVA_BIND(releaseShared, SharedRelease) &&
               NVVA_BIND(releaseDevice, DeviceRelease);
#undef NVVA_BIND
    }
};

static NVVAAccel api {};

static bool number(io_service_t svc, CFStringRef key, uint32_t &out) {
    CFTypeRef obj = IORegistryEntryCreateCFProperty(svc, key, nullptr, 0);
    if (!obj)
        return false;
    int64_t value = 0;
    const bool ok = CFGetTypeID(obj) == CFNumberGetTypeID() &&
                    CFNumberGetValue(static_cast<CFNumberRef>(obj), kCFNumberSInt64Type, &value) &&
                    value >= 0 &&
                    value <= UINT32_MAX;
    if (ok)
        out = static_cast<uint32_t>(value);
    CFRelease(obj);
    return ok;
}

NVVADevice::~NVVADevice() { close(); }

void NVVADevice::close() {
    if (context) {
        auto conn = api.connect(context);
        if (events)
            IOConnectUnmapMemory64(conn, 2, mach_task_self(), events);
        if (side)
            IOConnectUnmapMemory64(conn, 0, mach_task_self(), side);
        api.releaseContext(context);
    }
    for (auto &output : outputs)
        output.release();
    if (input)
        api.releaseResource(input);
    if (shared)
        api.releaseShared(shared);
    if (device)
        api.releaseDevice(device);
    if (service)
        IOObjectRelease(service);
    service = 0;
    device = shared = context = input = nullptr;
    side = events = 0;
    resetGeneration = 0;
    submitted = retired = 0;
}

bool NVVADevice::submit() const {
    uint32_t flags = 0, error = 0;
    return api.submit(context, 0, &flags, &error) == kIOReturnSuccess && !error && !(flags & 0xa0000000U);
}

bool NVVADevice::supportsDecode(io_service_t svc) {
    if (!svc || !IOObjectConformsTo(svc, "NVAccelerator"))
        return false;
    uint32_t decoder = 0, copy = 0, count = 0;
    return number(svc, CFSTR("NVClassNvdec"), decoder) &&
           decoder &&
           number(svc, CFSTR("NVClassCopy"), copy) &&
           copy &&
           number(svc, CFSTR("NVNvdecEngineCount"), count) &&
           count &&
           count <= 8;
}

bool NVVADevice::open(io_service_t selected) {
    static const bool loaded = api.load();
    if (!loaded || service || !selected)
        return false;
    if (openContext(selected))
        return true;
    close();
    return false;
}

bool NVVADevice::openContext(io_service_t selected) {
    if (IOObjectRetain(selected) != KERN_SUCCESS)
        return false;
    service = selected;
    if (!supportsDecode(service) || !number(service, CFSTR("NVChannelResetGen"), resetGeneration))
        return false;
    device = api.deviceCreate(service);
    shared = device ? api.sharedCreate(device) : nullptr;
    context = shared ? api.contextCreate(shared) : nullptr;
    if (!context)
        return false;
    const auto conn = api.connect(context);
    uint64_t bytes = 0;
    return IOConnectMapMemory64(conn, 0, mach_task_self(), &side, &bytes, kIOMapAnywhere) == KERN_SUCCESS &&
           side &&
           bytes >= 16 + sizeof(NVVAStream) &&
           IOConnectMapMemory64(conn, 2, mach_task_self(), &events, &bytes, kIOMapAnywhere) == KERN_SUCCESS &&
           events &&
           bytes >= 64 * kNVVideoDepth &&
           submit();
}

void NVVADevice::Output::release() {
    for (auto *plane : planes) {
        if (plane)
            api.releaseResource(plane);
    }
    if (surface)
        CFRelease(surface);
    *this = Output {};
}

NVVADevice::Output *NVVADevice::bindOutput(IOSurfaceRef surface, const NVH264Picture &format) {
    Output *output = nullptr;
    // A retained surface cannot recycle its ID. An outstanding copy still owns both plane resources.
    for (auto &entry : outputs) {
        if (entry.surface == surface)
            return entry.lastUse <= retired ? &entry : nullptr;
        if (entry.lastUse <= retired && (!output || entry.lastUse < output->lastUse))
            output = &entry;
    }
    if (!output)
        return nullptr;
    for (unsigned i = 0; i < 2; i++) {
        if (IOSurfaceGetBytesPerRowOfPlane(surface, i) > UINT32_MAX ||
            IOSurfaceGetWidthOfPlane(surface, i) != (format.width >> i) ||
            IOSurfaceGetHeightOfPlane(surface, i) != (format.height >> i))
            return nullptr;
    }
    output->release();
    for (unsigned i = 0; i < 2; i++) {
        NVVAResourceArgs args {};
        args.type = 0x82;
        args.version = 1;
        args.width = format.width >> i;
        args.height = format.height >> i;
        args.pitch = static_cast<uint32_t>(IOSurfaceGetBytesPerRowOfPlane(surface, i));
        args.surface = IOSurfaceGetID(surface);
        args.plane = i;
        args.virtualSize = args.residentSize = (IOSurfaceGetAllocSize(surface) + 4095ULL) & ~4095ULL;
        output->planes[i] = api.resourceCreate(shared, &args, sizeof(args));
        if (!output->planes[i]) {
            output->release();
            return nullptr;
        }
    }
    CFRetain(surface);
    output->surface = surface;
    return output;
}

bool NVVADevice::decodeSurface(NVVAH264 &parser,
                               const uint8_t *data,
                               size_t length,
                               IOSurfaceRef surface,
                               const NVVAFrame &expected,
                               uint64_t &ticket) {
    if (!context || !data || !length || length > kNVVideoMaxStream)
        return false;
    const auto &format = parser.format();
    if (!surface ||
        IOSurfaceGetPixelFormat(surface) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
        IOSurfaceGetPlaneCount(surface) != 2 ||
        IOSurfaceGetWidth(surface) != format.width ||
        IOSurfaceGetHeight(surface) != format.height)
        return false;
    const size_t size = (sizeof(NVH264Picture) + length + 4095U) & ~size_t(4095);
    if (!input || api.getSize(input) < size) {
        if (input)
            api.releaseResource(input);
        NVVAResourceArgs args {};
        args.version = 1;
        args.virtualSize = args.residentSize = size;
        input = api.resourceCreate(shared, &args, sizeof(args));
    }
    if (!input || api.getSize(input) < size)
        return false;
    auto *bytes = static_cast<uint8_t *>(api.getBytes(input));
    if (!bytes)
        return false;
    NVH264Picture pic {};
    if (!parser.parse(data, length, pic, bytes + sizeof(pic), size - sizeof(pic)) ||
        pic.sliceCount != expected.slices ||
        pic.frameNum != expected.frameNum ||
        pic.top != expected.top ||
        pic.bottom != expected.bottom)
        return false;
    if (submitted == UINT64_MAX ||
        (submitted - retired == kNVVideoDepth && (!wait(retired + 1) || !retire(retired + 1))))
        return false;
    memcpy(bytes, &pic, sizeof(pic));
    NVVAStream stream {{0x100, 2, 0}, {kNVVideoDecodeH264, 8, 0}, {}, {0x200, 0, 0}};
    auto &request = stream.request;
    request.fenceIndex = submitted % kNVVideoDepth;
    request.inputBytes = static_cast<uint32_t>(sizeof(pic)) + pic.offsets[pic.sliceCount];
    auto *output = bindOutput(surface, format);
    if (!output)
        return false;
    api.addResource(context, input, 0x100, &request.inputResource);
    api.addResource(context, output->planes[0], 0x100, &request.lumaResource);
    api.addResource(context, output->planes[1], 0x100, &request.chromaResource);
    if (!request.inputResource ||
        !request.lumaResource ||
        !request.chromaResource ||
        request.lumaResource == request.chromaResource)
        return false;
    memcpy(reinterpret_cast<void *>(side + 16), &stream, sizeof(stream));
    // An untouched event also satisfies finish. Require a new channel stamp from this submit.
    const auto *slot = event(request.fenceIndex);
    const uint64_t before = *slot;
    if (!submit())
        return false;
    const uint64_t after = *slot;
    if (after == before || static_cast<uint32_t>(after) >= 128)
        return false;
    ticket = ++submitted;
    output->lastUse = ticket;
    return true;
}

const volatile uint64_t *NVVADevice::event(unsigned index) const {
    return reinterpret_cast<const volatile uint64_t *>(events + 64U * index);
}

bool NVVADevice::wait(uint64_t ticket) const {
    return ticket && context && api.finish(context, (ticket - 1) % kNVVideoDepth) == kIOReturnSuccess;
}

bool NVVADevice::retire(uint64_t ticket) {
    uint32_t current = 0;
    if (!ticket ||
        ticket > submitted ||
        !number(service, CFSTR("NVChannelResetGen"), current) ||
        current != resetGeneration)
        return false;
    if (ticket <= retired)
        return true;
    NVVAStream stream {{0x100, 2, 0}, {kNVVideoRetireH264, 8, 0}, {}, {0x200, 0, 0}};
    stream.request.fenceIndex = (ticket - 1) % kNVVideoDepth;
    memcpy(reinterpret_cast<void *>(side + 16), &stream, sizeof(stream));
    // Only the kernel can clear this read-only slot after checking the decode reports.
    if (!submit() || *event(stream.request.fenceIndex) != UINT32_MAX)
        return false;
    retired = ticket;
    return true;
}
