# SPDX-License-Identifier: MIT
"""Scan system MPS kernels or assemble independent, synthetic AIR probes."""
import argparse
import os
import re
import struct
import subprocess
from pathlib import Path

parser = argparse.ArgumentParser(description="Scan 25G342 MPS kernels or assemble synthetic AIR probes")
parser.add_argument("directory", nargs="?", type=Path, help="assemble all synthetic probes here instead of scanning MPS")
group = parser.add_mutually_exclusive_group()
group.add_argument("--subset", help="one-based MPS ordinals separated by commas, or a file of ordinals (first TSV column)")
group.add_argument("--fast", action="store_true", help="scan a small Gen8 sample")
cli = parser.parse_args()
if cli.directory is None:
    os.environ.pop("NM_MPS_RETRY", None)
    selection = "1,128,1024,2246,3378" if cli.fast else cli.subset
    if selection is not None:
        if not re.fullmatch(r"[0-9]+(,[0-9]+)*", selection):
            try:
                lines = Path(selection).read_text().splitlines()
                if lines and lines[0].startswith("ordinal\t"):
                    lines.pop(0)
            except OSError as exc:
                parser.error(str(exc))
            selection = ",".join(line.split("\t")[0].strip() for line in lines
                                 if line.strip() and not line.lstrip().startswith("#"))
        if not re.fullmatch(r"[0-9]+(,[0-9]+)*", selection):
            parser.error("expected ordinals or a file with one ordinal per line")
        indices = sorted(set(map(int, selection.split(","))))
        if indices[0] < 1 or indices[-1] > 3378:
            parser.error("MPS ordinals must be in 1..3378")
        os.environ["NM_MPS_RETRY"] = "," + ",".join(map(str, indices)) + ","
    script = Path(__file__).resolve().parents[1] / "scripts/build_stage1_mps.sh"
    os.execvp("bash", ["bash", str(script)])
if cli.fast or cli.subset is not None:
    parser.error("MPS selectors cannot be combined with a synthetic probe directory")
assembler = subprocess.check_output(["xcrun", "-f", "air-as"], text=True).strip()


def emit(name, declarations, body, *, texture=False, texture_array=None):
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
    if texture_array:
        pointer, spelling, size, access = texture_array
        ir = ir.replace("i8 addrspace(1)*", pointer)
        ir = ir.replace('!"air.buffer"', '!"air.texture"').replace(
            'i32 1, !"air.read_write", !"air.address_space", i32 1',
            f'i32 {size}, !"air.{access}", !"air.arg_type_name", !"{spelling}"')
    if texture:
        ir = ir.replace('!"air.buffer"', '!"air.texture"').replace(
            '!"air.address_space", i32 1', '!"air.arg_type_name", !"texture2d<float, read_write>"')
    subprocess.run([assembler, "-o", cli.directory/(name+".bc"), "-"],
                   input=ir, text=True, check=True)

    path = cli.directory/(name+".bc")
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

# Gen6: indirect scratch with a private pointer round-tripped through a field.
emit("private", "%slot = type { i32, i32* }", """
  %buf = alloca [8192 x i32], align 4
  %s = alloca %slot, align 8
  %slotptr = getelementptr %slot, %slot* %s, i64 0, i32 1
  %ptr = getelementptr [8192 x i32], [8192 x i32]* %buf, i64 0, i64 0
  store i32* %ptr, i32** %slotptr
  %idx = and i32 %id, 8191
  %dst = getelementptr i32, i32* %ptr, i32 %idx
  store i32 %id, i32* %dst
  %base = load i32*, i32** %slotptr
  %other = load i8, i8 addrspace(1)* %p
  %j = zext i8 %other to i64
  %src = getelementptr i32, i32* %base, i64 %j
  store i32 7, i32* %src
  %v = load i32, i32* %dst
  %q = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*
  store i32 %v, i32 addrspace(1)* %q
""")

