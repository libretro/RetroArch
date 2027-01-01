package com.retroarch.browser.retroactivity;

import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.Charset;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.TreeSet;

/** Loaded once, on the first Android controller without a loose profile. */
final class GamepadProfiles
{
  private static final GamepadProfiles INSTANCE = load();
  private final HashMap<Object, ArrayList<Integer>> index = new HashMap<>();
  private final byte[][] records;

  private static GamepadProfiles load()
  {
    InputStream stream = GamepadProfiles.class.getResourceAsStream("/retroarch-gamepads.bin");
    if (stream == null)
      return null;
    try (DataInputStream in = new DataInputStream(new BufferedInputStream(stream)))
    {
      return new GamepadProfiles(in);
    }
    catch (IOException e)
    {
      return null;
    }
  }

  private void add(Object key, int id)
  {
    ArrayList<Integer> ids = index.get(key);
    if (ids == null)
      index.put(key, ids = new ArrayList<>());
    ids.add(id);
  }

  private GamepadProfiles(DataInputStream in) throws IOException
  {
    if (in.readInt() != 0x52415031) // RAP1, see gamepad-profiles.gradle
      throw new IOException("Unknown gamepad database");
    int count = in.readInt();
    if (count < 0 || count > 65535)
      throw new IOException("Invalid profile count");
    records = new byte[count][];
    for (int i = 0; i < count; i++)
    {
      int keys = in.readUnsignedByte();
      for (int j = 0; j < keys; j++)
      {
        String name = in.readUTF();
        int vendor = in.readUnsignedShort();
        int product = in.readUnsignedShort();
        if (!name.isEmpty())
          add(name, i);
        if (vendor != 0 && product != 0)
          add((vendor << 16) | product, i);
      }
      int size = in.readInt();
      if (size <= 0 || size > 1048576)
        throw new IOException("Invalid profile size");
      records[i] = new byte[size];
      in.readFully(records[i]);
    }
  }

  static byte[][] lookup(byte[] name, int vendor, int product)
  {
    if (INSTANCE == null)
      return null;
    // Union the two candidate sets in filename order. Native code scores
    // individual alternatives, including physical location constraints.
    TreeSet<Integer> ids = new TreeSet<>();
    ArrayList<Integer> byName = INSTANCE.index.get(new String(name, Charset.forName("UTF-8")));
    ArrayList<Integer> byId = INSTANCE.index.get((vendor << 16) | product);
    if (byName != null)
      ids.addAll(byName);
    if (byId != null)
      ids.addAll(byId);
    if (ids.isEmpty())
      return null;
    byte[][] matches = new byte[ids.size()][];
    int i = 0;
    for (int id : ids)
      matches[i++] = INSTANCE.records[id];
    return matches;
  }
}
