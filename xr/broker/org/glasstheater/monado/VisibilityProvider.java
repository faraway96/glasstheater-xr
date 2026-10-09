package org.glasstheater.monado;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.net.Uri;

/**
 * 空 provider,其 URI 被 {@link GameLauncher} grant 给第三方应用;
 * 应用持有 grant 即对本 runtime 可见(docs/10 §2.4 机制)。不导出,必须显式 grant 才能用。
 *
 * 改编自 PhoneXR VisibilityProvider;authority 相应 glasstheater 化。
 */
public final class VisibilityProvider extends ContentProvider {
    public static final String AUTHORITY = "org.glasstheater.monado.visibility";

    @Override public boolean onCreate() { return true; }
    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] arguments, String order) { return null; }
    @Override public String getType(Uri uri) { return null; }
    @Override public Uri insert(Uri uri, ContentValues values) { return null; }
    @Override public int delete(Uri uri, String selection, String[] arguments) { return 0; }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] arguments) { return 0; }
}
