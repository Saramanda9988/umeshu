/* Measure silence and a non-musical PCM test signal in separate runs.
 * The automation scenarios mute only this stream after measuring its samples. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    static short pcm[48000 * 2];
    WAVEFORMATEX format = { WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0 };
    WAVEHDR header = { .lpData = (char *)pcm, .dwBufferLength = sizeof(pcm) };
    HWAVEOUT out;
    char flag[2];
    HANDLE done;
    BOOL silent = argc == 2 && !strcmp(argv[1], "silent");
    if (GetEnvironmentVariableA("UMESHU_AUDIO_METRICS", flag, sizeof(flag)) != 1 || flag[0] != '1' ||
        GetEnvironmentVariableA("UMESHU_AUDIO_METRICS_MUTE", flag, sizeof(flag)) != 1 || flag[0] != '1')
        return 7;
    done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!done) return 1;
    if (!silent) {
        for (unsigned i = 0; i < sizeof(pcm) / sizeof(pcm[0]); i++)
            pcm[i] = ((i / 2) & 1) ? 32 : -32;
    }
    if (waveOutOpen(&out, WAVE_MAPPER, &format, (DWORD_PTR)done, 0, CALLBACK_EVENT)) return 2;
    if (waveOutPrepareHeader(out, &header, sizeof(header))) return 3;
    ResetEvent(done);
    if (waveOutWrite(out, &header, sizeof(header))) return 4;
    while (!(header.dwFlags & WHDR_DONE)) {
        if (WaitForSingleObject(done, 10000) != WAIT_OBJECT_0) return 5;
    }
    if (waveOutUnprepareHeader(out, &header, sizeof(header)) || waveOutClose(out)) return 6;
    CloseHandle(done);
    puts(silent ? "PCM_SILENT_DONE" : "PCM_NONZERO_DONE");
    fflush(stdout);
    Sleep(3000); /* Allow a controller to request live stats before normal exit. */
    return 0;
}
