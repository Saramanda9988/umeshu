/* Standalone host test of Wine's native decoder + FFmpeg selection path.
 * Include the Unix implementation to test its internal transform entry points. */
#include "umeshu_media_unix.c"
#include <assert.h>

static unsigned int native_attempts;
static int32_t reject_native(const struct umeshu_decoder_create_desc *desc, UmeshuMediaDecoder **decoder)
{
    (void)desc;
    ++native_attempts;
    *decoder = NULL;
    return UMESHU_MEDIA_ERR_UNSUPPORTED;
}

static void assert_event(int fd, const char *detail)
{
    struct umeshu_diagnostic event;
    ssize_t got = recv(fd, &event, sizeof(event), MSG_DONTWAIT);
    if (!detail)
    {
        assert(got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
        return;
    }
    assert(got == sizeof(event));
    assert(event.magic == UMESHU_DIAGNOSTIC_MAGIC && event.version == UMESHU_DIAGNOSTIC_VERSION);
    assert(event.kind == UMESHU_DIAG_MEDIA_DECODER_FAILED && event.status == STATUS_NOT_SUPPORTED);
    assert(!strcmp(event.module, "winegstreamer") && !strcmp(event.detail, detail));
    assert_event(fd, NULL);
}

int main(void)
{
    struct wg_transform_create_params p = {0};
    MFVIDEOFORMAT in = {0}, out;
    WAVEFORMATEX pcm = { WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0 }, invalid = pcm;
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    char dir[] = "/tmp/umeshu-media.XXXXXX";
    assert(fd >= 0 && mkdtemp(dir));
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/d", dir);
    assert(!bind(fd, (struct sockaddr *)&addr, sizeof(addr)));
    assert(!setenv(UMESHU_DIAGNOSTIC_SOCKET_ENV, addr.sun_path, 1));
    assert(!setenv("UMESHU_MEDIA_NATIVE", "1", 1));
    assert(!wg_init_gstreamer(NULL));
    g_media_api.loaded = true;
    g_media_api.decoder_create = reject_native;

    in.guidFormat = MFVideoFormat_NV12;
    in.dwSize = sizeof(in);
    in.videoInfo.dwWidth = in.videoInfo.dwHeight = 32;
    out = in;
    p.input_type.major = p.output_type.major = MFMediaType_Video;
    p.input_type.u.video = &in;
    p.output_type.u.video = &out;
    p.input_type.format_size = p.output_type.format_size = sizeof(in);
    assert(!wg_transform_create(&p) && native_attempts == 1);
    assert(get_transform(p.transform)->backend == UMESHU_BACKEND_FFMPEG);
    assert(!wg_transform_destroy(&p.transform));
    assert_event(fd, NULL);
    puts("NV12 native reject -> FFmpeg rawvideo success: no error");

    in.guidFormat.Data1 = MAKEFOURCC('Z','Z','Z','Z');
    assert(wg_transform_create(&p) == STATUS_NOT_SUPPORTED);
    assert_event(fd, "open_video_decoder");
    puts("Unsupported video: one media_decoder_failed 0xC00000BB");
    out.guidFormat = in.guidFormat;
    assert(wg_transform_create(&p) == STATUS_NOT_SUPPORTED);
    assert_event(fd, NULL);
    puts("Output format negotiation: no error");

    p.input_type.major = p.output_type.major = MFMediaType_Audio;
    p.input_type.u.audio = &invalid;
    p.output_type.u.audio = &pcm;
    p.input_type.format_size = p.output_type.format_size = sizeof(pcm);
    assert(!wg_transform_create(&p));
    assert(!wg_transform_destroy(&p.transform));
    assert_event(fd, NULL);
    puts("PCM16 FFmpeg success: no error");
    invalid.wFormatTag = 0xf17d;
    assert(wg_transform_create(&p) == STATUS_NOT_SUPPORTED);
    assert_event(fd, "open_audio_decoder");
    puts("Unsupported audio: one media_decoder_failed 0xC00000BB");

    close(fd);
    unlink(addr.sun_path);
    rmdir(dir);
    return 0;
}