emit("nested-phi", "%pair = type { [2 x i32], i32 }", """
  %a = insertvalue %pair poison, i32 %id, 0, 0
  %b = insertvalue %pair %a, i32 3, 0, 1
  %c = insertvalue %pair %b, i32 7, 1
  %cond = icmp eq i32 %id, 4
  br i1 %cond, label %left, label %right
left:
  %x = insertvalue %pair %c, i32 17, 0, 0
  br label %end
right:
  %y = insertvalue %pair %c, i32 19, 1
  br label %end
end:
  %s = phi %pair [ %x, %left ], [ %y, %right ]
  %v = extractvalue %pair %s, 0, 0
  %w = extractvalue %pair %s, 1
  %sum = add i32 %v, %w
  %q = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*
  store i32 %sum, i32 addrspace(1)* %q
""")

emit("fragment8", """
declare <64 x float> @air.simdgroup_matrix_8x8_load.v64f32.p1f32(float addrspace(1)*,<2 x i64>,<2 x i64>,<2 x i64>)
declare <64 x float> @air.simdgroup_matrix_8x8_init_diag.v64f32.f32(float)
declare <64 x float> @air.simdgroup_matrix_8x8_multiply_accumulate.v64f32.v64f32.v64f32.v64f32(<64 x float>,<64 x float>,<64 x float>)
declare void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float>,float addrspace(1)*,<2 x i64>,<2 x i64>,<2 x i64>)
""", """
  %q = bitcast i8 addrspace(1)* %p to float addrspace(1)*
  %x = call <64 x float> @air.simdgroup_matrix_8x8_load.v64f32.p1f32(float addrspace(1)* %q,<2 x i64> <i64 8,i64 8>,<2 x i64> <i64 1,i64 8>,<2 x i64> zeroinitializer)
  %d = call <64 x float> @air.simdgroup_matrix_8x8_init_diag.v64f32.f32(float 1.0)
  %r = call <64 x float> @air.simdgroup_matrix_8x8_multiply_accumulate.v64f32.v64f32.v64f32.v64f32(<64 x float> %x,<64 x float> %x,<64 x float> %d)
  call void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float> %r,float addrspace(1)* %q,<2 x i64> <i64 8,i64 8>,<2 x i64> <i64 1,i64 8>,<2 x i64> zeroinitializer)
""")

emit("tile-copy", """
@tile = internal addrspace(3) global [64 x i32] undef, align 4
declare i8* @air.simdgroup_async_copy_2d.p3i8.p1i8(i64,i64,i8 addrspace(3)*,i64,i64,<2 x i64>,i8 addrspace(1)*,i64,i64,<2 x i64>,<2 x i64>,i32)
declare void @air.wait_simdgroup_events(i32,i8**)
""", """
  %slot = alloca i8*
  %dst = bitcast [64 x i32] addrspace(3)* @tile to i8 addrspace(3)*
  %event = call i8* @air.simdgroup_async_copy_2d.p3i8.p1i8(i64 4,i64 4,i8 addrspace(3)* %dst,i64 8,i64 1,<2 x i64> <i64 8,i64 8>,i8 addrspace(1)* %p,i64 8,i64 1,<2 x i64> <i64 7,i64 8>,<2 x i64> zeroinitializer,i32 0)
  store i8* %event, i8** %slot
  call void @air.wait_simdgroup_events(i32 1,i8** %slot)
  %index = and i32 %id, 63
  %src = getelementptr [64 x i32], [64 x i32] addrspace(3)* @tile, i64 0, i32 %index
  %v = load i32, i32 addrspace(3)* %src
  %q = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*
  store i32 %v, i32 addrspace(1)* %q
""")

