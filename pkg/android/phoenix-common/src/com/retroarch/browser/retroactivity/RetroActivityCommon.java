/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - Adam "TideGear" Milecki
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Foundation,
 *  either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */
package com.retroarch.browser.retroactivity;

import com.retroarch.BuildConfig;
import com.retroarch.browser.preferences.util.UserPreferences;
import com.retroarch.playcore.PlayCoreManager;

import android.annotation.TargetApi;
import android.app.NativeActivity;
import android.app.PendingIntent;
import android.content.res.Configuration;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.hardware.input.InputManager;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbManager;
import android.media.AudioAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.storage.StorageManager;
import android.os.storage.StorageVolume;
import android.system.Os;
import android.view.accessibility.AccessibilityManager;
import android.view.HapticFeedbackConstants;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.Surface;
import android.graphics.Point;
import android.view.Display;
import android.view.WindowManager;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.app.UiModeManager;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Environment;
import android.os.PowerManager;
import android.os.CombinedVibration;
import android.os.Vibrator;
import android.os.VibrationEffect;
import android.os.VibratorManager;
import android.provider.Settings;
import android.util.Log;
import android.util.SparseArray;
import android.text.Editable;
import android.text.TextWatcher;
import android.widget.EditText;
import android.widget.TextView;


import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicReferenceArray;

/**
 * Class which provides common methods for RetroActivity related classes.
 */
public class RetroActivityCommon extends NativeActivity
{
   @SuppressWarnings("deprecation")
   private android.text.ClipboardManager clipboard;

   /* Keep ClipData references out of the legacy Activity's verifier path. */
   private static class ClipboardUris
   {
      private static android.content.ClipData primary(RetroActivityCommon activity)
      {
         android.content.ClipboardManager manager =
               (android.content.ClipboardManager)activity.clipboard;
         return manager != null ? manager.getPrimaryClip() : null;
      }

      static boolean copyPng(RetroActivityCommon activity, java.nio.ByteBuffer png)
      {
         Uri uri = com.retroarch.browser.provider.QrImageProvider.stageClipboard(
               activity.getPackageName(), png);
         if (uri == null)
            return false;
         boolean success = false;
         try
         {
            android.content.ClipboardManager manager =
                  (android.content.ClipboardManager)activity.clipboard;
            if (manager == null)
               return false;
            manager.setPrimaryClip(new android.content.ClipData("QR",
                  new String[]{"image/png"}, new android.content.ClipData.Item(uri)));
            success = true;
            return true;
         }
         finally
         {
            com.retroarch.browser.provider.QrImageProvider.finishClipboard(uri, success);
         }
      }

      static Uri first(RetroActivityCommon activity)
      {
         android.content.ClipData clip = primary(activity);
         return clip != null && clip.getItemCount() == 1 ? clip.getItemAt(0).getUri() : null;
      }

      /* Snapshot removable mounts once per paste, only when needed. A
       * cloned filesystem can give two mounted drives the same UUID. */
      private Map<String, File> removable;

      private static class MountedVolumes
      {
         static void collect(RetroActivityCommon activity, Map<String, File> roots)
         {
            try
            {
               StorageManager manager = (StorageManager)activity.getSystemService(Context.STORAGE_SERVICE);
               if (manager == null)
                  return;
               for (StorageVolume volume : manager.getStorageVolumes())
               {
                  if (volume == null || !volume.isRemovable() || volume.isPrimary())
                     continue;
                  String uuid = volume.getUuid();
                  File root = volume.getDirectory();
                  if (uuid == null || uuid.isEmpty() || root == null || !root.isAbsolute())
                     continue;
                  String key = uuid.toLowerCase(Locale.ROOT);
                  roots.put(key, roots.containsKey(key) ? null : root);
               }
            }
            catch (RuntimeException e)
            {
               /* A mount changed during enumeration. Do not use partial results. */
               roots.clear();
            }
         }
      }

      /* Only Android's external storage provider uses this mapping.
       * Build a candidate for comparison with existing Tiles rows without
       * querying the provider, resolving symlinks or opening the document. */
      @SuppressWarnings("deprecation")
      private String localPath(RetroActivityCommon activity, Uri uri)
      {
         String host = uri.getAuthority();
         if ("file".equals(uri.getScheme()))
            return host == null || host.isEmpty() || "localhost".equalsIgnoreCase(host)
                  ? uri.getPath() : null;
         if (!"content".equals(uri.getScheme()) ||
               !"com.android.externalstorage.documents".equals(host))
            return null;

         List<String> parts = uri.getPathSegments();
         String id;
         if (parts.size() == 2 && "document".equals(parts.get(0)))
            id = parts.get(1);
         else if (parts.size() == 4 && "tree".equals(parts.get(0)) &&
               "document".equals(parts.get(2)))
         {
            String tree = parts.get(1);
            id = parts.get(3);
            int colon = tree.indexOf(':');
            if (colon <= 0 || !id.startsWith(colon == tree.length() - 1 ? tree : tree + "/"))
               return null;
         }
         else
            return null;
         int separator = id.indexOf(':');
         if (separator <= 0)
            return null;
         String volume = id.substring(0, separator);
         String relative = id.substring(separator + 1);
         for (String part : relative.split("/", -1))
            if (part.isEmpty() || ".".equals(part) || "..".equals(part))
               return null;
         File root;
         if ("primary".equals(volume))
            root = Environment.getExternalStorageDirectory();
         else
         {
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R)
               return null;
            if (removable == null)
            {
               removable = new HashMap<String, File>();
               MountedVolumes.collect(activity, removable);
            }
            root = removable.get(volume.toLowerCase(Locale.ROOT));
         }
         return root == null ? null : new File(root, relative).getAbsolutePath();
      }

