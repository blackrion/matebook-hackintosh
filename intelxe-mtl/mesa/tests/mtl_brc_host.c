/* SPDX-License-Identifier: MIT
 * CPU-only probe, built with the configured ANV video translation unit flags.
 */
#include "anv_video.c"
#include "genX_cmd_video_enc.c"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void
check_av1(enum intel_platform platform, bool huc, bool vdenc)
{
   static struct anv_physical_device physical;
   static struct anv_device device;
   struct anv_video_session session = {0};
   const bool bmg = platform == INTEL_PLATFORM_BMG;
   physical.info.platform = platform;
   physical.info.ver = bmg ? 20 : 12;
   physical.info.verx10 = bmg ? 200 : 125;
   physical.has_huc = huc;
   device.physical = &physical;
   device.info = &physical.info;
   const VkVideoEncodeAV1ProfileInfoKHR av1 = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PROFILE_INFO_KHR,
      .stdProfile = STD_VIDEO_AV1_PROFILE_MAIN,
   };
   VkVideoProfileInfoKHR profile = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, .pNext = &av1,
      .videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR,
      .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
   };
   for (int depth = 8; depth <= 10; depth += 2) {
      profile.lumaBitDepth = profile.chromaBitDepth = depth == 8 ?
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
      VkVideoEncodeAV1CapabilitiesKHR av1_caps = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_CAPABILITIES_KHR,
      };
      VkVideoEncodeCapabilitiesKHR enc = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR, .pNext = &av1_caps,
      };
      VkVideoCapabilitiesKHR caps = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR, .pNext = &enc,
      };
      CHECK(anv_GetPhysicalDeviceVideoCapabilitiesKHR(anv_physical_device_to_handle(&physical),
                                                     &profile, &caps) == VK_SUCCESS);
      CHECK(enc.rateControlModes == (vdenc && huc ? 7 : 1));
      CHECK(caps.maxCodedExtent.width == (bmg ? 8192 : 4096));
   }
   session.vk.max_coded.width = 1920;
   session.vk.max_coded.height = 1080;
   for (unsigned encode = 0; encode <= 1; encode++) {
      session.vk.op = encode ? VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR :
                               VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;
      VkVideoSessionMemoryRequirementsKHR req[ANV_VID_MEM_BRC_MAX] = {0};
      uint32_t count = ARRAY_SIZE(req);
      get_av1_video_session_mem_reqs(&device, &session, req, &count, 1);
      uint64_t size[ANV_VID_MEM_BRC_MAX] = {0};
      for (uint32_t i = 0; i < count; i++) {
         CHECK(req[i].memoryBindIndex < ARRAY_SIZE(size));
         CHECK(!size[req[i].memoryBindIndex]);
         size[req[i].memoryBindIndex] = req[i].memoryRequirements.size;
      }
      CHECK(!!size[ANV_VID_MEM_AV1_ENCODE_VDENC_STATS] == (vdenc && encode));
      CHECK(!!size[ANV_VID_MEM_BRC_HISTORY] == (vdenc && encode && huc));
      CHECK(!!size[ANV_VID_MEM_BRC_PAK_MMIO_SEM] == (vdenc && encode && huc));
      /* Only 0111 supplies the Gfx125 CDF and SLBB definitions. */
#if !defined(ANV_PROBE_BASELINE) || GFX_VER >= 20
      if (vdenc && encode) {
         CHECK(size[ANV_VID_MEM_AV1_ENCODE_BRC_SLB_OUT] >= 8192);
         CHECK(size[ANV_VID_MEM_AV1_ENCODE_BRC_CDF_DEFAULTS] >= 4 * ANV_AV1_BRC_CDF_TABLE_SIZE);
         CHECK(size[ANV_VID_MEM_AV1_ENCODE_BRC_CDF_IN_USE] >= ANV_AV1_BRC_CDF_TABLE_SIZE);
      }
#endif
   }
}