coop = "__tensorops_impl_matmul2d_op_cooperative_tensor_"
sig = "i32,i32,i32,i32,i8,i8,i8,i32"
args = "i32 2,i32 16,i32 16,i32 16,i8 0,i8 0,i8 0,i32 1"
types = "i32 268435488,i32 268435488,i32 268435488"
emit("cooperative", f"""
declare i64 @{coop}data_size({sig},i32,i32,i32,i32)
declare void @{coop}init({sig},i8*,i32,i32,i32,i32)
declare i8* @{coop}get_element_pointer({sig},i8*,i16,i32,i32,i32)
declare void @{coop}get_coordinate({sig},i8*,i16,i8*,i32,i32,i32,i32,i32)
declare void @air.init_strided_private_tensor.i32.global(i8*,i16,i8 addrspace(1)*,i8*,i8*,i8)
declare void @__tensorops_impl_matmul2d_op_run_cooperative_dv_f32_dv_f32_f32(i8*,i8*,i32,i8*,i32,i8*,i32)
""", f"""
  %n = call i64 @{coop}data_size({args},{types},i32 32)
  %c = alloca i8, i64 %n, align 4
  %a = alloca i8, i64 24, align 8
  %shape = alloca <2 x i32>
  %stride = alloca <2 x i32>
  %xy = alloca <2 x i32>
  store <2 x i32> <i32 16,i32 16>, <2 x i32>* %shape
  store <2 x i32> <i32 1,i32 16>, <2 x i32>* %stride
  %s = bitcast <2 x i32>* %shape to i8*
  %t = bitcast <2 x i32>* %stride to i8*
  %u = bitcast <2 x i32>* %xy to i8*
  call void @air.init_strided_private_tensor.i32.global(i8* %a,i16 2,i8 addrspace(1)* %p,i8* %s,i8* %t,i8 0)
  call void @{coop}init({args},i8* %c,{types},i32 32)
  %buf = call i8* @{coop}get_element_pointer({args},i8* %c,i16 -1,{types})
  call void @__tensorops_impl_matmul2d_op_run_cooperative_dv_f32_dv_f32_f32(i8* null,i8* %a,i32 2,i8* %a,i32 2,i8* %buf,i32 32)
  call void @{coop}get_coordinate({args},i8* %c,i16 0,i8* %u,i32 536870944,i32 32,{types})
  %coord = load <2 x i32>, <2 x i32>* %xy
  %x = extractelement <2 x i32> %coord, i32 0
  %y = extractelement <2 x i32> %coord, i32 1
  %base = mul i32 %y, 16
  %idx = add i32 %base, %x
  %ptr = bitcast i8* %buf to float*
  %v = load float, float* %ptr
  %out = bitcast i8 addrspace(1)* %p to float addrspace(1)*
  %dst = getelementptr float, float addrspace(1)* %out, i32 %idx
  store float %v, float addrspace(1)* %dst
""")

# Dense FP32 integer-valued reference for the 8x8 and packed RHS routes.
def row8(lane):
    return ((lane >> 1) & 3) | ((lane >> 2) & 4)


def pair8(lane):
    return (lane & 1) | ((lane >> 2) & 2)


def entry(row, col):
    return 11 * row - 7 * col + 3


for lane in range(32):
    for j in range(2):
        row, col = row8(lane), 2 * pair8(lane) + j
        actual = int(row == col)
        for k in range(8):
            left = (lane & 22) | ((k & 4) << 1) | ((k & 2) >> 1)
            right = (lane & 9) | ((k & 4) << 2) | ((k & 3) << 1)
            actual += entry(row8(left), 2 * pair8(left) + k % 2) * entry(row8(right), 2 * pair8(right) + j)
        assert actual == int(row == col) + sum(entry(row, k) * entry(k, col) for k in range(8))

