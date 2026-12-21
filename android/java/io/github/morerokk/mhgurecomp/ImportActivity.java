// Copies the game files or a save into the app's folder from a folder or files the player picks (the system's own
// picker: any folder on the device, an SD card, Downloads...). Android/data can't be written by the player's file
// managers since Android 11, and files the app made there can't be replaced by them: the app copies them in itself.
// Also the other way, a save out to a folder (EXPORT), and a folder to keep the save in (FOLDER: a folder syncing software keeps in step,
// say; the app then reads and writes the save there itself, which takes Android's "All files access"), and a folder to
// use the game files from where they are (GAME_FOLDER: a USB drive, an SD card; nothing is copied).
//
// Started by runtime/platform/android.c (begin), which waits for state() to leave RUNNING. Its own window is see
// through: only its dialogs show, over the game.
package io.github.morerokk.mhgurecomp;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ContentResolver;
import android.content.DialogInterface;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.StatFs;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.view.View;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.Date;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

public class ImportActivity extends Activity {
    public static final int GAME = 1, SAVE = 2, EXPORT = 3, FOLDER = 4, MOD_ZIP = 5, MOD_FOLDER = 6, GAME_FOLDER = 7, FILES_FOLDER = 8, FILES_BACK = 9, DRIVERS = 13;
    public static final int RUNNING = 0, DONE = 1, CANCELLED = 2, FAILED = 3;
    static final long SAVE_SIZE = 0x4eb8bcL;  // (a save's system file: runtime/services/bonus.c)
    static final int PICK = 1, ALL_FILES = 2, PICK_DRIVER = 3;

    private static volatile int state = CANCELLED;
    private static int mode;
    private static String dest;  // GAME: the data folder (exefs/, romfs/ go in it); SAVE, EXPORT: the save's folder
    private static volatile String picked = "";  // FOLDER, GAME_FOLDER: the path of the folder chosen
    private static boolean closes;  // the game is running: the app closes after the import

    // From the native side, any thread. what: GAME or SAVE; folder: see dest; running: the game has started.
    public static void begin(Activity from, int what, String folder, boolean running) {
        mode = what;
        dest = folder;
        closes = running;
        state = RUNNING;
        from.startActivity(new Intent(from, ImportActivity.class));
    }

    public static int state() { return state; }
    public static String picked() { return picked; }

    private String title() {
        return mode == GAME ? "Import game files" : mode == SAVE ? "Import save" : mode == EXPORT ? "Export save"
            : mode == FOLDER ? "Save folder" : mode == GAME_FOLDER ? "Game files folder" : mode == FILES_FOLDER || mode == FILES_BACK ? "Files folder" : "Import mod";
    }

    private volatile boolean stop;
    private AlertDialog progress;

