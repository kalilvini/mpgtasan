// The co-op mod's text box on Android: an AlertDialog with an EditText, built and shown on the UI thread, so the phone's
// keyboard attaches to it (UE's own text dialog left the keyboard behind it). Loaded from libcoop.so (InMemoryDexClassLoader).
package net.sacoop;

import android.app.Activity;
import android.app.AlertDialog;
import android.text.InputType;
import android.view.Gravity;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;

public final class TextInput {
    static native void onResult(boolean ok, String text);

    // the clipboard's text, "" when none (the Paste button of the co-op window: invite codes are copied, not typed)
    public static String clipboard(Activity a) {
        android.content.ClipboardManager cm = (android.content.ClipboardManager) a.getSystemService(android.content.Context.CLIPBOARD_SERVICE);
        android.content.ClipData c = cm != null ? cm.getPrimaryClip() : null;
        CharSequence t = c != null && c.getItemCount() > 0 ? c.getItemAt(0).coerceToText(a) : null;
        return t != null ? t.toString() : "";
    }

    // type: 0 text, 1 digits, 4 password (as Input::EditText)
    public static void show(final Activity a, final String text, final int type, final String hint, final String ok, final String cancel) {
        a.runOnUiThread(new Runnable() {
            public void run() {
                final EditText e = new EditText(a);
                e.setSingleLine(true);
                e.setText(text);
                e.setSelection(text.length());
                e.setHint(hint);
                e.setInputType(type == 1 ? InputType.TYPE_CLASS_NUMBER
                        : type == 4 ? InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD
                        : InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
                e.setImeOptions(EditorInfo.IME_ACTION_DONE);
                final boolean[] done = {false};
                final AlertDialog d = new AlertDialog.Builder(a)
                        .setView(e)
                        .setPositiveButton(ok, (dlg, w) -> { done[0] = true; onResult(true, e.getText().toString()); })
                        .setNegativeButton(cancel, (dlg, w) -> { done[0] = true; onResult(false, ""); })
                        .create();
                d.setOnDismissListener(dlg -> { if (!done[0]) { done[0] = true; onResult(false, ""); } });
                e.setOnEditorActionListener((v, action, ev) -> {
                    if (done[0]) return true;
                    done[0] = true;
                    onResult(true, e.getText().toString());
                    d.dismiss();
                    return true;
                });
                d.getWindow().setGravity(Gravity.TOP);
                d.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE
                        | WindowManager.LayoutParams.SOFT_INPUT_ADJUST_PAN);
                d.show();
                e.requestFocus();
            }
        });
    }
}
