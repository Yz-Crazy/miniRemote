#pragma once

namespace remote {

// BT.601 limited-range NV12 to RGBA8. Launch with 32 x 8 threads per block.
inline constexpr char Nv12RgbaKernel[] = R"ptx(
.version 6.0
.target sm_52
.address_size 64
.visible .entry nv12_rgba(.param .u64 inputPtr, .param .u32 pitch, .param .u64 outputPtr, .param .u32 stride, .param .u32 rows, .param .u32 columns)
{
    .reg .pred outside;
    .reg .u64 src, dst, addr;
    .reg .u32 col, row, step, offset, temp;
    .reg .s32 luma, chromaU, chromaV, channelR, channelG, channelB;
    ld.param.u64 src, [inputPtr];
    ld.param.u64 dst, [outputPtr];
    ld.param.u32 step, [pitch];
    mov.u32 col, %ctaid.x;
    mov.u32 temp, %tid.x;
    mad.lo.u32 col, col, 32, temp;
    mov.u32 row, %ctaid.y;
    mov.u32 temp, %tid.y;
    mad.lo.u32 row, row, 8, temp;
    ld.param.u32 temp, [columns];
    setp.ge.u32 outside, col, temp;
    @outside ret;
    ld.param.u32 temp, [rows];
    setp.ge.u32 outside, row, temp;
    @outside ret;
    mad.lo.u32 offset, row, step, col;
    cvt.u64.u32 addr, offset;
    add.u64 addr, src, addr;
    ld.global.u8 luma, [addr];
    shr.u32 offset, row, 1;
    ld.param.u32 temp, [rows];
    add.u32 offset, offset, temp;
    and.b32 temp, col, 0xfffffffe;
    mad.lo.u32 offset, offset, step, temp;
    cvt.u64.u32 addr, offset;
    add.u64 addr, src, addr;
    ld.global.u8 chromaU, [addr];
    ld.global.u8 chromaV, [addr+1];
    sub.s32 chromaU, chromaU, 128;
    sub.s32 chromaV, chromaV, 128;
    mad.lo.s32 luma, luma, 298, -4640;
    mad.lo.s32 channelR, chromaV, 409, luma;
    mad.lo.s32 channelG, chromaU, -100, luma;
    mad.lo.s32 channelG, chromaV, -208, channelG;
    mad.lo.s32 channelB, chromaU, 516, luma;
    shr.s32 channelR, channelR, 8;
    shr.s32 channelG, channelG, 8;
    shr.s32 channelB, channelB, 8;
    cvt.sat.u8.s32 channelR, channelR;
    cvt.sat.u8.s32 channelG, channelG;
    cvt.sat.u8.s32 channelB, channelB;
    ld.param.u32 step, [stride];
    shl.b32 temp, col, 2;
    mad.lo.u32 offset, row, step, temp;
    cvt.u64.u32 addr, offset;
    add.u64 addr, dst, addr;
    mov.u32 temp, 255;
    st.global.v4.u8 [addr], {channelR, channelG, channelB, temp};
    ret;
}
)ptx";

}
