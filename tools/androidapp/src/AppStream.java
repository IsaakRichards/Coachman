// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shows an Android app (Waze) on a hidden display of the car screen's size and streams it.
// Runs inside Sailfish's Android support with app_process, as Android's "shell" user.
//
// AppSupport hands every window to Sailfish itself and never composes virtual displays, so
// nothing arrives on a virtual display's own surface. Asking the window manager for a picture
// of that display does work; each one is drawn into the hardware encoder.
//
//   AppStream <width> <height> <x> <y> <w> <h> <dpi> <fps> <package/activity>
//             the video's size, then where in it the app goes
//   stdout: records of type (1 byte), length (4, big endian), payload
//             1 = H.264 SPS and PPS, 2 = picture, 3 = key picture, 4 = log text,
//             5 = "1" once a text field takes typing, "0" once none does (looked up after touches)
//   stdin:  lines: down|move|up|cancel <x> <y> (in the app), back, key (send a key picture),
//             page <x> <y> <w> <h> <dpi> (the app's new place and size),
//             text <UTF-8 in hex>, code <66 enter or 67 delete>,
//             show, hide (make no pictures; the app carries on), quit,
//             overlay <length> and that many bytes of PNG, the video's size, drawn on top
//
// Setting up a Context without an app follows scrcpy's server (Apache-2.0).
import android.content.*;
import android.graphics.*;
import android.hardware.HardwareBuffer;
import android.hardware.display.*;
import android.media.*;
import android.os.*;
import android.view.*;
import java.io.*;
import java.lang.reflect.*;
import java.nio.ByteBuffer;
import java.util.concurrent.Semaphore;

public final class AppStream {
    private static DataOutputStream out;
    private static volatile boolean quit, shown = true;
    private static volatile Bitmap overlay;
    private static volatile Rect page;
    private static VirtualDisplay screen;
    private static String app;
    private static boolean typing;
    private static final Semaphore touched = new Semaphore(0);
    private static final Semaphore wake = new Semaphore(0);
    private static volatile MediaCodec encoder;
    private static Object input; private static Method inject;
    private static int display; private static long downTime;

    private static synchronized void record(int type, byte[] data) {
        try { out.writeByte(type); out.writeInt(data.length); out.write(data); out.flush(); }
        catch (IOException e) { quit = true; } // nobody is watching any more
    }
    private static void log(String s) { record(4, s.getBytes()); }

    private static final class ShellContext extends ContextWrapper {
        ShellContext(Context base) { super(base); }
        @Override public String getPackageName() { return "com.android.shell"; }
        @Override public String getOpPackageName() { return "com.android.shell"; }
        @Override public AttributionSource getAttributionSource() {
            return new AttributionSource.Builder(2000).setPackageName("com.android.shell").build();
        }
        @Override public Context getApplicationContext() { return this; }
    }

    private static void set(Class<?> c, Object o, String field, Object value) throws Exception {
        Field f = c.getDeclaredField(field); f.setAccessible(true); f.set(o, value);
    }

    private static Context systemContext() throws Exception {
        Class<?> at = Class.forName("android.app.ActivityThread");
        Constructor<?> c = at.getDeclaredConstructor(); c.setAccessible(true);
        Object thread = c.newInstance();
        set(at, null, "sCurrentActivityThread", thread);
        set(at, thread, "mSystemThread", true);
        Constructor<?> cc = Class.forName("android.app.ConfigurationController")
                .getDeclaredConstructor(Class.forName("android.app.ActivityThreadInternal"));
        cc.setAccessible(true);
        set(at, thread, "mConfigurationController", cc.newInstance(thread));
        Method m = at.getDeclaredMethod("getSystemContext"); m.setAccessible(true);
        return (Context) m.invoke(thread);
    }

