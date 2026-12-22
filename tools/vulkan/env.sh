#!/bin/sh
# SPDX-License-Identifier: MIT
# Wire the Vulkan tooling on this machine: source it in the shell that runs Vulkan
# work (vulkaninfo, a validation-layer app, gfxrecon capture/replay).
#
#   . tools/vulkan/env.sh              loader + layers + the project's IntelXe ICD
#   . tools/vulkan/env.sh validation   same, plus VK_LAYER_KHRONOS_validation
#
# The LunarG SDK (loader, validation layers, gfxreconstruct layer, glslang, spirv
# tools) is expected at ~/VulkanSDK/1.4.370.0; override with VULKAN_SDK_ROOT.
# The ICD manifest is the one user/vulkan-loader/install.sh writes; it is skipped
# when absent so the SDK's own devices remain visible.
_vk_root=${VULKAN_SDK_ROOT:-$HOME/VulkanSDK/1.4.370.0}
# Explicit roots are authoritative. Otherwise pick the newest usable numeric release.
if [ -z "${VULKAN_SDK_ROOT:-}" ] && [ ! -f "$_vk_root/macOS/lib/libvulkan.dylib" ]; then
  _vk_version=$(
    find "$HOME/VulkanSDK" -mindepth 1 -maxdepth 1 -name '[0-9]*' -print 2>/dev/null |
    while IFS= read -r _vk_dir; do
      [ -f "$_vk_dir/macOS/lib/libvulkan.dylib" ] || continue
      printf '%s\n' "${_vk_dir##*/}"
    done | sort -t. -k1,1n -k2,2n -k3,3n -k4,4n | tail -1
  )
  [ -z "$_vk_version" ] || _vk_root=$HOME/VulkanSDK/$_vk_version
  unset _vk_version
fi
if [ ! -f "$_vk_root/macOS/lib/libvulkan.dylib" ]; then
  echo "tools/vulkan/env.sh: no Vulkan SDK at $_vk_root (set VULKAN_SDK_ROOT)" >&2
  return 1 2>/dev/null || exit 1
fi
export VULKAN_SDK="$_vk_root/macOS"
case ":$PATH:" in *":$VULKAN_SDK/bin:"*) ;; *) PATH="$VULKAN_SDK/bin:$PATH" ;; esac
export PATH
export DYLD_LIBRARY_PATH="$VULKAN_SDK/lib${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
export VK_ADD_LAYER_PATH="$VULKAN_SDK/share/vulkan/explicit_layer.d"
export VK_LAYER_PATH="$VULKAN_SDK/share/vulkan/explicit_layer.d"
if [ -f /Library/GPUBundles/nvmtl/intel_icd.json ]; then
  export VK_DRIVER_FILES=/Library/GPUBundles/nvmtl/intel_icd.json
  export VK_ICD_FILENAMES="$VK_DRIVER_FILES"
fi
if [ "${1-}" = validation ]; then
  export VK_INSTANCE_LAYERS="${VK_INSTANCE_LAYERS:+$VK_INSTANCE_LAYERS:}VK_LAYER_KHRONOS_validation"
fi
unset _vk_root
