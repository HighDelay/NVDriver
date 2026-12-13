//
// NVVideoDecode.hpp
// NVGeForce
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef nvgeforce_nvvideodecode_hpp
#define nvgeforce_nvvideodecode_hpp

#include <stddef.h>
#include <string.h>
#include <nvidia/classes/clc5b0.h>
#include <nvidia/video/nvdec_drv.h>
#include "NVVideoH264.hpp"

static_assert(sizeof(nvdec_h264_pic_s) == 764 && offsetof(nvdec_h264_pic_s, dpb) == 192);
static_assert(sizeof(nvdec_status_s) == 56 && offsetof(nvdec_status_s, slice_header_error_code) == 52);

struct NVVideoUpload {
    alignas(256) nvdec_h264_pic_s pic;
    alignas(256) uint32_t slices[256];
    alignas(256) uint32_t commands[80];
    alignas(256) uint32_t completed;
    alignas(4096) nvdec_status_s status;

    void pack(const NVH264Picture &p, const NVH264Layout &layout) {
        memset(this, 0, sizeof(*this));
        for (unsigned i = 0; i < 16; i += 8) {
            pic.eos[i + 2] = 1;
            pic.eos[i + 3] = 11;
        }
        pic.explicitEOSPresentFlag = 1;
        pic.gptimer_timeout_value = 81000000;
        pic.slice_count = p.sliceCount;
        const uint32_t range = NVH264Layout::align(p.offsets[p.sliceCount], 256);
        pic.stream_len = range + sizeof(pic.eos);
        pic.mbhist_buffer_size = layout.mbhist;
        pic.log2_max_pic_order_cnt_lsb_minus4 = p.logPoc;
        pic.frame_mbs_only_flag = 1;
        pic.PicWidthInMbs = p.widthMB;
        pic.FrameHeightInMbs = p.heightMB;
        pic.tileFormat = 1;
        pic.entropy_coding_mode_flag = p.entropy;
        pic.pic_order_present_flag = p.bottomPoc;
        pic.num_ref_idx_l0_active_minus1 = p.defaultL0;
        pic.num_ref_idx_l1_active_minus1 = p.defaultL1;
        pic.deblocking_filter_control_present_flag = p.deblocking;
        pic.transform_8x8_mode_flag = p.transform8x8;
        pic.pitch_luma = layout.pitch;
        pic.pitch_chroma = layout.pitch;
        pic.luma_bot_offset = 16U * p.widthMB;
        pic.chroma_bot_offset = layout.pitch / 2;
        pic.HistBufferSize = layout.history >> 8;
        pic.direct_8x8_inference_flag = p.direct8x8;
        pic.weighted_pred_flag = p.weightedPred;
        pic.constrained_intra_pred_flag = p.constrained;
        pic.ref_pic_flag = p.reference;
        pic.log2_max_frame_num_minus4 = p.logFrame;
        pic.chroma_format_idc = 1;
        pic.pic_order_cnt_type = p.pocType;
        pic.pic_init_qp_minus26 = p.initQP;
        pic.chroma_qp_index_offset = p.chromaQP;
        pic.second_chroma_qp_index_offset = p.secondChromaQP;
        pic.weighted_bipred_idc = p.weightedBipred;
        pic.frame_num = p.frameNum;
        pic.CurrFieldOrderCnt[0] = p.top;
        pic.CurrFieldOrderCnt[1] = p.bottom;
        pic.CurrPicIdx = p.slot;
        pic.CurrColIdx = p.slot;
        memset(pic.WeightScale, 16, sizeof(pic.WeightScale));
        memset(pic.WeightScale8x8, 16, sizeof(pic.WeightScale8x8));
        for (unsigned i = 0; i < p.refCount; i++) {
            const auto &r = p.refs[i];
            auto &d = pic.dpb[r.entry];
            d.index = r.slot;
            d.col_idx = r.slot;
            d.state = 3;
            d.top_field_marking = 1;
            d.bottom_field_marking = 1;
            d.FieldOrderCnt[0] = static_cast<uint32_t>(r.top);
            d.FieldOrderCnt[1] = static_cast<uint32_t>(r.bottom);
            d.FrameIdx = r.frameNum;
        }
        memcpy(slices, p.offsets, p.sliceCount * sizeof(uint32_t));
        slices[p.sliceCount] = range;
    }

    uint32_t encode(const NVH264Picture &p, const NVH264Layout &layout, uint64_t upload, uint64_t dpb, uint32_t frame) {
        const uint64_t coloc = dpb + layout.stride * (p.maxRefs + 1U);
        const uint64_t mbhist = coloc + layout.coloc;
        const uint64_t done = upload + offsetof(NVVideoUpload, completed);
        auto addr = [](uint64_t va) { return static_cast<uint32_t>(va >> 8); };
        uint32_t n = 0;
        auto method = [&](uint32_t offset, uint32_t count) {
            commands[n++] = (1U << 29) | (count << 16) | (4U << 13) | (offset >> 2);
        };
        method(NVC5B0_SET_APPLICATION_ID, 1);
        commands[n++] = NVC5B0_SET_APPLICATION_ID_ID_H264;
        method(NVC5B0_SET_CONTROL_PARAMS, 7);
        commands[n++] =
            NVC5B0_SET_CONTROL_PARAMS_CODEC_TYPE_H264 | (1U << 4) | (1U << 6) | ((frame % p.maxRefs) << 7) | (1U << 13);
        commands[n++] = addr(upload);
        commands[n++] = addr(upload + sizeof(*this));
        commands[n++] = frame;
        commands[n++] = addr(upload + offsetof(NVVideoUpload, slices));
        commands[n++] = addr(coloc);
        commands[n++] = addr(mbhist + layout.mbhist);
        method(NVC5B0_SET_NVDEC_STATUS_OFFSET, 1);
        commands[n++] = addr(upload + offsetof(NVVideoUpload, status));
        // Error concealment can select an allocated slot outside the current reference list.
        method(NVC5B0_SET_PICTURE_LUMA_OFFSET0, 34);
        for (unsigned plane = 0; plane < 2; plane++) {
            for (unsigned i = 0; i < 17; i++) {
                commands[n++] = i <= p.maxRefs ? addr(dpb + i * layout.stride + plane * layout.luma) : 0;
            }
        }
        method(NVC5B0_H264_SET_MBHIST_BUF_OFFSET, 1);
        commands[n++] = addr(mbhist);
        method(NVC5B0_EXECUTE, 1);
        commands[n++] = 0;

        // Order the host stamp after the NVDEC backend has flushed the picture and report.
        method(NVC5B0_SEMAPHORE_A, 3);
        commands[n++] = static_cast<uint32_t>(done >> 32);
        commands[n++] = static_cast<uint32_t>(done);
        commands[n++] = 1;
        method(NVC5B0_SEMAPHORE_D, 1);
        commands[n++] = 0;
        commands[n++] = (1U << 29) | (5U << 16) | (0x5cU >> 2);
        commands[n++] = static_cast<uint32_t>(done);
        commands[n++] = static_cast<uint32_t>(done >> 32);
        commands[n++] = 1;
        commands[n++] = 0;
        commands[n++] = 3U | (1U << 12);
        return n;
    }
};
static_assert(sizeof(NVVideoUpload) == 8192);

#endif
