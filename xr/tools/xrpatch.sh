#!/system/bin/sh
# GlassTheater XR patch 工具(替代旧的 git archive + tar -x 重建树流程)
#
# 旧流程每次要几分钟(Monado 树 29M, 还要 git init 重建索引);
# 现在一棵树三个 commit, 最慢操作 0.3 秒。
#
#   分支/commit 拓扑:
#     baseline-clean = upstream a6d31c6 (干净树)
#     allinone       = baseline-clean + 整合 patch(27 文件)
#     full-work      = allinone + P10b(遥控器驱动, 4 文件)
#
# 用法:
#   ./xrpatch.sh gen-p10    生成 P10b patch
#   ./xrpatch.sh gen-all    生成 all-in-one patch
#   ./xrpatch.sh clean      工作区回到干净树
#   ./xrpatch.sh check      用三个 commit 校验 P10b 分层正确
set -e

MONADO=/storage/emulated/0/Aicode/Vrglass_re/monado_study/monado
CI=/storage/emulated/0/Aicode/glasstheater-xr-ci
OUT=/storage/emulated/0/Aicode/.gen
P10_FILES="src/xrt/drivers/CMakeLists.txt src/xrt/drivers/android/android_prober.c src/xrt/drivers/android/cv10_ctrl.c src/xrt/drivers/android/cv10_ctrl.h"

case "$1" in
  gen-p10)
    cd "$MONADO"
    git diff allinone full-work -- $P10_FILES > "$OUT/p10.patch"
    wc -l "$OUT/p10.patch"
    grep -c "^diff --git" "$OUT/p10.patch" | xargs echo "文件数:"
    ;;
  gen-all)
    cd "$MONADO"
    git diff baseline-clean allinone > "$OUT/allinone.patch"
    wc -l "$OUT/allinone.patch"
    ;;
  clean)
    cd "$MONADO"
    git checkout baseline-clean -- .
    git checkout baseline-clean 2>/dev/null || true
    echo "工作区 = 干净树"
    ;;
  check)
    cd "$MONADO"
    # 关键: P10b 必须恰好是 allinone 与 full-work 的差集, 且只含 4 个文件
    n=$(git diff allinone full-work --name-only | wc -l)
    [ "$n" -eq 4 ] || { echo "FAIL: P10b 应含 4 文件, 实际 $n"; exit 1; }
    # 断言: 不能残留 generic_controller 路径
    grep -q "XRT_INPUT_GENERIC_" src/xrt/drivers/android/cv10_ctrl.c && \
      { echo "FAIL: 仍用 XRT_INPUT_GENERIC_"; exit 1; } || true
    grep -q "d->base.name = XRT_DEVICE_VIVE_WAND;" src/xrt/drivers/android/cv10_ctrl.c \
      || { echo "FAIL: 未挂 VIVE_WAND"; exit 1; }
    echo "✔ 分层正确"
    ;;
  *)
    echo "用法: $0 {gen-p10|gen-all|clean|check}"
    exit 1
    ;;
esac