    private AlertDialog.Builder dialog() {
        return new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert).setCancelable(false);
    }

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null) { end(CANCELLED); return; }  // (made again by the system: its dialogs are gone)
        picked = "";
        if (mode == DRIVERS) { driversDialog(); return; }
        String text = mode == GAME
            ? "Pick the folder that holds your dump's exefs and romfs folders (for example in Download). "
              + "They are copied into the app, replacing the game files it has. This takes a few minutes."
            : mode == SAVE
            ? "Pick your save's system file, and its system_backup file if you have one (the files you'd use on "
              + "PC, or from a Switch save manager). Your current save is kept in a save_0.before-import folder."
            : mode == EXPORT
            ? "Pick the folder to copy your save's system and system_backup files into (for example in Download). "
              + "Files of those names that are already there are replaced."
            : mode == MOD_ZIP
            ? "Pick a mod's .zip file (for example in Download). The app checks it has the layout the game loads mods "
              + "from, offers to fix it if it doesn't, and puts it in the mods folder. Restart the app afterwards to load it."
            : mode == MOD_FOLDER
            ? "Pick a mod's folder (for example in Download). The app checks it has the layout the game loads mods "
              + "from, offers to fix it if it doesn't, and copies it into the mods folder. Restart the app afterwards to load it."
            : mode == FILES_FOLDER
            ? "Pick a folder for the app's files: the settings (mhgurecomp.ini), the save, mods, cheats, screenshots and log.txt, "
              + "so you can open them with the file managers on this device (the app's own folder, in Android/data, can't be "
              + "opened by them). For example a new MHGURecomp folder in the device's storage; if you used one before (and "
              + "reinstalled the app), pick it again. The app copies its files there (it asks before replacing older files already there) and uses "
              + "that folder from now on" + (closes ? ", then closes: start it again to play." : ".") + " The game files are not "
              + "copied: they are used where they are. The app reads and writes the folder itself, so Android asks you to allow "
              + "\"All files access\" for it."
            : mode == FILES_BACK
            ? "The app's files go back into its own folder (in Android/data): the settings, the save, mods, cheats and "
              + "screenshots in " + dest + " are copied there (it asks before replacing older files already there), and the app closes: start it again "
              + "to play. The files in " + dest + " are left where they are."
            : mode == GAME_FOLDER
            ? "Pick the folder that holds your dump's exefs and romfs folders, for example on a USB drive or SD card. Nothing is "
              + "copied: the game reads them there, so the drive has to stay connected while you play. The app reads the folder "
              + "itself, so Android asks you to allow \"All files access\" for it."
            : "Pick the folder the save is kept in from now on: the one that holds (or will hold) save_0, as the PC "
              + "version's save folder does. Made so syncing software can keep the save the same on your devices: point it at the "
              + "same folder on each. The app reads and writes it itself, so Android asks you to allow \"All files access\" "
              + "for it. Your current save is not moved: use Export save first if you want it there.";
        if (closes && mode <= SAVE) text += "\n\nThe app closes when the import is done: start it again to play.";
        dialog().setTitle(title()).setMessage(text)
            .setPositiveButton(mode == FILES_BACK ? "Copy" : "Choose", on(0))
            .setNegativeButton("Cancel", on(CANCELLED))
            .show();
    }

    private void pick() {
        if (mode == FILES_BACK) { copyFiles(getExternalFilesDir(null)); return; }  // (nothing to pick: the app's own folder)
        if (mode == FILES_FOLDER && Build.VERSION.SDK_INT < 30) { fail("This needs Android 11 or newer."); return; }  // (before the picker, not after)
        // (Android would close the game behind the picker, and SDL's activity can't come back from that: the app restarts
        // and the choice is lost)
        if (Settings.Global.getInt(getContentResolver(), Settings.Global.ALWAYS_FINISH_ACTIVITIES, 0) != 0) {
            fail("The developer option \"Don't keep activities\" is on, which closes the app while the file picker is open. Turn "
                 + "it off in Android's settings (Developer options), then try again.");
            return;
        }
        Intent i;
        if (mode == MOD_ZIP) {
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
        } else if (mode != SAVE) {
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        } else {
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        }
        try {
            startActivityForResult(i, PICK);
        } catch (Exception e) {
            fail("This device has no file picker (" + e + ").");
        }
    }

    @Override
    protected void onActivityResult(int request, int result, final Intent data) {
        super.onActivityResult(request, result, data);
        if (request == ALL_FILES) {  // back from Android's settings page for "All files access"
            if (allFiles()) finishFolder();
            else fail("Without \"All files access\" the app can't use that folder, so " + (mode == FOLDER ? "the save stays where it was." : "nothing was changed."));
            return;
        }
        if (request == PICK_DRIVER) {
            if (result != RESULT_OK || data == null) { end(CANCELLED); return; }
            driverZipPicked(data.getData());
            return;
        }
        if (request != PICK) return;
        if (result != RESULT_OK || data == null) { end(CANCELLED); return; }
        if (mode == FOLDER || mode == GAME_FOLDER || mode == FILES_FOLDER) { folderPicked(data.getData()); return; }
        if (mode == MOD_ZIP || mode == MOD_FOLDER) { modPicked(data.getData()); return; }
        progress = dialog().setTitle(title()).setMessage("Starting...")
            .setNegativeButton("Stop", null).show();
        progress.getButton(AlertDialog.BUTTON_NEGATIVE).setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                stop = true;
                show("Stopping...");
            }
        });
        new Thread(new Runnable() {
            @Override public void run() {
                String error;
                try {
                    error = mode == GAME ? importGame(data.getData()) : mode == EXPORT ? exportSave(data.getData()) : importSave(data);
                } catch (Exception e) {
                    error = "The copy failed: " + e.getMessage();
                }
                final String err = error;
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        progress.dismiss();
                        if (stop && err != null) end(CANCELLED);
                        else if (err != null) fail(err);
                        else done(mode == GAME ? "The game files are in." : mode == EXPORT ? "The save is exported." : "The save is in.");
                    }
                });
            }
        }, "import").start();
    }

    private void show(final String text) {
        runOnUiThread(new Runnable() {
            @Override public void run() { if (progress != null) progress.setMessage(text); }
        });
    }

    // A dialog button: 0 opens the picker, else ends the import so (no lambdas: the SDK's android.jar has no
    // LambdaMetafactory for javac)
    private DialogInterface.OnClickListener on(final int how) {
        return new DialogInterface.OnClickListener() {
            @Override public void onClick(DialogInterface d, int w) {
                if (how == 0) pick();
                else end(how);
            }
        };
    }

    private void fail(String text) {
        dialog().setTitle("Import failed").setMessage(text).setPositiveButton("OK", on(FAILED)).show();
    }

    private void done(String text) {
        if (closes && mode <= SAVE) text += " The app closes now: start it again to play.";
        dialog().setTitle(title()).setMessage(text)
            .setPositiveButton("OK", on(DONE)).show();
    }

    // Starts the app again: RestartActivity lives in its own process, so it outlives this one: it ends this process,
    // then starts the app (an alarm is left to Android's timing, which can be seconds).
    private void restartApp() {
        try {
            Intent i = new Intent(this, RestartActivity.class);
            i.putExtra("pid", android.os.Process.myPid());
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION);
            startActivity(i);
        } catch (Exception e) {
            finishAffinity();
            android.os.Process.killProcess(android.os.Process.myPid());
        }
    }

    private void end(int how) {
        state = how;
        finish();
    }

    // ------------------------------------------------------------------ game files
    static class Item { String id, name, mime; long size; Item(String i, String n, String m, long s) { id = i; name = n; mime = m; size = s; } }
    static class Entry { String id, path; long size; Entry(String i, String p, long s) { id = i; path = p; size = s; } }

    private List<Item> children(Uri tree, String id) {
        List<Item> out = new ArrayList<>();
        String[] cols = {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE};
        try (Cursor c = getContentResolver().query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, id), cols, null, null, null)) {
            while (c != null && c.moveToNext())
                out.add(new Item(c.getString(0), c.getString(1), c.getString(2), c.isNull(3) ? 0 : c.getLong(3)));
        }
        return out;
    }

    private static Item named(List<Item> items, String name, boolean dir) {
        for (Item i : items)
            if (i.name != null && i.name.equalsIgnoreCase(name) && dir == Document.MIME_TYPE_DIR.equals(i.mime)) return i;
        return null;
    }

    private int found;

    private void walk(Uri tree, String id, String path, List<Entry> out) throws IOException {
        for (Item i : children(tree, id)) {
            if (stop) throw new IOException("stopped");
            // (a name is the document provider's say: one that would step out of the folder it is copied into is refused,
            // as clean() does for a mod's)
            if (i.name == null || i.name.isEmpty() || i.name.equals(".") || i.name.equals("..") || i.name.indexOf('/') >= 0
                || i.name.indexOf('\\') >= 0 || i.name.indexOf('\0') >= 0)
                throw new IOException("a file in it has a name that can't be used: \"" + i.name + "\"");
            String p = path + "/" + i.name;
            if (Document.MIME_TYPE_DIR.equals(i.mime)) walk(tree, i.id, p, out);
            else out.add(new Entry(i.id, p, i.size));
            if (++found % 500 == 0) show("Looking at the files: " + found + " so far...");
        }
    }

    private String importGame(Uri tree) throws IOException {
        // the folder picked, or one inside it (data/, game/...), holds exefs/ and romfs/
        String root = DocumentsContract.getTreeDocumentId(tree);
        List<Item> top = children(tree, root);
        Item exefs = named(top, "exefs", true), romfs = named(top, "romfs", true);
        for (Item sub : top) {
            if (exefs != null && romfs != null) break;
            if (!Document.MIME_TYPE_DIR.equals(sub.mime)) continue;
            List<Item> in = children(tree, sub.id);
            if (named(in, "exefs", true) != null && named(in, "romfs", true) != null) {
                exefs = named(in, "exefs", true);
                romfs = named(in, "romfs", true);
            }
        }
        if (exefs == null || romfs == null)
            return "That folder has no exefs and romfs folders in it. Pick the folder that holds both.";
        if (named(children(tree, exefs.id), "main", false) == null)
            return "The exefs folder has no main file in it: it isn't a complete dump.";
        List<Entry> files = new ArrayList<>();
        walk(tree, exefs.id, "exefs", files);
        walk(tree, romfs.id, "romfs", files);
        long total = 0;
        for (Entry e : files) total += e.size;

        File data = new File(dest), part = new File(data, "import.part");
        File oldExefs = new File(data, "exefs"), oldRomfs = new File(data, "romfs");
        delete(part);
        data.mkdirs();
        long free = new StatFs(data.getPath()).getAvailableBytes(), margin = 200L << 20;
        if (free < total + margin) {  // (the old game files go first when that makes room: they are being replaced)
            long old = size(oldExefs) + size(oldRomfs);
            if (free + old < total + margin)
                return "Not enough free space: the game files need " + gb(total) + " and the device has " + gb(free + old) + ".";
            show("Removing the old game files...");
            delete(oldExefs);
            delete(oldRomfs);
        }
        byte[] buf = new byte[1 << 20];
        long copied = 0, shown = 0;
        int n = 0;
        ContentResolver cr = getContentResolver();
        try {
            for (Entry e : files) {
                File to = new File(part, e.path);
                to.getParentFile().mkdirs();
                try (InputStream in = cr.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, e.id));
                     OutputStream out = new FileOutputStream(to)) {
                    if (in == null) throw new IOException("can't read " + e.path);
                    for (int r; (r = in.read(buf)) > 0; ) {
                        if (stop) throw new IOException("stopped");
                        out.write(buf, 0, r);
                        copied += r;
                        if (copied - shown > (64L << 20)) {
                            shown = copied;
                            show("Copying: " + gb(copied) + " of " + gb(total) + " (" + n + " of " + files.size() + " files)");
                        }
                    }
                }
                n++;
            }
            show("Finishing...");
            delete(oldExefs);
            delete(oldRomfs);
            if (!new File(part, "exefs").renameTo(oldExefs) || !new File(part, "romfs").renameTo(oldRomfs))
                throw new IOException("can't move the files into " + data);
        } catch (IOException e) {
            delete(part);
            throw e;
        }
        delete(part);
        return null;
    }

    // ------------------------------------------------------------------ mods
    // A mod is a folder in mods/ that has a romfs, exefs or nativeNX folder at most three levels down (runtime/modorder.c
    // mods_find_dir). Zips and folders found in other shapes are offered a fix: the game files moved up out of folders
    // wrapped around them, or loose patch files put in an exefs folder.
    static final String[] MARKERS = {"romfs", "exefs", "nativenx"};
    static final int MARKER_DEPTH = 3;

    static class Group {
        String name, root = "", orig = "", fix = "";  // fix: "" fine, "up" (root moved up to the game files), "patches", "none" (unknown)
        int level;
        List<String> files = new ArrayList<>();
    }

    private Uri modSource;
    private String modSourceName = "mod";
    private List<String> modPaths = new ArrayList<>();
    private Map<String, String> modDocs = new HashMap<>();  // (a folder: the paths' document ids)

    private static boolean junk(String p) {
        String n = p.substring(p.lastIndexOf('/') + 1);
        return p.startsWith("__MACOSX/") || n.equals(".DS_Store") || n.equalsIgnoreCase("Thumbs.db") || n.equalsIgnoreCase("desktop.ini");
    }

    private static boolean marker(String seg) {
        for (String m : MARKERS) if (m.equalsIgnoreCase(seg)) return true;
        return false;
    }

    private static boolean patch(String p) {
        String l = p.toLowerCase(Locale.ROOT);
        return l.endsWith(".pchtxt") || l.endsWith(".ips");
    }

    // Where the first game folder (romfs, exefs, nativeNX) is in files, relative to root: the number of folders above it;
    // -1 when there is none.
    private static int markerLevel(List<String> files, String root) {
        int best = -1;
        for (String f : files) {
            String[] seg = f.substring(root.length()).split("/");
            for (int i = 0; i < seg.length - 1; i++)
                if (marker(seg[i])) { if (best < 0 || i < best) best = i; break; }
        }
        return best;
    }

    private static String safeName(String n) {
        n = n.replaceAll("[\\\\/:*?\"<>|\\p{Cntrl}]", " ").trim();
        while (n.startsWith(".") || n.startsWith("_")) n = n.substring(1).trim();
        return n.length() > 100 ? n.substring(0, 100).trim() : n;
    }

    // A mod's folder name: never empty (a zip whose folder is named "___" or "..." would otherwise be the mods folder
    // itself, replaced as a whole without the Replace? question).
    private static String modName(String n) {
        String s = safeName(n);
        return s.isEmpty() ? "mod" : s;
    }

    static List<Group> plan(List<String> files, String source) {
        Set<String> tops = new LinkedHashSet<>();
        boolean rootFiles = false;
        for (String f : files) {
            int slash = f.indexOf('/');
            if (slash < 0) rootFiles = true; else tops.add(f.substring(0, slash));
        }
        List<Group> groups = new ArrayList<>();
        boolean wrapper = !rootFiles && tops.size() == 1 && !marker(tops.iterator().next())
            && !tops.iterator().next().equalsIgnoreCase("atmosphere");
        if (wrapper) {  // Mod/romfs/...: the mod's own folder
            Group g = new Group();
            g.name = tops.iterator().next();
            g.root = g.name + "/";
            groups.add(g);
        } else if (!rootFiles && tops.size() > 1) {  // several mods in one zip, when each is one
            boolean each = true;
            for (String t : tops) {
                List<String> in = new ArrayList<>();
                for (String f : files) if (f.startsWith(t + "/")) in.add(f);
                int lv = markerLevel(in, t + "/");
                boolean p = false;
                for (String f : in) if (patch(f)) p = true;
                if (marker(t) || (lv < 0 && !p)) each = false;
            }
            if (each)
                for (String t : tops) {
                    Group g = new Group();
                    g.name = t;
                    g.root = t + "/";
                    groups.add(g);
                }
        }
        if (groups.isEmpty()) {
            Group g = new Group();
            g.name = source;
            groups.add(g);
        }
        for (Group g : groups) {
            g.orig = g.root;
            for (String f : files) if (f.startsWith(g.root)) g.files.add(f);
            g.level = markerLevel(g.files, g.root);
            if (g.level >= 0 && g.level <= MARKER_DEPTH) continue;
            if (g.level > MARKER_DEPTH) {  // buried: the root moves down to the folder holding the game folder
                String first = null;
                for (String f : g.files) {
                    String[] seg = f.substring(g.root.length()).split("/");
                    if (seg.length - 1 > g.level && marker(seg[g.level])) {
                        StringBuilder b = new StringBuilder(g.root);
                        for (int i = 0; i < g.level; i++) b.append(seg[i]).append('/');
                        first = b.toString();
                        break;
                    }
                }
                g.fix = "up";
                g.root = first == null ? g.root : first;
                g.files.clear();
                for (String f : files) if (f.startsWith(g.root)) g.files.add(f);
                continue;
            }
            boolean p = false;
            for (String f : g.files) if (patch(f)) p = true;
            g.fix = p ? "patches" : "none";
        }
        return groups;
    }

    private void modPicked(final Uri src) {
        modSource = src;
        progress = dialog().setTitle(title()).setMessage("Looking at the mod...").setNegativeButton("Stop", null).show();
        progress.getButton(AlertDialog.BUTTON_NEGATIVE).setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { stop = true; }
        });
        new Thread(new Runnable() {
            @Override public void run() {
                String error = null;
                final List<Group> groups;
                try {
                    List<String> files = new ArrayList<>();
                    if (mode == MOD_ZIP) {
                        modSourceName = safeName(displayName(src).replaceAll("(?i)\\.zip$", ""));
                        try (ZipInputStream z = new ZipInputStream(getContentResolver().openInputStream(src))) {
                            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                                String n = clean(e.getName());
                                if (!e.isDirectory() && n != null && !junk(n)) files.add(n);
                            }
                        }
                    } else {
                        String root = DocumentsContract.getTreeDocumentId(src);
                        modSourceName = safeName(treeName(src, root));
                        List<Entry> all = new ArrayList<>();
                        walk(src, root, "", all);
                        for (Entry e : all) {
                            String n = clean(e.path);
                            if (n != null && !junk(n)) { files.add(n); modDocs.put(n, e.id); }
                        }
                    }
                    if (modSourceName.isEmpty()) modSourceName = "mod";
                    if (files.isEmpty()) error = "There are no files in it.";
                    groups = error == null ? plan(files, modSourceName) : null;
                    modPaths = files;
                } catch (Exception e) {
                    runOnUiThread(new Runnable() { @Override public void run() { progress.dismiss(); } });
                    final String m = "Can't read it: " + e.getMessage();
                    runOnUiThread(new Runnable() { @Override public void run() { fail(m); } });
                    return;
                }
                final String err = error;
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        progress.dismiss();
                        if (stop) end(CANCELLED);
                        else if (err != null) fail(err);
                        else offerFix(groups);
                    }
                });
            }
        }, "mod-scan").start();
    }

    private static String clean(String n) {
        n = n.replace('\\', '/');
        while (n.startsWith("./") || n.startsWith("/")) n = n.startsWith("/") ? n.substring(1) : n.substring(2);
        for (String seg : n.split("/")) if (seg.equals("..")) return null;
        return n.isEmpty() ? null : n;
    }

    private String displayName(Uri u) {
        try (Cursor c = getContentResolver().query(u, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && c.getString(0) != null) return c.getString(0);
        }
        return "mod";
    }

    private String treeName(Uri tree, String id) {
        try (Cursor c = getContentResolver().query(DocumentsContract.buildDocumentUriUsingTree(tree, id),
                new String[] {Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && c.getString(0) != null) return c.getString(0);
        }
        return "mod";
    }

    // What is wrong with the layout, and the choice to fix it.
    private void offerFix(final List<Group> groups) {
        StringBuilder what = new StringBuilder();
        boolean up = false, patches = false, none = false;
        for (Group g : groups) {
            if (g.fix.equals("up")) { up = true; what.append("\n- ").append(g.name).append(": its game files are ").append(g.level).append(" folders deep inside it; the app looks ").append(MARKER_DEPTH).append(" deep at most."); }
            if (g.fix.equals("patches")) { patches = true; what.append("\n- ").append(g.name).append(": its patch files (.pchtxt / .ips) are not in an exefs folder, where the app looks for them."); }
            if (g.fix.equals("none")) { none = true; what.append("\n- ").append(g.name).append(": it has no romfs, exefs or nativeNX folder, where a mod's game files go."); }
        }
        if (!up && !patches && !none) { confirmReplace(groups, false); return; }
        if (none && !up && !patches) {
            dialog().setTitle(title()).setMessage("This doesn't look like a Monster Hunter Generations Ultimate mod:" + what
                + "\n\nImport it anyway?")
                .setPositiveButton("Import anyway", new DialogInterface.OnClickListener() {
                    @Override public void onClick(DialogInterface d, int w) { confirmReplace(groups, false); }
                })
                .setNegativeButton("Cancel", on(CANCELLED)).show();
            return;
        }
        dialog().setTitle(title()).setMessage("This mod isn't laid out the way the app loads mods from:" + what
            + "\n\nFix it while importing? The files are copied as they are, only to other places"
            + (none ? ", and the parts that aren't recognised are imported as they are." : "."))
            .setPositiveButton("Fix and import", new DialogInterface.OnClickListener() {
                @Override public void onClick(DialogInterface d, int w) { confirmReplace(groups, true); }
            })
            .setNeutralButton("Import as is", new DialogInterface.OnClickListener() {
                @Override public void onClick(DialogInterface d, int w) { confirmReplace(groups, false); }
            })
            .setNegativeButton("Cancel", on(CANCELLED)).show();
    }

    private void confirmReplace(final List<Group> groups, final boolean fix) {
        for (Group g : groups) {  // (as is: the layout of the source, under the name of the zip or folder)
            if (!fix) { g.fix = ""; g.root = g.orig; }
        }
        StringBuilder have = new StringBuilder();
        for (Group g : groups) if (new File(dest, modName(g.name)).exists()) have.append(have.length() > 0 ? ", " : "").append(modName(g.name));
        if (have.length() == 0) { installMods(groups); return; }
        dialog().setTitle(title()).setMessage(have + " is already in the mods folder. Replace it? (Its settings files go too.)")
            .setPositiveButton("Replace", new DialogInterface.OnClickListener() {
                @Override public void onClick(DialogInterface d, int w) { installMods(groups); }
            })
            .setNegativeButton("Cancel", on(CANCELLED)).show();
    }

    // Where a file of the source goes inside its mod's folder; null when it is not part of the group.
    private static String target(Group g, String path) {
        if (!path.startsWith(g.root)) return null;
        String rel = path.substring(g.root.length());
        if (g.fix.equals("patches") && patch(rel)) {
            boolean inExefs = false;
            for (String seg : rel.split("/")) if (seg.equalsIgnoreCase("exefs")) inExefs = true;
            if (!inExefs) return "exefs/" + rel.substring(rel.lastIndexOf('/') + 1);
        }
        return rel.isEmpty() ? null : rel;
    }

    private void installMods(final List<Group> groups) {
        progress = dialog().setTitle(title()).setMessage("Starting...").setNegativeButton("Stop", null).show();
        progress.getButton(AlertDialog.BUTTON_NEGATIVE).setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { stop = true; show("Stopping..."); }
        });
        new Thread(new Runnable() {
            @Override public void run() {
                String error = null;
                File mods = new File(dest), part = new File(mods, ".import.part");
                try {
                    delete(part);
                    part.mkdirs();
                    int n = 0, total = modPaths.size();
                    byte[] buf = new byte[1 << 16];
                    if (mode == MOD_ZIP) {
                        try (ZipInputStream z = new ZipInputStream(getContentResolver().openInputStream(modSource))) {
                            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                                if (stop) throw new IOException("stopped");
                                String path = clean(e.getName());
                                if (e.isDirectory() || path == null || junk(path)) continue;
                                for (Group g : groups) {
                                    String t = target(g, path);
                                    if (t == null) continue;
                                    copy(z, new File(new File(part, modName(g.name)), t), buf);
                                    if (++n % 50 == 0) show("Copying: " + n + " of " + total + " files");
                                    break;
                                }
                            }
                        }
                    } else {
                        for (String path : modPaths) {
                            if (stop) throw new IOException("stopped");
                            for (Group g : groups) {
                                String t = target(g, path);
                                if (t == null) continue;
                                try (InputStream in = getContentResolver().openInputStream(DocumentsContract.buildDocumentUriUsingTree(modSource, modDocs.get(path)))) {
                                    copy(in, new File(new File(part, modName(g.name)), t), buf);
                                }
                                if (++n % 50 == 0) show("Copying: " + n + " of " + total + " files");
                                break;
                            }
                        }
                    }
                    for (Group g : groups) {
                        File from = new File(part, modName(g.name)), to = new File(mods, modName(g.name));
                        if (!from.isDirectory()) continue;
                        delete(to);
                        if (!from.renameTo(to)) throw new IOException("can't move the mod into " + mods);
                    }
                } catch (Exception e) {
                    String m = String.valueOf(e.getMessage());
                    error = stop ? "stopped" : m.contains("ENOSPC") || m.contains("No space") ? "Not enough free space." : "The copy failed: " + m;
                } finally {
                    delete(part);
                }
                final String err = error;
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        progress.dismiss();
                        if (stop && err != null) end(CANCELLED);
                        else if (err != null) fail(err);
                        else done("The mod is in the mods folder. Close the app and open it again to load it (turn it on in the Mods tab if it isn't).");
                    }
                });
            }
        }, "mod-copy").start();
    }

    private static void copy(InputStream in, File to, byte[] buf) throws IOException {
        to.getParentFile().mkdirs();
        try (OutputStream out = new FileOutputStream(to)) {
            for (int r; (r = in.read(buf)) > 0; ) out.write(buf, 0, r);
        }
    }

    // ------------------------------------------------------------------ save out, and the save's folder
    private String exportSave(Uri tree) throws IOException {
        File save = new File(dest);
        File[] have = {new File(save, "system"), new File(save, "system_backup")};
        if (!have[0].isFile()) return "There is no save yet to export (" + have[0] + ").";
        ContentResolver cr = getContentResolver();
        String root = DocumentsContract.getTreeDocumentId(tree);
        Uri dir = DocumentsContract.buildDocumentUriUsingTree(tree, root);
        List<Item> there = children(tree, root);
        byte[] buf = new byte[1 << 16];
        for (File f : have) {
            if (!f.isFile()) continue;
            Item old = named(there, f.getName(), false);
            if (old != null) DocumentsContract.deleteDocument(cr, DocumentsContract.buildDocumentUriUsingTree(tree, old.id));
            Uri out = DocumentsContract.createDocument(cr, dir, "application/octet-stream", f.getName());
            if (out == null) return "Can't write to that folder: pick another one.";
            try (InputStream in = new java.io.FileInputStream(f); OutputStream o = cr.openOutputStream(out)) {
                if (o == null) throw new IOException("can't write " + f.getName());
                for (int r; (r = in.read(buf)) > 0; ) o.write(buf, 0, r);
            }
        }
        return null;
    }

    private String folderPath;

    // The folder's path as the app can use it, from the picker's document id ("primary:Sync/MHGU" is
    // /storage/emulated/0/Sync/MHGU; "1234-ABCD:Sync" an SD card's /storage/1234-ABCD/Sync; an NTFS drive's id is longer,
    // "B21468E01468A8D5:Sync").
    private void folderPicked(Uri tree) {
        String id = DocumentsContract.getTreeDocumentId(tree);
        int colon = id.indexOf(':');
        String vol = colon < 0 ? id : id.substring(0, colon), rel = colon < 0 ? "" : id.substring(colon + 1);
        String path;
        if (vol.equals("primary")) path = Environment.getExternalStorageDirectory().getPath() + (rel.isEmpty() ? "" : "/" + rel);
        else if (vol.equals("raw")) path = rel;
        else if (vol.matches("[0-9A-Fa-f]+(-[0-9A-Fa-f]+)*")) path = "/storage/" + vol + (rel.isEmpty() ? "" : "/" + rel);
        else { fail("That folder can't be used (" + id + "): pick one in the device's storage, on an SD card or on a USB drive."); return; }
        if (path.contains("/Android/data") || path.contains("/Android/obb")) {
            fail("Android doesn't let apps use other apps' Android/data folders: pick another folder."); return;
        }
        if (path.length() > 240 || path.matches("(?s).*[;#\\r\\n].*")) {  // (what mhgurecomp.ini can hold: runtime/config.c)
            fail("The app can't remember that folder (" + path + "): pick one with a shorter name, without ; or #."); return;
        }
        folderPath = path;
        if (Build.VERSION.SDK_INT < 30) { fail("This needs Android 11 or newer."); return; }
        if (allFiles()) { finishFolder(); return; }
        dialog().setTitle(title())
            .setMessage((mode == GAME_FOLDER ? "To read the game files in that folder itself" : mode == FILES_FOLDER ? "To keep its files in that folder"
                         : "To read and write the save in that folder itself")
                        + ", the app needs \"All files access\". The next screen is Android's own: turn it on for MHGU Recomp, then go back.")
            .setPositiveButton("Continue", new DialogInterface.OnClickListener() {
                @Override public void onClick(DialogInterface d, int w) {
                    try {
                        startActivityForResult(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                            Uri.parse("package:" + getPackageName())), ALL_FILES);
                    } catch (Exception e) {
                        fail("Can't open Android's settings (" + e + ").");
                    }
                }
            })
            .setNegativeButton("Cancel", on(CANCELLED)).show();
    }

    private boolean allFiles() { return Build.VERSION.SDK_INT >= 30 && Environment.isExternalStorageManager(); }

    // The folder that has exefs/main and romfs/: this one or one just inside it (data/, game/...), as an import takes it.
    private static File gameRoot(File dir) {
        if (new File(dir, "exefs/main").isFile() && new File(dir, "romfs").isDirectory()) return dir;
        File[] subs = dir.listFiles();
        if (subs == null) return null;
        for (File sub : subs)
            if (new File(sub, "exefs/main").isFile() && new File(sub, "romfs").isDirectory()) return sub;
        return null;
    }

    private void finishFolder() {
        File dir = new File(folderPath);
        if (mode == GAME_FOLDER) {
            File root = gameRoot(dir);
            if (root == null) { fail("That folder has no exefs and romfs folders in it. Pick the folder that holds both."); return; }
            if (root.getPath().length() > 240) { fail("The app can't remember that folder (" + root + "): pick one with a shorter name."); return; }
            picked = root.getPath();
            done("The game files in " + root + " will be used." + (closes ? " Press Save in the menu, then restart the app." : ""));
            return;
        }
        dir.mkdirs();
        if (!dir.isDirectory() || !dir.canWrite()) {
            fail("The app can't write to " + folderPath + ".");
            return;
        }
        picked = folderPath;
        if (mode == FILES_FOLDER) { copyFiles(dir); return; }
        done("The save will be kept in " + folderPath + ". Press Save in the menu, then restart the app to use it.");
    }

    // ------------------------------------------------------------------ the files folder (FILES_FOLDER, FILES_BACK)
    // The app's files in dest (its files folder now) copied into to where they are missing there (and over older ones
    // if the player says so): only these names at the top of it, since a chosen folder can hold anything else of the
    // player's (Documents, say). So not the game files (data/: they are used where they are, the settings copied over
    // then point at them) nor the shader cache (made again) nor this run's log. The native side
    // (runtime/platform/android.c) then notes the folder in files-folder.txt.
    private static final Set<String> COPIED = new LinkedHashSet<>(java.util.Arrays.asList(
        "mhgurecomp.ini", "save", "mods", "cheats", "shots", "bonus", "env.txt", "crash-log.txt", "pipelines.list",
        "chat_box.txt", "forge_imgui.ini"));

    private void copyFiles(final File to) {
        final File from = new File(dest);
        String a, b;
        try { a = from.getCanonicalPath(); b = to.getCanonicalPath(); } catch (IOException e) { a = from.getPath(); b = to.getPath(); }
        if (a.equals(b)) { fail("That is the folder the app's files are in already."); return; }
        if (b.startsWith(a + "/")) { fail("That folder is inside the one the app's files are in now: pick another one."); return; }
        progress = dialog().setTitle(title()).setMessage("Looking at the app's files...")
            .setNegativeButton("Stop", null).show();
        progress.getButton(AlertDialog.BUTTON_NEGATIVE).setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { stop = true; show("Stopping..."); }
        });
        new Thread(new Runnable() {
            @Override public void run() {
                final List<File> files = new ArrayList<>(), newer = new ArrayList<>();
                list(from, true, files);
                // Files there already that are older than the ones here (a switch back after playing in the other
                // folder: its save, its settings): asked about before anything is copied
                for (File f : files) {
                    File out = target(from, to, f);
                    if (out.isFile() && f.lastModified() > out.lastModified() + 2000 && !sameContent(f, out)) newer.add(f);
                }
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        if (stop) { progress.dismiss(); end(CANCELLED); return; }
                        if (newer.isEmpty()) { copyAll(from, to, files, false); return; }
                        StringBuilder names = new StringBuilder();
                        java.text.DateFormat when = java.text.DateFormat.getDateTimeInstance(java.text.DateFormat.MEDIUM, java.text.DateFormat.SHORT);
                        for (int i = 0; i < newer.size() && i < 6; i++) {
                            File f = newer.get(i);
                            names.append("\n").append(from.toURI().relativize(f.toURI()).getPath()).append(": ")
                                 .append(when.format(new java.util.Date(f.lastModified()))).append(" here, ")
                                 .append(when.format(new java.util.Date(target(from, to, f).lastModified()))).append(" there");
                        }
                        if (newer.size() > 6) names.append("\n... and ").append(newer.size() - 6).append(" more");
                        progress.hide();
                        dialog().setTitle(title())
                            .setMessage(newer.size() + " files in " + to + " are older than the ones being copied (if the save is one of "
                                        + "them, the progress there is older):" + names + "\n\nReplace them with the newer ones? The "
                                        + "replaced files are kept beside them as .bak. Or keep what is there and copy only what is missing.")
                            .setCancelable(false)
                            .setPositiveButton("Replace", new DialogInterface.OnClickListener() {
                                public void onClick(DialogInterface d, int w) { progress.show(); copyAll(from, to, files, true); }
                            })
                            .setNegativeButton("Keep what's there", new DialogInterface.OnClickListener() {
                                public void onClick(DialogInterface d, int w) { progress.show(); copyAll(from, to, files, false); }
                            })
                            .setNeutralButton("Cancel", new DialogInterface.OnClickListener() {
                                public void onClick(DialogInterface d, int w) { progress.dismiss(); end(CANCELLED); }
                            })
                            .show();
                    }
                });
            }
        }, "files folder").start();
    }

    private static File target(File from, File to, File f) {
        return new File(to, from.toURI().relativize(f.toURI()).getPath());
    }

    private static boolean sameContent(File a, File b) {
        if (a.length() != b.length()) return false;
        byte[] x = new byte[1 << 16], y = new byte[1 << 16];
        try (InputStream p = new java.io.FileInputStream(a); InputStream q = new java.io.FileInputStream(b)) {
            for (int n; (n = p.read(x)) > 0; ) {
                int m = 0;
                while (m < n) { int r = q.read(y, m, n - m); if (r <= 0) return false; m += r; }
                for (int i = 0; i < n; i++) if (x[i] != y[i]) return false;
            }
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    // replace: files there already that are older than the ones here are replaced (kept as .bak); otherwise only what
    // is missing there is copied
    private void copyAll(final File from, final File to, final List<File> files, final boolean replace) {
        new Thread(new Runnable() {
            @Override public void run() {
                String error = null;
                final int[] counts = new int[3];  // copied, kept, replaced
                final boolean existing = new File(to, "mhgurecomp.ini").isFile();
                try {
                    long total = 0;
                    for (File f : files) total += f.length();
                    long done = 0;
                    byte[] buf = new byte[1 << 16];
                    for (File f : files) {
                        if (stop) throw new IOException("stopped");
                        File out = target(from, to, f);
                        done += f.length();
                        boolean replacing = false;
                        if (out.exists()) {
                            replacing = replace && out.isFile() && f.lastModified() > out.lastModified() + 2000 && !sameContent(f, out);
                            if (!replacing) { counts[1]++; continue; }
                        }
                        File part = new File(out.getPath() + ".part");
                        try (InputStream in = new java.io.FileInputStream(f)) { copy(in, part, buf); }
                        part.setLastModified(f.lastModified());  // (so the newer one stays newer)
                        if (replacing && !out.renameTo(backupOf(out))) { part.delete(); throw new IOException("can't keep " + out + " as .bak"); }
                        if (!part.renameTo(out)) { part.delete(); throw new IOException("can't write " + out); }
                        counts[replacing ? 2 : 0]++;
                        show("Copying the app's files: " + (total > 0 ? done * 100 / total : 100) + "% (" + f.getName() + ")");
                    }
                    pointGameFolder(from, to);
                } catch (Exception e) {
                    error = stop ? null : "The copy failed (" + e.getMessage() + "). The app keeps its files where they are. What was "
                        + "copied is left in " + to + (counts[2] > 0 ? ", and the " + counts[2] + " files it replaced there are kept beside "
                        + "them as .bak." : ".");
                }
                final String err = error;
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        progress.dismiss();
                        if (stop) { end(CANCELLED); return; }
                        if (err != null) { fail(err); return; }
                        picked = to.getPath();
                        done((existing && mode == FILES_FOLDER ? "The app's files from before were found in " + to + " and are used. " : "")
                             + counts[0] + " files copied" + (counts[2] > 0 ? ", " + counts[2] + " older ones replaced (kept as .bak)" : "")
                             + (counts[1] > 0 ? ", " + counts[1] + " already there kept" : "")
                             + ". The app's files are in " + to + " from now on."
                             + (closes ? " The app closes now: start it again to play." : ""));
                    }
                });
            }
        }, "files folder").start();
    }

    // A name for keeping out beside it: x.bak, or x.2.bak on if an earlier replace left one (never written over)
    private static File backupOf(File out) {
        File bak = new File(out.getPath() + ".bak");
        for (int i = 2; bak.exists(); i++) bak = new File(out.getPath() + "." + i + ".bak");
        return bak;
    }

    private void list(File dir, boolean top, List<File> out) {
        File[] in = dir.listFiles();
        if (in == null) return;
        for (File f : in) {
            if (top && !COPIED.contains(f.getName())) continue;
            if (f.getName().endsWith(".part") || f.getName().endsWith(".bak")) continue;
            if (f.isDirectory()) list(f, false, out);
            else if (f.isFile()) out.add(f);
        }
    }

    // The game files stay where they are (in from's data/): the settings in to point at them, unless to has game files
    // of its own or its settings name a game files folder already.
    private static void pointGameFolder(File from, File to) throws IOException {
        if (!new File(from, "data/exefs/main").isFile() || new File(to, "data/exefs/main").isFile()) return;
        File ini = new File(to, "mhgurecomp.ini");
        List<String> lines = new ArrayList<>();
        if (ini.isFile()) {
            try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(ini))) {
                for (String l; (l = r.readLine()) != null; ) lines.add(l);
            }
        }
        String value = new File(from, "data").getPath();
        int section = -1;
        for (int i = 0; i < lines.size(); i++) {
            String t = lines.get(i).trim();
            if (t.equalsIgnoreCase("[Android]")) section = i;
            if (t.regionMatches(true, 0, "GameFolder", 0, 10) && t.substring(10).trim().startsWith("=")) {
                String v = t.substring(t.indexOf('=') + 1).replaceAll("[;#].*", "").trim();
                if (!v.isEmpty()) return;  // (a folder of the player's already)
                lines.set(i, "GameFolder = " + value);
                write(ini, lines);
                return;
            }
        }
        if (section < 0) { lines.add(""); lines.add("[Android]"); section = lines.size() - 1; }
        lines.add(section + 1, "GameFolder = " + value);
        write(ini, lines);
    }

    private static void write(File f, List<String> lines) throws IOException {
        File part = new File(f.getPath() + ".part");
        try (java.io.Writer w = new java.io.OutputStreamWriter(new FileOutputStream(part), "UTF-8")) {
            for (String l : lines) w.write(l + "\n");
        }
        if (!part.renameTo(f)) { part.delete(); throw new IOException("can't write " + f); }
    }

    // ------------------------------------------------------------------ save
    private String importSave(Intent data) throws IOException {
        List<Uri> picked = new ArrayList<>();
        if (data.getData() != null) picked.add(data.getData());
        ClipData clip = data.getClipData();
        if (clip != null)
            for (int i = 0; i < clip.getItemCount(); i++)
                if (!picked.contains(clip.getItemAt(i).getUri())) picked.add(clip.getItemAt(i).getUri());
        Map<String, Uri> files = new HashMap<>();
        for (Uri u : picked) {
            String name = null;
            long size = -1;
            try (Cursor c = getContentResolver().query(u, new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE}, null, null, null)) {
                if (c != null && c.moveToFirst()) {
                    name = c.getString(0);
                    if (!c.isNull(1)) size = c.getLong(1);
                }
            }
            // (system and system_backup; a download may have become "system (1)" or "system.bin")
            String as = name == null ? null : name.toLowerCase(Locale.ROOT).startsWith("system")
                ? (name.toLowerCase(Locale.ROOT).contains("backup") ? "system_backup" : "system") : null;
            if (as == null) return "\"" + name + "\" isn't a save file: pick the files named system and system_backup.";
            if (size >= 0 && size != SAVE_SIZE)
                return "\"" + name + "\" isn't a Monster Hunter Generations Ultimate save (" + size + " bytes, a save has " + SAVE_SIZE + ").";
            if (files.containsKey(as)) return "Two of the files picked are both the save's " + as + " file: pick one of each.";
            files.put(as, u);
        }
        if (!files.containsKey("system")) return "Pick the save's system file too (system_backup alone isn't enough).";

        File save = new File(dest), part = new File(save.getParentFile(), save.getName() + ".import.part");
        delete(part);
        part.mkdirs();
        byte[] buf = new byte[1 << 16];
        try {
            for (Map.Entry<String, Uri> f : files.entrySet()) {
                long n = 0;
                try (InputStream in = getContentResolver().openInputStream(f.getValue());
                     OutputStream out = new FileOutputStream(new File(part, f.getKey()))) {
                    if (in == null) throw new IOException("can't read the " + f.getKey() + " file");
                    for (int r; (r = in.read(buf)) > 0; n += r) out.write(buf, 0, r);
                }
                if (n != SAVE_SIZE) throw new IOException("the " + f.getKey() + " file isn't a save (" + n + " bytes)");
            }
            if (save.exists()) {
                String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date());
                File keep = new File(save.getParentFile(), save.getName() + ".before-import-" + stamp);
                if (!save.renameTo(keep)) throw new IOException("can't move the current save aside");
            }
            if (!part.renameTo(save)) throw new IOException("can't move the save into " + save);
        } catch (IOException e) {
            delete(part);
            throw e;
        }
        return null;
    }

    // ------------------------------------------------------------------ files
    private static void delete(File f) {
        File[] in = f.listFiles();
        if (in != null) for (File i : in) delete(i);
        f.delete();
    }

    private static long size(File f) {
        File[] in = f.listFiles();
        if (in == null) return f.length();
        long n = 0;
        for (File i : in) n += size(i);
        return n;
    }

    private static String gb(long n) { return String.format(Locale.ROOT, "%.1f GB", n / 1e9); }

    // The Vulkan driver screen (mode DRIVERS, the settings' Android tab): the system driver or one of the drivers in the
    // app's internal drivers/ folder, and importing a driver from a .zip the player picks (unpacked straight into that
    // folder). The choice and its file's SHA-256 go into the app's private preferences (MHGUActivity.approveDriver),
    // checked at the next start; the app then restarts (RestartActivity). The visible files folder is not used for
    // drivers: other apps can write it, and a driver is native code the game runs.
    private File driversDir() {
        File d = MHGUActivity.driversHome(this);
        if (!d.isDirectory()) d.mkdirs();
        return d;
    }

    private static String firstSo(File dir) {
        File[] f = dir.listFiles();
        if (f == null) return null;
        for (File x : f) if (x.isFile() && x.getName().endsWith(".so")) return x.getAbsolutePath();
        return null;
    }

    private List<File> driverDirs() {
        List<File> out = new ArrayList<>();
        File[] f = driversDir().listFiles();
        if (f != null) for (File x : f) if (x.isDirectory() && !x.getName().startsWith(".") && firstSo(x) != null) out.add(x);
        java.util.Collections.sort(out, new java.util.Comparator<File>() {
            @Override public int compare(File a, File b) { return a.getName().compareToIgnoreCase(b.getName()); }
        });
        return out;
    }

    private void driversDialog() {
        final List<File> dirs = driverDirs();
        final String current = MHGUActivity.chosenDriver(this);
        final String[] items = new String[dirs.size() + 2];
        items[0] = "System driver (default)";
        int checked = 0;
        for (int i = 0; i < dirs.size(); i++) {
            items[i + 1] = dirs.get(i).getName();
            if (!current.isEmpty() && new File(current).getParentFile() != null
                && new File(current).getParentFile().getName().equals(dirs.get(i).getName())) checked = i + 1;
        }
        items[items.length - 1] = "Import driver (.zip)...";
        AlertDialog d = dialog().setTitle("Vulkan driver")
            .setSingleChoiceItems(items, checked, new DialogInterface.OnClickListener() {
                @Override public void onClick(DialogInterface dialog, int which) {
                    if (which == items.length - 1) { dialog.dismiss(); pickDriverZip(); return; }
                    try {
                        if (which == 0) MHGUActivity.forgetDriver(ImportActivity.this);
                        else MHGUActivity.approveDriver(ImportActivity.this, new File(firstSo(dirs.get(which - 1))));
                        dialog.dismiss();
                        dialog().setTitle("Vulkan driver").setMessage((which == 0 ? "The system driver is set." : "The driver "
                                + items[which] + " is set.") + " The app restarts now to use it.")
                            .setCancelable(false).setPositiveButton("OK", new DialogInterface.OnClickListener() {
                                @Override public void onClick(DialogInterface d2, int w2) { restartApp(); }
                            }).show();
                    } catch (Exception e) {
                        dialog.dismiss();
                        fail("Can't save the choice: " + e.getMessage());
                    }
                }
            })
            .setNegativeButton("Cancel", on(CANCELLED))
            .create();
        d.show();
    }

    private void pickDriverZip() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("application/zip");
        i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {"application/zip", "application/octet-stream"});
        try {
            startActivityForResult(i, PICK_DRIVER);
        } catch (Exception e) {
            fail("No file picker: " + e.getMessage());
        }
    }

    private void driverZipPicked(final Uri src) {
        progress = dialog().setTitle("Vulkan driver").setMessage("Unpacking the driver...").setNegativeButton("Stop", null).show();
        progress.getButton(AlertDialog.BUTTON_NEGATIVE).setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { stop = true; }
        });
        new Thread(new Runnable() {
            @Override public void run() {
                String error = null, so = null, name = "driver";
                try {
                    name = safeName(displayName(src).replaceAll("(?i)\\.zip$", ""));
                    if (name.isEmpty()) name = "driver";
                    File dir = new File(driversDir(), name);
                    File part = new File(driversDir(), ".import.part");
                    delete(part);
                    part.mkdirs();
                    long total = 0;
                    byte[] buf = new byte[1 << 16];
                    try (ZipInputStream z = new ZipInputStream(getContentResolver().openInputStream(src))) {
                        for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                            if (stop) throw new IOException("stopped");
                            String n = clean(e.getName());
                            if (e.isDirectory() || n == null) continue;
                            File out = new File(part, n);
                            copy(z, out, buf);
                            total += out.length();
                            if (total > (512L << 20)) throw new IOException("the zip is larger than 512 MB");
                        }
                    }
                    if (firstSo(part) == null) throw new IOException("there is no .so file in the zip");
                    delete(dir);
                    if (!part.renameTo(dir)) throw new IOException("can't move the driver into " + driversDir());
                    so = firstSo(dir);
                    new File(so).setReadable(true, false);  // (as the copies made at each start before were)
                    MHGUActivity.approveDriver(ImportActivity.this, new File(so));
                } catch (Exception e) {
                    error = stop ? "stopped" : "The driver could not be unpacked: " + e.getMessage();
                } finally {
                    delete(new File(driversDir(), ".import.part"));
                }
                final String err = error, shown = name;
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        progress.dismiss();
                        if (err != null) { fail(err); return; }
                        done("The driver " + shown + " is in and set. The app closes: start it again to use it.");
                    }
                });
            }
        }, "driver-import").start();
    }
}
