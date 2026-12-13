//
// nvva_avd.hpp
// NVVADriver
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef nvva_avd_hpp
#define nvva_avd_hpp

#include "nvva_avd_abi.hpp"
#include "nvva_device.hpp"

#include <cstdlib>
#include <memory>
#include <mutex>
#include <new>

namespace nvva::avd {

enum Status { Success = 0, Failed = 1, Invalid = 5, NoMemory = 7, UnsupportedContext = 10 };
static constexpr uint32_t renderer = 0x1040008;
static constexpr uint32_t engineID = 0;
static constexpr Format raw {'rawb', 1}, nv12 {'NV12', 5};

static bool matches(Format a, Format b) { return a.code == b.code && a.layout == b.layout; }

static bool direct(uint32_t kind, uint64_t selector, uint32_t engine) {
    return kind == 1 && selector == 0x200 && engine == engineID;
}

struct Catalog {
    Engine engine {engineID, "NVDEC"};
    const Engine *engines[1] {&engine};
    FunctionCaps output {{0x10, 1, engineID}, {UINT64_MAX, UINT64_MAX}, 1, {nv12}, 1, {nv12}, nullptr};
    FunctionCaps decode {{1, 0x200, engineID}, {}, 1, {raw}, 1, {nv12}, &output};
    // QT0 negotiates NV12 output separately even when the decode command already supplies the surface.
    FunctionCaps transfer {{2, 0x10, engineID}, {UINT64_MAX, UINT64_MAX}, 1, {nv12}, 1, {nv12}, nullptr};
    const FunctionCaps *roots[2] {&decode, &transfer};
    Capabilities caps {{1, engines}, {2, roots}};

    Catalog() = default;
    Catalog(const Catalog &) = delete;
    Catalog &operator=(const Catalog &) = delete;
};

struct Accelerator {
    Table table {};
    io_service_t service = 0;
    Catalog catalog;

    ~Accelerator() {
        if (service)
            IOObjectRelease(service);
    }
};

struct Completion {
    uint64_t token = 0, ticket = 0;
    IOSurfaceRef surface = nullptr;

    void release() {
        if (surface)
            CFRelease(surface);
        surface = nullptr;
        token = ticket = 0;
    }
    ~Completion() { release(); }
};

struct Driver {
    Catalog catalog;
    io_service_t service = 0;
    std::mutex lock;
    std::mutex queryLock;
    std::unique_ptr<NVVADevice> device;
    NVVAH264 parser;
    uint32_t contextCount = 0;
    uint8_t *stream = nullptr;
    uint32_t bytes = 0;
    uint32_t width = 0, height = 0, count = 0;
    Completion pending[32];
    uint64_t serial = 0;

    ~Driver() {
        device.reset();
        free(stream);
        if (service)
            IOObjectRelease(service);
    }

    static int create(Driver **out, const DriverCreate *in) {
        if (!out)
            return Invalid;
        *out = nullptr;
        if (!in || in->index || !in->table || in->table->create != create || !in->table->owner)
            return Invalid;
        auto *owner = static_cast<Accelerator *>(in->table->owner);
        if (&owner->table != in->table || !owner->service)
            return Invalid;
        std::unique_ptr<Driver> driver(new (std::nothrow) Driver);
        if (!driver)
            return NoMemory;
        if (IOObjectRetain(owner->service) != KERN_SUCCESS)
            return Failed;
        driver->service = owner->service;
        *out = driver.release();
        return Success;
    }

    static int destroy(Driver *d) {
        if (!d)
            return Invalid;
        {
            std::lock_guard queries(d->queryLock);
            std::lock_guard guard(d->lock);
            d->device.reset();
        }
        delete d;
        return Success;
    }

    static int createContexts(Driver *d, ContextInit *init) {
        if (!d || !init || !init->contexts)
            return Invalid;
        const auto &c = *init->contexts;
        if (!c.handles ||
            (c.functions.count != 1 && c.functions.count != 2) ||
            !c.functions.items ||
            !c.functions.items[0])
            return UnsupportedContext;
        const auto &f = *c.functions.items[0];
        if (!direct(f.kind, f.selector, f.engine))
            return UnsupportedContext;
        if (c.functions.count == 2) {
            const auto *transfer = c.functions.items[1];
            if (!transfer || transfer->kind != 2 || transfer->selector != 0x10 || transfer->engine != engineID)
                return UnsupportedContext;
        }
        std::lock_guard guard(d->lock);
        if (d->device || !d->stream)
            return Invalid;
        std::unique_ptr<NVVADevice> device(new (std::nothrow) NVVADevice);
        if (!device)
            return NoMemory;
        if (!device->open(d->service))
            return Failed;
        d->device = std::move(device);
        d->contextCount = c.functions.count;
        c.handles[0] = d->device.get();
        if (d->contextCount == 2)
            c.handles[1] = &d->catalog.transfer;
        init->caps = &d->catalog.caps;
        return Success;
    }

