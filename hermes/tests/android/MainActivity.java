package org.purehermes.test;
import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;
import java.io.*;
public class MainActivity extends Activity {
    static { com.facebook.soloader.nativeloader.NativeLoader.initIfUninitialized(new com.facebook.soloader.nativeloader.SystemDelegate()); System.loadLibrary("fbjni"); System.loadLibrary("test"); }
    static native String run(String path);
    public static void main(String[] args) {
        if (args.length != 1) throw new IllegalArgumentException("expected HBC fixture path");
        String result = run(args[0]);
        System.out.println(result);
        if (!result.startsWith("PASS HBC ")) System.exit(1);
    }

    private File copyAsset(String name) throws IOException {
        File file = new File(getFilesDir(), name);
        try (InputStream input = getAssets().open(name); OutputStream output = new FileOutputStream(file)) {
            byte[] bytes = new byte[8192];
            int count;
            while ((count = input.read(bytes)) != -1) output.write(bytes, 0, count);
        }
        return file;
    }

    @Override public void onCreate(Bundle bundle) {
        super.onCreate(bundle);
        TextView view = new TextView(this); setContentView(view);
        try {
            File file = copyAsset("fixture.hbc");
            for (String asset : getAssets().list("")) {
                if (asset.equals("root-probe.hbc")) copyAsset(asset);
            }
            String result=run(file.getAbsolutePath());
            android.util.Log.i("PurehermesTest", result); view.setText(result);
        } catch(Exception error) { view.setText(error.toString()); android.util.Log.e("PurehermesTest","FAIL",error); }
    }
}
