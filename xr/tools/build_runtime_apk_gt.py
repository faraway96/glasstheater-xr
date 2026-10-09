#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
GlassTheater Runtime APK 换皮/broker 注入脚本(P1a,任务 EXP-08 产出)。

改编自 PhoneXR 的 apk_work/monado_study/phonexr/openxr-runtime/build_runtime_apk.py
(docs/10 §2.5 评级 A:RuntimeBroker+GameLauncher+VisibilityProvider 注入方案直接搬)。
流程与原版一致:
    apktool d -s -f  →  rebrand  →  add_broker(javac→d8→classesN.dex+manifest)  →
    slim(去 x86,llvm-strip)  →  apktool b  →  zipalign -P 16  →  apksigner sign

与 PhoneXR 版的差异(GlassTheater 适配):
  * 名称:PhoneXR Runtime → GlassTheater Runtime;broker Java 包:org.freedesktop.monado.phonexr
    → org.glasstheater.monado(源码在本仓库 xr/broker/,已 glasstheater 化);
    Khronos authority(org.khronos.openxr.system_runtime_broker)协议不变。
  * 幂等:若 APK 已按 xr/patch/monado-glasstheater-p1a.patch 在构建期烤入 broker
    (dex 里已含 org.glasstheater.monado.RuntimeBroker、manifest 已含 authority),
    则跳过对应注入步骤,只做换皮/瘦身/签名 —— CI patch 路线与本品互不冲突。
  * GameLauncher 的 VrApi(gearvr-shim)中转分支已从源码裁掉(P1 不含 VrApi shim)。
  * 签名密钥:默认自动生成本地 debug keystore(xr/tools/glasstheater-debug.keystore,
    storepass/alias 见下),可用 --ks/--ks-pass/--ks-alias 换正式密钥。

何时用本品 vs 走 CI patch(推荐默认):
  * CI workflow(xr/workflows/glasstheater-runtime-build.yml)构建时即烤入 broker,
    出包即可用 —— 首选。
  * 本品用于:①对"未打 patch 的上游/历史 monado APK"做事后注入;②不重跑 gradle 的
    快速换皮(改名/图标/签名);③验证注入链本身。
  * 依赖:python3、java(17)、apktool、d8、zipalign、apksigner、keytool、unzip;
    本机(DSH/Termux 前缀)已有 java/d8/zipalign/apksigner/keytool(2026-10-09 实测),
    apktool 获取方案见文件末尾「apktool 获取」注。

用法:
    python3 xr/tools/build_runtime_apk_gt.py --apk monado-openxr-android.apk [-o out.apk]
    python3 xr/tools/build_runtime_apk_gt.py --apk in.apk --no-broker   # 只换皮+签名
