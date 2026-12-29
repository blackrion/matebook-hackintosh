#!/bin/bash
# SPDX-License-Identifier: MIT
# Offline only. No device enumeration, installation or boot configuration.
set -euo pipefail
export PATH="$HOME/.local/bin:$PATH"
umask 077
cd "$(dirname "$0")/.."
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk
[[ $(sw_vers -buildVersion) == 25G342 && $(uname -m) == x86_64 ]] || exit 1
mode=${XE_STAGE_ALLOW_START-0}
case "$mode" in
    0) build=build; out=/tmp/native-kext-usb-stage ;;
    1) build=build/isolated; out=/tmp/native-kext-usb-stage-isolated ;;
    *) echo "XE_STAGE_ALLOW_START must be 0 or 1" >&2; exit 2 ;;
esac
# The main gate audits disposable copies without publishing over standalone packages.
if [[ -n ${XE_REVIEW_DIR:-} ]]; then out="$XE_REVIEW_DIR/review-$mode"; fi
tmp=$(mktemp -d "${XE_REVIEW_DIR:-/tmp}/native-kext-usb-stage.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
for item in XeGraphics.kext XeFramebuffer.kext XeMTLDriver.bundle; do
    src="$build/$item"
    if [[ $item == *.bundle ]]; then src=build/$item; fi
    [[ -d $src && ! -L $src && -z $(find "$src" -type l -print -quit) ]] || exit 1
    cp -R "$src" "$tmp/"
    if [[ $item == *.kext ]]; then
        codesign --force --sign - "$tmp/$item"
    fi
    codesign -v --strict "$tmp/$item"
done
for probe in xe_m1_live_probe xe_metal_live_probe; do
    cp "build/$probe" "$tmp/"
    codesign --verify --strict "$tmp/$probe"
done
python3 -B scripts/check_package.py "$K" "$tmp" "$mode"
python3 -B abi/25G342/verify.py "$K" "$build" "$tmp"
bin="$tmp/XeMTLDriver.bundle/Contents/MacOS/XeMTLDriver"
source scripts/check_metal.sh
"$tmp/xe_m1_live_probe" --verify-bundle "$bin"
XE_MTL_LIVE=0 build/metal_resources "$tmp/XeMTLDriver.bundle"
echo "25G342 x86_64 · MateBook 14 2024 · 8086:7D55 · START=$mode" >"$tmp/REVIEW.txt"
mkdir "$tmp/tier3_blackbox"
cp scripts/tier3_blackbox/{README.md,collect_boot_diag.sh,org.hacktion.tier3diag.plist} "$tmp/tier3_blackbox/"
cp scripts/parse_tier3_diag.py "$tmp/"
cat >>"$tmp/REVIEW.txt" <<'LIST'
Phase M1 Tier 3 仅供离线审查。禁止引导。START=0 两端拒绝启动，START=1 为隔离实验。
[x] 比对 25G342 ICL 双类别分数 80000 / 1000 与 Metal 插件标识。隔离版核对控制器属性和加速器发布调用。
[x] 离线仿真冷启 GSM、双 GT 的 8 MiB WOPCM 锁、Intel HDR 与 VESA 背光读回及回滚。
[x] 核对 25G342 模式通知跳表、Machine 两槽返回 AL、双 VBL 注册点和内部帧缓冲 prepare 调用。
[ ] Boot #9 核对双端 XeConnectDisplayV4、XeFBServerOpened=Yes、framebuffer prepare ok=1。
    核对 pipe submit/performTransaction 路径、pipe done、isTransactionComplete 和屏幕实际像素。
    区分 VBL register 和 pipe VBL register。若请求 type=4，核对 opened type=4 result=0x0。
    黑匣子模板未安装，核验同一次启动的 t0s / t3s / t15s / t45s 与真实首帧。
[ ] 记录 XeGFX / XeFB IRQ 2/16/120、VBL、任意首次 type、背光、get_name 和显示事务入口与返回。
[ ] 核对 irq_reg、irq_value、irq_mode、graphics_bound、vbl_enabled 与 brightness_1024，实测滑块与帧节奏。
[x] 离线模拟 8-bpc 高 GGTT，5400 页映射至 BAR2 + 0x800000，检查 BGRA8 翻页和交还。
[ ] 隔离机逐项 XE_MTL_LIVE=1 ./xe_metal_live_probe --stage device / blit / compute / render / iosurface。
    每项核对驱动身份、日志和故障计数，失败即停。禁止启用全局标志或据此签收 WindowServer。
[ ] Boot #10 仅手动运行 xe_m1_live_probe，依次 handshake / mi / copy / compute / render。
    先核对隔离驱动与插件身份，任一级错误或超时即停止。系统设备分配门禁仍关闭。
[x] 两个 Kext 均依赖 SystemKC，逐符号见 *.imports.tsv。禁止按 BootKC-only 注入。
[x] 包检查核对 START 隔离、KDK 符号和虚表。仅隔离版内嵌已核对 SHA-256 的 70.53.0 CSS。
[x] 接管代码已移除两项外部 Lease 请求。仿真验证启动 GOP 保护、双 GT Forcewake、SLPC、
    CT、16 资源时间戳批提交、三路事件戳、50 × 120 帧三缓冲锁存、Tile4 与 Linear 交接、
    120/60 Hz、HPD、CCS 隔离与重放、背光中断回滚与唤醒首帧。
[x] 离线 RCS 反射、MRT、MSAA、索引、CCS SLM、双向 Tile4、只读 ISA 与任务授权仿真。
[x] 200 表面 / 3 DPT 槽 / 1200 帧仿真。
[ ] 沙盒曾链接 816 KB AuxKC、UUID 2/2。本包需单独复核集合 UUID、依赖与入口点。
[ ] 仿真没有加载 Kext。确认真实 PCI 独占、启动服务顺序、GT1 固件认证和供电档位。
[ ] 验证 Family2 描述符、任务 VA、事件戳及目标表面身份。通用着色器提交仍关闭。
    GT1 仅电源 CT，异步媒体事件未签收。故障队列停止后尚无真机无辜队列重放验收。
[ ] 核实 IOPCIDevice 独占打开、原 PCI 命令位恢复、BAR0 和 BAR2、DMA 映射域与 MSI-X/MSI 路由。
[ ] 确认 XeFramebuffer 先附着，两端经 XeConnectDisplayV4 读取同一 Pipe A 快照。
    XeGOPProbeV1 仅证明寄存器读数一致。实测 EDO142 像素时钟、线性 aperture、VBlank 和 GOP 无闪屏。
    非目标格式、平铺或越界不能作为线性 CPU 映射。实测 XeFramebufferReady 发布后的 PCI 重匹配。
[ ] 在独立 XeGraphics 复测 420v/x420 双平面、MPSMatrixLUColumnScale、GPU 时间戳及异常输入回收。
[x] 离线联合测试覆盖 32 次第三方拥塞超时、3 次合成器超时、取消与陈旧票据。
[ ] 核实 type 6 签名权限和 XeGraphicsDiag 的 compositor_faults/recoveries/rebuilds。
    核实 compositor_guc_id=4、独立 LRCA、每槽完成戳、注销确认和隔离计数。
[x] 离线覆盖 6 个 GuC 槽、单槽超时期间 600 帧、回绕、注销丢答与按序重注册。
[x] 暗屏 CTM/Gamma 回读失败回滚、PSR2 退出超时和 FBC 互斥仅通过仿真。
[ ] 验证共享 CT 下 CCS0 超时隔离、RCS0 翻页连续性和唤醒首帧。联合生命周期仅离线模拟。
[ ] 独立 XeGraphics 复测可见函数表、RCS0 双 Pass GPU fence 与异步编译。现役 IntelXe 仅验证原型提交。
[ ] 核对 XeQueueCounters 五项及可信优先级来源。时间片抢占仅离线仿真，未接入 GuC。
[ ] 复测 3D/Cube、A64 ArgumentEncoder 与 QuartzCore SDF。核实 Pipe B HPD、EDID、断连时 Pipe A 帧节奏。
[ ] 确认 10-bit 禁用 FBC、PSR2 选择更新与 FBC 互斥。8-bit 仅为仿真候选，不可直接启用。
[ ] 独立 XeGraphics 复测特化、数组、间接提交及共享堆。验证 DMA 停止后回收、GuC 重建与无辜队列重放。
[ ] XeAppleGVAProbe 仅静态候选 0x01080001。IOGVACodec 未签收，禁止据此宣称硬解发现。
[ ] 对照 PCI 节点的 XeGraphicsDiag 和 XeFramebufferDiag，核对 D0、命令位、GOP、双 GT、GuC 与中断。
[ ] 核对两个服务的 XeCounters 字典各九项、事件来源与快照一致性。零值需独立确认采集路径。
[ ] 在独立 XeGraphics 复测 Tile64 ARRAY 4x Resolve、CCS0 SIMD16/32 和 QuartzCore Glass BGRA8。
[ ] XeGraphics setPowerState 仅仿真。核对内置电源域、Family2 电源档位、GT1 GuC 恢复、
    双 GT SLPC 独占 GGTT 页、CT 回复、Forcewake、RC6/MC6 驻留、MMIO 软复位及睡醒首帧。
[ ] BCS0 双向 Tile4、RCS0 S8 和 MPS 双内核接力使用现役 IntelXe。待独立 XeGraphics 复测。
[ ] HDR、Atomic、QuartzCore、CoreImage 和四队列验证使用现役 IntelXe 提交。待独立 XeGraphics 复测。
[ ] XeReserveMTL7D55V1 仅隔离版。核对 CSS、DMA、独占 GGTT、
    启动扫描面和 Family2 资源归属。停机前移交 PLANE_SURF 和 LIVE，复位失败保留映射。
[ ] 核实 AGDC 0x921 / 0x925 / 0x941 的链路、端口和能力。核对 0x988 EDID、0x989 流配置读回与真实链路。
[ ] 核对 SHA256SUMS、签名、KDK 匹配、启动集合链接与 KPI 策略。临时签名不能证明可加载。
[ ] 核对内置 XeAcquireMTL7D55V1、复位、ADS、锁定的 WOPCM、GuC 70.53.0、
    GGTT、LRC、stamp 页、MSI-X、显示管线注册、DMA 停止和失败回滚。缺一即停止。
[ ] 机主单独授权后才可规划独立测试 U 盘，保留已验证的恢复引导，隔离旧驱动。
    不改内置引导、Windows EFI、NVRAM、系统封印或安全策略。
[ ] 手动测试时先核实加载的两个 Kext 与插件身份，再核实类型 5/6/8、事件退休与回收。
[ ] 核对内屏 2880×1920、标称 120 Hz、10-bit、VBlank、AGDC、跨进程 Tile4。
[ ] 60 Hz 为推导候选。Tile4 保持 10-bit 切 VTOTAL，BGRA8 回线性 GOP。核对回滚和 AUX 渐变读回。
    120 与 60 Hz RGB10 接受新 Tile4 提交。Gamma 仅在 Blank 暂存，实际应用依赖面板恢复。
[ ] 核对 EDO142 EDID、XePanelStep7D55V1 链路所有者、PSR2 退出、暗屏恢复 LUT/CTM、
    新帧锁存与背光顺序。AUX、CR/EQ 和 50 轮睡醒仅仿真。现役服务的 Metal/握手结果不能签收新驱动。
[ ] 同一轮 sleep_d3hot_count、wake_d0_count、wake_count 和 wake_first_frames 各增一。
    检查 pm_error=0、flip_pending=0、DPT 引用归零和首个 VBlank 真锁存。PC3–PC10 单独测量。
[ ] 记录故障计数、真实锁存和唤醒恢复。黑屏、超时、故障增加或回滚失败即停止测试。
LIST
(
    cd "$tmp"
    find . -type f ! -name SHA256SUMS -print | LC_ALL=C sort | while read -r f; do
        shasum -a 256 "$f"
    done > SHA256SUMS
    shasum -a 256 -c SHA256SUMS
)
# Keep an earlier package intact. Never follow a destination symlink.
python3 - "$tmp" "$out" <<'PY'
import os, sys, tempfile
src, dst = sys.argv[1:]
if os.path.lexists(dst):
    if (os.path.islink(dst) or not os.path.isdir(dst) or os.stat(dst).st_uid != os.getuid()
            or not os.path.isfile(dst + "/SHA256SUMS") or os.path.ismount(dst)):
        sys.exit("Refusing to replace unrelated destination")
    backup = tempfile.mkdtemp(prefix="native-kext-usb-stage.previous.", dir="/tmp")
    os.rename(dst, backup + "/package")
    print("Previous package retained in", backup)
os.rename(src, dst)
PY
trap - EXIT
echo "Offline checks passed: $out"
cat "$out/REVIEW.txt"
