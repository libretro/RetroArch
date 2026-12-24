/* SPDX-License-Identifier: GPL-3.0-or-later */
package com.retroarch.browser.provider;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;

/* One immutable, process-local PNG. A reader that has opened the pipe
 * retains its own cursor even when the next drag replaces the image. */
public final class QrImageProvider extends ContentProvider
      implements ContentProvider.PipeDataWriter<QrImageProvider.Payload>
{
   private static Uri current;
   private static Payload image;
   private static ByteBuffer spare;

   static final class Payload
   {
      final ByteBuffer bytes;
      int readers;

      Payload(ByteBuffer bytes)
      {
         this.bytes = bytes;
      }
   }

   /* A checked-out buffer belongs exclusively to the native producer until
    * publication. Never expose a previous payload's unused tail. */
   public static synchronized ByteBuffer acquire(int size)
   {
      if (spare == null || spare.capacity() < size)
         return ByteBuffer.allocateDirect(size);
      ByteBuffer bytes = spare;
      spare = null;
      java.nio.Buffer bounds = bytes;
      bounds.clear();
      bounds.limit(size);
      return bytes;
   }

   public static synchronized void recycle(ByteBuffer bytes)
   {
      if (spare == null || spare.capacity() < bytes.capacity())
         spare = bytes;
   }

   public static synchronized Uri publish(String pkg, ByteBuffer png)
   {
      current = Uri.parse("content://" + pkg + ".qr/" +
            java.util.UUID.randomUUID() + "/qr.png");
      if (image != null && image.readers == 0)
         recycle(image.bytes);
      image = new Payload(png);
      /* Bound retention even if the source window disappears before ENDED.
       * Keep the URI usable briefly for asynchronous readers after DROP. */
      final Uri sent = current;
      new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(
            new Runnable()
            {
               @Override public void run() { discard(sent); }
            }, 60000);
      return current;
   }

   public static synchronized void discard(Uri uri)
   {
      if (uri != null && uri.equals(current))
      {
         if (image.readers == 0)
            recycle(image.bytes);
         image = null;
         current = null;
      }
   }

   private static synchronized int size(Uri uri)
   {
      return uri.equals(current) ? image.bytes.remaining() : -1;
   }

   private static synchronized Payload borrow(Uri uri)
   {
      if (!uri.equals(current))
         return null;
      image.readers++;
      return image;
   }

   private static synchronized void release(Payload payload)
   {
      if (--payload.readers == 0 && payload != image)
         recycle(payload.bytes);
   }

   @Override public boolean onCreate() { return true; }

   @Override public String getType(Uri uri)
   {
      return size(uri) >= 0 ? "image/png" : null;
   }

   @Override public Cursor query(Uri uri, String[] columns, String selection,
         String[] args, String order)
   {
      int length = size(uri);
      if (length < 0)
         return null;
      if (columns == null)
         columns = new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
      MatrixCursor cursor = new MatrixCursor(columns, 1);
      MatrixCursor.RowBuilder row = cursor.newRow();
      for (String column : columns)
      {
         if (OpenableColumns.DISPLAY_NAME.equals(column))
            row.add("qr.png");
         else if (OpenableColumns.SIZE.equals(column))
            row.add(length);
         else
            row.add(null);
      }
      return cursor;
   }

   @Override public ParcelFileDescriptor openFile(Uri uri, String mode)
         throws FileNotFoundException
   {
      Payload payload = "r".equals(mode) ? borrow(uri) : null;
      if (payload == null)
         throw new FileNotFoundException();
      boolean handedOff = false;
      try
      {
         ParcelFileDescriptor pipe = openPipeHelper(uri, "image/png", null, payload, this);
         handedOff = true;
         return pipe;
      }
      finally
      {
         if (!handedOff)
            release(payload);
      }
   }

   @Override public void writeDataToPipe(ParcelFileDescriptor output, Uri uri,
         String type, Bundle opts, Payload payload)
   {
      /* openPipeHelper owns the descriptor and closes it on return. */
      try
      {
         ByteBuffer png = payload.bytes.asReadOnlyBuffer();
         FileChannel channel = new FileOutputStream(output.getFileDescriptor()).getChannel();
         while (png.hasRemaining())
            channel.write(png);
      }
      catch (IOException ignored) { /* Receiver closed early. */ }
      finally { release(payload); }
   }

   @Override public Uri insert(Uri uri, ContentValues values)
   {
      throw new UnsupportedOperationException();
   }

   @Override public int update(Uri uri, ContentValues values, String where, String[] args)
   {
      throw new UnsupportedOperationException();
   }

   @Override public int delete(Uri uri, String where, String[] args)
   {
      throw new UnsupportedOperationException();
   }
}
