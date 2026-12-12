// The bottom screen of a dual-screen handheld ([Dual Screen] SecondDisplay; runtime/nvn/vulkan/second_display_android.c):
// a Presentation on a display other than the game's, holding a SurfaceView. Its Surface goes to the runtime, which puts
// the game's bottom picture on it, and its touches go back there for the panels.
// The display: any one Android offers for a presentation that the game's window isn't on, or the built-in screen when the
// game runs on another one (the AYN Thor counts its top screen as the external one). The runtime is told whether there
// is one (the settings menu greys the setting out without one), again whenever a display comes or goes.
// The Presentation's window never takes the focus, so the controller's keys stay with the game; it still gets touches.
// It goes while the activity is paused and comes back with it.
//   [Dual Screen] SwapScreens: the other way round, for devices whose second display is the top screen (the Retroid Dual
// Screen add-on: the handheld's own screen is display 0). An activity can't move to another display while it runs, so
// the windows stay where they are and their pictures swap: the Presentation's surface goes to the game's renderer, which
// draws the game there, and a SurfaceView over SDL's in the activity shows the bottom screen. SDL is told its window has
// the Presentation's size, and the Presentation's touches go to SDL's view, scaled to it: the game, its menus and the
// touch pointer follow the picture. The keys stay with the activity. Applied at once, both ways.
package io.github.morerokk.mhgurecomp;

import android.app.Activity;
import android.app.Presentation;
import android.content.Context;
import android.graphics.Matrix;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

final class DualScreen {
    private static final String TAG = "MHGURecomp";
    private static Activity activity;
    private static DisplayManager displays;
    private static final Handler ui = new Handler(Looper.getMainLooper());
    private static boolean wanted, swap, resumed, reported, reportedValue;
    private static Panel panel;          // the Presentation: the bottom screen, or (panel.game) the game's picture
    private static SurfaceView overlay;  // SwapScreens: the bottom screen over SDL's view in the activity
    private static SurfaceHolder hudHolder, gameHolder;  // the surfaces the runtime has now, for each
    private static int gameW, gameH;     // the game's surface on the Presentation, 0 none: SDL is told this size
    private static Display gameDisplay;

    static native void nativeAvailable(boolean yes);
    static native void nativeSurface(Surface surface, int width, int height);
    static native void nativeTouch(boolean down, float x, float y);
    static native void nativeGameSurface(Surface surface, int width, int height);

    // From MHGUActivity.onCreate, after SDL loaded the runtime (the native methods are in it).
    static void init(Activity a) {
        activity = a;
        displays = (DisplayManager) a.getSystemService(Context.DISPLAY_SERVICE);
        View sdl = MHGUActivity.sdlView();
        if (sdl instanceof SurfaceView) {
            // (after SDL's own callback: SDL tells itself its view's size when that surface changes, which while the game
            // is on the Presentation must stay the Presentation's)
            ((SurfaceView) sdl).getHolder().addCallback(new SurfaceHolder.Callback() {
                @Override public void surfaceCreated(SurfaceHolder h) {}
                @Override public void surfaceChanged(SurfaceHolder h, int format, int width, int height) {
                    if (gameW > 0) sdlSize(gameW, gameH, gameDisplay);
                }
                @Override public void surfaceDestroyed(SurfaceHolder h) {}
            });
        }
        if (displays == null) return;
        displays.registerDisplayListener(new DisplayManager.DisplayListener() {
            @Override public void onDisplayAdded(int id) { update(); }
            @Override public void onDisplayRemoved(int id) { update(); }
            @Override public void onDisplayChanged(int id) { update(); }
        }, ui);
        update();
    }

    static void resumed(boolean yes) {
        resumed = yes;
        update();
    }

    // The runtime ([Dual Screen] SecondDisplay and SwapScreens at the start, and after the settings menu's Save or its
    // screen swap going back): any thread.
    static void want(final boolean on, final boolean swapped) {
        ui.post(new Runnable() {
            @Override public void run() {
                wanted = on;
                swap = swapped;
                update();
            }
        });
    }

    // The display the game's window is on.
    private static int gameDisplay() {
        Display d = null;
        if (Build.VERSION.SDK_INT >= 30) {
            try { d = activity.getDisplay(); } catch (UnsupportedOperationException e) { d = null; }
        }
        if (d == null) d = activity.getWindowManager().getDefaultDisplay();
        return d != null ? d.getDisplayId() : Display.DEFAULT_DISPLAY;
    }

    // The display for the bottom screen, or null: one Android offers for presentations that isn't the game's, else the
    // built-in screen when the game is on another one.
    private static Display pick() {
        if (displays == null || activity == null) return null;
        int game = gameDisplay();
        Display builtin = null;
        for (Display d : displays.getDisplays()) {
            if (d.getDisplayId() == game || !d.isValid() || (d.getFlags() & Display.FLAG_PRIVATE) != 0) continue;
            if ((d.getFlags() & Display.FLAG_PRESENTATION) != 0) return d;
            if (d.getDisplayId() == Display.DEFAULT_DISPLAY) builtin = d;
        }
        return builtin;
    }