int main(void)
{
#ifdef ANV_PROBE_BASELINE
   const bool mtl_vdenc = false;
#else
   const bool mtl_vdenc = true;
#endif
   for (unsigned hu = 0; hu <= 1; hu++) {
      check_av1(INTEL_PLATFORM_MTL_H, hu, mtl_vdenc);
      check_av1(INTEL_PLATFORM_MTL_U, hu, mtl_vdenc);
      check_av1(INTEL_PLATFORM_DG2_G10, hu, false);
      check_av1(INTEL_PLATFORM_ARL_H, hu, false);
      check_av1(INTEL_PLATFORM_BMG, hu, true);
   }
#if !defined(ANV_PROBE_BASELINE) || GFX_VER >= 20
   struct anv_av1_brc_slb_layout av1 = anv_av1_brc_slb_layout(false);
   CHECK(av1.cmd1_offset == 80);
   CHECK(av1.cmd2_offset == (GFX_VER == 20 ? 240 : 216));
   CHECK(av1.pic_state_offset == (GFX_VER == 20 ? 492 : 468));
   CHECK(av1.size == 832);
   CHECK(anv_av1_brc_slb_layout(true).size <= ANV_AV1_BRC_PAK_INSERT_OUT_OFFSET);
#endif
   static struct anv_cmd_buffer cmd;
   struct anv_video_session session = {
      .rc_mode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR,
      .rc = { .average_bitrate = 8000000, .max_bitrate = 12000000,
              .frame_rate_num = 30, .frame_rate_den = 1,
              .vbv_size_bits = 16000000, .vbv_initial_fullness_bits = 8000000,
              .gop_frame_count = 60, .frame_counter = 17 },
   };
   cmd.video.vid = &session;
   const StdVideoH265SequenceParameterSet sps = {
      .pic_width_in_luma_samples = 1920, .pic_height_in_luma_samples = 1080,
   };
   static struct anv_device dev;
   struct intel_device_info info = { .platform = GFX_VER == 20 ? INTEL_PLATFORM_BMG : INTEL_PLATFORM_MTL_H };
   dev.info = &info;
   cmd.device = &dev;
#ifdef ANV_PROBE_BASELINE
   const bool cu_brc = false;
#else
   StdVideoH265PictureParameterSet pps = {0};
   CHECK(!anv_h265_mtl_cu_brc(&cmd, &pps));
   pps.flags.cu_qp_delta_enabled_flag = 1;
   const bool cu_brc = anv_h265_mtl_cu_brc(&cmd, &pps);
   CHECK(cu_brc == (GFX_VERx10 == 125));
#endif
   struct anv_huc_hevc_brc_init_dmem init = {0};
#ifdef ANV_PROBE_BASELINE
   anv_h265_brc_fill_init_dmem(&cmd, &sps, false, &init);
#else
   anv_h265_brc_fill_init_dmem(&cmd, &sps, false, cu_brc, &init);
#endif
   CHECK(init.CuQpCtrl_U8 == (cu_brc ? 3 : 0));
   CHECK(init.TargetBitrate_U32 == 8000000 && init.MaxRate_U32 == 12000000 && init.BRCFlag == 2);
   session.rc_mode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR;
#ifdef ANV_PROBE_BASELINE
   anv_h265_brc_fill_init_dmem(&cmd, &sps, false, &init);
#else
   anv_h265_brc_fill_init_dmem(&cmd, &sps, false, cu_brc, &init);
#endif
   CHECK(init.TargetBitrate_U32 == 8000000 && init.MaxRate_U32 == 8000000 && init.BRCFlag == 1);
   struct anv_h265_brc_slb_layout slb = { .num_slices = 1, .data_size = 768 };
   for (unsigned pass = 0; pass < 2; pass++) {
      anv_h265_brc_update_dmem upd = {0};
#ifdef ANV_PROBE_BASELINE
      anv_h265_brc_fill_update_dmem(&cmd, NULL, &sps, NULL, &slb, 26, pass, 0, false, 1, &upd);
#else
      anv_h265_brc_fill_update_dmem(&cmd, NULL, &sps, NULL, &slb, 26, pass, 0, false, 1, cu_brc, &upd);
#endif
      CHECK(upd.DeltaQPForSadZone0_S8 == (cu_brc ? -1 : 0));
      CHECK(upd.DeltaQPForMvZero_S8 == (cu_brc ? 3 : 0));
      CHECK(upd.FrameID_U32 == 17 && upd.CurrentPass_U8 == pass && upd.MaxNumPass_U8 == 2);
      CHECK(upd.CMD1_StartInBytes == 64 && upd.PIC_STATE_StartInBytes == (GFX_VER == 20 ? 220 : 196));
      CHECK(upd.CMD2_StartInBytes == (GFX_VER == 20 ? 384 : 360));
   }
   session.vk.enc_usage.tuning_mode = VK_VIDEO_ENCODE_TUNING_MODE_LOW_LATENCY_KHR;
   CHECK(anv_h265_brc_num_passes(&session) == 1);
   printf("gfx%d: AV1 caps/session matrix, HEVC BRC init/update PASS (MTL BRC %s)\n",
          GFX_VERx10, mtl_vdenc ? "on" : "off");
   return 0;
}
