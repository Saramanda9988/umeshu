package io.umeshu.runtime;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/** Exercise the production Java/JNI reader on the release bundle before packaging. */
public final class BundleStreamTest {
    private static void check(byte[] frame) throws IOException {
        try (BundleInputStream decoded = new BundleInputStream(new ByteArrayInputStream(frame));
             ZipInputStream zip = new ZipInputStream(decoded)) {
            int entries = 0;
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null; ) {
                entries++;
                if (entry.getMethod() != ZipEntry.STORED) throw new AssertionError(entry.getName());
                long size = zip.transferTo(OutputStream.nullOutputStream());
                if (size != entry.getSize()) throw new AssertionError(entry.getName());
            }
            decoded.finish();
            if (entries == 0) throw new AssertionError("Empty runtime bundle");
        }
    }

    private static void reject(byte[] frame) {
        try {
            check(frame);
            throw new AssertionError("Accepted invalid Zstandard frame");
        } catch (IOException expected) {
            // The installer must see an error before replacing any files.
        }
    }

    // A raw block with an explicit window and no frame content size. Only
    // the window descriptor changes between the accepted and rejected inputs.
    private static void checkWindowLimit() throws IOException {
        var dst = new ByteArrayOutputStream();
        try (var zip = new ZipOutputStream(dst)) {
            var file = new ZipEntry("wine/test.dat");
            file.setMethod(ZipEntry.STORED);
            file.setSize(0);
            file.setCrc(0);
            zip.putNextEntry(file);
            zip.closeEntry();
        }
        byte[] payload = dst.toByteArray();
        int block = (payload.length << 3) | 1; // last block, raw
        byte[] header = {0x28, (byte) 0xb5, 0x2f, (byte) 0xfd, 0, (23 - 10) << 3,
                         (byte) block, (byte) (block >>> 8), (byte) (block >>> 16)};
        byte[] frame = Arrays.copyOf(header, header.length + payload.length);
        System.arraycopy(payload, 0, frame, header.length, payload.length);
        check(frame);
        frame[5]++; // 8 MiB + 1/8 of the base window
        reject(frame);
    }

    public static void main(String[] args) throws IOException {
        checkWindowLimit();
        byte[] frame = Files.readAllBytes(Path.of(args[0]));
        check(frame);
        reject(Arrays.copyOf(frame, frame.length - 1));
        reject(Arrays.copyOf(frame, frame.length + 1));
        frame[frame.length - 1] ^= 1;
        reject(frame);
    }
}
