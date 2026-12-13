//
// nvva_avd_abi.hpp
// NVVADriver
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef nvva_avd_abi_hpp
#define nvva_avd_abi_hpp

#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurface.h>
#include <stddef.h>
#include <stdint.h>

namespace nvva::avd {

struct Table;
struct Driver;

template <typename T> struct List {
    uint32_t count;
    T *items;
};

struct Input {
    uint32_t index;
    const io_service_t *services;
    uint32_t mask;
    uint64_t reserved[2];
};

struct Function {
    uint32_t kind;
    uint64_t selector;
    uint32_t engine;
};

struct Format {
    uint32_t code, layout;
};

struct FunctionCaps {
    Function function;
    uint64_t limits[2];
    uint32_t inputCount;
    Format inputs[64];
    uint32_t outputCount;
    Format outputs[64];
    const FunctionCaps *next;
};

struct Engine {
    uint32_t id;
    char name[64];
};

struct Capabilities {
    List<const Engine *> engines;
    List<const FunctionCaps *> functions;
};

struct Reply {
    uint32_t renderer, flags;
    const Capabilities *caps;
    uint32_t version[3];
    char name[16];
    uint8_t reserved[0xfc];
};

struct DriverCreate {
    uint32_t index;
    const Table *table;
};

struct Contexts {
    List<const Function *> functions;
    void **handles;
};

struct ContextInit {
    const Contexts *contexts;
    const Capabilities *caps;
};

struct Request {
    uint32_t kind, selector, engine, output;
};

struct StreamInfo {
    Request request;
    uint32_t size;
    Format format;
    uint32_t alignment, granularity, padding[4];
};

struct StreamPool {
    uint32_t pool, reserved, size;
    Format format;
    uint32_t count;
    uint8_t **buffers;
};

struct Geometry {
    uint32_t *width, *height, *pitch, *alignment;
};

struct PixelInfo {
    Request request;
    uint32_t width, height;
    Format format;
    uint32_t planes, capacity;
    Geometry geometry;
};

struct Pixel {
    Format format;
    uint32_t planes;
    Geometry geometry;
    void **addresses;
};

struct PixelPool {
    uint32_t pool, reserved, width, height, count;
    Pixel *records;
};

struct Slice {
    uint32_t length, offset, bitOffset;
};

struct Picture {
    uint32_t pool, index;
    uint64_t secondary;
    uint32_t field;
    int32_t top, bottom;
    uint32_t reserved;
    uint8_t previous[16][0x40];
    const uint32_t *sps, *pps;
    uint32_t streamPool, streamIndex, count;
    const void *metadata;
    const uint32_t *const *headers;
    const Slice *const *slices;
};

struct Output {
    uint32_t width, height, pool, index;
    IOSurfaceRef surface;
};

struct Command {
    Function function;
    void *context;
    const void *payload;
    const Command *dependency, *next;
};

struct Query {
    uint64_t token;
    uint32_t engine, wait, status, detail;
};

struct Parameter {
    uint32_t key;
    const void *value;
};

struct Table {
    void *owner;
    int (*create)(Driver **, const DriverCreate *);
    int (*destroy)(Driver *);
    int (*createContexts)(Driver *, ContextInit *);
    int (*deleteContexts)(Driver *, const List<void *> *);
    int (*streamInfo)(Driver *, StreamInfo *);
    int (*allocateStream)(Driver *, StreamPool *);
    int (*freeStream)(Driver *, uint32_t);
    int (*pixelInfo)(Driver *, PixelInfo *);
    int (*allocatePixels)(Driver *, PixelPool *);
    int (*freePixels)(Driver *, uint32_t);
    int (*schedule)(Driver *, const List<const Command *> *, List<uint64_t> *);
    int (*query)(Driver *, List<Query> *);
    int (*setContext)(Driver *, void *);
    int (*getContext)(Driver *, void *);
    int (*setDriver)(Driver *, const List<Parameter> *);
    int (*getDriver)(Driver *, List<Parameter> *);
};

static_assert(sizeof(Input) == 0x28 && offsetof(Input, mask) == 0x10);
static_assert(sizeof(Reply) == 0x128 && offsetof(Reply, name) == 0x1c);
static_assert(sizeof(Table) == 0x88 && offsetof(Table, schedule) == 0x58);
static_assert(sizeof(FunctionCaps) == 0x438 &&
              offsetof(FunctionCaps, inputs) == 0x2c &&
              offsetof(FunctionCaps, outputs) == 0x230 &&
              offsetof(FunctionCaps, next) == 0x430);
static_assert(offsetof(StreamInfo, alignment) == 0x1c && offsetof(StreamPool, buffers) == 0x18);
static_assert(offsetof(PixelInfo, geometry) == 0x28 && sizeof(Pixel) == 0x38 && offsetof(PixelPool, records) == 0x18);
static_assert(offsetof(Command, payload) == 0x20 && offsetof(Command, next) == 0x30);
static_assert(offsetof(Picture, sps) == 0x420 && offsetof(Picture, slices) == 0x450);
static_assert(offsetof(Output, surface) == 0x10 && sizeof(Query) == 0x18);

}

extern "C" __attribute__((visibility("default"))) int AVD_CreateAVDAccelerator(nvva::avd::Table **out,
                                                                               const nvva::avd::Input *input,
                                                                               nvva::avd::Reply *reply);
extern "C" __attribute__((visibility("default"))) int AVD_DestroyAVDAccelerator(nvva::avd::Table *table);

#endif
