# SPDX-License-Identifier: MIT
"""Assemble original, single-entry AIR probes. No framework files required."""
from pathlib import Path
import subprocess
import sys
import struct

def emit(name, declarations, body, *, texture=False):
    ir = f'''target triple = "air64-apple-macosx26.0.0"
{declarations}
define void @probe(i8 addrspace(1)* %p, i32 %id) {{
{body}
  ret void
}}
!air.kernel = !{{!0}}
!0 = !{{void (i8 addrspace(1)*, i32)* @probe, !1, !2}}
!1 = !{{}}
!2 = !{{!3, !4}}
!3 = !{{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1}}
!4 = !{{i32 1, !"air.thread_position_in_grid"}}
'''
    if texture:
        ir = ir.replace('!"air.buffer"', '!"air.texture"').replace(
            '!"air.address_space", i32 1', '!"air.arg_type_name", !"texture2d<float, read_write>"')
    subprocess.run(["xcrun", "air-as", "-o", Path(sys.argv[1])/(name+".bc"), "-"],
                   input=ir, text=True, check=True)

    path = Path(sys.argv[1])/(name+".bc")
    data = path.read_bytes()
    if data[:4] == bytes.fromhex("dec0170b"):
        offset, size = struct.unpack_from("<II", data, 8)
        path.write_bytes(data[offset:offset+size])

emit("mask", """
declare i16 @llvm.agx3.edgecheck(i32,i32,i32)
declare <4 x i32> @llvm.agx3.load.with.emask.global.v4i32(i8 addrspace(1)*,i16,i16,i16)
declare void @llvm.agx3.store.with.emask.global.v4i32(i8 addrspace(1)*,<4 x i32>,i16,i16,i16)
""", """
  %mask = call i16 @llvm.agx3.edgecheck(i32 %id,i32 0,i32 7)
  %a = call <4 x i32> @llvm.agx3.load.with.emask.global.v4i32(i8 addrspace(1)* %p,i16 %mask,i16 15,i16 4)
  %q = getelementptr i8, i8 addrspace(1)* %p, i64 16
  call void @llvm.agx3.store.with.emask.global.v4i32(i8 addrspace(1)* %q,<4 x i32> %a,i16 %mask,i16 15,i16 4)
""")

def mma(kind, ty, suffix, result, ta, tb):
    name = f"air.simdgroup_matrix_16x16x16_{kind}.{suffix}"
    a, c = f"<8 x {ty}>", f"<8 x {result}>"
    emit(f"mma-{suffix}-{ta}-{tb}",
         f"declare {c} @{name}({a}, i1, {a}, i1, {c})", f"""
  %ptr = bitcast i8 addrspace(1)* %p to {a} addrspace(1)*
  %ptr2 = getelementptr {a}, {a} addrspace(1)* %ptr, i64 1
  %a = load {a}, {a} addrspace(1)* %ptr
  %b = load {a}, {a} addrspace(1)* %ptr2
  %r = call {c} @{name}({a} %a, i1 {ta}, {a} %b, i1 {tb}, {c} zeroinitializer)
  %dst = bitcast i8 addrspace(1)* %p to {c} addrspace(1)*
  store {c} %r, {c} addrspace(1)* %dst
""")

for left in (0, 1):
    for right in (0, 1):
        mma("multiply_accumulate", "half", "f.f.v8f32.v8f16.v8f16.v8f32", "float", left, right)
mma("widening_multiply_accumulate", "i8", "s.u.v8i32.v8i8.v8i8.v8i32", "i32", 0, 1)
mma("multiply_accumulate", "bfloat", "f.f.v8f32.v8bf16.v8bf16.v8f32", "float", 1, 1)
mma("multiply_accumulate", "i8", "f.f.v8f32.v8f8e5m2.v8f8e5m2.v8f32", "float", 0, 0)

emit("poll", """
declare void @llvm.agx3.yield(i16)
declare i64 @air.load.device_coherent.i64.p1i64(i64 addrspace(1)*)
declare void @air.store.device_coherent.i64.p1i64(i64,i64 addrspace(1)*)
declare i1 @air.simd_is_first()
declare i1 @air.simd_any(i1)
declare i32 @llvm.fshl.i32(i32,i32,i32)
""", """
  %q = bitcast i8 addrspace(1)* %p to i64 addrspace(1)*
  %pause = trunc i32 %id to i16
  call void @llvm.agx3.yield(i16 %pause)
  %old = call i64 @air.load.device_coherent.i64.p1i64(i64 addrspace(1)* %q)
  %x = trunc i64 %old to i32
  %first = call i1 @air.simd_is_first()
  %vote = call i1 @air.simd_any(i1 %first)
  %shift = call i32 @llvm.fshl.i32(i32 %x,i32 3,i32 %id)
  %v = select i1 %vote, i32 %shift, i32 1
  %sum = zext i32 %v to i64
  call void @air.store.device_coherent.i64.p1i64(i64 %sum,i64 addrspace(1)* %q)
""")

