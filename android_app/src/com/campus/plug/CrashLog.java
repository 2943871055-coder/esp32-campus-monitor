package com.campus.plug;

import android.app.Activity;
import android.content.Context;

import java.io.File;
import java.io.FileOutputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;

/** 把最后一次崩溃栈写进应用私有目录，方便在“设置 → 诊断”里查看。 */
public class CrashLog {

    private static boolean installed = false;

    public static void install(final Activity a) {
        if (installed) return;
        installed = true;
        final Context app = a.getApplicationContext();
        final Thread.UncaughtExceptionHandler old = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler(new Thread.UncaughtExceptionHandler() {
            @Override public void uncaughtException(Thread t, Throwable e) {
                note(app, e);
                if (old != null) old.uncaughtException(t, e);
                else System.exit(2);
            }
        });
    }

    public static void note(Context c, Throwable e) {
        try {
            StringWriter sw = new StringWriter();
            PrintWriter pw = new PrintWriter(sw);
            pw.println("thread: " + Thread.currentThread().getName());
            e.printStackTrace(pw);
            pw.flush();
            File f = file(c);
            FileOutputStream fos = new FileOutputStream(f);
            fos.write(sw.toString().getBytes(StandardCharsets.UTF_8));
            fos.close();
        } catch (Throwable ignored) { }
    }

    private static File file(Context c) {
        return new File(c.getFilesDir(), "last_crash.txt");
    }

    public static String read(Context c) {
        try {
            File f = file(c);
            if (!f.exists()) return "";
            byte[] b = new byte[(int) f.length()];
            java.io.FileInputStream in = new java.io.FileInputStream(f);
            in.read(b);
            in.close();
            return new String(b, StandardCharsets.UTF_8);
        } catch (Throwable e) {
            return "";
        }
    }

    public static void clear(Context c) {
        try { file(c).delete(); } catch (Throwable ignored) { }
    }
}
