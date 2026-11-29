package uk.kevinkaye.keystone.watch;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.view.MotionEvent;

/** The watch face for Keystone: ready, live, tuner. Tap the screen for the tuner. */
public final class WatchActivity extends Activity {
    private WatchView view;
    private float downX, downY;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        // the screen no longer stays on all the time: WatchView keeps it on while live,
        // on the tuner or updating, and lets it sleep like any other app otherwise (0.6.14)
        view = new WatchView(this);
        view.setOnTouchListener((v, e) -> {
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN) { downX = e.getX(); downY = e.getY(); }
            return false;
        });
        view.setOnClickListener(v -> {
            if (view.tap(downX, downY)) return;   // the update screens (0.6.6)
            WristService s = WristService.running;
            if (s == null) { wake(); return; }      // asleep: look for Keystone again (0.6.14)
            if (WristService.STATE.connected) s.toggleTuner();
        });
        setContentView(view);
        if (checkSelfPermission("android.permission.POST_NOTIFICATIONS") != PackageManager.PERMISSION_GRANTED)
            requestPermissions(new String[] { "android.permission.POST_NOTIFICATIONS" }, 1);
        wake();
    }

    /** Start looking for Keystone, or carry on if it already is. */
    private void wake() {
        WristService.STATE.asleep = false;
        startForegroundService(new Intent(this, WristService.class));
    }

    @Override
    protected void onResume() {
        super.onResume();
        // opening the app again after it went to sleep looks for Keystone again
        if (WristService.running == null && WristService.STATE.asleep) wake();
        view.start();
    }

    @Override
    protected void onPause() {
        view.stop();
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        // swiped away: the link stops too, so the watch isn't left streaming in a bag
        if (isFinishing()) stopService(new Intent(this, WristService.class));
        super.onDestroy();
    }
}
