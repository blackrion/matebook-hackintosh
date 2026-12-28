// SPDX-License-Identifier: MIT
// Verify the generated Intel constructor and actual DWORD offset.
#include <cstdio>
#include <cstring>
#define MEDIA_CLASS_DEFINE_END(name)
#define MOS_ZeroMemory(p,n) std::memset(p,0,n)
#include "mhw_vdbox_mfx_hwcmd_xe_lpm_plus.cpp"

int main() {
    using Pipe = mhw::vdbox::mfx::xe_lpm_plus_base::v0::Cmd::MFX_PIPE_BUF_ADDR_STATE_CMD;
    static_assert(sizeof(Pipe) == 68 * sizeof(uint32_t));
    Pipe pipe;
    if (pipe.DW0.Value != 0x70020042 || pipe.DW51.Value != 0) return 1;
    for (unsigned i = 1; i < 128; ++i) {
        pipe.DW51.ReferncePictureMemoryObjectControlState = i;
        uint32_t word;
        std::memcpy(&word, reinterpret_cast<const unsigned char *>(&pipe) + 51 * sizeof(word), sizeof(word));
        if (word != i || std::printf("%08x\n", word) < 0) return 1;
    }
    return std::fflush(stdout) != 0;
}
