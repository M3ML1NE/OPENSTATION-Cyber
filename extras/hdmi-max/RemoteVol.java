import android.os.*;
import java.io.*;
import java.lang.reflect.*;
import java.net.*;
import java.nio.*;
import java.nio.file.*;
import java.util.concurrent.*;
public class RemoteVol {
  static Object svc;
  static Method send, devices;
  static void init() throws Exception {
    Class<?> c = Class.forName("android.hardware.hdmi.IHdmiControlService");
    Object b = Class.forName("android.os.ServiceManager")
                   .getMethod("getService", String.class)
                   .invoke(null, "hdmi_control");
    svc = Class.forName(c.getName() + "$Stub")
              .getMethod("asInterface", IBinder.class)
              .invoke(null, b);
    send = c.getMethod("sendKeyEvent", int.class, int.class, boolean.class);
    devices =
        Class.forName("android.media.AudioSystem").getMethod("getDevicesForStream", int.class);
  }
  static boolean hdmi() throws Exception {
    return ((int) devices.invoke(null, 3) & 1024) != 0;
  }
  static void cec(int code, boolean press) throws Exception {
    send.invoke(svc, 4, code, press);
  }
  static void step(int code) throws Exception {
    HttpURLConnection h = (HttpURLConnection) new URL("http://127.0.0.1:8080/api/audio/volume")
                              .openConnection(java.net.Proxy.NO_PROXY);
    h.setConnectTimeout(250);
    h.setReadTimeout(400);
    h.setDoOutput(true);
    h.setRequestProperty("Content-Type", "application/json");
    try {
      try (OutputStream o = h.getOutputStream()) {
        o.write(("{\"delta\":" + (code == 24 ? 1 : -1) + "}").getBytes("UTF-8"));
      }
      if (h.getResponseCode() != 200)
        throw new IOException("local route failed");
    } finally {
      h.disconnect();
    }
  }
  static String read(File dir, String name) throws Exception {
    return new String(Files.readAllBytes(new File(dir, name).toPath()), "UTF-8").trim();
  }
  static String find() throws Exception {
    for (File f : new File("/sys/class/input").listFiles()) {
      if (!f.getName().startsWith("event"))
        continue;
      File d = new File(f, "device");
      if ("Yandex Remote".equals(read(d, "name")) && "057a".equals(read(d, "id/vendor"))
          && "0058".equals(read(d, "id/product")))
        return "/dev/input/" + f.getName();
    }
    return null;
  }
  static boolean mapped(String path) throws Exception {
    ProcessBuilder pb = new ProcessBuilder("/system/bin/dumpsys", "input");
    java.lang.Process p = pb.start();
    boolean match = false, ok = false;
    try (BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream()))) {
      String l;
      while ((l = br.readLine()) != null) {
        l = l.trim();
        if (l.startsWith("Path: "))
          match = l.equals("Path: " + path);
        if (match && l.endsWith("/Vendor_057a_Product_0058.kl") && l.startsWith("KeyLayoutFile:"))
          ok = true;
      }
    }
    return p.waitFor() == 0 && ok;
  }
  static final ScheduledExecutorService timer = Executors.newSingleThreadScheduledExecutor();
  static final int LOCAL = 1, TV = 2, BOTH = 3;
  static int mode() throws Exception {
    String json =
        new String(Files.readAllBytes(Paths.get("/data/local/openstation/config.json")), "UTF-8");
    String selection =
        new org.json.JSONObject(json).getJSONObject("audio").getString("outputRoute");
    if ("both".equals(selection))
      return BOTH;
    if ("auto".equals(selection))
      return hdmi() ? TV : LOCAL;
    return "hdmi".equals(selection) ? TV : LOCAL;
  }
  static int key, target;
  static boolean tv;
  static ScheduledFuture<?> repeat, limit;
  static synchronized void release() {
    if (repeat != null)
      repeat.cancel(false);
    if (limit != null)
      limit.cancel(false);
    if (key != 0 && tv)
      try {
        cec(key, false);
      } catch (Exception e) {
        System.err.println(e);
      }
    key = 0;
  }
  static synchronized void tick() {
    try {
      if (key == 0)
        return;
      if (mode() != target) {
        release();
        return;
      }
      if (tv)
        try {
          cec(key, true);
        } catch (Exception e) {
          if (target != BOTH)
            throw e;
          System.err.println(e);
        }
      if ((target & LOCAL) != 0)
        step(key);
    } catch (Exception e) {
      System.err.println(e);
      release();
    }
  }
  static synchronized void handle(int code, int value) throws Exception {
    if (value == 0) {
      if (key == code)
        release();
      return;
    }
    if (value != 1 || key == code)
      return;
    release();
    target = mode();
    tv = (target & TV) != 0;
    key = code;
    System.out.println((target == BOTH ? "BOTH "
                               : tv    ? "CEC "
                                       : "LOCAL ")
        + (code == 24 ? "+" : "-"));
    tick();
    if (key == 0)
      return;
    repeat = timer.scheduleWithFixedDelay(
        RemoteVol::tick, tv ? 175 : 420, tv ? 150 : 120, TimeUnit.MILLISECONDS);
    limit = timer.schedule(RemoteVol::release, 8, TimeUnit.SECONDS);
  }
  static void listen(String path) throws Exception {
    try (FileInputStream in = new FileInputStream(path)) {
      if (!mapped(path))
        return;
      System.out.println("ready " + path);
      byte[] b = new byte[24];
      ByteBuffer v = ByteBuffer.wrap(b).order(ByteOrder.nativeOrder());
      while (in.read(b) == 24) {
        if (v.getShort(16) != 1)
          continue;
        int k = v.getShort(18);
        if (k == 114 || k == 115)
          handle(k == 114 ? 25 : 24, v.getInt(20));
      }
    } finally {
      release();
    }
  }
  public static void main(String[] args) throws Exception {
    Looper.prepareMainLooper();
    init();
    if (args.length > 0) {
      String path = find();
      System.out.println(path + " mapped=" + (path != null && mapped(path)) + " hdmi=" + hdmi()
          + " target=" + mode());
      System.exit(0);
    }
    for (;;) {
      try {
        String path = find();
        if (path != null)
          listen(path);
      } catch (Exception e) {
        System.err.println(e);
        init();
      }
      Thread.sleep(1000);
    }
  }
}