    static int deleteContexts(Driver *d, const List<void *> *contexts) {
        if (!d || !contexts || !contexts->items)
            return Invalid;
        std::lock_guard queries(d->queryLock);
        std::lock_guard guard(d->lock);
        if (!d->device ||
            contexts->count != d->contextCount ||
            contexts->items[0] != d->device.get() ||
            (d->contextCount == 2 && contexts->items[1] != &d->catalog.transfer))
            return Invalid;
        d->contextCount = 0;
        d->device.reset();
        d->parser = NVVAH264 {};
        for (auto &entry : d->pending)
            entry.release();
        d->count = 0;
        return Success;
    }

    static int streamInfo(Driver *d, StreamInfo *info) {
        if (!d ||
            !info ||
            !direct(info->request.kind, info->request.selector, info->request.engine) ||
            info->request.output ||
            !matches(info->format, raw) ||
            !info->size ||
            info->size > kNVVideoMaxStream)
            return Invalid;
        info->alignment = info->granularity = 4096;
        for (auto &n : info->padding)
            n = 0;
        return Success;
    }

    static int allocateStream(Driver *d, StreamPool *pool) {
        if (!d ||
            !pool ||
            pool->pool ||
            !matches(pool->format, raw) ||
            pool->count != 1 ||
            !pool->buffers ||
            !pool->size ||
            pool->size > kNVVideoMaxStream)
            return Invalid;
        std::lock_guard guard(d->lock);
        if (d->stream)
            return Invalid;
        void *storage = nullptr;
        if (posix_memalign(&storage, 4096, pool->size))
            return NoMemory;
        d->bytes = pool->size;
        d->stream = static_cast<uint8_t *>(storage);
        memset(d->stream, 0, d->bytes);
        pool->buffers[0] = d->stream;
        return Success;
    }

    static int freeStream(Driver *d, uint32_t pool) {
        if (!d || pool)
            return Invalid;
        std::lock_guard guard(d->lock);
        if (d->device || !d->stream)
            return Invalid;
        free(d->stream);
        d->stream = nullptr;
        d->bytes = 0;
        return Success;
    }

    static bool validSize(uint32_t w, uint32_t h) {
        return w >= 48 && w <= 4096 && h >= 16 && h <= 4096 && !((w | h) & 15U);
    }

    static int pixelInfo(Driver *d, PixelInfo *info) {
        if (!d ||
            !info ||
            !direct(info->request.kind, info->request.selector, info->request.engine) ||
            info->request.output != 1 ||
            !matches(info->format, nv12) ||
            info->planes != 2 ||
            !validSize(info->width, info->height))
            return Invalid;
        const auto &g = info->geometry;
        if (!g.width || !g.height || !g.pitch || !g.alignment)
            return Invalid;
        for (unsigned i = 0; i < 2; ++i) {
            g.width[i] = info->width >> i;
            g.height[i] = info->height >> i;
            g.pitch[i] = (info->width + 127U) & ~127U;
            g.alignment[i] = 128;
        }
        return Success;
    }

    static int allocatePixels(Driver *d, PixelPool *pool) {
        if (!d ||
            !pool ||
            pool->pool != 1 ||
            !validSize(pool->width, pool->height) ||
            !pool->records ||
            !pool->count ||
            pool->count > 32)
            return Invalid;
        std::lock_guard guard(d->lock);
        if (!d->device || d->count)
            return Invalid;
        for (uint32_t i = 0; i < pool->count; ++i) {
            const auto &p = pool->records[i];
            if (!matches(p.format, nv12) || p.planes != 2)
                return Invalid;
        }
        // NVDEC owns the tiled DPB. QT0 supplies the linear output in the linked command.
        d->width = pool->width;
        d->height = pool->height;
        d->count = pool->count;
        return Success;
    }

    static int freePixels(Driver *d, uint32_t pool) {
        if (!d || pool != 1)
            return Invalid;
        std::lock_guard guard(d->lock);
        if (!d->count)
            return Invalid;
        d->count = 0;
        return Success;
    }