      static byte[] files(RetroActivityCommon activity) throws java.io.IOException
      {
         android.content.ClipData clip = primary(activity);
         if (clip == null)
            return null;
         ClipboardUris resolver = new ClipboardUris();
         StringBuilder paths = new StringBuilder();
         for (int i = 0; i < clip.getItemCount(); i++)
         {
            Uri uri = clip.getItemAt(i).getUri();
            if (uri == null)
               continue;
            String path = resolver.localPath(activity, uri);
            /* An empty native result suppresses text coercion for provider
             * URIs. Only a text-only clipboard should use the text reader. */
            if (path == null || !path.startsWith("/") || path.indexOf('\0') >= 0 ||
                  path.indexOf('\r') >= 0 || path.indexOf('\n') >= 0)
               return new byte[0];
            if (paths.length() != 0)
               paths.append('\n');
            paths.append(path);
         }
         return paths.length() == 0 ? null : paths.toString().getBytes("UTF-8");
      }
   }

   public byte[] readClipboardFiles() throws java.io.IOException
   {
      return Build.VERSION.SDK_INT >= 11 ? ClipboardUris.files(this) : null;
   }

   public byte[] readClipboardFile() throws java.io.IOException
   {
      Uri uri = Build.VERSION.SDK_INT >= 11 ? ClipboardUris.first(this) : null;
      if (uri == null || !"file".equals(uri.getScheme()) || uri.getPath() == null)
         return null;
      return uri.getPath().getBytes("UTF-8");
   }

   private native boolean qrDropActive(boolean requireSession);
   private native boolean queueQrDrop(String text, Object image);

   @SuppressWarnings("deprecation")
   public void writeQrString(String text)
   {
      clipboard.setText(text);
   }

   public boolean copyQrPng(java.nio.ByteBuffer png)
   {
      return Build.VERSION.SDK_INT >= 11 && ClipboardUris.copyPng(this, png);
   }

   @SuppressWarnings("deprecation")
   public String readQrString()
   {
      CharSequence text = clipboard.getText();
      return text == null || text.length() > 2953 ? null : text.toString();
   }

   public java.nio.ByteBuffer acquireQrBuffer(int size)
   {
      return com.retroarch.browser.provider.QrImageProvider.acquire(size);
   }

   public void startQrDrag(final java.nio.ByteBuffer payload, final String text)
   {
      if (Build.VERSION.SDK_INT >= 24)
         runOnUiThread(new Runnable()
         {
            @Override public void run()
            {
               if (!isFinishing() && qrDropActive(true))
                  QrDrop.start(RetroActivityCommon.this, payload, text);
               else if (payload != null)
                  com.retroarch.browser.provider.QrImageProvider.recycle(payload);
            }
         });
   }

   /* Keep drag grants out of the verifier path on pre-N devices. */
   @android.annotation.TargetApi(24)
   private static final class QrDrop implements View.OnDragListener
   {
      private final RetroActivityCommon activity;
      private final Uri uri;
      private android.view.DragAndDropPermissions grant;

      static void start(RetroActivityCommon activity, java.nio.ByteBuffer payload,
            String text)
      {
         View view = activity.findViewById(android.R.id.content);
         if (view == null || !view.isAttachedToWindow())
         {
            if (payload != null)
               com.retroarch.browser.provider.QrImageProvider.recycle(payload);
            return;
         }
         int flags = View.DRAG_FLAG_GLOBAL;
         android.content.ClipData clip;
         Uri published = null;
         boolean started = false;
         try
         {
            if (text != null)
               clip = android.content.ClipData.newPlainText("QR", text);
            else
            {
               published = com.retroarch.browser.provider.QrImageProvider.publish(
                     activity.getPackageName(), payload);
               clip = new android.content.ClipData("QR", new String[]{"image/png"},
                     new android.content.ClipData.Item(published));
               flags |= View.DRAG_FLAG_GLOBAL_URI_READ;
            }
            android.widget.TextView label = new android.widget.TextView(activity);
            label.setText(text != null ? "QR · TXT" : "QR · PNG");
            label.setTextColor(android.graphics.Color.BLACK);
            label.setBackgroundColor(android.graphics.Color.WHITE);
            label.setPadding(12, 8, 12, 8);
            label.measure(0, 0);
            label.layout(0, 0, label.getMeasuredWidth(), label.getMeasuredHeight());
            started = view.startDragAndDrop(clip, new View.DragShadowBuilder(label),
                  new QrDrop(activity, published), flags);
         }
         catch (RuntimeException ignored) { /* Window lost during dispatch. */ }
         finally
         {
            if (!started && published != null)
               com.retroarch.browser.provider.QrImageProvider.discard(published);
         }
      }

      static void install(RetroActivityCommon activity)
      {
         View content = activity.findViewById(android.R.id.content);
         if (content != null)
            content.setOnDragListener(new QrDrop(activity, null));
      }

      QrDrop(RetroActivityCommon activity, Uri uri)
      {
         this.activity = activity;
         this.uri = uri;
      }

      public void release()
      {
         if (grant != null)
         {
            grant.release();
            grant = null;
         }
      }

      public java.nio.ByteBuffer png() throws java.io.IOException
      {
         return activity.readQrPng(uri);
      }

      public android.graphics.Bitmap image() throws java.io.IOException
      {
         return activity.readImageUri(uri);
      }

      @Override
      public boolean onDrag(View view, android.view.DragEvent event)
      {
         int action = event.getAction();
         if (event.getLocalState() instanceof QrDrop)
         {
            if (action == android.view.DragEvent.ACTION_DRAG_ENDED && !event.getResult())
               com.retroarch.browser.provider.QrImageProvider.discard(
                     ((QrDrop)event.getLocalState()).uri);
            return action != android.view.DragEvent.ACTION_DROP;
         }
         if (action == android.view.DragEvent.ACTION_DRAG_ENDED)
            return true;
         if (!activity.qrDropActive(true))
            return false;
         if (action == android.view.DragEvent.ACTION_DRAG_STARTED)
         {
            android.content.ClipDescription desc = event.getClipDescription();
            return desc != null && (desc.hasMimeType("text/plain") ||
                  desc.hasMimeType("image/*"));
         }
         if (action != android.view.DragEvent.ACTION_DROP)
            return true;

         android.content.ClipData clip = event.getClipData();
         if (clip == null || clip.getItemCount() != 1)
            return false;
         android.content.ClipData.Item item = clip.getItemAt(0);
         Uri source = item.getUri();
         if (source != null && "content".equals(source.getScheme()) &&
               clip.getDescription().hasMimeType("image/*"))
         {
            QrDrop drop = new QrDrop(activity, source);
            boolean accepted = false;
            try
            {
               drop.grant = activity.requestDragAndDropPermissions(event);
               accepted = activity.queueQrDrop(null, drop);
               return accepted;
            }
            catch (SecurityException denied) { return false; }
            finally { if (!accepted) drop.release(); }
         }
         CharSequence text = item.getText();
         if (text == null || text.length() == 0 || text.length() > 2953)
            return false;
         return activity.queueQrDrop(text.toString(), null);
      }
   }

   /* The QR menu serializes reads and finishes scanning before the next
    * request. Lend only the bytes read, never the unused capacity. */
   private java.nio.ByteBuffer clipboardPng;

   public java.nio.ByteBuffer readClipboardPng() throws java.io.IOException
   {
      Uri uri = Build.VERSION.SDK_INT >= 11 ? ClipboardUris.first(this) : null;
      java.nio.ByteBuffer local = com.retroarch.browser.provider.QrImageProvider.localClipboard(uri);
      return local != null ? local : readQrPng(uri);
   }

   private java.nio.ByteBuffer readQrPng(Uri uri) throws java.io.IOException
   {
      if (uri == null || !"content".equals(uri.getScheme()))
         return null;
      android.content.res.AssetFileDescriptor asset =
            getContentResolver().openAssetFileDescriptor(uri, "r");
      if (asset == null)
         return null;
      try
      {
         long size = asset.getLength();
         if (size < 68 || size > 65536)
            return null;
         if (clipboardPng == null)
            clipboardPng = java.nio.ByteBuffer.allocateDirect(65536);
         java.nio.Buffer bounds = clipboardPng;
         bounds.clear();
         bounds.limit((int)size);
         java.io.FileInputStream stream = asset.createInputStream();
         try
         {
            java.nio.channels.FileChannel channel = stream.getChannel();
            while (bounds.hasRemaining())
               if (channel.read(clipboardPng) <= 0)
                  return null;
         }
         finally { stream.close(); }
         bounds.flip();
         return clipboardPng.slice();
      }
      finally { asset.close(); }
   }

   public int[] readClipboardImage() throws java.io.IOException
   {
      android.graphics.Bitmap bitmap = readClipboardBitmap();
      if (bitmap == null)
         return null;
      try { return copyQrBitmap(bitmap); }
      finally { recycleQrBitmap(bitmap); }
   }

   public android.graphics.Bitmap readClipboardBitmap() throws java.io.IOException
   {
      return readImageUri(Build.VERSION.SDK_INT >= 11 ? ClipboardUris.first(this) : null);
   }

   /* Keep at most one 4 MiB software allocation. Only the QR visitor
    * returns a bitmap here, after the native pixel lock has ended. */
   private android.graphics.Bitmap spareQrBitmap;

   private synchronized android.graphics.Bitmap takeQrBitmap(int width, int height)
   {
      android.graphics.Bitmap bitmap = spareQrBitmap;
      if (bitmap == null || bitmap.getWidth() != width || bitmap.getHeight() != height)
         return null;
      spareQrBitmap = null;
      return bitmap;
   }

   private android.graphics.Bitmap decodeQrStream(Uri uri,
         android.graphics.BitmapFactory.Options options) throws java.io.IOException
   {
      java.io.InputStream stream = getContentResolver().openInputStream(uri);
      if (stream == null)
         return null;
      try { return android.graphics.BitmapFactory.decodeStream(stream, null, options); }
      finally { stream.close(); }
   }

   private android.graphics.Bitmap readImageUri(Uri uri) throws java.io.IOException
   {
      if (uri == null || !"content".equals(uri.getScheme()))
         return null;
      android.graphics.BitmapFactory.Options options = new android.graphics.BitmapFactory.Options();
      options.inJustDecodeBounds = true;
      java.io.InputStream stream = getContentResolver().openInputStream(uri);
      if (stream == null)
         return null;
      try
      {
         android.graphics.BitmapFactory.decodeStream(stream, null, options);
      }
      finally { stream.close(); }
      if (options.outWidth <= 0 || options.outHeight <= 0 ||
            (long)options.outWidth * options.outHeight > 64L * 1024 * 1024)
         return null;
      options.inJustDecodeBounds = false;
      options.inPreferredConfig = android.graphics.Bitmap.Config.ARGB_8888;
      android.graphics.Bitmap bitmap = null;
      if (Build.VERSION.SDK_INT >= 19 && (long)options.outWidth * options.outHeight <= 1024 * 1024)
      {
         options.inMutable = true;
         options.inBitmap = takeQrBitmap(options.outWidth, options.outHeight);
      }
      try
      {
         try { bitmap = decodeQrStream(uri, options); }
         catch (IllegalArgumentException incompatible)
         {
            if (options.inBitmap == null)
               throw incompatible;
         }
      }
      finally
      {
         if (options.inBitmap != null && options.inBitmap != bitmap)
            options.inBitmap.recycle();
      }
      if (bitmap == null && options.inBitmap != null)
      {
         options.inBitmap = null;
         bitmap = decodeQrStream(uri, options);
      }
      if (bitmap != null && (long)bitmap.getWidth() * bitmap.getHeight() > 64L * 1024 * 1024)
      {
         bitmap.recycle();
         return null;
      }
      return bitmap;
   }

   public synchronized void recycleQrBitmap(android.graphics.Bitmap bitmap)
   {
      if (Build.VERSION.SDK_INT >= 19 && bitmap.isMutable() &&
            bitmap.getConfig() == android.graphics.Bitmap.Config.ARGB_8888 &&
            bitmap.getByteCount() <= 4 * 1024 * 1024)
      {
         if (spareQrBitmap != null)
            spareQrBitmap.recycle();
         spareQrBitmap = bitmap;
      }
      else
         bitmap.recycle();
   }

   @Override public synchronized void onLowMemory()
   {
      if (spareQrBitmap != null)
      {
         spareQrBitmap.recycle();
         spareQrBitmap = null;
      }
      super.onLowMemory();
   }

   public int[] copyQrBitmap(android.graphics.Bitmap bitmap)
   {
      int w = bitmap.getWidth(), h = bitmap.getHeight();
      int[] pixels = new int[2 + w * h];
      pixels[0] = w;
      pixels[1] = h;
      bitmap.getPixels(pixels, 2, w, 0, 0, w, h);
      return pixels;
   }

   @SuppressWarnings("deprecation")
   public byte[] readClipboardText() throws java.io.UnsupportedEncodingException
   {
      CharSequence text = clipboard.getText();
      return text == null ? null : text.toString().getBytes("UTF-8");
   }

   @SuppressWarnings("deprecation")
   public void writeClipboardText(byte[] text) throws java.io.UnsupportedEncodingException
   {
      clipboard.setText(new String(text, "UTF-8"));
   }

  static {
    System.loadLibrary("retroarch-activity");
  }

  public static final int FRONTEND_POWERSTATE_NONE = 0;
  public static final int FRONTEND_POWERSTATE_NO_SOURCE = 1;
  public static final int FRONTEND_POWERSTATE_CHARGING = 2;
  public static final int FRONTEND_POWERSTATE_CHARGED = 3;
  public static final int FRONTEND_POWERSTATE_ON_POWER_SOURCE = 4;
  public static final int FRONTEND_ORIENTATION_0 = 0;
  public static final int FRONTEND_ORIENTATION_90 = 1;
  public static final int FRONTEND_ORIENTATION_180 = 2;
  public static final int FRONTEND_ORIENTATION_270 = 3;
  public static final int RETRO_RUMBLE_STRONG = 0;
  public static final int RETRO_RUMBLE_WEAK = 1;
  public static final int REQUEST_CODE_OPEN_DOCUMENT_TREE = 0;
  /* Startup permission flow; distinct from the in-session all-files
   * re-ask loop on requestCode 124, which restarts the app on grant. */
  private static final int REQUEST_CODE_STARTUP_PERMISSIONS = 126;
  private boolean mStartupSettingsPending;
  private boolean mStartupSettingsPaused;
  public boolean sustainedPerformanceMode = true;
  public int screenOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;

  /* USB HID rumble: action string for the runtime permission broadcast. */
  private static final String ACTION_USB_PERMISSION = "com.retroarch.USB_PERMISSION";

  /* Supported USB VID/PID constants for Sony controllers (controlTransfer rumble). */
  private static final int VID_SONY      = 0x054C;
  private static final int PID_DS4_V1    = 0x05C4;
  private static final int PID_DS4_V2    = 0x09CC;
  private static final int PID_DUALSENSE = 0x0CE6;

  /* Pooled USB connections keyed by Android InputDevice ID.
   * Opened on first successful permission grant; closed on error or destroy.
   * Access only from the native JNI thread — no locking needed. */
  private final Map<Integer, UsbDeviceConnection> mUsbConnections =
          new HashMap<Integer, UsbDeviceConnection>();

  /* Guards against permission request storms — one in-flight request per device. */
  private final Map<Integer, Boolean> mUsbPermissionPending =
          new HashMap<Integer, Boolean>();

  /* Resolution cache for findUsbDeviceForInputDevice, including negative
   * results.  doVibrateUSB runs for every controller on every rumble
   * amplitude change, and an uncached miss costs an InputDevice binder
   * lookup plus a full UsbManager.getDeviceList() marshal each time -
   * per frame during rumble ramps on non-USB controllers.  Entries are
   * invalidated from the InputDeviceListener callbacks.  Accessed from
   * both the JNI rumble thread and the main thread. */
  private final Map<Integer, UsbDevice> mUsbDeviceCache =
          new HashMap<Integer, UsbDevice>();

  /* Clears the in-flight permission flag when the user responds to the system dialog. */
  private BroadcastReceiver mUsbPermissionReceiver = new BroadcastReceiver() {
    @Override
    public void onReceive(Context context, Intent intent) {
      if (!ACTION_USB_PERMISSION.equals(intent.getAction()))
        return;
      UsbDevice device = (UsbDevice) intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
      if (device == null)
        return;
      /* Clear the pending flag by matching on VID/PID so the next rumble
       * call will proceed without re-requesting permission. */
      for (Map.Entry<Integer, Boolean> entry :
              new ArrayList<Map.Entry<Integer, Boolean>>(mUsbPermissionPending.entrySet()))
      {
        InputDevice inputDevice = InputDevice.getDevice(entry.getKey());
        if (inputDevice != null
                && inputDevice.getVendorId()  == device.getVendorId()
                && inputDevice.getProductId() == device.getProductId())
          mUsbPermissionPending.remove(entry.getKey());
      }
      Log.i("RetroActivity", "USB permission "
              + (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
                      ? "granted" : "denied")
              + " for " + device.getProductName());
    }
  };

  /* Startup gate bookkeeping.  The native thread is held on one gate
   * until both the storage permission has been resolved and the core
   * symlink pass has finished; whichever of the two lands last
   * releases it.  All fields are guarded by mStartupGateLock. */
  private final Object mStartupGateLock = new Object();
  private boolean mStartupPermissionResolved;
  private boolean mStartupPermissionGranted;
  private boolean mStartupSymlinksDone;
  private boolean mStartupGateReleased;

  /* Serializes the symlink pass against the one PlayCoreManager runs
   * after a module install, so two passes never delete and recreate
   * the same links at once. */
  private final Object mSymlinkLock = new Object();
  private Object mInputDeviceListener;
  /* API 17+: the second display's Presentation; null below */
  private SecondDisplayController secondDisplay;

  /* Keep the API 16 interface off the activity loaded on Android 2.x. */
  @TargetApi(16)
  private static final class DeviceListener implements InputManager.InputDeviceListener
  {
    private final RetroActivityCommon activity;
    private final InputManager manager;

    DeviceListener(RetroActivityCommon activity)
    {
      this.activity = activity;
      manager = (InputManager) activity.getSystemService(Context.INPUT_SERVICE);
      manager.registerInputDeviceListener(this, null);
    }

    public void onInputDeviceAdded(int id) { activity.onInputDeviceAdded(id); }
    public void onInputDeviceChanged(int id) { activity.onInputDeviceChanged(id); }
    public void onInputDeviceRemoved(int id) { activity.onInputDeviceRemoved(id); }
    void unregister() { manager.unregisterInputDeviceListener(this); }
  }

  @Override
  protected void onSaveInstanceState(Bundle state)
  {
    super.onSaveInstanceState(state);
    state.putBoolean("startupSettingsPending", mStartupSettingsPending);
  }

  @Override
  protected void onPause()
  {
    if (mStartupSettingsPending)
      mStartupSettingsPaused = true;
    super.onPause();
  }

  @Override
  protected void onCreate(Bundle savedInstanceState) {
    if (savedInstanceState != null)
      mStartupSettingsPending = savedInstanceState.getBoolean("startupSettingsPending");
    /* The symlink pass walks the app data and native library trees,
     * which is disk I/O that does not belong on the UI thread.  Run
     * it on a worker and let it release its half of the startup gate
     * when done; the native side keeps waiting for it, so cores are
     * still in place before native core enumeration runs. */
    if (Build.VERSION.SDK_INT >= 21)
      new Thread(new Runnable() {
        @Override
        public void run() {
          try {
            cleanupSymlinks();
            updateSymlinks();
          } finally {
            startupSymlinksDone();
          }
        }
      }, "RetroArch-symlinks").start();
    else
      startupSymlinksDone();

    if (Build.VERSION.SDK_INT >= 33) {
      registerReceiver(
        mUsbPermissionReceiver,
        new IntentFilter(ACTION_USB_PERMISSION),
        4 /* Context.RECEIVER_NOT_EXPORTED */
      );
    } else {
      registerReceiver(
        mUsbPermissionReceiver,
        new IntentFilter(ACTION_USB_PERMISSION)
      );
    }
    if (Build.VERSION.SDK_INT >= 16)
      mInputDeviceListener = new DeviceListener(this);
    /* Bind the hardware volume keys to the game audio stream;
     * previously done by the Java launcher activity. */
    setVolumeControlStream(AudioManager.STREAM_MUSIC);

    PlayCoreManager.getInstance().onCreate(this);
    clipboard = (android.text.ClipboardManager)getSystemService(CLIPBOARD_SERVICE);
    super.onCreate(savedInstanceState);
    if (Build.VERSION.SDK_INT >= 24 && qrDropActive(false))
       QrDrop.install(this);
    if (Build.VERSION.SDK_INT >= 17)
      secondDisplay = new SecondDisplayController(this);

    /* super.onCreate has loaded the native library and started the
     * native thread; it now waits on the permission gate until this
     * resolves. */
    if (!mStartupSettingsPending)
      resolveStartupPermissions();
    else
      mStartupSettingsPaused = true;
  }

  @Override
  protected void onStart()
  {
    super.onStart();
    if (secondDisplay != null)
      secondDisplay.onStart();
  }

  @Override
  protected void onStop()
  {
    /* The second display lets go of its surface while the app thread
     * still answers */
    if (secondDisplay != null)
      secondDisplay.onStop();
    super.onStop();
  }

  @Override
  protected void onDestroy() {
    mTouchHapticHandler.removeCallbacks(mTouchHaptic);
    mTouchHapticPending.set(false);
    if (Build.VERSION.SDK_INT >= 16 && mInputDeviceListener != null)
      ((DeviceListener) mInputDeviceListener).unregister();
    unregisterReceiver(mUsbPermissionReceiver);
    closeAllUsbConnections();
    PlayCoreManager.getInstance().onDestroy();
    super.onDestroy();
  }

  @TargetApi(30)
  @SuppressWarnings("deprecation")
  private String getScopedStoragePath()
  {
    try
    {
      if (Environment.isExternalStorageManager())
        return null;
    }
    catch (RuntimeException e)
    {
      Log.w("RetroActivityCommon", "Cannot check all-files access", e);
    }

    File[] dirs = getExternalMediaDirs();
    if (dirs == null || dirs.length == 0 || dirs[0] == null)
      return null;
    File dir = dirs[0];
    try
    {
      dir.mkdirs();
    }
    catch (RuntimeException e)
    {
      // Keep the path. Native code checks writability separately.
      Log.w("RetroActivityCommon", "Cannot create media directory", e);
    }
    return dir.getAbsolutePath();
  }

  public String getExternalFilesPath()
  {
    File dir = getExternalFilesDir(null);
    return dir == null ? null : dir.getAbsolutePath();
  }

  public String getInternalFilesPath()
  {
    File dir = getFilesDir();
    return dir == null ? null : dir.getAbsolutePath();
  }

  /** Shared storage for launches without an SDCARD override. */
  @SuppressWarnings("deprecation")
  public String getSharedStoragePath()
  {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
    {
      try
      {
        String path = getScopedStoragePath();
        if (path != null && !path.isEmpty())
          return path;
      }
      catch (RuntimeException e)
      {
        Log.w("RetroActivityCommon", "External media directory unavailable", e);
      }
    }

    File root = Environment.getExternalStorageDirectory();
    return root == null ? null : root.getAbsolutePath();
  }

  /** Current storage permission state for this SDK level. */
  private boolean hasStoragePermission()
  {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
      return android.os.Environment.isExternalStorageManager();
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
      return checkSelfPermission(android.Manifest.permission.WRITE_EXTERNAL_STORAGE)
              == android.content.pm.PackageManager.PERMISSION_GRANTED
          && checkSelfPermission(android.Manifest.permission.READ_EXTERNAL_STORAGE)
              == android.content.pm.PackageManager.PERMISSION_GRANTED;
    return true;
  }

  /**
   * Records the startup permission outcome and releases the native
   * gate if the symlink pass has already finished.  Runs on the UI
   * thread, after super.onCreate has loaded the native library.
   */
  private void startupPermissionResolved(boolean granted)
  {
    synchronized (mStartupGateLock)
    {
      mStartupPermissionResolved = true;
      mStartupPermissionGranted  = granted;
      releaseStartupGateLocked();
    }
  }

  /**
   * Records completion of the symlink pass and releases the native
   * gate if the permission outcome is already known.  Runs on the
   * symlink worker; the native library is guaranteed loaded by then
   * because the permission outcome is only recorded after
   * super.onCreate.
   */
  private void startupSymlinksDone()
  {
    synchronized (mStartupGateLock)
    {
      mStartupSymlinksDone = true;
      releaseStartupGateLocked();
    }
  }

  /** Caller holds mStartupGateLock. */
  private void releaseStartupGateLocked()
  {
    if (mStartupGateReleased
        || !mStartupPermissionResolved
        || !mStartupSymlinksDone)
      return;
    mStartupGateReleased = true;
    permissionsResolved(mStartupPermissionGranted);
  }

  /**
   * Resolves the startup storage permission and releases the native
   * startup gate.  A launch through the Java launcher (recognized by
   * its CONFIGFILE extra), a Play Store build, or an already-settled
   * permission resolves immediately; only a direct launch that is
   * missing the permission asks, and any outcome - grant, denial,
   * cancel - releases the gate, with denial falling back to
   * app-private storage.
   */
  private void resolveStartupPermissions()
  {
    boolean viaLauncher = getIntent() != null && getIntent().hasExtra("CONFIGFILE");
    boolean granted = hasStoragePermission();

    if (viaLauncher || isPlayStoreBuild() || granted)
    {
      startupPermissionResolved(granted);
      return;
    }

    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
    {
      new android.app.AlertDialog.Builder(this)
        .setMessage("RetroArch requires All Files Access permission to scan and load game ROMs from your storage.")
        .setPositiveButton(android.R.string.ok, new android.content.DialogInterface.OnClickListener()
        {
          @Override
          public void onClick(android.content.DialogInterface dialog, int which)
          {
            mStartupSettingsPending = true;
            mStartupSettingsPaused = false;
            /* Settings may finish a redirect activity before the user
             * responds. Resolve on return from its task, not a result. */
            try
            {
              Intent intent = new Intent(android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
              intent.addCategory("android.intent.category.DEFAULT");
              intent.setData(Uri.parse("package:" + getPackageName()));
              intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
              startActivity(intent);
            }
            catch (Exception e)
            {
              try
              {
                Intent intent = new Intent(android.provider.Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION);
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                startActivity(intent);
              }
              catch (Exception e2)
              {
                mStartupSettingsPending = false;
                startupPermissionResolved(false);
              }
            }
          }
        })
        .setNegativeButton(android.R.string.cancel, new android.content.DialogInterface.OnClickListener()
        {
          @Override
          public void onClick(android.content.DialogInterface dialog, int which)
          {
            startupPermissionResolved(false);
          }
        })
        .setOnCancelListener(new android.content.DialogInterface.OnCancelListener()
        {
          @Override
          public void onCancel(android.content.DialogInterface dialog)
          {
            startupPermissionResolved(false);
          }
        })
        .show();
      return;
    }

    /* Android 6 through 10: runtime storage permissions. */
    requestPermissions(new String[] {
        android.Manifest.permission.READ_EXTERNAL_STORAGE,
        android.Manifest.permission.WRITE_EXTERNAL_STORAGE },
        REQUEST_CODE_STARTUP_PERMISSIONS);
  }

  @Override
  public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults)
  {
    if (requestCode == REQUEST_MICROPHONE)
      microphoneRequestPending = false;
    if (requestCode == REQUEST_CODE_STARTUP_PERMISSIONS)
    {
      startupPermissionResolved(hasStoragePermission());
      return;
    }
    super.onRequestPermissionsResult(requestCode, permissions, grantResults);
  }

  @Override
  public void onActivityResult(int requestCode, int resultCode, Intent intent)
  {
    if (requestCode == 124)
    {
      if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.R)
      {
        if (android.os.Environment.isExternalStorageManager())
        {
          Intent restartIntent = getPackageManager().getLaunchIntentForPackage(getPackageName());
          if (restartIntent != null)
          {
            restartIntent.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(restartIntent);
          }
          finish();
        }
        else
        {
          try
          {
            Intent permIntent = new Intent(android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
            permIntent.addCategory("android.intent.category.DEFAULT");
            permIntent.setData(Uri.parse(String.format("package:%s", getPackageName())));
            startActivityForResult(permIntent, 124);
          }
          catch (Exception e)
          {
            Intent permIntent = new Intent(android.provider.Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION);
            startActivityForResult(permIntent, 124);
          }
        }
      }
      return;
    }

    if (intent == null)
      return;

    switch (requestCode)
    {
      case REQUEST_CODE_OPEN_DOCUMENT_TREE:
        {
          Uri uri = intent.getData();
          if (uri == null)
            break;
          if (Build.VERSION.SDK_INT >= 19)
            getContentResolver().takePersistableUriPermission(uri, intent.getFlags() & (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION));
          safTreeAdded(uri.toString());
        }
        break;

      default:
        break;
    }
  }

  public void requestOpenDocumentTree()
  {
    startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), REQUEST_CODE_OPEN_DOCUMENT_TREE);
  }

  /* Shared attributes for every vibrate() call.  Built lazily from
   * SDK-guarded paths only: AudioAttributes is API 21 and this class
   * must stay loadable on older devices.  The unsynchronized lazy init
   * is a benign race - the object is immutable and the reference write
   * is atomic. */
  private static AudioAttributes sVibrateAttrs;

  private static AudioAttributes vibrateAttrs()
  {
    if (sVibrateAttrs == null)
      sVibrateAttrs = new AudioAttributes.Builder()
          .setUsage(AudioAttributes.USAGE_GAME)
          .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
          .build();
    return sVibrateAttrs;
  }

  /* Per-device VibratorManager cache for the API 31+ dual-motor rumble
   * path.  Rumble amplitude changes arrive per frame during effect
   * ramps, and resolving InputDevice.getDevice() plus
   * getVibratorManager() costs a binder round trip each time; caching
   * them leaves only the vibrate() call itself on the hot path.
   * Referenced exclusively from SDK_INT >= S guarded code, so the
   * class is never loaded - and its API 31 member types never
   * resolved - on older devices. */
  @TargetApi(Build.VERSION_CODES.S)
  private static final class JoypadVibrators
  {
    private static final SparseArray<JoypadVibrators> sCache =
            new SparseArray<JoypadVibrators>();

    final VibratorManager vm;
    final int[] ids;

    private JoypadVibrators(VibratorManager vm, int[] ids)
    {
      this.vm = vm;
      this.ids = ids;
    }

    static JoypadVibrators get(int deviceId)
    {
      synchronized (sCache)
      {
        JoypadVibrators entry = sCache.get(deviceId);
        if (entry != null)
          return entry;

        InputDevice dev = InputDevice.getDevice(deviceId);
        if (dev == null)
          return null;

        VibratorManager vm = dev.getVibratorManager();
        entry = new JoypadVibrators(vm, vm.getVibratorIds());
        sCache.put(deviceId, entry);
        Log.i("RetroActivity", "doVibrateJoypad id=" + deviceId
            + ": " + entry.ids.length + " vibrator(s)");
        return entry;
      }
    }

    static void remove(int deviceId)
    {
      synchronized (sCache)
      {
        sCache.remove(deviceId);
      }
    }
  }

  private static final long[] RUMBLE_LOOP = {0, 1000};
  private static final long[] RUMBLE_PULSE = {0, 16};

  /* Keep VibrationEffect out of class initialization before API 26. */
  @TargetApi(26)
  private static final class RumbleEffects
  {
    private static final AtomicReferenceArray<VibrationEffect> loops =
        new AtomicReferenceArray<VibrationEffect>(256);

    static VibrationEffect loop(int amplitude)
    {
      VibrationEffect effect = loops.get(amplitude);
      if (effect == null)
      {
        effect = VibrationEffect.createWaveform(RUMBLE_LOOP, new int[]{0, amplitude}, 0);
        loops.set(amplitude, effect);
      }
      return effect;
    }
  }

  public void doVibrate(int id, int effect, int strength, int oneShot)
  {
    Vibrator vibrator = null;

    if (Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.JELLY_BEAN) {
      if (id == -1)
        vibrator = (Vibrator)getSystemService(Context.VIBRATOR_SERVICE);
      else
      {
        InputDevice dev = InputDevice.getDevice(id);

        if (dev != null)
          vibrator = dev.getVibrator();
      }
    }

    if (vibrator == null)
      return;

    if (strength == 0) {
      vibrator.cancel();
      return;
    }

    if (Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O) {
      VibrationEffect vibration = oneShot > 0
          ? VibrationEffect.createWaveform(RUMBLE_PULSE, new int[]{0, strength}, -1)
          : RumbleEffects.loop(strength);
      vibrator.vibrate(vibration, vibrateAttrs());
    } else {
      vibrator.vibrate(oneShot > 0 ? RUMBLE_PULSE : RUMBLE_LOOP, oneShot > 0 ? -1 : 0);
    }
  }

  /**
   * Vibrates a controller's motors independently for dual-rumble gamepads.
   *
   * On Android 12+ (API 31) this uses VibratorManager to address each
   * controller motor separately, preserving the RETRO_RUMBLE_STRONG /
   * RETRO_RUMBLE_WEAK distinction that the legacy single-vibrator path lost
   * by OR-merging both channels into one amplitude value.
   *
   * Falls back to doVibrate (single-vibrator) on Android < 12 or when the
   * controller does not expose multiple vibrators.
   *
   * @param id             InputDevice ID of the controller
   * @param strongStrength  Large / low-frequency motor amplitude (0–255)
   * @param weakStrength    Small / high-frequency motor amplitude (0–255)
   */
  public void doVibrateJoypad(int id, int strongStrength, int weakStrength)
  {
    /* USB DS4 and DualSense controllers may expose only one vibrator. */
    try
    {
      if (doVibrateUSB(id, strongStrength, weakStrength))
        return;
    }
    catch (RuntimeException e)
    {
      Log.w("RetroActivity", "USB rumble failed, trying platform vibrators", e);
    }

    /* Android 12+ (API 31): attempt the multi-vibrator path. */
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S)
    {
      if (doVibrateJoypadApi31(id, strongStrength, weakStrength))
        return;
    }

    /* Fallback for Android < 12 or when VibratorManager cannot be used:
     * drive the single vibrator with the stronger channel value so the
     * controller still rumbles rather than staying silent. */
    int fallbackStrength = Math.max(strongStrength, weakStrength);
    doVibrate(id, RETRO_RUMBLE_STRONG, fallbackStrength, 0);
  }

  /**
   * Inner implementation of doVibrateJoypad for Android 12+ (API 31).
   *
   * Uses InputDevice.getVibratorManager() to enumerate the controller's
   * vibrator IDs and drive them independently via CombinedVibration so each
   * motor receives its own amplitude.
   *
   * The mapping assumes vibratorIds[0] is the large / low-frequency
   * (strong) motor and vibratorIds[1] is the small / high-frequency (weak)
   * motor.  This ordering has been observed consistently for DualShock 4,
   * DualSense, and Xbox controllers on Android 12+, but is NOT guaranteed
   * by the Android API — treat this as a best-effort heuristic and code
   * defensively.
   *
   * @return true if vibration was handled, false to trigger fallback
   */
  @TargetApi(Build.VERSION_CODES.S)
  private boolean doVibrateJoypadApi31(int id, int strongStrength, int weakStrength)
  {
    JoypadVibrators cached = JoypadVibrators.get(id);
    if (cached == null)
      return false;

    VibratorManager vm  = cached.vm;
    int[]  vibratorIds  = cached.ids;

    if (vibratorIds.length == 0)
      return false;

    try
    {
      return doVibrateJoypadMotors(id, vm, vibratorIds,
          strongStrength, weakStrength);
    }
    catch (RuntimeException e)
    {
      /* Disconnect race: the cached manager can go stale between the
       * removal callback and a rumble call in flight.  Drop the entry
       * and let the caller take the single-vibrator fallback. */
      Log.w("RetroActivity", "doVibrateJoypad id=" + id
          + ": stale vibrator, invalidating", e);
      JoypadVibrators.remove(id);
      return false;
    }
  }

  @TargetApi(Build.VERSION_CODES.S)
  private boolean doVibrateJoypadMotors(int id, VibratorManager vm,
      int[] vibratorIds, int strongStrength, int weakStrength)
  {

    if (vibratorIds.length == 1)
    {
      /* Single-motor controller: use the stronger channel value so the
       * controller still rumbles rather than going silent. */
      int singleStrength = Math.max(strongStrength, weakStrength);
      Vibrator singleVibrator = vm.getVibrator(vibratorIds[0]);

      if (singleStrength == 0)
      {
        singleVibrator.cancel();
        return true;
      }

      singleVibrator.vibrate(RumbleEffects.loop(singleStrength), vibrateAttrs());
      return true;
    }

    /* Dual-motor (or more) path: cancel cleanly when both are zero. */
    if (strongStrength == 0 && weakStrength == 0)
    {
      vm.cancel();
      return true;
    }

    /* Drive both motors with independent looping waveforms. */
    VibrationEffect strongEffect = RumbleEffects.loop(strongStrength);
    VibrationEffect weakEffect   = RumbleEffects.loop(weakStrength);

    CombinedVibration combined = CombinedVibration.startParallel()
        .addVibrator(vibratorIds[0], strongEffect)
        .addVibrator(vibratorIds[1], weakEffect)
        .combine();

    vm.vibrate(combined);
    return true;
  }

  /**
   * Sends a dual-motor rumble report to a USB HID controller.
   *
   * Called from the native JNI thread during the rumble update cycle.
   * Returns false if the device is not a supported USB HID target,
   * permission has not yet been granted, or the transfer failed.
   *
   * @param deviceId  Android InputDevice ID (from InputDevice.getId())
   * @param strong    Large/low-frequency motor amplitude (0–255)
   * @param weak      Small/high-frequency motor amplitude (0–255)
   * @return true if the HID report was sent successfully
   */
  private boolean doVibrateUSB(int deviceId, int strong, int weak)
  {
    UsbDevice usbDevice = findUsbDeviceForInputDevice(deviceId);
    if (usbDevice == null)
      return false;

    UsbManager usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
    if (usbManager == null)
      return false;

    if (!usbManager.hasPermission(usbDevice))
    {
      requestUsbPermission(usbManager, usbDevice, deviceId);
      return false;
    }

    return sendUsbRumble(usbManager, usbDevice, deviceId, strong, weak);
  }

  /**
   * Finds the UsbDevice corresponding to the given Android InputDevice ID
   * by matching VID/PID. Returns null if the controller is not connected
   * via USB or is not a supported HID target.
   */
  private UsbDevice findUsbDeviceForInputDevice(int deviceId)
  {
    Integer key = Integer.valueOf(deviceId);

    synchronized (mUsbDeviceCache)
    {
      if (mUsbDeviceCache.containsKey(key))
        return mUsbDeviceCache.get(key);
    }

    UsbDevice resolved = resolveUsbDeviceForInputDevice(deviceId);

    synchronized (mUsbDeviceCache)
    {
      mUsbDeviceCache.put(key, resolved);
    }
    return resolved;
  }

  /** Uncached resolution behind findUsbDeviceForInputDevice. */
  private UsbDevice resolveUsbDeviceForInputDevice(int deviceId)
  {
    InputDevice inputDevice = InputDevice.getDevice(deviceId);
    if (inputDevice == null)
      return null;

    int vid = inputDevice.getVendorId();
    int pid = inputDevice.getProductId();

    if (!isSupportedUsbHidController(vid, pid))
      return null;

    UsbManager usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
    if (usbManager == null)
      return null;

    for (UsbDevice device : usbManager.getDeviceList().values())
    {
      if (device.getVendorId() == vid && device.getProductId() == pid)
        return device;
    }

    return null;
  }

  /** Returns true for controllers whose USB HID output report format is known. */
  private boolean isSupportedUsbHidController(int vid, int pid)
  {
    return vid == VID_SONY
            && (pid == PID_DS4_V1 || pid == PID_DS4_V2 || pid == PID_DUALSENSE);
  }

  /**
   * Requests USB permission from the system. Shows a one-time dialog to the
   * user. The pending-flag guard ensures we only issue one request at a time
   * per device. The BroadcastReceiver clears the flag when the user responds.
   */
  private void requestUsbPermission(UsbManager usbManager,
          UsbDevice usbDevice, int deviceId)
  {
    Integer key = Integer.valueOf(deviceId);
    if (Boolean.TRUE.equals(mUsbPermissionPending.get(key)))
      return;
    mUsbPermissionPending.put(key, Boolean.TRUE);
    PendingIntent pi = PendingIntent.getBroadcast(this, 0,
            new Intent(ACTION_USB_PERMISSION), PendingIntent.FLAG_IMMUTABLE);
    usbManager.requestPermission(usbDevice, pi);
    Log.i("RetroActivity", "doVibrateUSB: requested USB permission for "
            + usbDevice.getProductName() + " (inputDeviceId=" + deviceId + ")");
  }

  /**
   * Dispatches to the per-controller HID report builder. On transfer failure
   * the cached connection is closed so the next call will reopen it.
   */
  private boolean sendUsbRumble(UsbManager usbManager, UsbDevice usbDevice,
          int deviceId, int strong, int weak)
  {
    UsbDeviceConnection conn = getOrOpenUsbConnection(usbManager, usbDevice, deviceId);
    if (conn == null)
      return false;

    int vid = usbDevice.getVendorId();
    int pid = usbDevice.getProductId();

    try
    {
      if (vid == VID_SONY && (pid == PID_DS4_V1 || pid == PID_DS4_V2))
        return sendDs4Rumble(conn, strong, weak);
      if (vid == VID_SONY && pid == PID_DUALSENSE)
        return sendDualSenseRumble(conn, strong, weak);
    }
    catch (Exception e)
    {
      Log.e("RetroActivity", "doVibrateUSB: transfer failed, closing connection", e);
      closeUsbConnection(deviceId);
    }

    return false;
  }

  /** Returns the cached connection for this device, or opens a new one. */
  private UsbDeviceConnection getOrOpenUsbConnection(UsbManager usbManager,
          UsbDevice usbDevice, int deviceId)
  {
    Integer key = Integer.valueOf(deviceId);
    UsbDeviceConnection conn = mUsbConnections.get(key);
    if (conn != null)
      return conn;

    conn = usbManager.openDevice(usbDevice);
    if (conn == null)
    {
      Log.e("RetroActivity", "doVibrateUSB: failed to open USB device");
      return null;
    }

    mUsbConnections.put(key, conn);
    Log.i("RetroActivity", "doVibrateUSB: opened connection for inputDeviceId=" + deviceId);
    return conn;
  }

  private void closeUsbConnection(int deviceId)
  {
    UsbDeviceConnection conn = mUsbConnections.remove(Integer.valueOf(deviceId));
    if (conn != null)
      conn.close();
  }

  private void closeAllUsbConnections()
  {
    for (UsbDeviceConnection conn : mUsbConnections.values())
      conn.close();
    mUsbConnections.clear();
  }

  /* InputManager.InputDeviceListener — request USB permission as soon as a
   * supported controller is connected, before any rumble call can occur. */

  public void onInputDeviceAdded(int deviceId)
  {
    invalidateDeviceCaches(deviceId);

    if (Build.VERSION.SDK_INT < 19)
      return;
    UsbDevice usbDevice = findUsbDeviceForInputDevice(deviceId);
    if (usbDevice == null)
      return;
    UsbManager usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
    if (usbManager == null || usbManager.hasPermission(usbDevice))
      return;
    requestUsbPermission(usbManager, usbDevice, deviceId);
  }

  /**
   * Proactively requests USB permission for any DS4/DualSense already connected.
   *
   * InputDeviceListener.onInputDeviceAdded() only fires for devices that connect
   * AFTER the listener is registered — it does not fire for devices that were
   * already connected at startup or while the activity was backgrounded.  This
   * method fills that gap by iterating all current InputDevice IDs and requesting
   * permission for any supported USB HID controller that does not yet have it.
   *
   * Safe to call multiple times; the mUsbPermissionPending guard ensures at most
   * one in-flight permission request per device at any time.
   */
  private void requestPermissionForConnectedSonyControllers()
  {
    if (Build.VERSION.SDK_INT < 19)
      return;
    UsbManager usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
    if (usbManager == null)
      return;
    for (int deviceId : InputDevice.getDeviceIds())
    {
      UsbDevice usbDevice = findUsbDeviceForInputDevice(deviceId);
      if (usbDevice == null)
        continue;
      if (usbManager.hasPermission(usbDevice))
        continue;
      requestUsbPermission(usbManager, usbDevice, deviceId);
    }
  }

  @Override
  protected void onResume()
  {
    super.onResume();
    if (mStartupSettingsPending && mStartupSettingsPaused)
    {
      mStartupSettingsPending = false;
      mStartupSettingsPaused = false;
      startupPermissionResolved(hasStoragePermission());
    }
    /* Covers controllers connected at startup or while the activity was
     * backgrounded — cases where onInputDeviceAdded() never fires. */
    requestPermissionForConnectedSonyControllers();
  }

  public boolean isAlphabeticKeyboard(int deviceId)
  {
    InputDevice device = InputDevice.getDevice(deviceId);
    return device != null && device.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC;
  }

  public void onInputDeviceChanged(int deviceId)
  {
    /* The vibrator topology can change with the device. */
    invalidateDeviceCaches(deviceId);
  }

  public void onInputDeviceRemoved(int deviceId)
  {
    /* Close any cached USB connection so we don't hold a stale handle. */
    closeUsbConnection(deviceId);
    mUsbPermissionPending.remove(Integer.valueOf(deviceId));
    invalidateDeviceCaches(deviceId);
    /* Tell the native input driver: no input event marks a removal, so
     * this callback is the only way it learns that a pad is gone. */
    inputDeviceRemoved(deviceId);
  }

  /** Drops every cached per-device lookup for an input device id. */
  private void invalidateDeviceCaches(int deviceId)
  {
    synchronized (mUsbDeviceCache)
    {
      mUsbDeviceCache.remove(Integer.valueOf(deviceId));
    }
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S)
      JoypadVibrators.remove(deviceId);
  }

  /* The synchronous OUT transfer borrows the calling thread's report
   * until it returns. Both formats overwrite the same four bytes. */
  private static final ThreadLocal<byte[]> usbRumbleReport = new ThreadLocal<byte[]>()
  {
    @Override protected byte[] initialValue()
    {
      return new byte[48];
    }
  };

  /**
   * DS4 USB rumble: 48-byte HID SET_REPORT (class request).
   * Report ID 0x05; rumble bytes at offsets 3 (right/weak) and 4 (left/strong).
   */
  private boolean sendDs4Rumble(UsbDeviceConnection conn, int strong, int weak)
  {
    byte[] report = usbRumbleReport.get();
    report[0] = 0x05;                   /* Report ID */
    report[1] = 0x01;                   /* Flags: enable rumble */
    report[3] = (byte)(weak   & 0xFF);  /* Right motor (weak / high-freq) */
    report[4] = (byte)(strong & 0xFF);  /* Left  motor (strong / low-freq) */

    int result = conn.controlTransfer(
            0x21,    /* bmRequestType: Host→Device, Class, Interface */
            0x09,    /* bRequest: SET_REPORT */
            0x0305,  /* wValue: Report Type = Output (0x03), Report ID = 0x05 */
            0x0000,  /* wIndex: Interface 0 */
            report, report.length, 1000);

    return result == report.length;
  }

  /**
   * DualSense USB rumble: 48-byte HID SET_REPORT.
   * Report ID 0x02; rumble bytes at offsets 3 (right/weak) and 4 (left/strong).
   */
  private boolean sendDualSenseRumble(UsbDeviceConnection conn, int strong, int weak)
  {
    byte[] report = usbRumbleReport.get();
    report[0] = 0x02;                   /* Report ID */
    report[1] = (byte)0xFF;             /* Enable compatible rumble */
    report[3] = (byte)(weak   & 0xFF);  /* Right motor */
    report[4] = (byte)(strong & 0xFF);  /* Left  motor */

    int result = conn.controlTransfer(
            0x21,
            0x09,
            0x0302,  /* wValue: Output report, ID 0x02 */
            0x0000,
            report, report.length, 1000);

    return result == report.length;
  }

  @TargetApi(21)
  private static final class TouchHapticAttributes
  {
    static final AudioAttributes VALUE = new AudioAttributes.Builder()
        .setUsage(AudioAttributes.USAGE_ASSISTANCE_SONIFICATION)
        .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build();
  }

  @TargetApi(26)
  private static final class TouchHapticEffect
  {
    static final VibrationEffect VALUE = VibrationEffect.createOneShot(
        30, VibrationEffect.DEFAULT_AMPLITUDE);
  }

  private final android.os.Handler mTouchHapticHandler =
      new android.os.Handler(android.os.Looper.getMainLooper());
  private final java.util.concurrent.atomic.AtomicBoolean mTouchHapticPending =
      new java.util.concurrent.atomic.AtomicBoolean();
  private boolean mTouchVibratorResolved;
  private Vibrator mTouchVibrator;
  private final Runnable mTouchHaptic = new Runnable() {
    @Override
    public void run() {
      mTouchHapticPending.set(false);
      if (!getWindow().getDecorView().hasWindowFocus()
          || Settings.System.getInt(getContentResolver(),
              Settings.System.HAPTIC_FEEDBACK_ENABLED, 0) == 0)
        return;

      if (!mTouchVibratorResolved) {
        mTouchVibrator = (Vibrator)getSystemService(Context.VIBRATOR_SERVICE);
        if (mTouchVibrator != null && !mTouchVibrator.hasVibrator())
          mTouchVibrator = null;
        mTouchVibratorResolved = true;
      }
      if (mTouchVibrator == null)
        return;

      if (Build.VERSION.SDK_INT >= 26)
        mTouchVibrator.vibrate(TouchHapticEffect.VALUE, TouchHapticAttributes.VALUE);
      else if (Build.VERSION.SDK_INT >= 21)
        mTouchVibrator.vibrate(30, TouchHapticAttributes.VALUE);
      else
        mTouchVibrator.vibrate(30);
    }
  };

  public void doHapticFeedback(final int effect)
  {
    if (effect == HapticFeedbackConstants.KEYBOARD_PRESS) {
      if (mTouchHapticPending.compareAndSet(false, true)
          && !mTouchHapticHandler.post(mTouchHaptic))
        mTouchHapticPending.set(false);
      return;
    }
    // Called from the native app thread. View.performHapticFeedback is not
    // documented as thread safe, so hand it to the UI thread.
    runOnUiThread(new Runnable() {
      @Override
      public void run() {
        getWindow().getDecorView().performHapticFeedback(effect,
            HapticFeedbackConstants.FLAG_IGNORE_VIEW_SETTING);
      }
    });
  }

  // Exiting cleanly from NDK seems to be nearly impossible.
  // Have to use exit(0) to avoid weird things happening, even with runOnUiThread() approaches.
  // Use a separate JNI function to explicitly trigger the readback.
  public void onRetroArchExit()
  {
      finish();
  }

  /** Use one volume list so a mount change cannot shift indices mid-read. */
  public String[] getVolumePaths()
  {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R)
      return null;

    StorageManager manager = (StorageManager)getApplicationContext()
        .getSystemService(Context.STORAGE_SERVICE);
    if (manager == null)
      return null;
    List<StorageVolume> volumes = manager.getStorageVolumes();
    if (volumes == null || volumes.isEmpty())
      return null;

    String[] paths = new String[volumes.size()];
    for (int i = 0; i < paths.length; i++)
    {
      try
      {
        StorageVolume volume = volumes.get(i);
        File dir = volume == null ? null : volume.getDirectory();
        if (dir != null)
          paths[i] = dir.getPath();
      }
      catch (RuntimeException e)
      {
        Log.w("RetroActivityCommon", "Storage volume unavailable", e);
      }
    }
    return paths;
  }

  public String[] getPersistedSafTrees()
  {
    if (Build.VERSION.SDK_INT >= 19)
    {
      List<android.content.UriPermission> permissions =
          getContentResolver().getPersistedUriPermissions();
      String[] trees = new String[permissions.size()];
      for (int i = 0; i < trees.length; i++)
      {
        Uri uri = permissions.get(i).getUri();
        if (uri != null)
          trees[i] = uri.toString();
      }
      return trees;
    }
    else
      return new String[0];
  }

