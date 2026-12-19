package local.nsz.hdmiboost;

import android.app.Service;
import android.content.Intent;
import android.media.audiofx.LoudnessEnhancer;
import android.os.IBinder;
import android.util.Log;

// A single positive media session. Never attach to session 0 (global mix).
public final class BoostService extends Service {
  private LoudnessEnhancer effect;

  private void releaseEffect() {
    if (effect != null) {
      effect.release();
      effect = null;
    }
  }

  @Override
  public IBinder onBind(Intent intent) {
    return null;
  }

  @Override
  public int onStartCommand(Intent intent, int flags, int id) {
    releaseEffect();
    int session = intent == null ? 0 : intent.getIntExtra("session", 0);
    if (session < 1 || intent.getIntExtra("gain", 1000) != 1000) {
      stopSelf(id);
      return START_NOT_STICKY;
    }
    try {
      effect = new LoudnessEnhancer(session);
      effect.setTargetGain(1000); // millibels
      if (effect.setEnabled(true) != 0 || !effect.getEnabled())
        throw new IllegalStateException("Effect not enabled");
      Log.i("NSZ-HDMI", "Session=" + session + " gain=" + effect.getTargetGain());
    } catch (RuntimeException error) {
      releaseEffect();
      Log.e("NSZ-HDMI", "Effect failed", error);
      stopSelf(id);
    }
    return START_NOT_STICKY;
  }

  @Override
  public void onDestroy() {
    releaseEffect();
    super.onDestroy();
  }
}
