// Host-side packer shared by Gradle and build_apk.py. Never shipped in the APK.
import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import static java.nio.charset.StandardCharsets.UTF_8;

class PackGamepadProfiles {
  private static final Pattern KEY = Pattern.compile(
      "^(input_(?:vendor_id|product_id|device|driver)(?:_alt[1-9])?)\\s*=\\s*");
  private static final Pattern VALUE = Pattern.compile(
      "(?:\"([^\"]*)\"|([^#\\s]+))\\s*(?:#.*)?");

  private static boolean writeProfile(DataOutputStream out, Path file) throws IOException {
    Map<String, String> keys = new HashMap<>();
    StringBuilder body = new StringBuilder();
    boolean first = true;
    for (String line : Files.readAllLines(file, UTF_8)) {
      if (first && line.startsWith("\uFEFF"))
        line = line.substring(1);
      first = false;
      String clean = line.trim();
      if (clean.startsWith("#include") || line.indexOf('\0') >= 0)
        throw new IOException("Unsupported directive or NUL in " + file);
      if (clean.isEmpty() || clean.startsWith("#"))
        continue;
      body.append(line).append('\n');
      Matcher key = KEY.matcher(clean);
      if (key.find()) {
        Matcher value = VALUE.matcher(clean.substring(key.end()));
        if (!value.matches())
          throw new IOException("Cannot index " + key.group(1) + " in " + file);
        keys.putIfAbsent(key.group(1), value.group(1) != null ? value.group(1) : value.group(2));
      }
    }

    if (!"android".equals(keys.get("input_driver"))) {
      System.err.println("Skipping non-Android profile " + file);
      return false;
    }
    if (out == null)
      return true;

    // Disabled duplicates have no active identity and stay unindexed.
    List<String> suffixes = new ArrayList<>();
    for (int i = 0; i <= 9; i++) {
      String suffix = i == 0 ? "" : "_alt" + i;
      if (!keys.getOrDefault("input_device" + suffix, "").isEmpty()
          || (id(keys, "input_vendor_id" + suffix) != 0
              && id(keys, "input_product_id" + suffix) != 0))
        suffixes.add(suffix);
    }
    out.writeByte(suffixes.size());
    for (String suffix : suffixes) {
      out.writeUTF(keys.getOrDefault("input_device" + suffix, ""));
      out.writeShort(id(keys, "input_vendor_id" + suffix));
      out.writeShort(id(keys, "input_product_id" + suffix));
    }
    byte[] record = (file.getFileName() + "\0" + body).getBytes(UTF_8);
    if (record.length > 1048576)
      throw new IOException("Oversized gamepad profile " + file);
    out.writeInt(record.length);
    out.write(record);
    return true;
  }

  private static int id(Map<String, String> keys, String key) {
    return Integer.decode(keys.getOrDefault(key, "0")) & 65535;
  }

  public static void main(String[] args) throws IOException {
    Path source = Path.of(args[0]);
    Path dir = Files.createDirectories(Path.of(args[1]));
    List<Path> profiles = new ArrayList<>();
    try (var files = Files.newDirectoryStream(source)) {
      for (Path file : files)
        if (file.getFileName().toString().endsWith(".cfg") && Files.isRegularFile(file))
          profiles.add(file);
    }
    if (profiles.isEmpty())
      return;
    profiles.sort(Comparator.comparing(p -> p.getFileName().toString()));
    boolean loose = args.length == 3 && args[2].equals("loose");
    ByteArrayOutputStream records = new ByteArrayOutputStream();
    DataOutputStream data = new DataOutputStream(records);
    int count = 0;
    for (Path profile : profiles) {
      if (!writeProfile(loose ? null : data, profile))
        continue;
      if (loose)
        Files.copy(profile, Files.createDirectories(dir.resolve("android")).resolve(profile.getFileName()));
      count++;
    }
    if (count == 0)
      return;
    Path notice = source.resolveSibling("COPYING");
    if (Files.isRegularFile(notice))
      Files.copy(notice, dir.resolve(loose ? "COPYING" : "retroarch-gamepads-LICENSE.txt"));
    if (!loose) {
      if (count > 65535)
        throw new IOException("Too many gamepad profiles");
      try (DataOutputStream out = new DataOutputStream(
          Files.newOutputStream(dir.resolve("retroarch-gamepads.bin")))) {
        out.writeInt(0x52415031); // RAP1, see GamepadProfiles.java
        out.writeInt(count);
        records.writeTo(out);
      }
    }
  }
}
