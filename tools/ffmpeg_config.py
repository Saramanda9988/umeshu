"""Shared FFmpeg configuration for the Android and macOS runtime builds."""

FFMPEG_FLAGS = (
    "--enable-shared",
    "--disable-static",
    "--disable-programs",
    "--disable-doc",
    "--disable-debug",
    "--disable-avdevice",
    "--disable-swresample",
    "--disable-swscale",
    "--disable-postproc",
    "--disable-avfilter",
    "--disable-network",
    "--disable-everything",
    "--disable-autodetect",
    "--enable-zlib",
    "--enable-neon",
    "--enable-asm",
    "--enable-pic",
    "--enable-demuxer="
    "asf,asf_o,avi,mov,mpegps,mpegts,mpegvideo,matroska,ogg,wav,mp3,aac,flac,flv,bink,smacker,ivf,"
    "obu,rawvideo",
    "--enable-parser="
    "h264,hevc,mpegvideo,mpeg4video,mpegaudio,aac,aac_latm,vp8,vp9,av1,vc1,vorbis,opus,flac,mjpeg,"
    "ac3",
    "--enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,aac_adtstoasc,null",
    "--enable-decoder="
    "h264,hevc,vp8,vp9,av1,vp6,vp6f,vp6a,mpeg4,msmpeg4v1,msmpeg4v2,msmpeg4v3,wmv1,wmv2,wmv3,vc1,"
    "mpeg1video,mpeg2video,cinepak,indeo3,indeo4,indeo5,theora,msvideo1,msrle,huffyuv,utvideo,"
    "bink,binkaudio_dct,binkaudio_rdft,smackvid,smackaud,truemotion1,truemotion2,flv,qtrle,mjpeg,"
    "rawvideo,aac,aac_latm,mp1,mp2,mp3,wmav1,wmav2,wmapro,wmavoice,wmalossless,vorbis,opus,flac,"
    "pcm_u8,pcm_s16le,pcm_s24le,pcm_s32le,pcm_f32le,pcm_f64le,adpcm_ms,adpcm_ima_wav,h263i,h263p,"
    "wmv3image,vc1image,svq1,svq3,ac3,adpcm_ima_qt,adpcm_adx,pcm_s8,pcm_s16be,pcm_alaw,pcm_mulaw",
    "--enable-protocol=file",
)
