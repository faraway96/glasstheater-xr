package org.glasstheater.monado;

import android.app.Activity;
import android.content.ClipData;
import android.content.ComponentName;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;

/**
 * 从 runtime 内启动第三方 OpenXR 应用,并授予其可见性(URI grant)。
 *
 * 改编自 PhoneXR GameLauncher(同目录素材,docs/10 §2.4 第 2 层机制):Android 11+ 的
 * package visibility 会把 runtime 对商店应用藏起来,应用内置的 Khronos loader 因此查不到
 * broker;从本 Activity 启动并授予 VisibilityProvider 的 content URI 读权限后,
 * Android 让"被 grant 过 URI 的包"对它可见,broker/so/service 随之全部可见。
 *
 * P1a 裁剪:去掉 PhoneXR 的 VrApi(gearvr-shim)中转分支——那是把老 VrApi 游戏先转到
 * 伪 com.oculus.systemdriver 驱动的路径,GlassTheater P1 不含 VrApi shim
 * (docs/10 §2.5 将 gearvr-shim 评为 B/远期)。协议保持:extra "component" = "包名/类名"。
 */
public final class GameLauncher extends Activity {
    public static final String EXTRA_COMPONENT = "component";

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        String name = getIntent().getStringExtra(EXTRA_COMPONENT);
        ComponentName component = name == null ? null : ComponentName.unflattenFromString(name);
        if (component != null) {
            Uri uri = Uri.parse("content://" + VisibilityProvider.AUTHORITY + "/" + component.getPackageName());
            Intent game = new Intent(Intent.ACTION_MAIN)
                .setComponent(component)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION);
            game.setClipData(ClipData.newRawUri("GlassTheater", uri));
            try {
                startActivity(game);
            } catch (RuntimeException ignored) {
                // 目标未安装或不可启动:静默返回,由调用方(壳 app launcher 页)提示。
            }
        }
        finish();
    }
}
