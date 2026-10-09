# P1a·OpenXR hello-world(手机屏,不碰眼镜)——方案裁决与骨架

## 裁决

**主方案:自写最小骨架(本目录 `app/src/hello_gt.c`,NativeActivity + GLES,约 500 行 C,零 Java);
交叉验证工具:Khronos 官方 hello_xr(OpenXR-SDK-Source,锁 release-1.1.46)——CI 实验性 job
可顺带产出其 APK,作 P1b 的"第三方应用替身"。**

### 为什么主方案不用 hello_xr 改造

| 考量 | hello_xr 改造 | 自写骨架(选定) |
| --- | --- | --- |
| 工程形态 | C++ 多文件 + 自带 Android gradle 工程,构建链是第二套体系 | 单 C 文件 + aapt/apksigner 打包,与壳 App 的免 gradle 管线同构 |
| P1a 验收面 | 大而全(多后端/Vulkan+GLES/hand tracking/调试 UI),超出"传感器驱动 cube"验收 | 只实现 P1 验收所需最小闭环:loader→broker→runtime→GLES swapchain→display 0 |
| 风险 | 其 Android gradle task 未经本组 CI 实跑确认(EXP-08 已在 workflow 里标 continue-on-error) | 代码全在自己手里;首跑问题都可断点定位 |
| 复用价值 | 高(P5 第三方应用兼容性测试替身) | P2 cv10_hmd 接入时就是现成测试客户端 |

hello_xr 的价值定位:它**自带 Khronos loader**,经 `org.khronos.openxr.system_runtime_broker`
发现 runtime(docs/10 §2.4 发现链第 1 层),等于"零改动第三方 OpenXR 应用"的最严格替身——
P1b/P5 用它验证 broker 兼容性,而不是当 P1 demo 本体。

### 显示目标=手机屏(display 0)的实现路径

无需任何 patch:
1. 客户端 APK 是普通 2D 应用,Activity 落在 display 0(手机屏);
2. 客户端把渲染提交给 runtime(Monado);out-of-process 合成器的输出窗口由上游
   `comp_window_android.c` 硬编码 `display_id=0`(素材
   `apk_work/monado_study/monado_upstream/comp_window_android.c` 第 95 行,docs/10 §2.3 实证),
   经 `android_custom_surface.cpp` 以 `TYPE_APPLICATION_OVERLAY` 悬浮窗加到 display 0——
   **正好是"手机屏预览"形态,P1b 装 `SYSTEM_ALERT_WINDOW` 授权后应能看到合成画面悬浮在手机上**;
3. 眼镜(CV10)整条通路 P1 不插、不碰。

### 头动来源(P1 验收:手机自带传感器)

不写任何传感器代码——Monado 上游 `android_sensors.c` 的 `android_device` 已用
`ASensorManager` 订阅 accel+gyro 并做 3DoF 融合(docs/10 §2.2 实证)。客户端
`xrLocateViews` 拿到的姿态即手机传感器融合结果。inProcess flavor 调试时同理。

## 文件

- `app/src/hello_gt.c` —— 最小 OpenXR 客户端骨架(NativeActivity,零 Java,
  android:hasCode="false")
- `app/src/main/AndroidManifest.xml`
- `build_hello_apk.sh` —— 免 gradle 打包脚本(桌面机手动构建用;同流程已固化进 CI)
- `../tools/glasstheater-debug.keystore` —— debug 签名钥(提交入库,跨 run 签名稳定)

## 构建与运行(P1b)

**首选:CI 构建**(EXP-08 续作起为正式客户端):CI workflow 的 `hello-gt` job 自动
完成 cmake 交叉编 Khronos loader(release-1.1.46)→ NDK clang 编 hello_gt.c →
aapt 打包 → zipalign -P 16 → apksigner(debug 签名),artifact 名 **`hello-gt-debug`**。

```bash
# 桌面手动等价流程(需 Android SDK + NDK r27):
ANDROID_HOME=/path/to/sdk ANDROID_NDK_HOME=/path/to/ndk bash build_hello_apk.sh
adb install -r hello-gt-debug.apk          # P1b 执行
adb shell am start -n org.glasstheater.hello/android.app.NativeActivity
```

前置:GlassTheater Runtime(outOfProcess debug 包)已安装;系统设置里给 runtime 开
"显示在其他应用上层"(SYSTEM_ALERT_WINDOW),否则合成器悬浮窗被静默拒绝(docs/10 §2.3
权限代价,待真机确认)。

## 骨架里的诚实标注

`hello_gt.c` 按锁定 commit 的 vendored 头
(`apk_work/monado_study/monado/src/external/openxr_includes/openxr/`,OpenXR 1.1.58)
编写。**验证状态(诚实标注):未做编译级验证**——本机 Termux 无 clang,且 apt 源在本
环境存在 https 方法挂起问题(EXP-08 实测记录),首跑 CI/桌面机时先 `clang
-fsyntax-only` 一遍再打包;结构类型名/枚举均已对照 vendored 头逐一核实(XrLoaderInitInfoAndroidKHR
L451、XrGraphicsBindingOpenGLESAndroidKHR L184、xrCreateSwapchainAndroidSurfaceKHR L54 等)。
帧循环、EGL surfaceless 回退、swapchain 格式协商等处的 TODO 用 `/* P1b */` 标出。
