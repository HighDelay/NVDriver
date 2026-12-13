//
// nvva_device.hpp
// NVVADriver
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef nvva_device_hpp
#define nvva_device_hpp

#include <CoreVideo/CVPixelBuffer.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurface.h>

#include "nvva_h264.hpp"

struct NVVAFrame {
    uint32_t frameNum, slices;
    int32_t top, bottom;
};

class NVVADevice {
    io_service_t service = 0;
    void *device = nullptr;
    void *shared = nullptr;
    void *context = nullptr;
    void *input = nullptr;
    struct Output {
        IOSurfaceRef surface = nullptr;
        void *planes[2] {};
        uint64_t lastUse = 0;

        void release();
    };
    Output outputs[kNVVideoOutputCount];
    uint64_t side = 0, events = 0;
    uint32_t resetGeneration = 0;
    uint64_t submitted = 0, retired = 0;

    const volatile uint64_t *event(unsigned index) const;

    Output *bindOutput(IOSurfaceRef surface, const NVH264Picture &format);
    void close();
    bool openContext(io_service_t selected);
    bool submit() const;

public:
    NVVADevice() = default;
    NVVADevice(const NVVADevice &) = delete;
    NVVADevice &operator=(const NVVADevice &) = delete;
    ~NVVADevice();
    static bool supportsDecode(io_service_t service);
    bool open(io_service_t selected);
    bool decodeSurface(NVVAH264 &parser,
                       const uint8_t *data,
                       size_t length,
                       IOSurfaceRef surface,
                       const NVVAFrame &expected,
                       uint64_t &ticket);
    bool pending(uint64_t ticket) const { return ticket > retired && ticket <= submitted; }
    bool wait(uint64_t ticket) const;
    bool retire(uint64_t ticket);
};

#endif