"""

import argparse
import glob
import os
import re
import shutil
import subprocess
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))  # 项目根
BROKER_SRC = os.path.join(REPO, "xr", "broker")
DEFAULT_KEYSTORE = os.path.join(REPO, "xr", "tools", "glasstheater-debug.keystore")

NAME = "GlassTheater Runtime"
VERSION_CODE = 1
VERSION_NAME = "0.1.0"
MIN_API = 26  # monado openxr_android sharedMinSdk(build.gradle 第 84 行)
BROKER_PKG = "org.glasstheater.monado"


# ---------------------------------------------------------------- 工具定位

def sdk_build_tool(name):
    """优先 $ANDROID_HOME 的 build-tools(与 PhoneXR build_tool() 同思路),退回 PATH。"""
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    if sdk and os.path.isdir(os.path.join(sdk, "build-tools")):
        for version in sorted(os.listdir(os.path.join(sdk, "build-tools")), reverse=True):
            path = os.path.join(sdk, "build-tools", version, name)
            if os.path.exists(path):
                return path
    found = shutil.which(name)
    if found:
        return found
    raise SystemExit(f"[!] 找不到 {name}:设 ANDROID_HOME 或确认它在 PATH(本机实测有 d8/zipalign/apksigner)")


def strip_tool():
    """llvm-strip:NDK 自带;本机无 NDK 时跳过 strip(仅影响体积)。"""
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    candidates = []
    if sdk:
        candidates += glob.glob(os.path.join(sdk, "ndk", "*", "toolchains", "llvm", "prebuilt", "*", "bin", "llvm-strip"))
    candidates += [shutil.which("llvm-strip") or ""]
    return candidates[-1] if candidates and candidates[-1] else None


def need_apktool():
    found = shutil.which("apktool")
    if not found:
        raise SystemExit(
            "[!] 找不到 apktool。获取方案:\n"
            "    Termux/DSH 前缀: pkg install apktool(官方 termux-main 源带 aarch64 适配的 aapt;\n"
            "        上游 jar 内嵌 x86_64 aapt,手机上直接跑 rebuild 会失败,务必用 Termux 包)\n"
            "    桌面 CI: https://github.com/iBotPeaches/Apktool/releases 下载 jar + wrapper 脚本\n"
            "    [替代路线] 不用本品:broker 已在 xr/patch/monado-glasstheater-p1a.patch 中烤入构建,\n"
            "        走 xr/workflows/glasstheater-runtime-build.yml 即可,无需 apktool。")
    return found


# ---------------------------------------------------------------- 换皮

def rebrand(folder):
    """应用名/图标/versionInfo(对应 PhoneXR rebrand())。图标沿用原包,后续替换。"""
    manifest = os.path.join(folder, "AndroidManifest.xml")
    text = open(manifest, encoding="utf-8").read()
    text = re.sub(r'android:label="[^"]*"', f'android:label="{NAME}"', text, count=1)
    open(manifest, "w", encoding="utf-8").write(text)

    strings = os.path.join(folder, "res", "values", "strings.xml")
    if os.path.exists(strings):
        text = open(strings, encoding="utf-8").read()
        text = re.sub(r'(<string name="app_name">)[^<]*(</string>)', rf"\g<1>{NAME}\g<2>", text)
        text = re.sub(r'(<string name="service_name">)[^<]*(</string>)', r"\g<1>GlassTheater OpenXR\g<2>", text)
        open(strings, "w", encoding="utf-8").write(text)

    yml = os.path.join(folder, "apktool.yml")
    text = open(yml, encoding="utf-8").read()
    if "versionInfo:" in text:
        text = re.sub(r"versionInfo:\n(?:  .*\n)*", f"versionInfo:\n  versionCode: {VERSION_CODE}\n  versionName: {VERSION_NAME}\n", text, count=1)
    open(yml, "w", encoding="utf-8").write(text)


# ---------------------------------------------------------------- broker 注入

def dex_already_has_broker(folder):
    """decoded 根下 classes*.dex 二进制含 broker 类描述符即视为已烤入(patch 路线)。
    dex 字符串表存 JVM 斜杠描述符(如 Lorg/glasstheater/monado/RuntimeBroker;)。"""
    needle = b"L" + BROKER_PKG.replace(".", "/").encode() + b"/RuntimeBroker;"
    for dex in glob.glob(os.path.join(folder, "classes*.dex")):
        with open(dex, "rb") as f:
            if needle in f.read():
                return True
    return False


def broker_dex(work):
    """javac → d8(与 PhoneXR add_broker() 同链;JDK17 + android.jar)。"""
    android_jar = None
    for root in (os.environ.get("ANDROID_HOME"), os.path.expanduser("~/android_jar")):
        if root:
            hits = sorted(glob.glob(os.path.join(root, "platforms", "android-*", "android.jar")))
            hits += sorted(glob.glob(os.path.join(root, "android-*.jar")))
            if hits:
                android_jar = hits[-1]
                break
    if not android_jar:
        raise SystemExit("[!] 找不到 android.jar(设 ANDROID_HOME 或放 ~/android_jar/android-34.jar)")
    classes = os.path.join(work, "classes")
    os.makedirs(classes)
    sources = glob.glob(os.path.join(BROKER_SRC, "**", "*.java"), recursive=True)
    subprocess.run(["javac", "-source", "11", "-target", "11", "-cp", android_jar, "-d", classes, *sources],
                   check=True)
    out = os.path.join(work, "dex")
    os.makedirs(out)
    subprocess.run([sdk_build_tool("d8"), "--release", "--lib", android_jar, "--min-api", str(MIN_API),
                    "--output", out, *glob.glob(os.path.join(classes, "**", "*.class"), recursive=True)], check=True)
    return os.path.join(out, "classes.dex")


def add_broker(folder, work, force=False):
    if not force and dex_already_has_broker(folder):
        print("[i] 检测到 broker 已烤入(patch 路线),跳过 dex 注入,仅校验 manifest")
    else:
        dex = broker_dex(work)
        index = 2
        while os.path.exists(os.path.join(folder, f"classes{index}.dex")):
            index += 1
        shutil.copy(dex, os.path.join(folder, f"classes{index}.dex"))
        print(f"[+] 已注入 classes{index}.dex({BROKER_PKG} 三件套)")

    manifest = os.path.join(folder, "AndroidManifest.xml")
    text = open(manifest, encoding="utf-8").read()
    if "system_runtime_broker" not in text:
        provider = (f'<provider android:name="{BROKER_PKG}.RuntimeBroker" '
                    'android:authorities="org.khronos.openxr.system_runtime_broker" android:exported="true"/>')
        text = text.replace("</application>", provider + "</application>", 1)
    if "GameLauncher" not in text:
        launcher = (f'<activity android:name="{BROKER_PKG}.GameLauncher" android:exported="true" '
                    'android:excludeFromRecents="true" android:noHistory="true" '
                    'android:theme="@android:style/Theme.Translucent.NoTitleBar"/>'
                    f'<provider android:name="{BROKER_PKG}.VisibilityProvider" '
                    f'android:authorities="{BROKER_PKG}.visibility" android:exported="false" '
                    'android:grantUriPermissions="true"/>')
        text = text.replace("</application>", launcher + "</application>", 1)
    # 双 ABI 落地 + 解压 so(multiArch 让 32 位游戏也能加载 32 位 runtime)
    text = re.sub(r'android:extractNativeLibs="false"', 'android:extractNativeLibs="true"', text)
    if "android:multiArch" not in text:
        text = text.replace("<application", '<application android:multiArch="true"', 1)
    if "android:extractNativeLibs" not in text:
        text = text.replace("<application", '<application android:extractNativeLibs="true"', 1)
    if "QUERY_ALL_PACKAGES" not in text:
        text = text.replace("<application",
                            '<uses-permission android:name="android.permission.QUERY_ALL_PACKAGES"/><application', 1)
    open(manifest, "w", encoding="utf-8").write(text)
    print("[+] manifest:broker provider/GameLauncher/VisibilityProvider/multiArch/QUERY_ALL_PACKAGES 就绪")


# ---------------------------------------------------------------- 瘦身/签名

def slim(folder):
    lib = os.path.join(folder, "lib")
    for abi in ("x86", "x86_64", "mips", "armeabi"):
        shutil.rmtree(os.path.join(lib, abi), ignore_errors=True)  # armeabi(armv5)同理不需要
    strip = strip_tool()
    if not strip:
        print("[i] 无 llvm-strip,跳过 strip(体积略大,不影响功能)")
        return
    for so in glob.glob(os.path.join(lib, "*", "*.so")):
        subprocess.run([strip, "--strip-unneeded", so], check=True)


def ensure_keystore(path):
    if os.path.exists(path):
        return path
    os.makedirs(os.path.dirname(path), exist_ok=True)
    subprocess.run(["keytool", "-genkeypair", "-keystore", path, "-alias", "glasstheater",
                    "-keyalg", "RSA", "-keysize", "2048", "-validity", "10000",
                    "-storepass", "glasstheater", "-keypass", "glasstheater",
                    "-dname", "CN=GlassTheater Debug,O=GlassTheater,C=CN"], check=True)
    print(f"[+] 已生成 debug keystore:{path}(storepass=glasstheater alias=glasstheater)")
    return path


# ---------------------------------------------------------------- 主流程

def main():
    parser = argparse.ArgumentParser(description="GlassTheater Runtime APK 换皮/broker 注入")
    parser.add_argument("--apk", required=True, help="输入 monado openxr_android APK")
    parser.add_argument("-o", "--output", default="glasstheater-runtime.apk")
    parser.add_argument("--no-broker", action="store_true", help="跳过 broker 注入(仅换皮+瘦身+签名)")
    parser.add_argument("--force-broker", action="store_true", help="忽略已烤入检测,强制再注入一份 dex")
    parser.add_argument("--ks", default=DEFAULT_KEYSTORE)
    parser.add_argument("--ks-pass", default="pass:glasstheater")
    parser.add_argument("--ks-alias", default="glasstheater")
    args = parser.parse_args()

    apktool = need_apktool()
    with tempfile.TemporaryDirectory() as work:
        decoded = os.path.join(work, "decoded")
        subprocess.run([apktool, "d", "-q", "-s", "-f", args.apk, "-o", decoded], check=True)
        rebrand(decoded)
        if not args.no_broker:
            add_broker(decoded, work, force=args.force_broker)
        slim(decoded)
        unsigned = os.path.join(work, "unsigned.apk")
        subprocess.run([apktool, "b", "-q", decoded, "-o", unsigned], check=True)
        aligned = os.path.join(work, "aligned.apk")
        # -P 16:16KB 页对齐(Android 15+ 对 targetSdk 35 的要求;PhoneXR 同款)
        subprocess.run([sdk_build_tool("zipalign"), "-P", "16", "-f", "4", unsigned, aligned], check=True)
        keystore = ensure_keystore(args.ks)
        os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
        subprocess.run([sdk_build_tool("apksigner"), "sign", "--ks", keystore, "--ks-pass", args.ks_pass,
                        "--ks-key-alias", args.ks_alias, "--key-pass", args.ks_pass,
                        "--out", args.output, aligned], check=True)
        subprocess.run([sdk_build_tool("apksigner"), "verify", args.output], check=True)
    print(f"[✔] 完成:{args.output}({os.path.getsize(args.output) >> 20} MB)")


if __name__ == "__main__":
    main()
