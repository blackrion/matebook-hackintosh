# SPDX-License-Identifier: MIT
# Address-point offset -> (reference implementation address, Itanium suffix).
# Return types aren't encoded in these non-template names.
ACCEL = {
    0x860: (0x29cde, "12tmpTotalVRAMEv"),
    0x868: (0x24658, "18totalTextureMemoryEv"),
    0x878: (0x23376, "14getStampMemoryEPj"),
    0x888: (0x247e2, "15newEventMachineEv"),
    0x998: (0x28a1e, "17createUserGPUTaskEv"),
    0x9b0: (0x233bc, "19populateAccelConfigEP13IOAccelConfig"),
    0x9c0: (0x24678, "15configureDeviceEP11IOPCIDevice"),
    0x9c8: (0x246d8, "14teardownDeviceEP11IOPCIDevice"),
    0x9d0: (0x28a14, "19createKernelGPUTaskEv"),
    0xa00: (0x247fa, "17newDisplayMachineEv"),
    0xa10: (0x2482a, "19newSharedUserClientEv"),
    0xa18: (0x24842, "9newDeviceEv"),
    0xa20: (0x2485a, "12newGLContextEv"),
    0xa28: (0x24872, "12newCLContextEv"),
    0xa30: (0x2488a, "10newSurfaceEv"),
    0xa38: (0x248a2, "12new2DContextEv"),
    0xa40: (0x248ba, "15newVideoContextEv"),
    0xa48: (0x24812, "14newDisplayPipeEv"),
    0xa60: (0x24912, "12newSysMemoryEv"),
    0xa68: (0x24972, "12newVidMemoryEv"),
    0xa70: (0x2492a, "11newResourceEv"),
    0xa88: (0x2495a, "12newMemoryMapEv"),
    0xae0: (0x2497a, "15newCommandQueueEv"),
}
CONTROL = {
    0x850: (0xa71f8, "24vendor_doDeviceAttributeEjPmmS0_S0_P25IOExternalMethodArguments"),
}
QUEUE = {
    0x960: (0x4785a, "13getOwningTaskEv"),
    0x968: (0x47868, "10getGPUTaskEv"),
    0x970: (0x47876, "16getOwningTaskPidEv"),
    0x978: (0x47882, "23affectedByHardwareResetEbj"),
    0x988: (0x47888, "27shouldHardwareCommandNoopedEv"),
    0xa00: (0x45b1a, "28processSegmentKernelCommandsEP26IOAccelSegmentResourceListPK20IOAccelKernelCommandS4_"),
    0xa30: (0x45e7a, "16parseSegmentListEP14IOAccelShared2PK32IOAccelSegmentResourceListHeaderP18IOAccelDeviceShmem"),
    0xa78: (0x47890, "22canSubmitCommandBufferEv"),
    0xa80: (0x47898, "24pauseSubmitCommandBufferEv"),
}

RESOURCE = {
    0x1d0: (0x66d4c, "19rebuildPagingBufferEv"),
    0x1e0: (0x6b620, "14getLevelOffsetEhhPi"),
    0x1e8: (0x6b6c6, "21getBackingLevelOffsetEhhPi"),
    0x1f0: (0x6a8d6, "38calculateIOSurfaceDeviceCacheVRAMBytesEPyS0_"),
    0x1f8: (0x6bf6c, "13addToApertureEv"),
    0x200: (0x6c0f6, "18removeFromApertureEv"),
    0x208: (0x6c150, "27getApertureMemoryDescriptorEPy"),
}

MACHINE = {
    0x868: (0x75e32, "21displayModeWillChangeEv"),
    0x870: (0x75e44, "20displayModeDidChangeEv"),
}
PIPE = {
    0x850: (0x76ae6, "4initEP22IOGraphicsAccelerator2P21IOAccelDisplayMachineP13IOFramebufferj"),
    0x858: (0x77096, "23initFramebufferResourceEjP16IOAccelResource2"),
    0x860: (0x77406, "26destroyFramebufferResourceEjP16IOAccelResource2"),
    0x8a8: (0x78a52, "18performTransactionEP30IOAccelDisplayPipeTransaction2"),
    0x8b0: (0x792a0, "21isTransactionCompleteEP30IOAccelDisplayPipeTransaction2"),
    0x8b8: (0x789e6, "17submitTransactionEP30IOAccelDisplayPipeTransaction2"),
    0x8e0: (0x78988, "25signalTransactionCompleteEP12IOAccelEvent"),
}
RESOURCE_LIFE = {
    0x120: (0x23918, "11allocMemoryEP14IOAccelShared2"),
    0x138: (0x210de, "4initEP22IOGraphicsAccelerator2P14IOAccelShared2j"),
    0x140: (0x23c08, "10initializeEP22IOAccelNewResourceArgsy"),
    0x170: (0x26efa, "7prepareEv"),
    0x178: (0x27412, "8completeEv"),
}

MEMORY_MAP = {
    0x170: (0xebf4, "22commitIntoGPUPageTableEv"),
    0x178: (0xed34, "23releaseFromGPUPageTableEv"),
    0x180: (0xee74, "18updateGPUPageTableEv"),
}

EVENT = {
    0x118: (0x1265c, "4initEP22IOGraphicsAccelerator2ji"),
    0x138: (0x1277e, "14getStampOffsetEi"),
    0x2a0: (0x128bc, "10writeStampEiP17vendevtCommandRecj"),
    0x2a8: (0x12b7e, "14prepareBarrierEP17vendevtBarrierRec"),
    0x2b0: (0x12b9e, "15completeBarrierEP17vendevtBarrierRec"),
    0x2b8: (0x12b84, "19writeBarrierElementEP17vendevtBarrierRecij"),
}
