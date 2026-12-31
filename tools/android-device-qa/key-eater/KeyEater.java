package me.totb.keyeater;

import android.inputmethodservice.InputMethodService;
import android.util.Log;
import android.view.KeyEvent;
import android.view.View;
import android.widget.TextView;

/**
 * A keyboard app for the test of a real keyboard (run.mjs, `keyboard`): it keeps every letter for itself, as one that makes Hangul of
 * them does, whether a text field is open or not. Android gives a key to the keyboard app before the app on the screen gets it.
 */
public class KeyEater extends InputMethodService {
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
