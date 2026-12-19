import android.os.*;
import java.lang.reflect.*;
import java.util.concurrent.*;
public class AutoTV {
  static int power() throws Exception {
    Class<?> mgr = Class.forName("android.hardware.hdmi.HdmiControlManager");
    Class<?> svc = Class.forName("android.hardware.hdmi.IHdmiControlService");
    Object binder = Class.forName("android.os.ServiceManager")
                        .getMethod("getService", String.class)
                        .invoke(null, "hdmi_control");
    Object s = Class.forName(svc.getName() + "$Stub")
                   .getMethod("asInterface", IBinder.class)
                   .invoke(null, binder);
    Constructor<?> ctor = mgr.getDeclaredConstructor(svc);
    ctor.setAccessible(true);
    Object client = mgr.getMethod("getPlaybackClient").invoke(ctor.newInstance(s));
    Class<?> cb = Class.forName("android.hardware.hdmi.HdmiPlaybackClient$DisplayStatusCallback");
    BlockingQueue<Integer> q = new LinkedBlockingQueue<>();
    Object listener = java.lang.reflect.Proxy.newProxyInstance(
        cb.getClassLoader(), new Class[] {cb}, (p, m, a) -> {
          if (m.getName().equals("onComplete"))
            q.offer((Integer) a[0]);
          return null;
        });
    client.getClass().getMethod("queryDisplayStatus", cb).invoke(client, listener);
    Integer r = q.poll(6, TimeUnit.SECONDS);
    return r == null ? -1 : r;
  }
  static void publish(boolean on) throws Exception {
    long deadline = on ? SystemClock.uptimeMillis() + 26000 : 0;
    Class.forName("android.os.SystemProperties")
        .getMethod("set", String.class, String.class)
        .invoke(null, "sys.nsz.tv_until", Long.toString(deadline));
  }
  public static void main(String[] args) throws Exception {
    Looper.prepareMainLooper();
    int lost = 0, last = -99;
    for (;;) {
      try {
        int p = power();
        if (p != last) {
          System.out.println("CEC=" + p);
          last = p;
        }
        if (p == 0) {
          publish(true);
          lost = 0;
        } else if (p == 1 || p == 3) {
          publish(false);
          lost = 0;
        } else if (++lost >= 3)
          publish(false);
        if (args.length > 0)
          System.exit(0);
      } catch (Exception e) {
        System.err.println(e);
        if (args.length > 0)
          System.exit(1);
      }
      Thread.sleep(2500);
    }
  }
}
