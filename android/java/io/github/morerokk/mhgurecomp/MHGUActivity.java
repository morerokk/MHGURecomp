// The app's activity: SDL's own, which also keeps the status and navigation bars hidden. SDL asks for that with the
// system UI flags it set before Android 11, which newer Android versions (the app targets 15) don't always follow, so
// the bars stayed over the game on some devices. A swipe from the edge still shows them for a moment (and they hide
// again by themselves).
// It also asks to share the log after a crash (LogActivity), before the game starts and writes a new one, and shows
// SDL_ShowMessageBox's boxes as plain AlertDialogs (messageboxCreateAndShow).
package io.github.morerokk.mhgurecomp;

import android.app.AlertDialog;
import android.content.DialogInterface;
import android.content.Intent;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.View;
import android.view.Window;
import android.widget.Button;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

import org.libsdl.app.SDLActivity;

public class MHGUActivity extends SDLActivity {
    @Override
    protected void onCreate(Bundle saved) {
        syncDrivers();  // (before the runtime opens a driver: the linker only loads from the app's internal folder)
        if (saved == null) offerCrashLog();  // (before SDL starts the game, which starts log.txt over)
        super.onCreate(saved);
        hideBars();
        hideBarsSoon();
        hideFromAccessibility(getWindow());
        DualScreen.init(this);  // (the bottom screen's display, when the device has one: after SDL loaded the runtime)
    }

    @Override
    protected void onPause() {
        DualScreen.resumed(false);
        super.onPause();
    }

    // A Vulkan driver the player imported sits in the visible files folder (drivers/<name>/), where Android's linker
    // refuses to load it: the app's internal folder is what it may dlopen from. Copy each driver there and point
    // MHGU_VK_DRIVER in env.txt at the copy (runtime/nvn/vulkan/vk_driver.c reads it; docs/CUSTOM-DRIVERS.md).
    private void syncDrivers() {
        File visible = FilesFolder.get(this), internal = new File(getFilesDir(), "drivers");
        if (visible == null) return;
        unpackHooks();
        File[] dirs = new File(visible, "drivers").listFiles();
        java.util.Set<String> present = new java.util.HashSet<>();
        if (dirs != null) for (File d : dirs) {
            File[] files = d.listFiles();
            if (!d.isDirectory() || files == null) continue;
            present.add(d.getName());
            for (File f : files) {
                if (!f.isFile() || !f.getName().endsWith(".so")) continue;
                File to = new File(new File(internal, d.getName()), f.getName());
                // (size and time: a driver imported again under the same name is copied even when it is as large as the
                // old one. The copy takes the original's time once it is whole.)
                if (to.isFile() && to.length() == f.length() && to.lastModified() == f.lastModified()) continue;
                File part = new File(to.getPath() + ".part");
                try {
                    to.getParentFile().mkdirs();
                    try (InputStream in = new FileInputStream(f); OutputStream out = new FileOutputStream(part)) {
                        byte[] buf = new byte[1 << 16];
                        for (int n; (n = in.read(buf)) > 0;) out.write(buf, 0, n);
                    }
                    if (!part.renameTo(to) && !(to.delete() && part.renameTo(to))) throw new IOException("can't replace " + to);
                    to.setLastModified(f.lastModified());
                    to.setReadable(true, false);
                } catch (IOException e) {
                    part.delete();  // (the driver stays unusable, which vk_driver.c logs)
                }
            }
        }
        try {
            chooseDriver(visible, internal);
        } finally {
            pruneDrivers(visible, internal, present);
        }
    }

    // The internal copies of drivers that are no longer in the visible drivers/ folder go, unless the choice points at
    // one (the files folder was changed and the driver didn't come along: it keeps working until another is picked).
    private static void pruneDrivers(File visible, File internal, java.util.Set<String> present) {
        File[] copies = internal.listFiles();
        if (copies == null) return;
        String choice = readDriverChoice(visible);
        for (File c : copies) {
            if (!c.isDirectory() || present.contains(c.getName())) continue;
            if (!choice.isEmpty() && choice.startsWith(c.getAbsolutePath() + "/")) continue;
            File[] files = c.listFiles();
            if (files != null) for (File f : files) f.delete();
            c.delete();
        }
    }

