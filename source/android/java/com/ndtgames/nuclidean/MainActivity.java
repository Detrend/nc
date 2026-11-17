package com.ndtgames.nuclidean;

// Entry activity. SDL's own classes must stay in org.libsdl.app (the JNI symbol prefix is hardcoded in SDL_android.c), but the activity may live anywhere:
// natives bind to the declaring class org/libsdl/app/SDLActivity, which this subclass inherits.
public class MainActivity extends org.libsdl.app.SDLActivity {
    @Override
    protected String[] getLibraries() {
        // Unlike desktop builds, we don't build multiple libraries, instead we just put everything into single libNuclideanAndroid.so.
        return new String[] { "NuclideanAndroid" };
    }

    @Override
    protected String[] getArguments() {
        // We can pass commandline arguments like this:
        //  adb shell am start -n com.ndtgames.nuclidean/.MainActivity --es nc_args "-gles -res_scale 0.1"
        String extra = getIntent().getStringExtra("nc_args");
        if (extra != null && !extra.isEmpty()) {
            return extra.split(" ");
        }
        // If no user-requested arguments, just use GL ES and ensure we render in lower resolution to get good performance.
        return new String[] { "-gles", "-res_scale", "0.5" };
    }
}