for rows, cols, threads in [(16, 16, 32), (32, 32, 32), (16, 64, 64), (64, 64, 128)]:
    outputs = set()
    for thread in range(threads):
        for i in range(rows * cols // threads):
            tile = i // 4 * (threads // 32) + thread // 32
            col = tile % (cols // 16) * 16 + 4 * pair8(thread) + i % 4
            row = tile // (cols // 16) * 8 + row8(thread)
            outputs.add((row, col))
    assert outputs == {(r, c) for r in range(rows) for c in range(cols)}

for rows, cols in [(16, 32), (32, 16), (32, 32)]:
    packed = {}
    for lane in range(32):
        for i in range(rows * cols // 32):
            x = i // 8 // (rows // 16) * 16 + 4 * pair8(lane) + i % 4
            y = i // 8 % (rows // 16) * 16 + row8(lane) + (i // 4 % 2) * 8
            packed[lane, i] = entry(y, x)
    for x in range(cols):
        for y in range(rows):
            owner = (y & 3) << 1 | (y & 4) << 2 | (x >> 2 & 1) | (x & 8)
            index = (x // 16 * (rows // 16) + y // 16) * 8 + x % 4 + (y & 8) // 2
            assert packed[owner, index] == entry(y, x)
print("CPU 8x8 MMA, four cooperative shapes and three packed RHS layouts matched")

# A nonconstant public input is not a bound for an AIR stack allocation.
emit("unbounded", "", """
  %stack = alloca i8, i32 %id
  store i8 7, i8* %stack
  %v = load i8, i8* %stack
  store i8 %v, i8 addrspace(1)* %p
""")

# Exercise the private, transposed RHS path independently of strided SLM.
rhs = args.replace("i32 2,", "i32 1,", 1).replace("i8 0,i8 0,i8 0", "i8 0,i8 1,i8 0")
acc = args.replace("i8 0,i8 0,i8 0", "i8 0,i8 1,i8 0")
emit("packed", f"""
declare void @{coop}init({sig},i8*,i32,i32,i32,i32)
declare i8* @{coop}get_element_pointer({sig},i8*,i16,i32,i32,i32)
declare void @air.init_strided_private_tensor.i32.global(i8*,i16,i8 addrspace(1)*,i8*,i8*,i8)
declare void @__tensorops_impl_matmul2d_op_run_cooperative_dv_f32_f32_f32(i8*,i8*,i32,i8*,i8*,i32)
""", f"""
  %c = alloca i8, i64 32, align 4
  %b = alloca i8, i64 32, align 4
  %a = alloca i8, i64 24, align 8
  %shape = alloca <2 x i32>
  %stride = alloca <2 x i32>
  store <2 x i32> <i32 16,i32 16>, <2 x i32>* %shape
  store <2 x i32> <i32 1,i32 16>, <2 x i32>* %stride
  %s = bitcast <2 x i32>* %shape to i8*
  %t = bitcast <2 x i32>* %stride to i8*
  call void @air.init_strided_private_tensor.i32.global(i8* %a,i16 2,i8 addrspace(1)* %p,i8* %s,i8* %t,i8 0)
  call void @{coop}init({acc},i8* %c,{types},i32 32)
  call void @{coop}init({rhs},i8* %b,{types},i32 32)
  %data = bitcast i8 addrspace(1)* %p to <8 x float> addrspace(1)*
  %src = getelementptr <8 x float>, <8 x float> addrspace(1)* %data, i32 %id
  %v = load <8 x float>, <8 x float> addrspace(1)* %src
  %dst = bitcast i8* %b to <8 x float>*
  store <8 x float> %v, <8 x float>* %dst
  %buf = call i8* @{coop}get_element_pointer({acc},i8* %c,i16 -1,{types})
  %right = call i8* @{coop}get_element_pointer({rhs},i8* %b,i16 -1,{types})
  call void @__tensorops_impl_matmul2d_op_run_cooperative_dv_f32_f32_f32(i8* null,i8* %a,i32 2,i8* %right,i8* %buf,i32 32)
  %ptr = bitcast i8* %buf to <8 x float>*
  %r = load <8 x float>, <8 x float>* %ptr
  store <8 x float> %r, <8 x float> addrspace(1)* %src
""")

# Gen7: each group of eight lanes owns a different tile. Compare the
# shuffle mapping with dense multiplication, including both output columns.
for lane in range(32):
    group, local = divmod(lane, 8)
    row, pair = divmod(local, 2)
    for component in range(2):
        col = 2*pair + component
        def data(which, l, c):
            return (l//8)*31 + (l%8//2)*7 + (2*(l%2)+c)*which - 10
        got = sum(data(1, (lane & ~1) | (k >> 1), k & 1) *
                  data(3, (lane & ~6) | (k << 1), component) for k in range(4))
        ref = sum((group*31+row*7+k-10)*(group*31+k*7+3*col-10) for k in range(4))
        assert got == ref

for bits, ty in [(16, "half"), (32, "float")]:
    op = f"llvm.agx2.f{bits}matmad4x4.v2f{bits}"
    v = f"<2 x {ty}>"
    emit(f"tile4-f{bits}", f"declare {v} @{op}({v},{v},{v})", f"""
  %ptr = bitcast i8 addrspace(1)* %p to {v} addrspace(1)*
  %src = getelementptr {v}, {v} addrspace(1)* %ptr, i32 %id
  %a = load {v}, {v} addrspace(1)* %src
  %v = call {v} @{op}({v} %a,{v} %a,{v} %a)
  store {v} %v, {v} addrspace(1)* %src
""")

emit("fp8-scalar", """
declare half @air.convert.f.f16.f.f8e5m2(i8)
declare <4 x half> @air.convert.f.v4f16.f.v4f8e4m3fn(<4 x i8>)
""", """
  %i = trunc i32 %id to i8
  %s = call half @air.convert.f.f16.f.f8e5m2(i8 %i)
  %v = insertelement <4 x i8> zeroinitializer, i8 %i, i32 1
  %h = call <4 x half> @air.convert.f.v4f16.f.v4f8e4m3fn(<4 x i8> %v)
  %r = insertelement <4 x half> %h, half %s, i32 2
  %q = bitcast i8 addrspace(1)* %p to <4 x half> addrspace(1)*
  store <4 x half> %r, <4 x half> addrspace(1)* %q
""")

emit("forward-branch", "", """
entry:
  br label %producer
consumer:
  br i1 %test, label %write, label %end
producer:
  %test = icmp eq i32 %id, 0
  br label %consumer
write:
  store i8 1, i8 addrspace(1)* %p
  br label %end
end:
""")

emit("private-edges", "declare void @llvm.memset.p0i8.i64(i8*,i8,i64,i1)", """
  %word = alloca i32, align 4
  store i32 %id, i32* %word
  %base = bitcast i32* %word to i8*
  %at = getelementptr i8, i8* %base, i32 1
  call void @llvm.memset.p0i8.i64(i8* %at,i8 85,i64 2,i1 false)
  %v = load i32, i32* %word
  %out = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*
  store i32 %v, i32 addrspace(1)* %out
""")

emit("deep-copy", """
%pair = type {i32, i32}
%outer = type {[2 x %pair]}
define internal %outer @make(i32 %x) {
  %a = insertvalue %outer undef, i32 %x, 0, 1, 0
  %b = insertvalue %outer %a, i32 7, 0, 1, 1
  ret %outer %b
}""", """
  %a = call %outer @make(i32 %id)
  %b = insertvalue %outer %a, i32 1, 0, 1, 0
  %arr = extractvalue %outer %a, 0
  %x = extractvalue [2 x %pair] %arr, 1, 0
  %y = extractvalue %outer %b, 0, 1, 0
  %v = add i32 %x, %y
  %q = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*
  store i32 %v, i32 addrspace(1)* %q
""")

long_name = "helper_" + "a"*520
emit("select-internal", f"""
define internal void @{long_name}(i8 addrspace(1)* %a) {{
  store i8 1, i8 addrspace(1)* %a
  ret void
}}
define internal void @second(i8 addrspace(1)* %a) {{
  store i8 2, i8 addrspace(1)* %a
  ret void
}}""", f"""
  %cond = icmp eq i32 %id, 0
  %fn = select i1 %cond, void (i8 addrspace(1)*)* @{long_name}, void (i8 addrspace(1)*)* @second
  call void %fn(i8 addrspace(1)* %p)
""")

emit("i1-byte", "", """
  %q = bitcast i8 addrspace(1)* %p to i1 addrspace(1)*
  %b = load i1, i1 addrspace(1)* %q, align 1
  %v = zext i1 %b to i8
  store i8 %v, i8 addrspace(1)* %p
""")

emit("wide-phi", "", """
  %q = bitcast i8 addrspace(1)* %p to <32 x half> addrspace(1)*
  %stack = alloca <32 x half>, align 64
  %i = and i32 %id, 31
  %cond = icmp ult i32 %id, 16
  br i1 %cond, label %a, label %b
a:
  %src = load <32 x half>, <32 x half> addrspace(1)* %q, align 64
  br label %join
b:
  %alt = insertelement <32 x half> zeroinitializer, half 1.0, i32 17
  br label %join
join:
  %v = phi <32 x half> [%src, %a], [%alt, %b]
  %r = insertelement <32 x half> %v, half 2.0, i32 %i
  store <32 x half> %r, <32 x half>* %stack, align 64
  %copy = load <32 x half>, <32 x half>* %stack, align 64
  %j = xor i32 %i, 16
  %s = extractelement <32 x half> %copy, i32 %j
  %o = bitcast i8 addrspace(1)* %p to half addrspace(1)*
  store half %s, half addrspace(1)* %o
""")

emit("tensor-slice", f"""
declare void @air.init_strided_private_tensor.i32.global(i8*,i16,i8 addrspace(1)*,i8*,i8*,i8)
declare void @air.slice_private_tensor_private_tensor.s.i32(i8*,i8*,i16,i8*,i8*)
declare i32 @air.get_extent_private_tensor.i32(i8*,i16,i16)
declare i64 @{coop}data_size({sig},i32,i32,i32,i32)
""", f"""
  %d = alloca i8, i64 32, align 8
  %s = alloca i8, i64 32, align 8
  %shape = alloca <2 x i32>
  %stride = alloca <2 x i32>
  %pos = alloca <2 x i32>
  store <2 x i32> <i32 16,i32 16>, <2 x i32>* %shape
  store <2 x i32> <i32 1,i32 16>, <2 x i32>* %stride
  store <2 x i32> <i32 0,i32 8>, <2 x i32>* %pos
  %a = bitcast <2 x i32>* %shape to i8*
  %b = bitcast <2 x i32>* %stride to i8*
  %c = bitcast <2 x i32>* %pos to i8*
  call void @air.init_strided_private_tensor.i32.global(i8* %s,i16 2,i8 addrspace(1)* %p,i8* %a,i8* %b,i8 0)
  store <2 x i32> <i32 16,i32 8>, <2 x i32>* %shape
  call void @air.slice_private_tensor_private_tensor.s.i32(i8* %d,i8* %s,i16 2,i8* %c,i8* %a)
  %n = call i32 @air.get_extent_private_tensor.i32(i8* %d,i16 2,i16 1)
  %bytes = call i64 @{coop}data_size(i32 2,i32 8,i32 16,i32 16,i8 0,i8 0,i8 0,i32 1,{types},i32 128)
  %k = trunc i64 %bytes to i32
  %result = add i32 %n, %k
  %q = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*
  store i32 %result, i32 addrspace(1)* %q
""")

# Cross-check tail-word masking against literal byte replacement.
for start in range(8):
    for end in range(start, 9):
        words = [0x67452301, 0xefcdab89]
        expected = bytearray(struct.pack("<II", *words))
        expected[start:end] = bytes([85])*(end-start)
        pos = start
        while pos < end:
            n = min(4-pos%4, end-pos)
            mask = ((1 << (8*n))-1) << (8*(pos%4))
            words[pos//4] = (words[pos//4] & ~mask) | (0x55555555 & mask)
            pos += n
        assert struct.pack("<II", *words) == expected
print("Gen7: four independent 4x4 tiles and 45 byte ranges matched")

emit("fixed-textures", "", "", texture_array=(
    "[8 x i8 addrspace(1)*]*", "array<texture2d<half, sample>, 8>", 8, "sample"))
emit("ref-textures", "", "", texture_array=(
    "i8 addrspace(1)**", "array_ref<texture2d<half, read>>", 1, "read"))

# Gen8: propagation through a nested select and a helper parameter. The
# same-signature wrapper cannot be a target of its own indirect dispatch.
emit("nested-targets", """
define internal void @left(i8 addrspace(1)* %a) {
  store i8 1, i8 addrspace(1)* %a
  ret void
}
define internal void @right(i8 addrspace(1)* %a) {
  store i8 2, i8 addrspace(1)* %a
  ret void
}
define internal void @invoke(i8 addrspace(1)* %a, void (i8 addrspace(1)*)* %fn) {
  call void %fn(i8 addrspace(1)* %a)
  ret void
}
define internal void @wrapper(i8 addrspace(1)* %a) {
  %x = load i8, i8 addrspace(1)* %a
  %cond = icmp eq i8 %x, 0
  %alt = icmp eq i8 %x, 1
  %one = select i1 %cond, void (i8 addrspace(1)*)* @left, void (i8 addrspace(1)*)* @right
  %two = select i1 %alt, void (i8 addrspace(1)*)* @left, void (i8 addrspace(1)*)* %one
  call void @invoke(i8 addrspace(1)* %a, void (i8 addrspace(1)*)* %two)
  ret void
}
""", """
  call void @wrapper(i8 addrspace(1)* %p)
""")

# Simultaneously live divergent values across an aliasing store. Exercise
# spill selection, repeated operands and reloads, without a private array.
loads = ["  %base = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*"]
stores = []
for j in range(160):
    loads.extend([
        f"  %idx{j} = add i32 %id, {j*64}",
        f"  %ptr{j} = getelementptr i32, i32 addrspace(1)* %base, i32 %idx{j}",
        f"  %val{j} = load i32, i32 addrspace(1)* %ptr{j}, align 4",
    ])
    stores.extend([
        f"  %prod{j} = mul i32 %val{j}, %val{j}",
        f"  store i32 %prod{j}, i32 addrspace(1)* %ptr{159-j}, align 4",
    ])
emit("spill-pressure", "", "\n".join(loads + stores))

# Gen9. A loop-carried value, conditionally executed loads and live values
# crossing multiple joins. The load must stay guarded by the divergent edge.
body = [
    "  %base = bitcast i8 addrspace(1)* %p to i32 addrspace(1)*",
    "  br label %loop",
    "loop:",
    "  %iter = phi i32 [ 0, %0 ], [ %next, %join95 ]",
    "  %acc = phi i32 [ %id, %0 ], [ %sum95, %join95 ]",
]
for j in range(96):
    prev = f"%sum{j-1}" if j else "%acc"
    pred = f"%join{j-1}" if j else "%loop"
    body.extend([
        f"  %mask{j} = and i32 {prev}, {1 << (j % 16)}",
        f"  %cond{j} = icmp ne i32 %mask{j}, 0",
        f"  br i1 %cond{j}, label %load{j}, label %join{j}",
        f"load{j}:",
        f"  %idx{j} = add i32 %iter, {j * 32}",
        f"  %ptr{j} = getelementptr i32, i32 addrspace(1)* %base, i32 %idx{j}",
        f"  %val{j} = load i32, i32 addrspace(1)* %ptr{j}, align 4",
        f"  %add{j} = add i32 {prev}, %val{j}",
        f"  br label %join{j}",
        f"join{j}:",
        f"  %sum{j} = phi i32 [ {prev}, {pred} ], [ %add{j}, %load{j} ]",
    ])
body.extend([
    "  %next = add i32 %iter, 1",
    "  %again = icmp ult i32 %next, 32",
    "  br i1 %again, label %loop, label %done",
    "done:",
    "  store i32 %sum95, i32 addrspace(1)* %base, align 4",
])
emit("guarded-loop", "", "\n".join(body))

# Shared and default destinations must each supply a single PHI edge.
emit("switch-joins", "", """
  switch i32 %id, label %fallback [
    i32 1, label %shared
    i32 2, label %second
    i32 3, label %shared
    i32 4, label %fallback
  ]
shared:
  br label %end
second:
  br label %end
fallback:
  br label %end
end:
  %value = phi i8 [ 11, %shared ], [ 22, %second ], [ 33, %fallback ]
  store i8 %value, i8 addrspace(1)* %p
""")