    private static void chooseDriver(File visible, File internal) {
        try {
            // env.txt is the choice (the Drivers screen writes it); vulkan_driver.txt is a hand-editable fallback.
            String path = readDriverChoice(visible);
            File choice = new File(visible, "vulkan_driver.txt");
            if (path.isEmpty() && choice.isFile()) {
                try (BufferedReader r = new BufferedReader(new FileReader(choice))) {
                    String l = r.readLine();
                    path = l == null ? "" : l.trim();
                }
            }
            if (path.isEmpty()) return;
            File asFile = new File(path);
            File sub = asFile.getParentFile() == null ? null : new File(asFile.getParentFile().getName(), asFile.getName());
            File mapped = sub == null ? null : new File(internal, sub.getPath());
            String wanted = mapped != null && mapped.isFile() ? mapped.getAbsolutePath() : path;
            writeDriverChoice(visible, wanted);  // (every start: env.txt is what the runtime reads)
        } catch (IOException e) {
            android.util.Log.w("MHGU", "drivers: choice not written: " + e);
        }
    }

    static String readDriverChoice(File visible) {
        try (BufferedReader r = new BufferedReader(new FileReader(new File(visible, "env.txt")))) {
            String v = "";
            for (String line; (line = r.readLine()) != null; )
                if (line.trim().startsWith("MHGU_VK_DRIVER=")) v = line.trim().substring("MHGU_VK_DRIVER=".length()).trim();
            return v;
        } catch (IOException e) {
            return "";
        }
    }

    // The two hook libraries libadrenotools needs (assets/hooks, built from third_party/adrenotools) go to the app's
    // internal folder, the only place the linker loads from; MHGU_VK_HOOKDIR tells the runtime where.
    private void unpackHooks() {
        try {
            File dir = new File(getFilesDir(), "hooks"), stamp = new File(getFilesDir(), "hooks.stamp");
            String[] names = getAssets().list("hooks");
            if (names == null || names.length == 0) return;
            dir.mkdirs();
            // (unpacked again after every install or update of the APK: an asset's length can't be had without reading it
            // whole, and a changed hook library can be as large as the old one)
            String want = String.valueOf(getPackageManager().getPackageInfo(getPackageName(), 0).lastUpdateTime);
            String have = "";
            try (BufferedReader r = new BufferedReader(new FileReader(stamp))) {
                String l = r.readLine();
                if (l != null) have = l.trim();
            } catch (IOException e) {
                // (none yet)
            }
            boolean fresh = want.equals(have);
            for (String n : names) {
                File to = new File(dir, n);
                if (fresh && to.isFile()) continue;
                try (InputStream in = getAssets().open("hooks/" + n); OutputStream out = new FileOutputStream(to)) {
                    byte[] buf = new byte[1 << 16];
                    for (int k; (k = in.read(buf)) > 0;) out.write(buf, 0, k);
                }
                to.setReadable(true, false);
            }
            if (!fresh) try (FileWriter w = new FileWriter(stamp)) { w.write(want + "\n"); }
            android.system.Os.setenv("MHGU_VK_HOOKDIR", dir.getAbsolutePath(), true);
        } catch (Exception e) {
            android.util.Log.w("MHGU", "drivers: hooks not unpacked: " + e);
        }
    }