// https://stackoverflow.com/questions/4553650/how-to-check-device-natural-default-orientation-on-android-i-e-get-landscape/4555528#4555528
  public int getDeviceDefaultOrientation() {
    WindowManager windowManager = (WindowManager)getSystemService(Context.WINDOW_SERVICE);
    Configuration config = getResources().getConfiguration();
    int rotation = windowManager.getDefaultDisplay().getRotation();

    if (((rotation == Surface.ROTATION_0 || rotation == Surface.ROTATION_180) &&
        config.orientation == Configuration.ORIENTATION_LANDSCAPE)
        || ((rotation == Surface.ROTATION_90 || rotation == Surface.ROTATION_270) &&
        config.orientation == Configuration.ORIENTATION_PORTRAIT))
    {
      return Configuration.ORIENTATION_LANDSCAPE;
    }else{
      return Configuration.ORIENTATION_PORTRAIT;
    }
  }

  public void setScreenOrientation(int orientation)
  {
    int naturalOrientation = getDeviceDefaultOrientation();
    int newOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;

    // We assume no device has a natural orientation that is reversed
    switch (naturalOrientation) {
      case Configuration.ORIENTATION_PORTRAIT:
      {
        if (orientation == FRONTEND_ORIENTATION_0) {
          newOrientation = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
        }else if (orientation == FRONTEND_ORIENTATION_90) {
          newOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE;
        }else if (orientation == FRONTEND_ORIENTATION_180) {
          newOrientation = ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT;
        }else if (orientation == FRONTEND_ORIENTATION_270) {
          newOrientation = ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE;
        }
        break;
      }
      case Configuration.ORIENTATION_LANDSCAPE:
      {
        if (orientation == FRONTEND_ORIENTATION_0) {
          newOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE;
        }else if (orientation == FRONTEND_ORIENTATION_90) {
          newOrientation = ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT;
        }else if (orientation == FRONTEND_ORIENTATION_180) {
          newOrientation = ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE;
        }else if (orientation == FRONTEND_ORIENTATION_270) {
          newOrientation = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
        }
        break;
      }
    }

    screenOrientation = newOrientation;

    Log.i("RetroActivity", "setting new orientation to " + screenOrientation);

    runOnUiThread(new Runnable() {
      @Override
      public void run() {
        setRequestedOrientation(screenOrientation);
      }
    });
  }

  public String getUserLanguageString()
  {
    final Locale locale = Locale.getDefault();
    final String lang = locale.getLanguage();

    if (lang.length() == 0)
      return "en";

    final String country = locale.getCountry();
    if (country.length() == 0)
      return lang;

    return lang + '_' + country;
  }

  /* Live values of native-owned window settings, pushed over JNI on
   * config load and whenever they change (see
   * android_app_set_window_settings in platform_unix.c). */
  protected volatile boolean notchWriteOver = false;
  protected volatile boolean autoMouseGrab = false;

  public void setWindowSettings(boolean notchWriteOver, boolean autoMouseGrab)
  {
    boolean notchChanged = (this.notchWriteOver != notchWriteOver);

    this.notchWriteOver = notchWriteOver;
    this.autoMouseGrab = autoMouseGrab;

    if (notchChanged)
      onNotchSettingChanged();
  }

  /* Overridden where a display cutout mode is applied, so a changed
   * notch setting takes effect without waiting for the next resume. */
  protected void onNotchSettingChanged()
  {
  }

  @TargetApi(24)
  public void setSustainedPerformanceMode(boolean on)
  {
    sustainedPerformanceMode = on;

    if (Build.VERSION.SDK_INT >= 24) {
      if (isSustainedPerformanceModeSupported()) {
        /* Window attributes are the UI thread's to touch, and this is
         * called from the native thread (config load, settings change) as
         * well as from onResume(). Post and return: the native thread must
         * not wait on the UI thread's looper, which may be occupied by a
         * lifecycle transition that is itself waiting for the native thread
         * to acknowledge it. */
        runOnUiThread(new Runnable() {
          @Override
          public void run() {
            Log.i("RetroActivity", "setting sustained performance mode to " + sustainedPerformanceMode);

            getWindow().setSustainedPerformanceMode(sustainedPerformanceMode);
          }
        });
      }
    }
  }

  @TargetApi(24)
  public boolean isSustainedPerformanceModeSupported()
  {
    boolean supported = false;

    if (Build.VERSION.SDK_INT >= 24)
    {
      PowerManager powerManager = (PowerManager)getSystemService(Context.POWER_SERVICE);

      if (powerManager.isSustainedPerformanceModeSupported())
        supported = true;
    }

    Log.i("RetroActivity", "isSustainedPerformanceModeSupported? " + supported);

    return supported;
  }

  /**
   * The refresh rate the screen is actually running at, in Hz, or 0
   * if it cannot be determined.
   *
   * Three tiers, because the way to reach the Display changed twice
   * and this ships back to API 16:
   *
   *  - API 30+ : Activity.getDisplay().  getDefaultDisplay() is
   *              deprecated from here, and on a non-visual context it
   *              can hand back something that reports nothing useful.
   *  - API 23+ : the display's current Display.Mode, which is the
   *              exact rate of the mode in effect rather than a
   *              rounded nominal figure.
   *  - below   : Display.getRefreshRate(), present since API 1.
   *
   * Read live rather than cached: the rate changes underneath us when
   * the system switches mode, which is precisely what a user checking
   * this setting wants to see.
   */
  /**
   * The display modes the screen supports, packed for JNI as
   * the current id followed by {id, packed size, millihertz} per mode.
   *
   * Mode enumeration is API 23: Display.getSupportedModes() and
   * Display.Mode both arrived in Marshmallow, and nothing before it
   * exposes more than the size currently in effect.  So on older
   * devices - Lollipop, KitKat, and the API 16 floor the jelly-bean
   * tree still builds against - this reports a single mode
   * describing the current state, which is all the platform knows.
   * That keeps the caller's shape identical everywhere: there is
   * always at least one mode, and exactly one of them is current.
   *
   * Refresh rate is carried as millihertz because the caller's
   * config carries an integer rate alongside the float one, and
   * 59.94 must not become 59 on the way through.
   *
   * Returns null when nothing can be determined.
   */
  @SuppressWarnings("deprecation")
  public int[] getDisplayModeSnapshot()
  {
    try
    {
      Display display = getActiveDisplay();

      if (display == null)
        return null;

      if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
      {
        Display.Mode[] modes = display.getSupportedModes();

        if (modes != null && modes.length > 0)
        {
          int[] packed = new int[1 + modes.length * 3];

          for (int i = 0; i < modes.length; i++)
          {
            Display.Mode mode = modes[i];
            int offset = 1 + i * 3;
            packed[offset]     = mode.getModeId();
            packed[offset + 1] = packDisplaySize(mode.getPhysicalWidth(), mode.getPhysicalHeight());
            packed[offset + 2] = Math.round(mode.getRefreshRate() * 1000.0f);
          }

          packed[0] = modes.length == 1 ? packed[1] : getCurrentDisplayModeId(display);
          return packed;
        }
      }

      /* Pre-Marshmallow, or a display that reports no modes: describe
       * the one state we can see. */
      {
        Point size = new Point();

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.JELLY_BEAN_MR1)
          display.getRealSize(size);
        else
          display.getSize(size);

        if (size.x <= 0 || size.y <= 0)
          return null;

        return new int[] {
          0, 0, packDisplaySize(size.x, size.y),
          Math.round(display.getRefreshRate() * 1000.0f)
        };
      }
    }
    catch (Exception e)
    {
      Log.w("RetroActivityCommon", "getDisplayModeSnapshot failed: " + e.getMessage());
      return null;
    }
  }

  /* Match VIDEO_SCALE_PACK, including its unsigned clamp. */
  private static int packDisplaySize(int width, int height)
  {
    return ((width & ~0xffff) != 0 ? 0xffff0000 : width << 16)
        | ((height & ~0xffff) != 0 ? 0xffff : height);
  }

  /** Android's app density includes the user's display size setting. */
  public int getDisplayDensityDpi()
  {
    return getResources().getDisplayMetrics().densityDpi;
  }

  /** Width and height in the upper 16 bits each, millihertz in the low 32.
   * Zero asks native code to use the mode list fallback. */
  public long getCurrentDisplayInfo()
  {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M)
      return 0;

    try
    {
      Display display = getActiveDisplay();
      Display.Mode mode = display != null ? display.getMode() : null;
      if (mode == null)
        return 0;

      int width = mode.getPhysicalWidth();
      int height = mode.getPhysicalHeight();
      if (width <= 0 || height <= 0 || width > 0xffff || height > 0xffff)
        return 0;

      return ((long)width << 48) | ((long)height << 32)
          | (Math.round(mode.getRefreshRate() * 1000.0f) & 0xffffffffL);
    }
    catch (Exception e)
    {
      return 0;
    }
  }

  /**
   * The mode id currently in effect, or 0 when it cannot be
   * determined - which is also the id reported for the synthesised
   * single mode on pre-Marshmallow devices, so the two agree.
   */
  public int getCurrentDisplayModeId()
  {
    try
    {
      Display display = getActiveDisplay();

      if (display == null || Build.VERSION.SDK_INT < Build.VERSION_CODES.M)
        return 0;

      return getCurrentDisplayModeId(display);
    }
    catch (Exception e)
    {
      return 0;
    }
  }

  @TargetApi(23)
  private static int getCurrentDisplayModeId(Display display)
  {
    try
    {
      Display.Mode mode = display.getMode();
      return (mode != null) ? mode.getModeId() : 0;
    }
    catch (Exception e)
    {
      Log.w("RetroActivityCommon",
            "getCurrentDisplayModeId failed: " + e.getMessage());
      return 0;
    }
  }

  /**
   * Asks the system for a display mode by id.  Returns false when
   * the request cannot be made, which on anything before API 23
   * means always: preferredDisplayModeId arrived with the mode API
   * itself, and there is no older way to ask.
   *
   * A request, not a guarantee - the system may keep the current
   * mode.  getCurrentDisplayModeId() is what says whether it took.
   */
  public boolean setDisplayModeId(final int modeId)
  {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M)
      return false;

    try
    {
      /* Window attributes are the UI thread's to touch. */
      runOnUiThread(new Runnable() {
        @Override
        public void run()
        {
          try
          {
            WindowManager.LayoutParams params = getWindow().getAttributes();

            params.preferredDisplayModeId     = modeId;

            /* Clearing the rate preference is what makes the mode
             * request effective.
             *
             * preferredRefreshRate is a SEPARATE request, and the two
             * contradict each other: a rate preference of 60 makes
             * the framework vote
             *   APP_REQUEST_REFRESH_RATE_RANGE [60, 60]
             *                     disableRefreshRateSwitching=true
             * which pins the display at 60 no matter which mode id
             * was asked for.  Selecting a 120 Hz mode then changed
             * nothing, because the app was still asking not to leave
             * 60.  The mode id names a rate already, so a rate
             * preference alongside it is redundant as well as
             * conflicting. */
            params.preferredRefreshRate       = 0.0f;

            getWindow().setAttributes(params);

            /* Remember it, so onResume() does not re-pin the rate and
             * undo this the next time the app comes forward. */
            explicitDisplayModeId             = modeId;

            Log.i("RetroActivityCommon",
                  "preferredDisplayModeId set to " + modeId
                  + " (rate preference cleared); display now reports"
                  + " mode " + getCurrentDisplayModeId());
          }
          catch (Exception e)
          {
            Log.w("RetroActivityCommon",
                  "setDisplayModeId failed: " + e.getMessage());
          }
        }
      });
      return true;
    }
    catch (Exception e)
    {
      Log.w("RetroActivityCommon",
            "setDisplayModeId failed: " + e.getMessage());
      return false;
    }
  }

  /**
   * Re-assert a chosen display mode when the activity comes back to
   * the foreground.
   *
   * The window is torn down when the app goes to the background, and
   * the mode chosen for it does not survive - which is why a 120 Hz
   * selection came back as 60 on returning from the Android UI.
   * Nothing was overriding it; it had simply gone with the window.
   */
  protected void reapplyDisplayMode()
  {
    if (explicitDisplayModeId == 0)
      return;
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M)
      return;

    try
    {
      WindowManager.LayoutParams params = getWindow().getAttributes();

      if (params.preferredDisplayModeId == explicitDisplayModeId
            && params.preferredRefreshRate == 0.0f)
        return;

      params.preferredDisplayModeId = explicitDisplayModeId;
      params.preferredRefreshRate   = 0.0f;
      getWindow().setAttributes(params);

      Log.i("RetroActivityCommon",
            "Re-applied display mode " + explicitDisplayModeId
            + " on resume; display reports mode "
            + getCurrentDisplayModeId());
    }
    catch (Exception e)
    {
      Log.w("RetroActivityCommon",
            "reapplyDisplayMode failed: " + e.getMessage());
    }
  }

  /**
   * Non-zero once a display mode has been chosen explicitly, which
   * means the refresh rate preference must not be re-applied: doing
   * so re-pins the rate and undoes the selection.
   */
  protected int explicitDisplayModeId = 0;

  /**
   * True when a display mode has been chosen explicitly, so a caller
   * knows not to express a competing rate preference.
   */
  public boolean hasExplicitDisplayMode()
  {
    return explicitDisplayModeId != 0;
  }

  /**
   * The Display this activity is on.  getDefaultDisplay() is
   * deprecated from API 30, and on a non-visual context it can hand
   * back something that reports nothing useful, so prefer the
   * activity's own display where it exists.
   */
  @SuppressWarnings("deprecation")
  private Display getActiveDisplay()
  {
    Display display = null;

    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
      display = getDisplay();

    if (display == null)
    {
      WindowManager wm = (WindowManager)getSystemService(Context.WINDOW_SERVICE);
      if (wm != null)
        display = wm.getDefaultDisplay();
    }

    return display;
  }

  /** The versioned feature query is available from Android 7.0. */
  public boolean hasVulkan11()
  {
    return Build.VERSION.SDK_INT >= Build.VERSION_CODES.N
        && getPackageManager().hasSystemFeature(
            android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x00401000);
  }

  /**
   * The display's peak luminance in nits, as its HDR capabilities
   * report it (API 24); 0 where the display reports none or is not HDR.
   */
  public float getHdrMaxLuminance()
  {
    try
    {
      Display display = getActiveDisplay();

      if (display == null || Build.VERSION.SDK_INT < Build.VERSION_CODES.N)
        return 0.0f;

      return SecondDisplayController.peakNits(display);
    }
    catch (Exception e)
    {
      return 0.0f;
    }
  }

  public float getRefreshRate()
  {
    try
    {
      Display display = getActiveDisplay();

      if (display == null)
        return 0.0f;

      if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
      {
        Display.Mode mode = display.getMode();
        if (mode != null)
          return mode.getRefreshRate();
      }

      return display.getRefreshRate();
    }
    catch (Exception e)
    {
      Log.w("RetroActivityCommon", "getRefreshRate failed: " + e.getMessage());
      return 0.0f;
    }
  }

  /** Keep the order in sync with android_env_launch_paths. */
  public String[] getLaunchPaths(Intent intent)
  {
    String config = intent.getStringExtra("CONFIGFILE");
    String core = intent.getStringExtra("LIBRETRO");
    String content = intent.getStringExtra("ROM");
    String shared = intent.getStringExtra("SDCARD");
    String apk = intent.getStringExtra("APK");
    String external = intent.getStringExtra("EXTERNAL");
    String data = intent.getStringExtra("DATADIR");
    if (config == null && core == null && content == null && shared == null
          && apk == null && external == null && data == null)
      return null;
    return new String[] {config, core, content, shared, apk, external, data};
  }

  public String getVersionCodeExtra(Intent intent)
  {
    return intent.getStringExtra("VERSIONCODE");
  }

  @SuppressWarnings("deprecation")
  public int getInstalledVersionCode()
  {
    try
    {
      return getPackageManager().getPackageInfo(getPackageName(), 0).versionCode;
    }
    catch (android.content.pm.PackageManager.NameNotFoundException e)
    {
      return 0;
    }
  }

  public boolean isInputDevicePresent(int id)
  {
    return InputDevice.getDevice(id) != null;
  }

  public InputDevice lookupInputDevice(int id)
  {
    return InputDevice.getDevice(id);
  }

  @TargetApi(19)
  private static boolean keyboardIdDiffers(int id, int vendor, int product)
  {
    InputDevice device = InputDevice.getDevice(id);
    return device != null && (device.getVendorId() != vendor || device.getProductId() != product);
  }

  /** Missing devices block registration until their removal is processed. */
  public boolean keyboardIdsDiffer(int first, int second, int vendor, int product)
  {
    // Before KitKat all keyboards have the same implicit zero IDs.
    return Build.VERSION.SDK_INT >= Build.VERSION_CODES.KITKAT
        && keyboardIdDiffers(first, vendor, product)
        && (second == first || keyboardIdDiffers(second, vendor, product));
  }

  public String lookupInputDeviceName(int id)
  {
    InputDevice device = InputDevice.getDevice(id);
    return device == null ? null : device.getName();
  }

  public String getInputDeviceName(InputDevice device)
  {
    return device.getName();
  }

  public byte[][] getGamepadProfiles(byte[] name, int vendor, int product)
  {
    return GamepadProfiles.lookup(name, vendor, product);
  }

  /** Only queried for the built-in Android Gamepad fallback. */
  @TargetApi(19)
  public int getGamepadLayout(int id)
  {
    if (Build.VERSION.SDK_INT < 19)
      return 0;
    InputDevice pad = InputDevice.getDevice(id);
    if (pad == null || (pad.getSources() & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD)
      return 0;

    // Bits shared with android_input_configure_gamepad(). Prefer a complete
    // hat and the dedicated trigger pair when devices expose both forms.
    int layout = 0;
    if (pad.getMotionRange(MotionEvent.AXIS_HAT_X) == null ||
        pad.getMotionRange(MotionEvent.AXIS_HAT_Y) == null)
    {
      boolean[] keys = pad.hasKeys(KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN,
          KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT);
      if (keys[0] && keys[1] && keys[2] && keys[3])
        layout |= 1;
    }
    if (pad.getMotionRange(MotionEvent.AXIS_LTRIGGER) != null &&
        pad.getMotionRange(MotionEvent.AXIS_RTRIGGER) != null)
      layout |= 2;
    else if (pad.getMotionRange(MotionEvent.AXIS_BRAKE) != null &&
             pad.getMotionRange(MotionEvent.AXIS_GAS) != null)
      layout |= 4;
    return layout;
  }

  /** Called on KitKat and later. Keep both IDs from the same device as the name. */
  @TargetApi(19)
  public long getInputDeviceHardwareIds(InputDevice device)
  {
    return ((long)device.getVendorId() << 32) | (device.getProductId() & 0xffffffffL);
  }

  /** Only controller IMEs override the pad name during hotplug. */
  public String getControllerIme(Intent intent)
  {
    String ime = intent != null ? intent.getStringExtra("IME") : null;
    if (ime == null || ime.isEmpty())
      ime = Settings.Secure.getString(getContentResolver(), Settings.Secure.DEFAULT_INPUT_METHOD);

    if (ime != null && (ime.contains("net.obsidianx.android.mogaime")
          || ime.contains("com.ccpcreations.android.WiiUseAndroid")
          || ime.contains("com.hexad.bluezime")))
      return ime;
    return null;
  }

  /* Accept the positive decimal prefix that native atoi used for launch extras. */
  private static int audioDefault(String text, int fallback)
  {
    if (text == null)
      return fallback;

    int i = 0;
    int value = 0;
    while (i < text.length() && text.charAt(i) <= ' ')
      i++;
    if (i < text.length() && text.charAt(i) == '+')
      i++;
    while (i < text.length())
    {
      int digit = text.charAt(i++) - '0';
      if (digit < 0 || digit > 9)
        break;
      if (value > (Integer.MAX_VALUE - digit) / 10)
        return fallback;
      value = value * 10 + digit;
    }
    return value > 0 ? value : fallback;
  }

  private static int audioExtra(Intent intent, String key, int fallback)
  {
    try
    {
      return audioDefault(intent.getStringExtra(key), fallback);
    }
    catch (RuntimeException e)
    {
      return fallback;
    }
  }

  @TargetApi(17)
  private static int audioProperty(AudioManager manager, String key, int fallback)
  {
    try
    {
      return audioDefault(manager.getProperty(key), fallback);
    }
    catch (RuntimeException e)
    {
      return fallback;
    }
  }

  /** Sample rate in the high word, frames per buffer in the low word. */
  public long getAudioDefaults(Intent intent, int rate, int frames)
  {
    if (intent != null)
    {
      rate = audioExtra(intent, "AUDIO_RATE", rate);
      frames = audioExtra(intent, "AUDIO_FRAMES", frames);
    }

    if ((rate <= 0 || frames <= 0) && Build.VERSION.SDK_INT >= Build.VERSION_CODES.JELLY_BEAN_MR1)
    {
      try
      {
        AudioManager manager = (AudioManager)getSystemService(Context.AUDIO_SERVICE);
        if (manager != null)
        {
          if (rate <= 0)
            rate = audioProperty(manager, AudioManager.PROPERTY_OUTPUT_SAMPLE_RATE, rate);
          if (frames <= 0)
            frames = audioProperty(manager, AudioManager.PROPERTY_OUTPUT_FRAMES_PER_BUFFER, frames);
        }
      }
      catch (RuntimeException e)
      {
        Log.w("RetroActivityCommon", "Audio defaults unavailable", e);
      }
    }
    return ((long)rate << 32) | (frames & 0xffffffffL);
  }

  /* Keep AudioDeviceInfo out of JNI signatures on pre-M devices. */
  @TargetApi(23)
  private static final class AudioOutputs
  {
    static AudioDeviceInfo[] devices(Context context, int direction)
    {
      AudioManager manager = (AudioManager)context.getSystemService(Context.AUDIO_SERVICE);
      return manager == null ? null : manager.getDevices(direction);
    }

    static long info(Object device)
    {
      AudioDeviceInfo output = (AudioDeviceInfo)device;
      int id = output.getId();
      return id > 0 ? ((long)id << 32) | (output.getType() & 0xffffffffL) : 0;
    }

    static String name(Object device)
    {
      CharSequence name = ((AudioDeviceInfo)device).getProductName();
      // Native uses the same fallback for null and empty product names.
      return name == null || name.length() == 0 ? null : name.toString();
    }

    static long caps(Context context, int id)
    {
      AudioDeviceInfo[] outputs = devices(context, AudioManager.GET_DEVICES_OUTPUTS);
      if (outputs != null)
      {
        for (AudioDeviceInfo output : outputs)
        {
          if (output == null || output.getId() != id)
            continue;

          int maxChannels = 0;
          int[] counts = output.getChannelCounts();
          if (counts != null)
            for (int count : counts)
              maxChannels = Math.max(maxChannels, count);

          long caps = (long)maxChannels << 1;
          int[] encodings = output.getEncodings();
          if (encodings != null)
            for (int encoding : encodings)
              if (encoding == AudioFormat.ENCODING_AC3)
                return caps | 1;
          return caps;
        }
      }
      return -1;
    }
  }

  private static final int REQUEST_MICROPHONE = 2137;
  private boolean microphoneRequestPending;

  public boolean ensureMicrophonePermission()
  {
    if (Build.VERSION.SDK_INT < 23 || checkSelfPermission(android.Manifest.permission.RECORD_AUDIO)
          == android.content.pm.PackageManager.PERMISSION_GRANTED)
      return true;
    runOnUiThread(new Runnable() {
      @Override public void run() {
        if (!microphoneRequestPending && !isFinishing() &&
              checkSelfPermission(android.Manifest.permission.RECORD_AUDIO)
              != android.content.pm.PackageManager.PERMISSION_GRANTED) {
          microphoneRequestPending = true;
          requestPermissions(new String[]{android.Manifest.permission.RECORD_AUDIO}, REQUEST_MICROPHONE);
        }
      }
    });
    return false;
  }

  public Object[] getAudioInputs()
  {
    return Build.VERSION.SDK_INT >= 23 ? AudioOutputs.devices(this, AudioManager.GET_DEVICES_INPUTS) : null;
  }

  public Object[] getAudioOutputs()
  {
    return Build.VERSION.SDK_INT >= Build.VERSION_CODES.M ? AudioOutputs.devices(this, AudioManager.GET_DEVICES_OUTPUTS) : null;
  }

  /** Device ID in the high word and type in the low word. */
  public long getAudioOutputInfo(Object device)
  {
    return AudioOutputs.info(device);
  }

  public String getAudioOutputName(Object device)
  {
    return AudioOutputs.name(device);
  }

  /** Maximum channel count shifted left one, AC-3 in bit zero, or -1 if absent. */
  public long getAudioDeviceCaps(int id)
  {
    return Build.VERSION.SDK_INT >= Build.VERSION_CODES.M ? AudioOutputs.caps(this, id) : -1;
  }

  private static final IntentFilter BATTERY_FILTER =
      new IntentFilter(Intent.ACTION_BATTERY_CHANGED);

  /** Power state in the high byte, battery percentage in the low byte. */
  public int getBatteryStatus()
  {
    Intent battery = registerReceiver(null, BATTERY_FILTER);
    if (battery == null)
      return FRONTEND_POWERSTATE_NONE;

    int status = battery.getIntExtra(BatteryManager.EXTRA_STATUS, -1);
    int powerstate;
    if (status == BatteryManager.BATTERY_STATUS_FULL)
      powerstate = FRONTEND_POWERSTATE_CHARGED;
    else if (status == BatteryManager.BATTERY_STATUS_CHARGING)
      powerstate = FRONTEND_POWERSTATE_CHARGING;
    else if (!battery.getBooleanExtra(BatteryManager.EXTRA_PRESENT, false))
      powerstate = FRONTEND_POWERSTATE_NO_SOURCE;
    else
      powerstate = FRONTEND_POWERSTATE_ON_POWER_SOURCE;

    int level = battery.getIntExtra(BatteryManager.EXTRA_LEVEL, 0);
    int scale = battery.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
    int percent = scale > 0 ? (int)((float)level / scale * 100.0f) : 0;
    return (powerstate << 8) | Math.max(0, Math.min(100, percent));
  }

  public boolean isAndroidTV()
  {
    Configuration config = getResources().getConfiguration();
    UiModeManager uiModeManager = (UiModeManager)getSystemService(UI_MODE_SERVICE);

    if (uiModeManager.getCurrentModeType() == Configuration.UI_MODE_TYPE_TELEVISION)
    {
      Log.i("RetroActivity", "isAndroidTV == true");
      return true;
    }
    else
    {
      Log.i("RetroActivity", "isAndroidTV == false");
      return false;
    }
  }

  @Override
  public void onConfigurationChanged(Configuration newConfig) {
    int oldOrientation = 0;
    boolean hasOldOrientation = false;

    super.onConfigurationChanged(newConfig);
    if (secondDisplay != null)
      secondDisplay.onConfigurationChanged();

    Log.i("RetroActivity", "onConfigurationChanged: orientation is now " + newConfig.orientation);

    SharedPreferences prefs = UserPreferences.getPreferences(this);
    SharedPreferences.Editor edit = prefs.edit();

    hasOldOrientation = prefs.contains("ORIENTATION");

    if (hasOldOrientation)
      oldOrientation = prefs.getInt("ORIENTATION", 0);

    edit.putInt("ORIENTATION", newConfig.orientation);
    edit.apply();

    Log.i("RetroActivity", "hasOldOrientation? " + hasOldOrientation + " newOrientation: " + newConfig.orientation + " oldOrientation: " + oldOrientation);
  }

  /**
   * Checks if this version of RetroArch is a Play Store build.
   *
   * @return true if this is a Play Store build, false otherwise
   */
  public boolean isPlayStoreBuild() {
    return BuildConfig.PLAY_STORE_BUILD;
  }

  /**
   * Checks if this version of RetroArch is a Meta Quest build.
   *
   * @return true if this is a Meta Quest build, false otherwise
   */
  public boolean isMetaQuestBuild() {
    return BuildConfig.META_QUEST_BUILD;
  }

  /**
   * Gets the list of available cores that can be downloaded as Dynamic Feature Modules.
   *
   * @return the list of available cores
   */
  public String[] getAvailableCores() {
    int id = getResources().getIdentifier(
      "module_names_" + Build.CPU_ABI.replace('-', '_'),
      "array",
      getPackageName()
    );

    if (id == 0) {
      Log.w("RetroActivity", "No dynamic feature core list found for ABI: " + Build.CPU_ABI);
      return new String[0];
    }

    return getResources().getStringArray(id);
  }

  public boolean isCoreInstalled(String coreName) {
    // Module names collapse dashes to underscores. Only accept the canonical core name.
    String moduleName = sanitizeCoreName(coreName);
    if (!PlayCoreManager.getInstance().isModuleInstalled(moduleName)
          || !coreName.equals(unsanitizeCoreName(moduleName)))
      return false;

    SharedPreferences prefs = UserPreferences.getPreferences(this);
    return !prefs.getBoolean("core_deleted_" + coreName, false)
          && Arrays.asList(getAvailableCores()).contains(coreName);
  }

  /**
   * Asks the system to download a core.
   *
   * @param coreName Name of the core to install
   * @param generation Native download identifier to return with the result.
   */
  public void downloadCore(final String coreName, final int generation) {
    Log.i("RetroActivity", "downloadCore: " + coreName);

    SharedPreferences prefs = UserPreferences.getPreferences(this);
    prefs.edit().remove("core_deleted_" + coreName).apply();

    PlayCoreManager.getInstance().downloadCore(coreName, generation);
  }

  /**
   * Asks the system to delete a core.
   *
   * Note that the actual module deletion will not happen immediately (the OS will delete
   * it whenever it feels like it), but the symlink will still be immediately removed.
   *
   * @param coreName Name of the core to delete
   */
  public void deleteCore(String coreName) {
    Log.i("RetroActivity", "deleteCore: " + coreName);

    String newFilename = getCorePath() + coreName + "_libretro_android.so";
    new File(newFilename).delete();

    SharedPreferences prefs = UserPreferences.getPreferences(this);
    prefs.edit().putBoolean("core_deleted_" + coreName, true).apply();

    PlayCoreManager.getInstance().deleteCore(coreName);
  }

  /////////////// System (IME) keyboard ///////////////

  /* A near-invisible EditText that proxies the system soft keyboard for the
   * menu's text entry, so users get clipboard paste and password managers
   * (which the built-in on-screen keyboard cannot offer). Committed/pasted
   * text is forwarded to native via onSystemKeyboardInput(). */
  private EditText keyboardEditText;
  private boolean  keyboardActive;
  private boolean  keyboardSuppressWatcher;

  /**
   * Raises the native system keyboard for menu text entry.
   *
   * Called from native code (the menu on-screen keyboard path). Runs the
   * UI work on the UI thread.
   *
   * @param label       Hint shown in the keyboard field, or null.
   * @param initialText Text to pre-fill the field with, or null.
   */
  public void showKeyboard(final String label, final String initialText) {
    runOnUiThread(new Runnable() {
      @Override public void run() {
        if (keyboardEditText == null) {
          keyboardEditText = new EditText(RetroActivityCommon.this) {
            @Override public boolean onKeyPreIme(int keyCode, KeyEvent event) {
              /* BACK while the keyboard is up = dismiss without confirming. */
              if (keyCode == KeyEvent.KEYCODE_BACK
                    && event.getAction() == KeyEvent.ACTION_UP
                    && keyboardActive) {
                hideKeyboard();
                onSystemKeyboardInput(null, true);
                return true;
              }
              return super.onKeyPreIme(keyCode, event);
            }
          };
          keyboardEditText.setSingleLine(true);
          keyboardEditText.setImeOptions(EditorInfo.IME_ACTION_DONE
                | EditorInfo.IME_FLAG_NO_EXTRACT_UI
                | EditorInfo.IME_FLAG_NO_FULLSCREEN);
          keyboardEditText.setAlpha(0.0f);

          keyboardEditText.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void onTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void afterTextChanged(Editable s) {
              if (keyboardActive && !keyboardSuppressWatcher)
                onSystemKeyboardInput(s.toString(), false);
            }
          });

          keyboardEditText.setOnEditorActionListener(new TextView.OnEditorActionListener() {
            @Override public boolean onEditorAction(TextView v, int actionId, KeyEvent event) {
              if (actionId == EditorInfo.IME_ACTION_DONE
                    || actionId == EditorInfo.IME_ACTION_GO
                    || actionId == EditorInfo.IME_ACTION_SEARCH
                    || actionId == EditorInfo.IME_ACTION_NEXT
                    || (event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER)) {
                String text = v.getText().toString();
                hideKeyboard();
                onSystemKeyboardInput(text, true);
                return true;
              }
              return false;
            }
          });

          addContentView(keyboardEditText, new ViewGroup.LayoutParams(1, 1));
        }

        keyboardActive = true;
        keyboardSuppressWatcher = true;
        keyboardEditText.setText(initialText != null ? initialText : "");
        keyboardEditText.setSelection(0, keyboardEditText.getText().length());
        keyboardSuppressWatcher = false;
        if (label != null)
          keyboardEditText.setHint(label);
        keyboardEditText.setVisibility(View.VISIBLE);
        keyboardEditText.setFocusable(true);
        keyboardEditText.setFocusableInTouchMode(true);
        keyboardEditText.requestFocus();

        askForKeyboard();
      }
    });
  }

  private void askForKeyboard() {
    InputMethodManager imm = (InputMethodManager)
          getSystemService(Context.INPUT_METHOD_SERVICE);
    if (imm != null)
      imm.showSoftInput(keyboardEditText, InputMethodManager.SHOW_FORCED);
  }

  /**
   * Shows the second display on display ordinal of the last published
   * list, or hides it for 0; request numbers the request. Called from
   * native code on any thread; posts to the UI thread and returns.
   */
  public void setSecondDisplay(final int ordinal, final int request) {
    runOnUiThread(new Runnable() {
      @Override public void run() {
        if (secondDisplay != null)
          secondDisplay.show(ordinal, request);
      }
    });
  }

  /**
   * Replaces the second display's surface of generation with a new one.
   * Called from native code on any thread; posts to the UI thread and
   * returns.
   */
  public void renewSecondSurface(final int generation) {
    runOnUiThread(new Runnable() {
      @Override public void run() {
        if (secondDisplay != null)
          secondDisplay.renew(generation);
      }
    });
  }

  /**
   * Covers the displays whose ids are in ids with black, and uncovers
   * the rest. Called from native code on any thread; posts to the UI
   * thread and returns.
   */
  public void setBlankDisplays(final int[] ids) {
    runOnUiThread(new Runnable() {
      @Override public void run() {
        if (secondDisplay != null)
          secondDisplay.blank(ids);
      }
    });
  }

  /**
   * Moves this Activity onto the display whose id is displayId; move
   * numbers the move. Called from native code on any thread; posts to
   * the UI thread and returns.
   */
  public void moveToDisplay(final int displayId, final int move) {
    runOnUiThread(new Runnable() {
      @Override public void run() {
        if (secondDisplay != null)
          secondDisplay.moveTo(displayId, move);
      }
    });
  }

  /**
   * Dismisses the system keyboard.
   *
   * Called from native code and after the user confirms or cancels.
   */
  public void hideKeyboard() {
    runOnUiThread(new Runnable() {
      @Override public void run() {
        if (keyboardEditText == null)
          return;
        keyboardActive = false;
        InputMethodManager imm = (InputMethodManager)
              getSystemService(Context.INPUT_METHOD_SERVICE);
        if (imm != null)
          imm.hideSoftInputFromWindow(keyboardEditText.getWindowToken(), 0);
        keyboardEditText.clearFocus();
        keyboardEditText.setVisibility(View.GONE);
      }
    });
  }

  @TargetApi(29)
  @Override
  public void onTopResumedActivityChanged(boolean top) {
    super.onTopResumedActivityChanged(top);
    if (secondDisplay != null)
      secondDisplay.onTopResumedChanged(top);
  }

  /* On a one-focus system the IME refuses the field while another
   * window holds the focus; it serves the field again only after this
   * returns */
  @Override
  public void onWindowFocusChanged(boolean hasFocus) {
    super.onWindowFocusChanged(hasFocus);
    if (secondDisplay != null)
      secondDisplay.onFocusChanged(hasFocus);
    if (hasFocus && keyboardActive && keyboardEditText != null)
      keyboardEditText.post(new Runnable() {
        @Override public void run() {
          if (keyboardActive)
            askForKeyboard();
        }
      });
  }

  /////////////// JNI methods ///////////////



  /**
   * Called when a core install is initiated.
   *
   * @param generation Native download identifier.
   * @param successful true if success, false if failure
   */
  public native void coreInstallInitiated(int generation, boolean successful);

  /**
   * Called when the status of a core install has changed.
   *
   * @param status One of INSTALL_STATUS_DOWNLOADING, INSTALL_STATUS_INSTALLING,
   *               INSTALL_STATUS_INSTALLED, or INSTALL_STATUS_FAILED
   * @param bytesDownloaded Number of bytes downloaded.
   * @param totalBytesToDownload Total number of bytes to download.
   */
  public native void coreInstallStatusChanged(int status, long bytesDownloaded, long totalBytesToDownload);

  /**
   * Called when the user grants access to a Storage Access Framework tree.
   */
  public native void safTreeAdded(String tree);

  /**
   * Tells the native side that the startup storage-permission flow has
   * finished, releasing the startup gate.  granted reflects the current
   * permission state; startup proceeds either way, falling back to
   * app-private storage when denied.
   */
  public native void permissionsResolved(boolean granted);

  /**
   * Forwards system-keyboard text to native menu input.
   *
   * @param text     Current text, or null to cancel (keyboard dismissed).
   * @param finished true when the user confirmed (Done/Enter) or cancelled.
   */
  public void onSystemKeyboardInput(String text, boolean finished) {
    // Pass the immutable string's UTF-16 length with the edit to avoid a JNI lookup.
    postSystemKeyboardInput(text, text != null ? text.length() : 0, finished);
  }

  private native void postSystemKeyboardInput(String text, int units, boolean finished);

  /**
   * Tells the native input driver that Android removed an input device.
   *
   * @param deviceId The id the device had.
   */
  public native void inputDeviceRemoved(int deviceId);



  /////////////// Private methods ///////////////



  /**
   * Sanitizes a core name so that it can be used when dealing with
   * Dynamic Feature Modules. Needed because Gradle modules cannot use
   * dashes, but we have at least one core name ("mesen-s") that uses them.
   *
   * @param coreName Name of the core to sanitize.
   * @return The sanitized core name.
   */
  public String sanitizeCoreName(String coreName) {
    return "core_" + coreName.replace('-', '_');
  }

  /**
   * Unsanitizes a core name from its module name.
   *
   * @param coreName Name of the core to unsanitize.
   * @return The unsanitized core name.
   */
  public String unsanitizeCoreName(String coreName) {
    if(coreName.equals("core_mesen_s")) {
      return "mesen-s";
    }

    return coreName.substring(5);
  }

  /**
   * Gets the path to the RetroArch cores directory.
   *
   * @return The path to the RetroArch cores directory
   */
  private String getCorePath() {
    String path = getApplicationInfo().dataDir + "/cores/";
    new File(path).mkdirs();

    return path;
  }

  /**
   * Cleans up existing symlinks before new ones are created.
   */
  private void cleanupSymlinks() {
    if(Build.VERSION.SDK_INT < Build.VERSION_CODES.LOLLIPOP) return;

    synchronized (mSymlinkLock) {
      File[] files = new File(getCorePath()).listFiles();
      if(files == null) return;
      for(int i = 0; i < files.length; i++) {
        try {
          Os.readlink(files[i].getAbsolutePath());
          files[i].delete();
        } catch (Exception e) {
          // File is not a symlink, so don't delete.
        }
      }
    }
  }

  /**
   * Triggers a symlink update in the known places that Dynamic Feature Modules
   * are installed to.
   */
  public void updateSymlinks() {
    if(!isPlayStoreBuild()) return;

    synchronized (mSymlinkLock) {
      List<String> availableCores = Arrays.asList(getAvailableCores());
      SharedPreferences prefs = UserPreferences.getPreferences(this);
      String corePath = getCorePath();
      traverseFilesystem(getFilesDir(), availableCores, prefs, corePath);
      traverseFilesystem(new File(getApplicationInfo().nativeLibraryDir),
              availableCores, prefs, corePath);
    }
  }

  /**
   * Traverse the filesystem, looking for native libraries.
   * Symlinks any libraries it finds to the main RetroArch "cores" folder,
   * updating any existing symlinks with the correct path to the native libraries.
   *
   * This is necessary because Dynamic Feature Modules are first downloaded
   * and installed to a temporary location on disk, before being moved
   * to a more permanent location by the system at a later point.
   *
   * This could probably be done in native code instead, if that's preferred.
   *
   * @param file The parent directory of the tree to traverse.
   * @param cores List of cores to update.
   * @param filenames List of filenames to update.
   */
  private void traverseFilesystem(File file, List<String> availableCores,
          SharedPreferences prefs, String corePath) {
    if(Build.VERSION.SDK_INT < Build.VERSION_CODES.LOLLIPOP) return;

    File[] list = file.listFiles();
    if(list == null) return;

    // Check each file in a directory to see if it's a native library.
    for(int i = 0; i < list.length; i++) {
      File child = list[i];
      String name = child.getName();

      if(name.startsWith("lib") && name.endsWith(".so") && !name.contains("retroarch-activity")) {
        // Found a native library!
        String core = name.subSequence(3, name.length() - 3).toString();
        String filename = child.getAbsolutePath();

        if(!prefs.getBoolean("core_deleted_" + core, false)
                && availableCores.contains(core)) {
          // Generate the destination filename and delete any existing symlinks / cores
          String newFilename = corePath + core + "_libretro_android.so";
          new File(newFilename).delete();

          try {
            Os.symlink(filename, newFilename);
          } catch (Exception e) {
            // Symlink failed to be created. Should never happen.
          }
        }
      } else if(child.isDirectory()) {
        // Found another directory, so traverse it
        traverseFilesystem(child, availableCores, prefs, corePath);
      }
    }
  }

  public boolean isScreenReaderEnabled() {
    AccessibilityManager accessibilityManager = (AccessibilityManager) getSystemService(ACCESSIBILITY_SERVICE);
    boolean isAccessibilityEnabled = accessibilityManager.isEnabled();
    boolean isExploreByTouchEnabled = accessibilityManager.isTouchExplorationEnabled();
    return isAccessibilityEnabled && isExploreByTouchEnabled;
  }

  /**
   * Speaks message through the running screen reader.
   *
   * @param interrupt Whether to cut off the current speech first. TalkBack
   *                  queues announcements, it does not replace them.
   */
  public void accessibilitySpeak(String message, boolean interrupt) {
    if (interrupt) {
      AccessibilityManager accessibilityManager = (AccessibilityManager) getSystemService(ACCESSIBILITY_SERVICE);
      /* interrupt() throws if accessibility is off */
      if (accessibilityManager.isEnabled())
        accessibilityManager.interrupt();
    }
    getWindow().getDecorView().announceForAccessibility(message);
  }
}
