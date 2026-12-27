# SPDX-License-Identifier: MIT
"""H.265 Main, level 1, four 32x32 I_PCM CTUs in one IDR_W_RADL."""
import sys


def ue(n):
    code = bin(n + 1)[2:]
    return '0' * (len(code) - 1) + code


def aligned(bits):
    bits += '1'
    return int(bits.ljust((len(bits)+7)//8*8, '0'), 2).to_bytes((len(bits)+7)//8, 'big')


def nal(kind, rbsp):
    data = bytearray([kind << 1, 1])
    for b in rbsp:
        if data[-2:] == b'\0\0' and b <= 3:
            data.append(3)
        data.append(b)
    sys.stdout.buffer.write(b'\0\0\0\1' + data)


ten = sys.argv[1:] == ['main10']
ptl = ('00000010' + '001' + '0'*29 if ten else '00000001' + '01' + '0'*30) + '1001' + '0'*44 + '00011110'
ordering = '0' + ue(1) + ue(0)*2
nal(32, aligned('0000110000000001' + '1'*16 + ptl + ordering + '000000100'))
sps = '00000001' + ptl + ue(0) + ue(1) + ue(64)*2 + '0'
sps += ue(2 if ten else 0)*2 + ue(0) + ordering + ue(0) + ue(2) + ue(0) + ue(3) + ue(0)*2
sps += '0001' + ('10011001' if ten else '01110111') + ue(2) + ue(0) + '1'  # PCM only at 32, no filtering
nal(33, aligned(sps + ue(0) + '00000'))
pps = ue(0)*2 + '0000000' + ue(0)*3 + '000' + ue(0)*2 + '000000'
nal(34, aligned(pps + '0101' + '00' + ue(0) + '00'))
idr = aligned('10' + ue(0) + ue(2) + ue(0))
# H.265 9.3, split_cu_flag initValue 139, QP 26 => state 0, MPS 0.
# After each PCM restart first code end_of_slice_segment_flag=0 (range -2).
# split=0 then pcm_flag=1 selects the top two offsets. Append alignment one.
for i, lps in enumerate((240, 227, 216, 205)):
    low = (508 if i else 510) - lps - 2
    idr += aligned(f'{low >> 1:08b}')
    for value, count in ((81, 1024), (90, 256), (240, 256)):
        if ten:
            idr += int(f'{value*4:010b}'*4, 2).to_bytes(5, 'big')*(count//4)
        else:
            idr += bytes([value])*count
nal(19, idr + aligned('11111110'))  # end_of_slice_segment_flag=1
