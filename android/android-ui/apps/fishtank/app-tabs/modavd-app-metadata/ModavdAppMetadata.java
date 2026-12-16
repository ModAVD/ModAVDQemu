// Copyright 2026 wess09
// SPDX-License-Identifier: Apache-2.0
package com.modavd.tabs;

import android.app.LocaleManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageItemInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import android.os.Build;
import android.os.LocaleList;
import android.os.Looper;
import android.os.UserHandle;
import android.util.Base64;

import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.List;

// A single short-lived app_process invocation over the emulator's existing ADB
// shell. Prime only launcher-visible apps for this user and look up other
// packages on demand. No app is installed, launched or loaded as code.
public final class ModavdAppMetadata {
    private static final int SIZE = 48;

    @SuppressWarnings("deprecation")
    private static Context shellContext(int user) throws Exception {
        if (Looper.getMainLooper() == null) Looper.prepareMainLooper();
        Class<?> type = Class.forName("android.app.ActivityThread");
        Object thread = type.getMethod("systemMain").invoke(null);
        Context system = (Context) type.getMethod("getSystemContext").invoke(thread);
        if (user == 0) {
            try {
                return system.createPackageContext("com.android.shell", 0);
            } catch (Exception ignored) {
                return system;
            }
        }
        UserHandle handle = (UserHandle) UserHandle.class.getMethod("of", int.class)
                .invoke(null, user);
        return (Context) Context.class.getMethod("createPackageContextAsUser",
                String.class, int.class, UserHandle.class)
                .invoke(system, "com.android.shell", 0, handle);
    }

    private static LocaleList locales(Context context, String fallback) {
        if (Build.VERSION.SDK_INT >= 33) {
            try {
                LocaleList current = context.getSystemService(LocaleManager.class)
                        .getSystemLocales();
                if (!current.isEmpty()) return current;
            } catch (Exception ignored) { }
        }
        if (!fallback.isEmpty() && !"null".equals(fallback)) {
            LocaleList list = LocaleList.forLanguageTags(fallback.replace('_', '-'));
            if (!list.isEmpty()) return list;
        }
        return LocaleList.getDefault();
    }

    private static String label(PackageItemInfo item, Resources resources) {
        if (item == null) return "";
        if (item.nonLocalizedLabel != null) return item.nonLocalizedLabel.toString().trim();
        if (item.labelRes != 0 && resources != null) {
            try {
                return resources.getText(item.labelRes).toString().trim();
            } catch (RuntimeException ignored) { }
        }
        return "";
    }

    private static String icon(ActivityInfo launcher, ApplicationInfo info,
                               PackageManager pm, Resources resources) {
        Drawable drawable = null;
        int id = launcher != null && launcher.icon != 0 ? launcher.icon : info.icon;
        if (resources != null && id != 0) {
            try {
                drawable = resources.getDrawable(id, null);
            } catch (RuntimeException ignored) { }
        }
        if (drawable == null && launcher != null) {
            try {
                drawable = launcher.loadIcon(pm);
            } catch (RuntimeException ignored) { }
        }
        if (drawable == null) drawable = info.loadIcon(pm);
        if (drawable == null) return "";
        // Draw adaptive, vector, layered and legacy drawable icons on Android;
        // fixed-size RGBA avoids passing untrusted image decoders to the host.
        Bitmap bitmap = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
        drawable.setBounds(0, 0, SIZE, SIZE);
        drawable.draw(new Canvas(bitmap));
        int[] pixels = new int[SIZE * SIZE];
        bitmap.getPixels(pixels, 0, SIZE, 0, 0, SIZE, SIZE);
        bitmap.recycle();
        byte[] rgba = new byte[pixels.length * 4];
        int out = 0;
        for (int color : pixels) {
            rgba[out++] = (byte) (color >>> 16);
            rgba[out++] = (byte) (color >>> 8);
            rgba[out++] = (byte) color;
            rgba[out++] = (byte) (color >>> 24);
        }
        return Base64.encodeToString(rgba, Base64.NO_WRAP);
    }

    @SuppressWarnings("deprecation")
    private static void emit(Context context, Configuration config, String pkg) throws Exception {
        PackageManager pm = context.getPackageManager();
        ApplicationInfo info = pm.getApplicationInfo(pkg, 0);
        ActivityInfo launcher = null;
        try {
            Intent intent = new Intent(Intent.ACTION_MAIN)
                    .addCategory(Intent.CATEGORY_LAUNCHER).setPackage(pkg);
            List<ResolveInfo> matches = pm.queryIntentActivities(intent, 0);
            if (!matches.isEmpty()) launcher = matches.get(0).activityInfo;
        } catch (RuntimeException ignored) { }
        Resources resources = null;
        try {
            resources = context.createPackageContext(pkg, 0)
                    .createConfigurationContext(config).getResources();
        } catch (Exception ignored) { }
        String name = label(launcher, resources);
        if (name.isEmpty()) name = label(info, resources);
        if (name.isEmpty()) {
            try {
                CharSequence fallback = launcher == null ? info.loadLabel(pm) : launcher.loadLabel(pm);
                if (fallback != null) name = fallback.toString().trim();
            } catch (RuntimeException ignored) { }
        }
        if (name.length() > 256) name = name.substring(0, 256);
        String pixels = "";
        try {
            pixels = icon(launcher, info, pm, resources);
        } catch (RuntimeException ignored) { }
        String text = Base64.encodeToString(name.getBytes(StandardCharsets.UTF_8), Base64.NO_WRAP);
        System.out.println(pkg + "\t" + text + "\t" + pixels);
    }

    // Launcher activity declarations and package resources are available
    // before an app has drawn its first frame (or even started its process).
    @SuppressWarnings("deprecation")
    private static void prime(Context context, Configuration config) {
        Intent intent = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER);
        HashSet<String> seen = new HashSet<>();
        for (ResolveInfo match : context.getPackageManager().queryIntentActivities(intent, 0)) {
            if (match.activityInfo == null || !match.activityInfo.exported) continue;
            String pkg = match.activityInfo.packageName;
            if (pkg == null || !seen.add(pkg)) continue;
            try {
                emit(context, config, pkg);
            } catch (Exception ignored) { }
            if (seen.size() == 48) break;
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length < 3 || args.length > 18) throw new IllegalArgumentException();
        Context context = shellContext(Integer.parseInt(args[0]));
        Configuration config = new Configuration();
        config.setLocales(locales(context, args[1]));
        System.out.println("MODAVD_APP_METADATA_1");
        if (args.length == 3 && "--launcher".equals(args[2])) {
            prime(context, config);
        } else {
            for (int i = 2; i < args.length; ++i) {
                try {
                    emit(context, config, args[i]);
                } catch (Exception ignored) {
                    // An uninstall or broken APK must not hide its siblings.
                }
            }
        }
        System.out.println("MODAVD_APP_METADATA_END");
        System.out.flush();
    }
}