    // The choice goes into env.txt as MHGU_VK_DRIVER, which runtime/platform/android.c loads into the environment
    // before the renderer starts (vulkan_driver.txt stays as a hand-editable fallback). Written to a copy and renamed,
    // so a crash mid-write can't leave a half line behind.
    static void writeDriverChoice(File visible, String path) {
        File env = new File(visible, "env.txt"), tmp = new File(visible, "env.txt.tmp");
        StringBuilder out = new StringBuilder();
        boolean set = false;
        try {
            if (env.isFile()) {
                try (BufferedReader r = new BufferedReader(new FileReader(env))) {
                    for (String line; (line = r.readLine()) != null; ) {
                        if (line.trim().startsWith("MHGU_VK_DRIVER=")) {
                            if (set) continue;
                            out.append("MHGU_VK_DRIVER=").append(path).append('\n');
                            set = true;
                        } else {
                            out.append(line).append('\n');
                        }
                    }
                }
            }
            if (!set) out.append("MHGU_VK_DRIVER=").append(path).append('\n');
            try (java.io.FileWriter w = new java.io.FileWriter(tmp)) {
                w.write(out.toString());
            }
            if (!tmp.renameTo(env)) {
                if (env.exists() && !env.delete()) throw new IOException("can't replace " + env);
                if (!tmp.renameTo(env)) throw new IOException("can't move the choice into " + env);
            }
        } catch (IOException e) {
            android.util.Log.w("MHGU", "drivers: choice not written: " + e);
        }
    }

    // The last run stopped on an error (runtime/platform/android.c left the marker): keep its log as crash-log.txt and
    // ask whether to share it. (A crash that comes back right away leaves a new marker for the next start.)
    private void offerCrashLog() {
        File dir = FilesFolder.get(this);  // (where runtime/platform/android.c writes them)
        if (dir == null) return;
        File marker = new File(dir, "last-run-crashed");
        if (!marker.exists()) return;
        marker.delete();
        File log = new File(dir, LogProvider.LOG), kept = new File(dir, LogProvider.CRASH_LOG);
        if (!log.isFile()) return;
        try (InputStream in = new FileInputStream(log); OutputStream out = new FileOutputStream(kept)) {
            byte[] buf = new byte[65536];
            for (int n; (n = in.read(buf)) > 0;) out.write(buf, 0, n);
        } catch (IOException e) {
            return;
        }
        startActivity(new Intent(this, LogActivity.class).putExtra(LogActivity.CRASH, true));
    }

