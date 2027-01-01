/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Use the real Wine driver, substituting only the Win32 callbacks and GDI application.
 * Each input pair changes a tile. Every submit must be released by the other process.
 */
#include "mock_windows.h"

extern int cgl_available(void);
extern void cgl_draw(void *, int, int, int, int);
extern void cgl_end(void);

static DWORD pixels[640 * 480];

static void await_release(void)
{
    int64_t deadline = now_ms() + 5000;
    while (now_ms() < deadline)
    {
        pthread_mutex_lock( &mutex );
        BOOL released = !ring_slots[buffer.slot].in_flight;
        pthread_mutex_unlock( &mutex );
        if (released) return;
        usleep( 1000 );
    }
    assert(!"framework did not release the submitted frame");
}

int main( int argc, char **argv )
{
    struct window_rects rects = {
        .window = {100,80,740,560}, .visible = {100,80,740,560}, .client = {100,80,740,560},
    };
    struct window_surface surf = {.hwnd = main_window, .alpha_bits = 0xff000000, .color_key = CLR_INVALID};
    RECT rect = {0,0,640,480};
    BITMAPINFO info = {.bmiHeader = {.biWidth = 640, .biHeight = -480}};
    int selected = -1;

    BOOL mixed = getenv( "UMESHU_TEST_CGL" ) != NULL;
    if (argc == 2 && !strcmp( argv[1], "--probe-gl" )) return cgl_available() ? 0 : 77;
    assert(argc == 2);
    alarm( 40 );
    setenv( "UMESHU_MACOS_PRESENT", "host", 1 );
    setenv( "UMESHU_HOST_SOCKET", argv[1], 1 );
    assert(!umeshu_macdrv_host_init( umeshu_macdrv_host_path() ));
    assert(display.feature_flags & UMESHU_FEATURE_FRAME_RELEASE);
    assert(!pipe( gui.pipe ) && !fcntl( gui.pipe[0], F_SETFL, O_NONBLOCK ));
    umeshu_bridge_window_changed( main_window, &rects, WS_VISIBLE | WS_POPUP );
    drain_input();

    if (mixed) assert(driver->pCreateWindow( panel ));
    for (unsigned int sequence = 1; sequence <= 7; ++sequence)
    {
        RECT dirty = {0,48,320,156};
        for (int y = 48; y < 156; ++y)
            for (int x = 0; x < 320; ++x)
                pixels[y * 640 + x] = x < 160 ? (selected == 0 ? 0xca9599 : 0x962b33)
                                               : (selected == 1 ? 0xcca38c : 0x9a481a);
        BOOL resized = mixed && sequence == 7;
        if (mixed && sequence != 3 && sequence != 6)
            cgl_draw( panel, selected, sequence & 1, resized ? 633 : 640, resized ? 471 : 480 );
        else
            assert(umeshu_bridge_flush_surface( &surf, &rect, &dirty, &info, pixels, NULL, 0 ));
        await_release();
        assert(frame_number == sequence && buffer.slot == (resized ? 0 : (sequence - 1) % UMESHU_RING_SLOTS));
        printf( "driver release frame=%u slot=%u\n", sequence, buffer.slot );
        if (sequence == 7) break;
        while (input_count < sequence * 2) drain_input();
        if (sequence & 1)
        {
            assert(last_input.type == INPUT_MOUSE && recipient == main_window);
            assert(last_input.mi.dx == 140 && last_input.mi.dy == 160);
            assert(last_input.mi.dwFlags & MOUSEEVENTF_LEFTUP);
            selected = 0;
        }
        else
        {
            assert(last_input.type == INPUT_KEYBOARD && last_input.ki.wVk == VK_SPACE);
            assert(last_input.ki.dwFlags & KEYEVENTF_KEYUP);
            selected = 1;
        }
    }
    drain_input();
    assert(closed == main_window);
    if (mixed)
    {
        cgl_end();
        driver->pDestroyWindow( panel );
    }
    driver->pDestroyWindow( main_window );
    driver->pThreadDetach();
    return 0;
}
