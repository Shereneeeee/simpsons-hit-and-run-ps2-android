package com.port.simpsonshitandrun;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import java.io.FileInputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class IsoInspector {
    public static class Result {
        public String displayName = "simpsons_hit_and_run.iso";
        public long sizeBytes = 0;
        public String serialId = "UNKNOWN";
        public boolean isChd = false;
        public boolean readable = false;
    }

    public static Result inspect(Context ctx, Uri uri) {
        Result res = new Result();
        try (Cursor c = ctx.getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int nIdx = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                int sIdx = c.getColumnIndex(OpenableColumns.SIZE);
                if (nIdx >= 0) res.displayName = c.getString(nIdx);
                if (sIdx >= 0) res.sizeBytes = c.getLong(sIdx);
            }
        } catch (Exception ignored) {}

        String lower = res.displayName.toLowerCase(Locale.US);
        if (lower.endsWith(".chd")) {
            res.isChd = true;
            res.serialId = "CHD-IMAGE";
            res.readable = true;
            return res;
        }

        try (ParcelFileDescriptor pfd = ctx.getContentResolver().openFileDescriptor(uri, "r")) {
            if (pfd == null) return res;
            res.readable = true;
            try (FileInputStream fis = new FileInputStream(pfd.getFileDescriptor())) {
                FileChannel ch = fis.getChannel();
                final int sector = 2048;
                ByteBuffer pvd = ByteBuffer.allocate(sector).order(ByteOrder.LITTLE_ENDIAN);
                ch.position(16L * sector);
                if (readFull(ch, pvd) < 200) return res;
                byte[] pvdArr = pvd.array();
                String sig = new String(pvdArr, 1, 5, StandardCharsets.US_ASCII);
                if (!"CD001".equals(sig)) return res;

                int rootLba = ByteBuffer.wrap(pvdArr, 158, 4).order(ByteOrder.LITTLE_ENDIAN).getInt();
                int rootSize = Math.min(ByteBuffer.wrap(pvdArr, 166, 4).order(ByteOrder.LITTLE_ENDIAN).getInt(), 65536);
                ByteBuffer dirBuf = ByteBuffer.allocate(rootSize);
                ch.position(((long) rootLba) * sector);
                readFull(ch, dirBuf);
                byte[] dir = dirBuf.array();

                int pos = 0;
                while (pos < dir.length) {
                    int recLen = dir[pos] & 0xFF;
                    if (recLen == 0) {
                        int nextSec = ((pos / sector) + 1) * sector;
                        if (nextSec <= pos) break;
                        pos = nextSec;
                        continue;
                    }
                    if (pos + 34 > dir.length) break;
                    int lba = ByteBuffer.wrap(dir, pos + 2, 4).order(ByteOrder.LITTLE_ENDIAN).getInt();
                    int fileLen = Math.min(ByteBuffer.wrap(dir, pos + 10, 4).order(ByteOrder.LITTLE_ENDIAN).getInt(), 4096);
                    int nameLen = dir[pos + 32] & 0xFF;
                    if (pos + 33 + nameLen > dir.length) break;
                    String name = new String(dir, pos + 33, nameLen, StandardCharsets.US_ASCII).toUpperCase(Locale.US);
                    if (name.startsWith("SYSTEM.CNF")) {
                        ByteBuffer cnfBuf = ByteBuffer.allocate(fileLen);
                        ch.position(((long) lba) * sector);
                        readFull(ch, cnfBuf);
                        String cnfText = new String(cnfBuf.array(), StandardCharsets.US_ASCII);
                        Pattern p = Pattern.compile("BOOT2\\s*=\\s*cdrom0:\\s*\\\\?\\s*([A-Z]{4})_(\\d{3})\\.(\\d{2})", Pattern.CASE_INSENSITIVE);
                        Matcher m = p.matcher(cnfText);
                        if (m.find()) {
                            res.serialId = m.group(1).toUpperCase(Locale.US) + "-" + m.group(2) + m.group(3);
                        }
                        break;
                    }
                    pos += recLen;
                }
            }
        } catch (Exception ignored) {}
        return res;
    }

    private static int readFull(FileChannel ch, ByteBuffer dst) throws Exception {
        dst.clear();
        int total = 0;
        while (dst.hasRemaining()) {
            int n = ch.read(dst);
            if (n < 0) break;
            total += n;
        }
        return total;
    }
}
