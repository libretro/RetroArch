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
      implements ContentProvider.PipeDataWriter<ByteBuffer>
{
   private static Uri current;
   private static ByteBuffer image;

   public static synchronized Uri publish(String pkg, ByteBuffer png)
   {
      current = Uri.parse("content://" + pkg + ".qr/" +
            java.util.UUID.randomUUID() + "/qr.png");
      image = png.asReadOnlyBuffer();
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
         image = null;
         current = null;
      }
   }

   private static synchronized ByteBuffer borrow(Uri uri)
   {
      return uri.equals(current) ? image.duplicate() : null;
   }

   @Override public boolean onCreate() { return true; }

   @Override public String getType(Uri uri)
   {
      return borrow(uri) != null ? "image/png" : null;
   }

   @Override public Cursor query(Uri uri, String[] columns, String selection,
         String[] args, String order)
   {
      ByteBuffer png = borrow(uri);
      if (png == null)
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
            row.add(png.remaining());
         else
            row.add(null);
      }
      return cursor;
   }

   @Override public ParcelFileDescriptor openFile(Uri uri, String mode)
         throws FileNotFoundException
   {
      ByteBuffer png = borrow(uri);
      if (!"r".equals(mode) || png == null)
         throw new FileNotFoundException();
      return openPipeHelper(uri, "image/png", null, png, this);
   }

   @Override public void writeDataToPipe(ParcelFileDescriptor output, Uri uri,
         String type, Bundle opts, ByteBuffer png)
   {
      /* openPipeHelper owns the descriptor and closes it on return. */
      try
      {
         FileChannel channel = new FileOutputStream(output.getFileDescriptor()).getChannel();
         while (png.hasRemaining())
            channel.write(png);
      }
      catch (IOException ignored) { /* Receiver closed early. */ }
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
