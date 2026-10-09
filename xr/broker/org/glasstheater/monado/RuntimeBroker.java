package org.glasstheater.monado;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.pm.ApplicationInfo;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;

import java.io.File;
import java.util.List;

/**
 * GlassTheater Runtime — Khronos OpenXR 系统级 runtime broker。
 *
 * 改编自 PhoneXR:apk_work/monado_study/phonexr/openxr-runtime/broker/org/freedesktop/monado/phonexr/RuntimeBroker.java
 * (docs/10 §2.4 实证的三层发现机制第 1 层)。协议不变:
 *   查询路径 openxr/{major}/abi/{abi}/runtimes/active/0      → 返回激活 runtime
 *   查询路径 openxr/{major}/abi/{abi}/runtimes/{pkg}/functions → 返回空表(无按名调用函数)
 * authority 必须保持 org.khronos.openxr.system_runtime_broker(Khronos loader 硬编码)。
 * 只有 Java 包名从 phonexr 改为 glasstheater;回包里的包名/库路径取自本应用自身。
 */
public final class RuntimeBroker extends ContentProvider {
    private static final String LIBRARY = "libopenxr_monado.so";

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] arguments, String order) {
        List<String> path = uri.getPathSegments();
        if (path.size() < 6 || !"openxr".equals(path.get(0)) || !"runtimes".equals(path.get(4))) return null;
        String abi = path.get(3);
        if (path.size() >= 7 && "functions".equals(path.get(6))) {
            return new MatrixCursor(new String[]{"function_name", "symbol_name"});
        }
        if (!"active".equals(path.get(5))) return null;
        String libraries = libraryDir(abi);
        MatrixCursor cursor = new MatrixCursor(new String[]{"package_name", "native_lib_dir", "so_filename", "has_functions"});
        if (libraries != null) cursor.addRow(new Object[]{getContext().getPackageName(), libraries, LIBRARY, 0});
        return cursor;
    }

    /** 本 runtime 在调用方 ABI 下的 native 库目录(32 位游戏需要 32 位库)。 */
    private String libraryDir(String abi) {
        ApplicationInfo info = getContext().getApplicationInfo();
        File primary = new File(info.nativeLibraryDir);
        // Khronos loader 对 32 位 ARM 的叫法因版本而异:"armeabi-v7a" 或 "armeabi-v7l"。
        String folder = abi.startsWith("arm64") ? "arm64" : abi.startsWith("armeabi") ? "arm" : null;
        if (folder == null) return null;
        if (folder.equals(primary.getName()) && new File(primary, LIBRARY).exists()) return primary.getPath();
        File other = new File(primary.getParentFile(), folder);
        return new File(other, LIBRARY).exists() ? other.getPath() : null;
    }

    @Override
    public String getType(Uri uri) {
        return null;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        return null;
    }

    @Override
    public int delete(Uri uri, String selection, String[] arguments) {
        return 0;
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] arguments) {
        return 0;
    }
}
