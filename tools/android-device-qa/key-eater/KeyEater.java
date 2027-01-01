package me.totb.keyeater;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.inputmethodservice.InputMethodService;
import android.os.Build;
import android.util.Log;
import android.view.KeyEvent;
import android.view.View;
import android.view.inputmethod.InputConnection;
import android.widget.TextView;

/**
 * A keyboard app for the test of a real keyboard (run.mjs, `keyboard`): it keeps every letter for itself, as one that makes Hangul of
 * them does, whether a text field is open or not. Android gives a key to the keyboard app before the app on the screen gets it.
 * It types into the open text field what a test sends it: am broadcast -a me.totb.keyeater.TYPE --es text <words>.
 */
public class KeyEater extends InputMethodService {
    private final BroadcastReceiver typist = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            InputConnection field = getCurrentInputConnection();
            Log.i("KeyEater", "typed " + (field != null && field.commitText(intent.getStringExtra("text"), 1)));
        }
    };

    @Override public void onCreate() {
        super.onCreate();
        IntentFilter type = new IntentFilter("me.totb.keyeater.TYPE");
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(typist, type, Context.RECEIVER_EXPORTED); else registerReceiver(typist, type);
    }

    @Override public void onDestroy() { unregisterReceiver(typist); super.onDestroy(); }

    private static boolean letter(int code) { return code >= KeyEvent.KEYCODE_A && code <= KeyEvent.KEYCODE_Z; }

    @Override public View onCreateInputView() {
        TextView view = new TextView(this);
        view.setText("Key eater");
        return view;
    }

    @Override public boolean onKeyDown(int code, KeyEvent event) {
        if (!letter(code)) return super.onKeyDown(code, event);
        Log.i("KeyEater", "kept " + KeyEvent.keyCodeToString(code) + (getCurrentInputConnection() == null ? " without" : " with") + " a text field");
        return true;
    }

    @Override public boolean onKeyUp(int code, KeyEvent event) { return letter(code) || super.onKeyUp(code, event); }
}