    private static void update() {
        if (activity == null) return;
        Display d = pick();
        boolean there = d != null;
        if (!reported || reportedValue != there) {
            reported = true;
            reportedValue = there;
            try {
                nativeAvailable(there);
            } catch (UnsatisfiedLinkError e) {
                reported = false;  // (the runtime isn't loaded yet: told at the next change)
            }
        }
        Display show = wanted && resumed ? d : null;
        boolean game = show != null && swap;
        if (panel != null && (show == null || panel.game != game || panel.getDisplay().getDisplayId() != show.getDisplayId())) {
            panel.dismiss();  // (its surface goes: surfaceDestroyed tells the runtime, and gives SDL its own size back)
            panel = null;
        }
        if (!game && overlay != null) {
            ViewGroup parent = (ViewGroup) overlay.getParent();
            if (parent != null) parent.removeView(overlay);  // (its surface goes: surfaceDestroyed tells the runtime)
            overlay = null;
        }
        if (show != null && panel == null && !activity.isFinishing()) {
            Panel p = new Panel(activity, show, game);
            try {
                p.show();
                panel = p;
                Log.i(TAG, (game ? "the game on display " : "bottom screen on display ") + show.getDisplayId() + " (" + show.getName() + ")");
            } catch (WindowManager.InvalidDisplayException e) {
                Log.w(TAG, "second screen: display " + show.getDisplayId() + " can't be used", e);
            }
        }
        if (game && panel != null && overlay == null) {
            overlay = hudView(activity);
            overlay.setZOrderMediaOverlay(true);  // (over SDL's surface, which shows nothing new while the game is away)
            overlay.setFocusable(false);
            activity.addContentView(overlay, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                                                                        ViewGroup.LayoutParams.MATCH_PARENT));
            Log.i(TAG, "bottom screen on the app's own screen");
        }
    }

    // The bottom screen's view: its surface to the runtime, its touches to the panels.
    private static SurfaceView hudView(Context c) {
        SurfaceView view = new SurfaceView(c);
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder h) {}
            @Override public void surfaceChanged(SurfaceHolder h, int format, int width, int height) {
                hudHolder = h;
                nativeSurface(h.getSurface(), width, height);
            }
            @Override public void surfaceDestroyed(SurfaceHolder h) {
                if (hudHolder != h) return;  // (another one has it already)
                hudHolder = null;
                nativeSurface(null, 0, 0);
            }
        });
        view.setOnTouchListener(new View.OnTouchListener() {
            @Override public boolean onTouch(View v, MotionEvent e) {
                int a = e.getActionMasked();
                // (one finger: the first one down; MHXX's panels take one touch at a time)
                boolean down = a != MotionEvent.ACTION_UP && a != MotionEvent.ACTION_CANCEL;
                nativeTouch(down, e.getX(0), e.getY(0));
                return true;
            }
        });
        return view;
    }

    // The game's view on the Presentation: its surface to the renderer (SDL told its size first), its touches to SDL.
    private static SurfaceView gameView(Context c, final Display d) {
        SurfaceView view = new SurfaceView(c);
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder h) {}
            @Override public void surfaceChanged(SurfaceHolder h, int format, int width, int height) {
                gameHolder = h;
                gameW = width;
                gameH = height;
                gameDisplay = d;
                sdlSize(width, height, d);
                nativeGameSurface(h.getSurface(), width, height);
            }
            @Override public void surfaceDestroyed(SurfaceHolder h) {
                if (gameHolder != h) return;
                gameHolder = null;
                gameW = gameH = 0;
                gameDisplay = null;
                View sdl = MHGUActivity.sdlView();
                if (sdl != null && sdl.getWidth() > 0 && sdl.getHeight() > 0) sdlSize(sdl.getWidth(), sdl.getHeight(), null);
                nativeGameSurface(null, 0, 0);  // (returns once the renderer is back on SDL's window)
            }
        });
        view.setOnTouchListener(new View.OnTouchListener() {
            @Override public boolean onTouch(View v, MotionEvent e) {
                View sdl = MHGUActivity.sdlView();
                if (!(sdl instanceof View.OnTouchListener) || sdl.getWidth() < 2 || sdl.getHeight() < 2 || v.getWidth() < 2 || v.getHeight() < 2)
                    return true;
                // (SDL makes a touch's place a fraction of its own view's size, then a place in its window, which has this
                // view's size now: so the touch is scaled to SDL's view and lands where it was on this one)
                MotionEvent m = MotionEvent.obtain(e);
                Matrix scale = new Matrix();
                scale.setScale((sdl.getWidth() - 1f) / (v.getWidth() - 1f), (sdl.getHeight() - 1f) / (v.getHeight() - 1f));
                m.transform(scale);
                ((View.OnTouchListener) sdl).onTouch(sdl, m);
                m.recycle();
                return true;
            }
        });
        return view;
    }

    // SDL's window size (what the game renders at and places touches by): w x h on display d, null the activity's.
    private static void sdlSize(int w, int h, Display d) {
        if (d == null) d = activity.getWindowManager().getDefaultDisplay();
        int dw = w, dh = h;
        float density = 1, rate = 60;
        if (d != null) {
            DisplayMetrics real = new DisplayMetrics();
            d.getRealMetrics(real);
            dw = real.widthPixels;
            dh = real.heightPixels;
            density = real.densityDpi / 160f;
            rate = d.getRefreshRate();
        }
        try {
            SDLActivity.nativeSetScreenResolution(w, h, dw, dh, density, rate);
            SDLActivity.onNativeResize();
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "second screen: SDL not loaded", e);
        }
    }

    private static final class Panel extends Presentation {
        final boolean game;  // the game's picture (SwapScreens), else the bottom screen

        Panel(Activity a, Display d, boolean game) {
            super(a, d);
            this.game = game;
        }

        @Override
        protected void onCreate(Bundle saved) {
            super.onCreate(saved);
            Window w = getWindow();
            if (w != null) {
                w.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
                           | WindowManager.LayoutParams.FLAG_FULLSCREEN | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN);
                if (Build.VERSION.SDK_INT >= 28)
                    w.getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
                w.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                                                       | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
            }
            setContentView(game ? gameView(getContext(), getDisplay()) : hudView(getContext()));
            MHGUActivity.hideFromAccessibility(getWindow());  // (no green accessibility focus box on it either)
        }
    }
}
