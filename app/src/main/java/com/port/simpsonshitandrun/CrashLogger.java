package com.port.simpsonshitandrun;

import android.content.ContentValues;
import android.content.Context;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.provider.MediaStore;
import java.io.File;
import java.io.FileOutputStream;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

public final class CrashLogger {
    private static boolean installed = false;

    public static void install(final Context ctx) {
        if (installed) return;
        installed = true;
        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, throwable) -> {
            writeCrash(ctx, "JAVA_CRASH", thread.getName(), throwable);
            if (prev != null) {
                prev.uncaughtException(thread, throwable);
            }
        });
    }

    public static void logLine(Context ctx, String tag, String msg) {
        try {
            File dir = new File(ctx.getFilesDir(), "logs");
            if (!dir.exists()) dir.mkdirs();
            String ts = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(new Date());
            String line = "[" + ts + "] [" + tag + "] " + msg + "\n";
            try (FileOutputStream fos = new FileOutputStream(new File(dir, "runtime.log"), true)) {
                fos.write(line.getBytes(StandardCharsets.UTF_8));
            }
        } catch (Throwable ignored) {}
    }

    public static void exportNativeCrashIfExists(Context ctx) {
        try {
            File f = new File(new File(ctx.getFilesDir(), "logs"), "native_crash.txt");
            if (!f.exists() || f.length() == 0) return;
            byte[] buf = new byte[(int) Math.min(f.length(), 16384)];
            int n;
            try (java.io.FileInputStream fis = new java.io.FileInputStream(f)) {
                n = fis.read(buf);
            }
            if (n > 0) {
                String text = new String(buf, 0, n, StandardCharsets.UTF_8);
                mirrorToDownloads(ctx, "native_crash", text);
                f.delete();
            }
        } catch (Throwable ignored) {}
    }

    private static void writeCrash(Context ctx, String kind, String threadName, Throwable t) {
        StringWriter sw = new StringWriter();
        t.printStackTrace(new PrintWriter(sw));
        String ts = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
        String report = "=== " + kind + " (" + ts + ") ===\n"
                + "Package: " + ctx.getPackageName() + "\n"
                + "Thread: " + threadName + "\n"
                + "Device: " + Build.MANUFACTURER + " " + Build.MODEL + " (API " + Build.VERSION.SDK_INT + ")\n\n"
                + sw.toString();
        try {
            File dir = new File(ctx.getFilesDir(), "logs");
            if (!dir.exists()) dir.mkdirs();
            try (FileOutputStream fos = new FileOutputStream(new File(dir, "crash_latest.txt"))) {
                fos.write(report.getBytes(StandardCharsets.UTF_8));
            }
        } catch (Throwable ignored) {}
        mirrorToDownloads(ctx, "java_crash", report);
    }

    private static void mirrorToDownloads(Context ctx, String prefix, String content) {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                String ts = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
                ContentValues values = new ContentValues();
                values.put(MediaStore.Downloads.DISPLAY_NAME, "shar_ps2_" + prefix + "_" + ts + ".txt");
                values.put(MediaStore.Downloads.MIME_TYPE, "text/plain");
                values.put(MediaStore.Downloads.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/PS2PortLogs");
                Uri uri = ctx.getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values);
                if (uri != null) {
                    try (OutputStream os = ctx.getContentResolver().openOutputStream(uri)) {
                        if (os != null) os.write(content.getBytes(StandardCharsets.UTF_8));
                    }
                }
            }
        } catch (Throwable ignored) {}
    }
}
