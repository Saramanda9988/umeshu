package io.umeshu.runtime;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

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

    public static void main(String[] args) throws IOException {
        byte[] frame = Files.readAllBytes(Path.of(args[0]));
        check(frame);
        reject(Arrays.copyOf(frame, frame.length - 1));
        reject(Arrays.copyOf(frame, frame.length + 1));
        frame[frame.length - 1] ^= 1;
        reject(frame);
    }
}
