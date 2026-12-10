package io.github.morerokk.mhgurecomp;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;

// Restarts the app (after a Vulkan driver was chosen: the driver is opened when the renderer starts). This activity runs
// in its own process (see the manifest), so it survives ending the app's: it kills that process, then starts the app.
public class RestartActivity extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        final int pid = getIntent().getIntExtra("pid", 0);
        if (pid > 0 && pid != Process.myPid()) Process.killProcess(pid);
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                Intent launch = getPackageManager().getLaunchIntentForPackage(getPackageName());
                if (launch != null) {
                    launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                    startActivity(launch);
                }
                finish();
                new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                    @Override public void run() { Process.killProcess(Process.myPid()); }
                }, 1500);
            }
        }, 500);
    }
}
