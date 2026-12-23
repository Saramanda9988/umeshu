package io.umeshu.runtime;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.channels.Channels;
import java.nio.channels.ReadableByteChannel;
import java.util.Objects;

/** Decodes the single Zstandard frame containing the embedded runtime ZIP. */
final class BundleInputStream extends InputStream {
    static { System.loadLibrary("umeshu_android_jni"); }

    private final ReadableByteChannel source;
    private final ByteBuffer input = ByteBuffer.allocateDirect(128 * 1024);
    private final ByteBuffer output = ByteBuffer.allocateDirect(128 * 1024);
    private final int[] positions = new int[2];
    private long decoder;
    private boolean finished;

    BundleInputStream(InputStream source) throws IOException {
        this.source = Channels.newChannel(source);
        input.limit(0);
        output.limit(0);
        decoder = create();
        if (decoder == 0) throw new IOException("Cannot initialize runtime decoder");
    }

    private boolean availableBlock() throws IOException {
        if (decoder == 0) throw new IOException("Runtime decoder closed");
        while (!output.hasRemaining()) {
            if (finished) return false;
            if (!input.hasRemaining()) {
                input.clear();
                if (source.read(input) < 0) throw new EOFException("Truncated runtime bundle");
                input.flip();
            }
            finished = decode(decoder, input, input.position(), input.limit(), output, positions);
            input.position(positions[0]);
            output.clear().limit(positions[1]);
            if (finished) {
                if (input.hasRemaining()) throw new IOException("Trailing data in runtime bundle");
                input.clear();
                if (source.read(input) >= 0) throw new IOException("Trailing data in runtime bundle");
            }
        }
        return true;
    }

    @Override public int read() throws IOException {
        return availableBlock() ? output.get() & 0xff : -1;
    }

    @Override public int read(byte[] bytes, int offset, int length) throws IOException {
        Objects.checkFromIndexSize(offset, length, bytes.length);
        if (length == 0) return 0;
        if (!availableBlock()) return -1;
        int count = Math.min(length, output.remaining());
        output.get(bytes, offset, count);
        return count;
    }

    // ZipInputStream stops at the central directory. Finish the frame to check its checksum.
    void finish() throws IOException {
        while (availableBlock()) output.position(output.limit());
    }

    @Override public void close() throws IOException {
        if (decoder != 0) {
            release(decoder);
            decoder = 0;
            source.close();
        }
    }

    private static native long create();
    private static native boolean decode(long decoder, ByteBuffer input, int start, int limit,
                                         ByteBuffer output, int[] positions) throws IOException;
    private static native void release(long decoder);
}