    // SDL's own box puts the text and the buttons in a plain layout, so a text taller than the screen (a phone held
    // sideways, a large font) pushed the buttons off it and the box couldn't be answered; Back didn't answer it either.
    // An AlertDialog's message scrolls and its buttons stay on screen. SDL's thread waits on messageboxSelection until
    // the dialog is dismissed. The last of SDL's buttons (the main choice in the app's boxes) goes in the positive slot,
    // the one before it in the negative one, a first of three in the neutral one; where they sit is up to the theme
    // (this one puts the positive first). Back, Escape and a controller's B press the escape button, Enter the return
    // one when no button has the focus.
    @Override
    protected void messageboxCreateAndShow(Bundle args) {
        final int[] flags = args.getIntArray("buttonFlags"), ids = args.getIntArray("buttonIds");
        final String[] texts = args.getStringArray("buttonTexts");
        if (texts == null || flags == null || ids == null || texts.length == 0 || texts.length > 3) {
            super.messageboxCreateAndShow(args);  // (AlertDialog has three button slots; the app never asks more)
            return;
        }
        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(args.getString("title"))
                .setMessage(args.getString("message"))
                .create();
        dialog.setCancelable(false);
        dialog.setOnDismissListener(new DialogInterface.OnDismissListener() {
            @Override
            public void onDismiss(DialogInterface unused) {
                synchronized (messageboxSelection) {
                    messageboxSelection.notify();
                }
            }
        });
        final int[] slots = {DialogInterface.BUTTON_POSITIVE, DialogInterface.BUTTON_NEGATIVE, DialogInterface.BUTTON_NEUTRAL};
        int escape = -1, enter = -1;
        for (int i = 0; i < texts.length; i++) {
            final int id = ids[i];
            dialog.setButton(slots[texts.length - 1 - i], texts[i], new DialogInterface.OnClickListener() {
                @Override
                public void onClick(DialogInterface d, int which) {
                    messageboxSelection[0] = id;  // (AlertDialog dismisses itself after this)
                }
            });
            if ((flags[i] & 1) != 0) enter = id;   // SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT
            if ((flags[i] & 2) != 0) escape = id;  // SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT
        }
        final int escapeId = escape, enterId = enter;
        dialog.setOnKeyListener(new DialogInterface.OnKeyListener() {
            @Override
            public boolean onKey(DialogInterface d, int keyCode, KeyEvent event) {
                int id;
                if (keyCode == KeyEvent.KEYCODE_BACK || keyCode == KeyEvent.KEYCODE_ESCAPE || keyCode == KeyEvent.KEYCODE_BUTTON_B) id = escapeId;
                else if (keyCode == KeyEvent.KEYCODE_ENTER || keyCode == KeyEvent.KEYCODE_NUMPAD_ENTER) {
                    View focus = dialog.getCurrentFocus();
                    if (focus instanceof Button) return false;  // (the focused button takes it)
                    id = enterId;
                } else return false;
                if (id < 0 && keyCode != KeyEvent.KEYCODE_BACK) return false;
                if (id >= 0 && event.getAction() == KeyEvent.ACTION_UP) {
                    messageboxSelection[0] = id;
                    dialog.dismiss();
                }
                return true;  // (Back with no escape button: nothing, the box stays)
            }
        });
        dialog.show();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) { hideBars(); hideBarsSoon(); unbufferedSticks(); }  // (back from a picker, the notification shade, the keyboard...)
    }

    // Android holds a controller's stick, trigger and (on many pads) d-pad movement back until the screen's next frame
    // and hands it over then, batched: up to a refresh (16.7 ms at 60 Hz) of input lag that a PC doesn't have. Buttons
    // aren't held. Asked on the window's root view, which the window reads it from (0 first: asking for the same
    // source again isn't passed on, and the window may not have been there to hear the first time).
    private void unbufferedSticks() {
        if (Build.VERSION.SDK_INT < 30 || getWindow() == null) return;
        View v = getWindow().getDecorView();
        v.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_NONE);
        v.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK);
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideBars();
        DualScreen.resumed(true);
    }

    // Some devices (handhelds with their own Android builds) show the bar again a moment after the window appears, after the
    // first hide: SDL sets its own flags when it creates the window. So hide once more shortly after the start and each time the
    // window comes back.
    private final Handler later = new Handler(Looper.getMainLooper());
    private final Runnable again = new Runnable() {
        @Override
        public void run() {
            hideBars();
        }
    };

    private void hideBarsSoon() {
        later.removeCallbacks(again);
        later.postDelayed(again, 300);
        later.postDelayed(again, 1000);
        later.postDelayed(again, 3000);
    }

    // An accessibility service (a button remapper, an autoclicker, Select to Speak, TalkBack...) could put its focus on
    // the game's full-screen view, and Android then drew its green focus box around the whole screen until the game was
    // restarted. A screen reader has nothing to read in the game, so its views aren't offered to those services at all.
    // (Services that watch keys or the foreground app still work: they don't need the views. Dialogs are their own
    // windows and stay readable.) DualScreen does the same for the bottom screen.
    // SDL's view (the game's surface, its touches): DualScreen's SwapScreens hands it the second display's touches.
    static View sdlView() {
        return mSurface;
    }

    static void hideFromAccessibility(Window w) {
        if (w != null) w.getDecorView().setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
    }

    private void hideBars() {
        Window w = getWindow();
        if (w == null) return;
        if (Build.VERSION.SDK_INT >= 30) {
            w.setDecorFitsSystemWindows(false);
            WindowInsetsController c = w.getInsetsController();
            if (c != null) {
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                c.hide(WindowInsets.Type.systemBars());
            }
            w.getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        }
    }
}