    int submit(const Picture &pic, const Output &out, uint64_t &token) {
        if (pic.pool != 1 ||
            pic.index >= count ||
            pic.secondary != UINT64_MAX ||
            pic.field ||
            out.pool != pic.pool ||
            out.index != pic.index ||
            out.width != width ||
            out.height != height ||
            !out.surface ||
            pic.streamPool ||
            pic.streamIndex ||
            !pic.count ||
            pic.count > 255 ||
            !pic.headers ||
            !pic.headers[0] ||
            !pic.slices ||
            !pic.slices[0])
            return Invalid;
        const uint32_t start = pic.slices[0]->offset;
        uint32_t end = start;
        for (uint32_t i = 0; i < pic.count; ++i) {
            const auto *s = pic.slices[i];
            if (!s ||
                s->offset != end ||
                s->length <= 4 ||
                end > bytes ||
                s->length > bytes - end ||
                memcmp(stream + end, "\0\0\0\1", 4))
                return Invalid;
            const uint8_t type = stream[end + 4] & 31;
            if (type != 1 && type != 5)
                return Invalid;
            end += s->length;
        }
        auto &entry = pending[pic.index];
        if (entry.token || serial == UINT64_MAX)
            return Invalid;
        auto next = parser;
        if (!next.configureAVD(pic.sps, pic.pps) ||
            next.format().widthMB * 16U != width ||
            next.format().heightMB * 16U != height)
            return Invalid;

        const NVVAFrame expected {pic.headers[0][4], pic.count, pic.top, pic.bottom};
        CFRetain(out.surface);
        if (!device->decodeSurface(next, stream + start, end - start, out.surface, expected, entry.ticket)) {
            CFRelease(out.surface);
            return Failed;
        }
        parser = next;
        entry.surface = out.surface;
        token = entry.token = ++serial;
        return Success;
    }

    static int schedule(Driver *d, const List<const Command *> *commands, List<uint64_t> *tokens) {
        if (!d ||
            !commands ||
            commands->count != 1 ||
            !commands->items ||
            !commands->items[0] ||
            !tokens ||
            tokens->count != 1 ||
            !tokens->items)
            return Invalid;
        tokens->items[0] = 0;
        std::lock_guard guard(d->lock);
        const auto &c = *commands->items[0];
        const auto *tail = c.next;
        if (!d->device ||
            !d->count ||
            !direct(c.function.kind, c.function.selector, c.function.engine) ||
            c.context != d->device.get() ||
            !c.payload ||
            c.dependency ||
            !tail ||
            tail->next ||
            tail->dependency ||
            tail->function.kind != 0x10 ||
            tail->function.selector != 1 ||
            tail->function.engine != engineID ||
            tail->context != c.context ||
            !tail->payload)
            return Invalid;
        return d->submit(
            *static_cast<const Picture *>(c.payload), *static_cast<const Output *>(tail->payload), tokens->items[0]);
    }

    static int query(Driver *d, List<Query> *queries) {
        if (!d || !queries || queries->count != 1 || !queries->items)
            return Invalid;
        std::lock_guard session(d->queryLock);
        std::unique_lock guard(d->lock);
        auto &q = queries->items[0];
        q.status = 3;
        q.detail = 4;
        if (!q.token || q.engine != engineID || q.wait > 1)
            return Invalid;
        for (auto &entry : d->pending) {
            if (entry.token == q.token) {
                if (!d->device)
                    return Invalid;
                if (d->device->pending(entry.ticket)) {
                    if (!q.wait)
                        return Invalid;
                    // Keep the context alive while allowing schedule to enqueue the next picture.
                    guard.unlock();
                    const bool done = d->device->wait(entry.ticket);
                    guard.lock();
                    if (!done)
                        return Failed;
                }
                if (!d->device->retire(entry.ticket))
                    return Failed;
                entry.release();
                q.status = 1;
                q.detail = 0;
                return Success;
            }
        }
        return Invalid;
    }

    static int unsupported(Driver *, void *) { return Invalid; }

    static int setDriver(Driver *d, const List<Parameter> *params) {
        if (!d ||
            !params ||
            params->count != 1 ||
            !params->items ||
            params->items[0].key != 6 ||
            !params->items[0].value)
            return Invalid;
        // QT0's frame-rate hint does not control NVDEC clocks.
        return Success;
    }

    static int getDriver(Driver *d, List<Parameter> *params) {
        if (!d || !params || params->count != 1 || !params->items || params->items[0].key != 14)
            return Invalid;
        params->items[0].value = &d->catalog.caps;
        return Success;
    }
};

}

#endif
