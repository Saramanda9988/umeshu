#include <jni.h>
#include <stdint.h>
#include <zstd.h>

JNIEXPORT jlong JNICALL
Java_io_umeshu_runtime_BundleInputStream_create(JNIEnv *env, jclass cls)
{
    ZSTD_DStream *stream = ZSTD_createDStream();
    if (!stream) return 0;
    /* Match tools/build_android.py --long=23. Keep the same 8 MiB ceiling
     * for older frames, regardless of the encoder's compression level. */
    if (ZSTD_isError(ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, 23))) {
        ZSTD_freeDStream(stream);
        return 0;
    }
    return (jlong)(uintptr_t)stream;
}

JNIEXPORT jboolean JNICALL
Java_io_umeshu_runtime_BundleInputStream_decode(JNIEnv *env, jclass cls, jlong handle,
        jobject input, jint start, jint limit, jobject output, jintArray positions)
{
    ZSTD_inBuffer in = {(*env)->GetDirectBufferAddress(env, input), (size_t)limit, (size_t)start};
    ZSTD_outBuffer out = {(*env)->GetDirectBufferAddress(env, output),
                          (size_t)(*env)->GetDirectBufferCapacity(env, output), 0};
    size_t remaining = ZSTD_decompressStream((ZSTD_DStream *)(uintptr_t)handle, &out, &in);
    if (ZSTD_isError(remaining)) {
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/io/IOException"), "Invalid Zstandard runtime bundle");
        return JNI_FALSE;
    }
    const jint updated[] = {(jint)in.pos, (jint)out.pos};
    (*env)->SetIntArrayRegion(env, positions, 0, 2, updated);
    return remaining == 0;
}

JNIEXPORT void JNICALL
Java_io_umeshu_runtime_BundleInputStream_release(JNIEnv *env, jclass cls, jlong handle)
{
    ZSTD_freeDStream((ZSTD_DStream *)(uintptr_t)handle);
}