emit("freeze", """
declare float @air.convert.f.f32.f.f8e5m2(i8)
declare float @air.atomic.global.sub.f32(float addrspace(1)*,float,i32,i32,i1)
""", """
  br label %source
sink:
  %v = freeze float %later
  %dst = bitcast i8 addrspace(1)* %p to float addrspace(1)*
  %old = call float @air.atomic.global.sub.f32(float addrspace(1)* %dst,float %v,i32 0,i32 2,i1 true)
  br label %exit
source:
  %tiny = trunc i32 %id to i8
  %later = call float @air.convert.f.f32.f.f8e5m2(i8 %tiny)
  br label %sink
exit:
""")

emit("aggregate", """
%pair = type { [2 x i32] }
""", """
  %x = insertvalue %pair zeroinitializer, i32 %id, 0, 1
  %arr = extractvalue %pair %x, 0
  %a = extractvalue [2 x i32] %arr, 0
  %b = extractvalue [2 x i32] %arr, 1
  %r = add i32 %a, %b
  %q = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*
  store i32 %r, i32 addrspace(1)* %q
""")

emit("callbacks", """
declare float @prefixOctonary_f.MTL_VISIBLE_FN_REF(i8*,i8 addrspace(2)*,<4 x i32>,i32)
declare void @postfixPrimaryAccumulate_cf.MTL_VISIBLE_FN_REF(i8*,i8 addrspace(2)*,<4 x i32>,i32,float,float)
declare void @postfixPrimary_4xi.MTL_VISIBLE_FN_REF(i8*,i8 addrspace(2)*,<4 x i32>,i32,<4 x i32>)
""", """
  %x = call float @prefixOctonary_f.MTL_VISIBLE_FN_REF(i8* null,i8 addrspace(2)* null,<4 x i32> zeroinitializer,i32 %id)
  call void @postfixPrimaryAccumulate_cf.MTL_VISIBLE_FN_REF(i8* null,i8 addrspace(2)* null,<4 x i32> zeroinitializer,i32 %id,float %x,float %x)
  %vec = insertelement <4 x i32> zeroinitializer, i32 %id, i32 0
  call void @postfixPrimary_4xi.MTL_VISIBLE_FN_REF(i8* null,i8 addrspace(2)* null,<4 x i32> zeroinitializer,i32 %id,<4 x i32> %vec)
""")

emit("wide", """
declare i16 @llvm.agx3.wide.edgecheck(i32,i32,i32)
declare <8 x i32> @llvm.agx3.wide.load.with.emask.global.v8i32(i8 addrspace(1)*,i16,i16,i16)
""", """
  %mask = call i16 @llvm.agx3.wide.edgecheck(i32 %id,i32 0,i32 13)
  %a = call <8 x i32> @llvm.agx3.wide.load.with.emask.global.v8i32(i8 addrspace(1)* %p,i16 %mask,i16 7,i16 4)
  %q = bitcast i8 addrspace(1)* %p to <8 x i32> addrspace(1)*
  store <8 x i32> %a, <8 x i32> addrspace(1)* %q
""")

emit("local", """
@tile = internal addrspace(3) global [16 x i32] undef, align 4
declare void @llvm.agx3.store.with.emask.local.v2i32(i8 addrspace(3)*,<2 x i32>,i16,i16,i16)
declare <2 x i32> @llvm.agx3.load.with.emask.local.v2i32(i8 addrspace(3)*,i16,i16,i16)
declare <2 x float> @air.simd_shuffle_xor.v2f32(<2 x float>,i16)
""", """
  %mask = trunc i32 %id to i16
  %ptr = bitcast [16 x i32] addrspace(3)* @tile to i8 addrspace(3)*
  %a = insertelement <2 x i32> zeroinitializer, i32 %id, i32 1
  call void @llvm.agx3.store.with.emask.local.v2i32(i8 addrspace(3)* %ptr,<2 x i32> %a,i16 %mask,i16 3,i16 4)
  %v = call <2 x i32> @llvm.agx3.load.with.emask.local.v2i32(i8 addrspace(3)* %ptr,i16 %mask,i16 3,i16 4)
  %f = bitcast <2 x i32> %v to <2 x float>
  %r = call <2 x float> @air.simd_shuffle_xor.v2f32(<2 x float> %f,i16 1)
  %q = bitcast i8 addrspace(1)* %p to <2 x float> addrspace(1)*
  store <2 x float> %r, <2 x float> addrspace(1)* %q
""")