    public static void main(String[] a) {
        int status = 0;
        try {
            // Keep our stdout for records; what native libraries print goes to stderr.
            FileDescriptor mine = android.system.Os.dup(FileDescriptor.out);
            android.system.Os.dup2(FileDescriptor.err, 1);
            out = new DataOutputStream(new BufferedOutputStream(new FileOutputStream(mine), 1 << 16));
            if (android.os.Process.myUid() == 0) { android.system.Os.setgid(2000); android.system.Os.setuid(2000); }
            stream(Integer.parseInt(a[0]), Integer.parseInt(a[1]), Integer.parseInt(a[2]), Integer.parseInt(a[3]),
                    Integer.parseInt(a[4]), Integer.parseInt(a[5]), Integer.parseInt(a[6]), Integer.parseInt(a[7]), a[8]);
        } catch (Throwable t) {
            StringWriter w = new StringWriter(); t.printStackTrace(new PrintWriter(w));
            if (out != null) log("stopped: " + w);
            status = 1;
        }
        System.exit(status);
    }

    private static MediaCodec openEncoder(int w, int h, int fps) throws Exception {
        MediaCodec c = MediaCodec.createEncoderByType("video/avc");
        for (int profile : new int[] {MediaCodecInfo.CodecProfileLevel.AVCProfileConstrainedBaseline, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline, 0}) {
            MediaFormat f = MediaFormat.createVideoFormat("video/avc", w, h);
            f.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
            f.setInteger(MediaFormat.KEY_BIT_RATE, w * h >= 1280 * 720 ? 4000000 : 2500000);
            f.setInteger(MediaFormat.KEY_FRAME_RATE, fps);
            f.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2);
            f.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
            if (profile != 0) {
                f.setInteger(MediaFormat.KEY_PROFILE, profile);
                f.setInteger(MediaFormat.KEY_LEVEL, MediaCodecInfo.CodecProfileLevel.AVCLevel31);
            }
            try { c.configure(f, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE); log("encoder " + c.getName() + ", profile " + profile); return c; }
            catch (Exception e) { log("encoder profile " + profile + ": " + e); c.reset(); }
        }
        throw new IOException("no H.264 encoder");
    }

    private static void drain(MediaCodec c) {
        MediaCodec.BufferInfo bi = new MediaCodec.BufferInfo();
        try {
            while (!quit) {
                int i = c.dequeueOutputBuffer(bi, 100000);
                if (i < 0) continue;
                ByteBuffer b = c.getOutputBuffer(i); byte[] d = new byte[bi.size];
                b.position(bi.offset); b.get(d); c.releaseOutputBuffer(i, false);
                if (d.length == 0) continue;
                record((bi.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0 ? 1 : (bi.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0 ? 3 : 2, d);
            }
        } catch (IllegalStateException e) { if (!quit) { log("encoder stopped: " + e); quit = true; } }
    }

    private static void send(InputEvent e) throws Exception {
        InputEvent.class.getMethod("setDisplayId", int.class).invoke(e, display);
        inject.invoke(input, e, 0); // don't wait for the app
    }

    // Whether the app's focused view takes text, from the input method service's own report.
    private static void watchTyping() {
        while (!quit) {
            try {
                touched.acquire(); Thread.sleep(350); touched.drainPermits();
                for (int look = 0; look < 3 && !quit; look++) { // fields may be slow to open
                    java.lang.Process p = new ProcessBuilder("/system/bin/dumpsys", "-t", "2", "input_method").redirectErrorStream(true).start();
                    boolean now = false, decided = false; String type = null;
                    try (BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream()))) {
                        for (String l; (l = r.readLine()) != null; ) {
                            int i = l.indexOf("inputType=0x");
                            if (i >= 0) type = l.substring(i + 12).split("[^0-9a-f]", 2)[0];
                            if (!decided && type != null && l.contains("packageName=" + app)) { decided = true; now = !type.matches("0*"); }
                        }
                    }
                    if (now != typing) { typing = now; record(5, (now ? "1" : "0").getBytes()); log("text field: " + (now ? "yes" : "no")); break; }
                    Thread.sleep(500);
                }
            } catch (InterruptedException e) { return; }
            catch (Exception e) { log("text field: " + e); }
        }
    }

    private static void requestKey() {
        Bundle b = new Bundle(); b.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
        MediaCodec c = encoder; if (c != null) c.setParameters(b);
    }

    private static String line(InputStream in) throws IOException {
        StringBuilder s = new StringBuilder();
        for (int c; (c = in.read()) != '\n'; ) { if (c < 0 || s.length() > 200) return null; s.append((char) c); }
        return s.toString();
    }

    private static Rect place(int vw, int vh, int x, int y, int w, int h, int dpi) {
        if (x < 0 || y < 0 || x + w > vw || y + h > vh || w < 240 || h < 240 || dpi < 80 || dpi > 640) throw new IllegalArgumentException("size");
        return new Rect(x, y, x + w, y + h);
    }

    private static void commands(int vw, int vh) {
        try (DataInputStream r = new DataInputStream(new BufferedInputStream(System.in))) {
            for (String l; !quit && (l = line(r)) != null; ) {
                String[] p = l.trim().split(" "); long now = SystemClock.uptimeMillis();
                try {
                    switch (p[0]) {
                    case "quit": quit = true; break;
                    case "key": requestKey(); break;
                    case "code": case "text": {
                        KeyEvent[] keys;
                        if (p[0].equals("code")) {
                            int code = Integer.parseInt(p[1]);
                            if (code != KeyEvent.KEYCODE_ENTER && code != KeyEvent.KEYCODE_DEL) break;
                            keys = new KeyEvent[] {new KeyEvent(KeyEvent.ACTION_DOWN, code), new KeyEvent(KeyEvent.ACTION_UP, code)};
                        } else {
                            byte[] b = new byte[p[1].length() / 2];
                            for (int i = 0; i < b.length; i++) b[i] = (byte) Integer.parseInt(p[1].substring(2 * i, 2 * i + 2), 16);
                            keys = KeyCharacterMap.load(KeyCharacterMap.VIRTUAL_KEYBOARD).getEvents(new String(b, "UTF-8").toCharArray());
                            if (keys == null) { log("no key for that character"); break; }
                        }
                        for (KeyEvent k : keys)
                            send(new KeyEvent(now, now, k.getAction(), k.getKeyCode(), 0, k.getMetaState(), KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD));
                        break;
                    }
                    case "page": {
                        int[] n = new int[5]; for (int i = 0; i < 5; i++) n[i] = Integer.parseInt(p[i + 1]);
                        Rect r2 = place(vw, vh, n[0], n[1], n[2], n[3], n[4]);
                        screen.resize(n[2], n[3], n[4]); page = r2;
                        break;
                    }
                    case "show": requestKey(); shown = true; wake.release(); break;
                    case "hide": shown = false; break;
                    case "overlay": {
                        int n = Integer.parseInt(p[1]);
                        if (n < 0 || n > 16 << 20) throw new IOException("overlay of " + n + " bytes");
                        byte[] png = new byte[n]; r.readFully(png);
                        overlay = BitmapFactory.decodeByteArray(png, 0, n);
                        break;
                    }
                    case "back":
                        for (int act = 0; act < 2; act++)
                            send(new KeyEvent(now, now, act, KeyEvent.KEYCODE_BACK, 0, 0, KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD));
                        break;
                    case "down": case "move": case "up": case "cancel": {
                        int act = p[0].equals("down") ? MotionEvent.ACTION_DOWN : p[0].equals("move") ? MotionEvent.ACTION_MOVE
                                : p[0].equals("up") ? MotionEvent.ACTION_UP : MotionEvent.ACTION_CANCEL;
                        if (act == MotionEvent.ACTION_DOWN) downTime = now;
                        else if (downTime == 0) break;
                        MotionEvent e = MotionEvent.obtain(downTime, now, act,
                                Math.max(0, Math.min(page.width() - 1, Float.parseFloat(p[1]))), Math.max(0, Math.min(page.height() - 1, Float.parseFloat(p[2]))), 0);
                        e.setSource(InputDevice.SOURCE_TOUCHSCREEN); send(e); e.recycle();
                        if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) { downTime = 0; touched.release(); }
                        break;
                    }
                    default: break;
                    }
                } catch (IOException e) { throw e;
                } catch (Exception e) { log("command " + p[0] + ": " + (e.getCause() != null ? e.getCause() : e)); }
            }
        } catch (IOException e) { }
        quit = true; wake.release();
    }

    private static void stream(int vw, int vh, int x, int y, int w, int h, int dpi, int fps, String app) throws Exception {
        if (vw > 1920 || vh > 1920 || fps < 1 || fps > 30) throw new IllegalArgumentException("size");
        page = place(vw, vh, x, y, w, h, dpi);
        Looper.prepareMainLooper();
        Context ctx = new ShellContext(systemContext());
        Class<?> im = Class.forName("android.hardware.input.InputManagerGlobal");
        input = im.getMethod("getInstance").invoke(null); inject = im.getMethod("injectInputEvent", InputEvent.class, int.class);

        Constructor<DisplayManager> dc = DisplayManager.class.getDeclaredConstructor(Context.class); dc.setAccessible(true);
        // public, presentation, own content, touch, rotates, destroy on removal, trusted, own group, always unlocked, own focus
        int flags = 1 | 2 | 8 | 1<<6 | 1<<7 | 1<<8 | 1<<10 | 1<<11 | 1<<12 | 1<<14;
        ImageReader unused = ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 2);
        VirtualDisplay vd = dc.newInstance(ctx).createVirtualDisplay("coachman", w, h, dpi, unused.getSurface(), flags);
        AppStream.app = app.split("/")[0]; screen = vd; display = vd.getDisplay().getDisplayId();

        MediaCodec c = openEncoder(vw, vh, fps); Surface target = c.createInputSurface(); c.start(); encoder = c;
        Thread d = new Thread(() -> drain(c), "drain"), in = new Thread(() -> commands(vw, vh), "commands"); in.setDaemon(true); d.start(); in.start();
        Thread watch = new Thread(AppStream::watchTyping, "typing"); watch.setDaemon(true); watch.start();

        java.lang.Process p = new ProcessBuilder("/system/bin/am", "start", "--display", "" + display, "-n", app).redirectErrorStream(true).start();
        try (BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream()))) { for (String l; (l = r.readLine()) != null; ) log(l); }

        Object wm = Class.forName("android.view.WindowManagerGlobal").getMethod("getWindowManagerService").invoke(null);
        Method capture = null; for (Method m : wm.getClass().getMethods()) if (m.getName().equals("captureDisplay") && m.getParameterCount() == 3) capture = m;
        Method listener = Class.forName("android.window.ScreenCapture").getMethod("createSyncCaptureListener");
        Method get = Class.forName("android.window.ScreenCapture$SynchronousScreenCaptureListener").getMethod("getBuffer"); get.setAccessible(true);
        Method asBitmap = null, buffer = null; Paint copy = new Paint(); copy.setBlendMode(BlendMode.SRC);
        long next = SystemClock.uptimeMillis(), report = next + 5000, since = next, spent = 0; int shownCount = 0, missed = 0, inARow = 0;
        while (!quit) {
            if (!shown) { wake.acquire(); wake.drainPermits(); next = SystemClock.uptimeMillis(); since = next; report = next + 5000; shownCount = missed = 0; spent = 0; continue; }
            long t = SystemClock.uptimeMillis(); if (t < next) { Thread.sleep(next - t); continue; }
            next = Math.max(next + 1000 / fps, t);
            Object l = listener.invoke(null); capture.invoke(wm, display, null, l); Object s = get.invoke(l);
            if (s == null) { missed++; if (++inARow > fps * 10) throw new IOException("the display gives no pictures"); continue; }
            inARow = 0;
            if (asBitmap == null) { asBitmap = s.getClass().getMethod("asBitmap"); buffer = s.getClass().getMethod("getHardwareBuffer"); asBitmap.setAccessible(true); buffer.setAccessible(true); }
            Bitmap b = (Bitmap) asBitmap.invoke(s); HardwareBuffer hb = (HardwareBuffer) buffer.invoke(s);
            if (b != null) {
                Canvas k = target.lockHardwareCanvas(); k.drawColor(Color.BLACK); k.drawBitmap(b, null, page, copy);
                Bitmap o = overlay; if (o != null) k.drawBitmap(o, 0, 0, null);
                target.unlockCanvasAndPost(k);
                b.recycle(); shownCount++;
            }
            if (hb != null) hb.close();
            long e = SystemClock.uptimeMillis(); spent += e - t;
            if (e >= report) { log(shownCount + " pictures in " + (e - since) + " ms, " + (shownCount > 0 ? spent / shownCount : 0) + " ms each, " + missed + " missed"); since = e; report = e + 30000; shownCount = missed = 0; spent = 0; }
        }
        d.join(500); encoder = null; c.release(); vd.release();
    }
}
