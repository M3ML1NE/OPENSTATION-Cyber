import android.content.Context;
import android.media.*;
import android.os.*;
import java.lang.reflect.*;
class Dual {
  static Context ctx;
  static AudioManager am;
  static boolean both() throws Exception {
    byte[] bytes = java.nio.file.Files.readAllBytes(
        java.nio.file.Paths.get("/data/local/openstation/config.json"));
    return "both".equals(new org.json.JSONObject(new String(bytes, "UTF-8"))
                               .getJSONObject("audio")
                               .getString("outputRoute"));
  }
  static boolean available() {
    for (AudioDeviceInfo d : am.getDevices(2))
      if (d.getType() == 9)
        return true;
    return false;
  }
  static void write(AudioTrack t, short[] b, int n) throws Exception {
    int off = 0;
    while (off < n) {
      int v = t.write(b, off, n - off);
      if (v <= 0)
        throw new Exception("write " + v);
      off += v;
    }
  }
  public static void main(String[] args) throws Exception {
    Thread.setDefaultUncaughtExceptionHandler((t, e) -> {
      e.printStackTrace();
      System.exit(1);
    });
    Looper.prepareMainLooper();
    Class<?> at = Class.forName("android.app.ActivityThread");
    Object obj = at.getMethod("systemMain").invoke(null);
    ctx = (Context) at.getMethod("getSystemContext").invoke(obj);
    am = (AudioManager) ctx.getSystemService("audio");
    if (!both() || !available())
      System.exit(0);
    AudioFormat fmt =
        new AudioFormat.Builder().setSampleRate(48000).setChannelMask(12).setEncoding(2).build();
    Object rule = cl("AudioMixingRule$Builder").newInstance();
    for (int usage : new int[] {1, 12, 16, 0})
      call(rule, "addRule", new AudioAttributes.Builder().setUsage(usage).build(), 1);
    call(rule, "excludeMixRule", 4, Integer.valueOf(android.os.Process.myUid()));
    Object mb = cl("AudioMix$Builder")
                    .getConstructor(cl("AudioMixingRule"))
                    .newInstance(call(rule, "build"));
    call(mb, "setRouteFlags", 2);
    call(mb, "setFormat", fmt);
    Object mix = call(mb, "build");
    Object pb = cl("AudioPolicy$Builder").getConstructor(Context.class).newInstance(ctx);
    call(pb, "addMix", mix);
    Object policy = call(pb, "build");
    int status = (Integer) call(am, "registerAudioPolicy", policy);
    System.out.println("register " + status);
    if (status != 0)
      System.exit(1);
    try {
      AudioRecord rec = (AudioRecord) call(policy, "createAudioRecordSink", mix);
      System.out.println("source " + rec.getAudioSource() + " state " + rec.getState());
      if (rec.getAudioSource() != 8)
        throw new Exception("not submix");
      AudioTrack h = out(fmt, 14), s = out(fmt, 4);
      h.play();
      s.play();
      rec.startRecording();
      short[] b = new short[1024];
      int peak = 0;
      boolean playing = false;
      for (int i = 0;; i++) {
        if (i % 12 == 0 && (!both() || !available()))
          break;
        int n = rec.read(b, 0, b.length);
        if (n <= 0)
          throw new Exception("read " + n);
        for (int j = 0; j < n; j++) peak = Math.max(peak, Math.abs((int) b[j]));
        write(h, b, n);
        write(s, b, n);
        if (i == 60 || i % 480 == 479) {
          int ht = h.getRoutedDevice() == null ? -1 : h.getRoutedDevice().getType();
          int st = s.getRoutedDevice() == null ? -1 : s.getRoutedDevice().getType();
          if (i == 60 || playing != (peak > 0))
            System.out.println("HDMI=" + ht + " speaker=" + st + " signal=" + (peak > 0));
          if (ht != 9 || st != 2)
            throw new Exception("route changed");
          playing = peak > 0;
          peak = 0;
        }
      }
      rec.release();
      h.release();
      s.release();
    } finally {
      call(am, "unregisterAudioPolicyAsync", policy);
    }
    System.exit(0);
  }
  static AudioTrack out(AudioFormat f, int usage) {
    AudioTrack t = new AudioTrack.Builder()
                       .setAudioAttributes(new AudioAttributes.Builder().setUsage(usage).build())
                       .setAudioFormat(f)
                       .setBufferSizeInBytes(20480)
                       .build();
    t.setVolume(1.0f);
    return t;
  }
  static Class<?> cl(String s) throws Exception {
    return Class.forName("android.media.audiopolicy." + s);
  }
  static Object call(Object o, String name, Object... args) throws Exception {
    for (Method m : o.getClass().getMethods())
      if (m.getName().equals(name) && m.getParameterTypes().length == args.length)
        return m.invoke(o, args);
    throw new Exception(name);
  }
}