for fmt in ("f8e4m3", "f8e4m3fn"):
    mma("multiply_accumulate", "i8", f"f.f.v8f32.v8{fmt}.v8{fmt}.v8f32", "float", 0, 1)
for fmt in ("f8e5m2", "f8e4m3", "f8e4m3fn"):
    op = "air.convert.f.v8f16.f.v8" + fmt
    emit("convert-"+fmt, f"declare <8 x half> @{op}(<8 x i8>)", f"""
  %q = bitcast i8 addrspace(1)* %p to <8 x i8> addrspace(1)*
  %v = load <8 x i8>, <8 x i8> addrspace(1)* %q
  %r = call <8 x half> @{op}(<8 x i8> %v)
  %dst = bitcast i8 addrspace(1)* %p to <8 x half> addrspace(1)*
  store <8 x half> %r, <8 x half> addrspace(1)* %dst
""")

emit("tile", """
declare void @air.fence_texture_2d(i8 addrspace(1)*)
declare i8 addrspace(4)* @air.imageblock_data(<2 x i16>,i32,i16)
declare void @air.write_imageblock_slice_to_texture_2d.i16.f32(i8 addrspace(1)*,i8 addrspace(4)*,i1,<2 x i16>,<2 x i16>,<2 x i16>,i16,i1,i32)
""", """
  %ptr = call i8 addrspace(4)* @air.imageblock_data(<2 x i16> zeroinitializer,i32 0,i16 0)
  %q = bitcast i8 addrspace(4)* %ptr to i32 addrspace(4)*
  store i32 %id, i32 addrspace(4)* %q
  call void @air.write_imageblock_slice_to_texture_2d.i16.f32(i8 addrspace(1)* %p,i8 addrspace(4)* %ptr,i1 true,<2 x i16> zeroinitializer,<2 x i16> <i16 7,i16 3>,<2 x i16> zeroinitializer,i16 0,i1 false,i32 2)
  call void @air.fence_texture_2d(i8 addrspace(1)* %p)
""", texture=True)

# CPU model of the SIMD routing. Compare against an independent dense
# multiply, including nonzero accumulators and asymmetric inputs.
def coord(lane, j):
    return ((lane >> 1 & 3) + (lane >> 2 & 4) + 8*(j//4),
            4*((lane & 1) + (lane >> 2 & 2)) + j%4)


def transpose(fragment):
    for cbit, lbit in ((1, 2), (2, 4), (4, 8)):
        result = {}
        for (lane, j), value in fragment.items():
            if bool(lane & lbit) != bool(j & cbit):
                lane, j = lane ^ lbit, j ^ cbit
            result[lane, j] = value
        fragment = result
    return {(lane ^ (17 if (lane ^ (lane >> 4)) & 1 else 0), j): value
            for (lane, j), value in fragment.items()}


slots = [(lane, j) for lane in range(32) for j in range(8)]
assert len({coord(*s) for s in slots}) == 256
a = {(r, c): (r*17+c*3+5)%23-11 for r in range(16) for c in range(16)}
b = {(r, c): (r*5+c*11+2)%31-15 for r in range(16) for c in range(16)}
for ta in (False, True):
    for tb in (False, True):
        x = {s: a[coord(*s)] for s in slots}
        y = {s: b[coord(*s)] for s in slots}
        if ta:
            x = transpose(x)
        if tb:
            y = transpose(y)
        for lane, j in slots:
            r, c = coord(lane, j)
            got = expected = r-c
            for k in range(16):
                al = (lane & 22) | (k & 8) | ((k & 4) >> 2)
                bl = (lane & 9) | ((k & 3) << 1) | ((k & 4) << 2)
                got += x[al, (j & 4)+(k & 3)] * y[bl, (j & 3)+((k & 8) >> 1)]
                expected += (a[k, r] if ta else a[r, k]) * (b[c, k] if tb else b[k, c])
            assert got == expected, (ta, tb, r, c, got, expected)
print("CPU fragment model matched 4 x 256 dense outputs")

emit("gep", """
%words = type { i32, i32 }
@data = internal addrspace(2) global i64 0, align 8
""", """
  %x = load i32, i32 addrspace(2)* getelementptr (%words, %words addrspace(2)* bitcast (i64 addrspace(2)* @data to %words addrspace(2)*), i64 0, i32 1)
  %dst = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*
  store i32 %x, i32 addrspace(1)* %dst
""")
