/* Windows platform layer (Windows 7 .. 11, x64).
   - Display: a resizable window drawing the 640x480 8-bit frame with GDI (StretchDIBits, nearest neighbour),
     letterboxed to keep 4:3. Alt+Enter or F11 toggles borderless full screen. DPI aware, so it stays sharp.
   - Input: mouse (captured while the button is held) and keyboard, as the original. The game draws its own
     cursor, so the Windows cursor is hidden over the picture while it does.
   - Sound: waveOut, mono 16-bit 22050 Hz, filled from a thread of its own.
   - Data: --data <disc root>, else the exe's folder or a folder above it, else any drive holding RSC\ and
     scripts\ (the game CD), else the folder picked once in a dialog (remembered in cf4.ini).
   - Saves: 4THADV.DAT (and cf4.ini, cf4.log) in the exe's folder, or in %LOCALAPPDATA%\CF4 when that folder
     is not writable (Program Files). */
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <mmsystem.h>
#include <shlobj.h>
#include "platform.h"

#define APP_TITLE "ClueFinders 4th Grade Adventures"

static HWND g_hwnd;
static HINSTANCE g_inst;
static HICON g_icon;
static int g_closing;
static int g_fullscreen;
static WINDOWPLACEMENT g_wp_prev;
static RECT g_view;                 /* where the 640x480 picture is drawn in the client area */
static int g_engine_cursor = 1;
static char g_exe_dir[MAX_PATH], g_save_dir[MAX_PATH], g_save_file[MAX_PATH + 16];
static FILE *g_logf;
static LARGE_INTEGER g_qpf, g_qp0;

/* the last frame, kept for WM_PAINT */
static struct { BITMAPINFOHEADER h; RGBQUAD pal[256]; } g_bmi;
static u8 g_frame[SCREEN_W * SCREEN_H];
static int g_have_frame;

/* ---------- events ---------- */

#define EVQ 256
static PlatEvent g_evq[EVQ];
static int g_evh, g_evt;

static void push_event(int type, int x, int y, int key, int mods) {
    int n = (g_evt + 1) % EVQ;
    if (n == g_evh) return;   /* full: drop */
    g_evq[g_evt].type = type; g_evq[g_evt].x = x; g_evq[g_evt].y = y;
    g_evq[g_evt].key = key; g_evq[g_evt].mods = mods;
    g_evt = n;
}

static int cur_mods(void) {
    return ((GetKeyState(VK_SHIFT) & 0x8000) ? 1 : 0) | ((GetKeyState(VK_CONTROL) & 0x8000) ? 2 : 0) |
           ((GetKeyState(VK_MENU) & 0x8000) ? 4 : 0);
}

/* client coordinates -> 640x480 game coordinates */
static void to_game(LPARAM lp, int *x, int *y) {
    int cx = (short)LOWORD(lp), cy = (short)HIWORD(lp);
    int w = g_view.right - g_view.left, h = g_view.bottom - g_view.top;
    if (w <= 0 || h <= 0) { *x = *y = 0; return; }
    *x = (int)((long long)(cx - g_view.left) * SCREEN_W / w);
    *y = (int)((long long)(cy - g_view.top) * SCREEN_H / h);
    if (*x < 0) *x = 0;
    if (*x >= SCREEN_W) *x = SCREEN_W - 1;
    if (*y < 0) *y = 0;
    if (*y >= SCREEN_H) *y = SCREEN_H - 1;
}

/* ---------- display ---------- */

static void layout_view(void) {
    RECT rc;
    int cw, ch, w, h;
    GetClientRect(g_hwnd, &rc);
    cw = rc.right; ch = rc.bottom;
    if (cw * SCREEN_H >= ch * SCREEN_W) { h = ch; w = ch * SCREEN_W / SCREEN_H; }
    else { w = cw; h = cw * SCREEN_H / SCREEN_W; }
    /* snap to a whole multiple when it is close, so pixels stay even */
    if (w >= SCREEN_W && (w % SCREEN_W) < 16) { w -= w % SCREEN_W; h = w * SCREEN_H / SCREEN_W; }
    g_view.left = (cw - w) / 2; g_view.top = (ch - h) / 2;
    g_view.right = g_view.left + w; g_view.bottom = g_view.top + h;
}

static void draw(HDC dc, int bars) {
    if (bars) {
        RECT rc, r;
        HBRUSH b = (HBRUSH)GetStockObject(BLACK_BRUSH);
        GetClientRect(g_hwnd, &rc);
        r = rc; r.bottom = g_view.top; FillRect(dc, &r, b);
        r = rc; r.top = g_view.bottom; FillRect(dc, &r, b);
        r = rc; r.top = g_view.top; r.bottom = g_view.bottom; r.right = g_view.left; FillRect(dc, &r, b);
        r.left = g_view.right; r.right = rc.right; FillRect(dc, &r, b);
    }
    if (!g_have_frame) return;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, g_view.left, g_view.top, g_view.right - g_view.left, g_view.bottom - g_view.top,
                  0, 0, SCREEN_W, SCREEN_H, g_frame, (BITMAPINFO *)&g_bmi, DIB_RGB_COLORS, SRCCOPY);
}

static void set_fullscreen(int on) {
    LONG st = GetWindowLong(g_hwnd, GWL_STYLE);
    if (on == g_fullscreen) return;
    if (on) {
        MONITORINFO mi;
        memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
        g_wp_prev.length = sizeof g_wp_prev;
        if (!GetWindowPlacement(g_hwnd, &g_wp_prev) ||
            !GetMonitorInfo(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
        SetWindowLong(g_hwnd, GWL_STYLE, st & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(g_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLong(g_hwnd, GWL_STYLE, st | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g_hwnd, &g_wp_prev);
        SetWindowPos(g_hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    g_fullscreen = on;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    int x, y;
    switch (m) {
    case WM_CLOSE:
        g_closing = 1;
        push_event(EV_QUIT, 0, 0, 0, 0);
        return 0;
    case WM_SIZE:
        layout_view();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        draw(dc, 1);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        RECT r = { 0, 0, SCREEN_W / 2, SCREEN_H / 2 };
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = r.right - r.left;
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p;
            GetCursorPos(&p); ScreenToClient(h, &p);
            if (g_engine_cursor && PtInRect(&g_view, p)) SetCursor(NULL);
            else SetCursor(LoadCursor(NULL, IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE:
        to_game(lp, &x, &y); push_event(EV_MOUSEMOVE, x, y, 0, 0);
        return 0;
    case WM_LBUTTONDOWN:
        SetCapture(h);
        to_game(lp, &x, &y); push_event(EV_MOUSEDOWN, x, y, 0, cur_mods());
        return 0;
    case WM_LBUTTONUP:
        ReleaseCapture();
        to_game(lp, &x, &y); push_event(EV_MOUSEUP, x, y, 0, cur_mods());
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) { set_fullscreen(!g_fullscreen); return 0; }   /* Alt+Enter */
        if (wp == VK_F4) break;                                             /* Alt+F4 closes */
        return 0;   /* no system menu on Alt / F10: it would pause the game */
    case WM_SYSKEYUP: case WM_SYSCHAR:
        return 0;
    case WM_KEYDOWN: {
        int k = 0, mods = cur_mods();
        switch (wp) {
        case VK_F11: set_fullscreen(!g_fullscreen); return 0;
        case VK_BACK: k = KEY_BACKSPACE; break;
        case VK_TAB: k = KEY_TAB; break;
        case VK_RETURN: k = (lp & (1 << 24)) ? KEY_ENTER : KEY_RETURN; break;
        case VK_ESCAPE:
            if (g_fullscreen && (mods & 1)) { set_fullscreen(0); return 0; }   /* Shift+Esc leaves full screen */
            k = KEY_ESCAPE; break;
        case VK_SPACE: k = KEY_SPACE; break;
        case VK_DELETE: k = KEY_DELETE; break;
        case VK_LEFT: k = KEY_LEFT; break;
        case VK_RIGHT: k = KEY_RIGHT; break;
        case VK_UP: k = KEY_UP; break;
        case VK_DOWN: k = KEY_DOWN; break;
        default:
            /* Ctrl+letter (Ctrl+R deletes a player on the sign-in screen): WM_CHAR only gives a control code */
            if ((mods & 2) && wp >= 'A' && wp <= 'Z') k = (int)(wp - 'A' + 'a');
            else if ((mods & 2) && wp >= '0' && wp <= '9') k = (int)wp;
        }
        if (k) push_event(EV_KEYDOWN, 0, 0, k, mods);
        return 0;
    }
    case WM_CHAR:
        /* printable characters; the keys above (space, enter, ...) come through WM_KEYDOWN */
        if (wp > 32 && wp < 256 && wp != 127) push_event(EV_KEYDOWN, 0, 0, (int)wp, cur_mods());
        return 0;
    case WM_DESTROY:
        return 0;
    }
    return DefWindowProc(h, m, wp, lp);
}

static void dpi_aware(void) {
    typedef BOOL (WINAPI *ctx_fn)(HANDLE);
    HMODULE u = GetModuleHandleA("user32.dll");
    ctx_fn f = u ? (ctx_fn)(void *)GetProcAddress(u, "SetProcessDpiAwarenessContext") : NULL;
    if (f && f((HANDLE)-4)) return;   /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 (Windows 10 1703+) */
    SetProcessDPIAware();
}

static int create_window(void) {
    WNDCLASSEXA wc;
    RECT work, r;
    int scale = 1, w, h;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = g_icon ? g_icon : LoadIcon(NULL, IDI_APPLICATION);
    wc.hIconSm = g_icon;
    wc.lpszClassName = "CF4Window";
    if (!RegisterClassExA(&wc)) return -1;
    /* the largest whole scale that fits the desktop's work area */
    SystemParametersInfo(SPI_GETWORKAREA, 0, &work, 0);
    for (;;) {
        r.left = r.top = 0; r.right = SCREEN_W * (scale + 1); r.bottom = SCREEN_H * (scale + 1);
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        if (r.right - r.left > work.right - work.left || r.bottom - r.top > work.bottom - work.top) break;
        scale++;
    }
    r.left = r.top = 0; r.right = SCREEN_W * scale; r.bottom = SCREEN_H * scale;
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    w = r.right - r.left; h = r.bottom - r.top;
    g_hwnd = CreateWindowExA(0, wc.lpszClassName, APP_TITLE, WS_OVERLAPPEDWINDOW,
                             work.left + ((work.right - work.left) - w) / 2, work.top + ((work.bottom - work.top) - h) / 2,
                             w, h, NULL, NULL, g_inst, NULL);
    if (!g_hwnd) return -1;
    layout_view();
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    return 0;
}

/* ---------- files ---------- */

static int dir_exists(const char *p) {
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* a folder holding the game: RSC\ and scripts\ with STARTUP.MPS */
static int is_disc_root(const char *root) {
    char p[MAX_PATH + 40];
    snprintf(p, sizeof p, "%s\\RSC", root);
    if (!dir_exists(p)) return 0;
    snprintf(p, sizeof p, "%s\\scripts\\STARTUP.MPS", root);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

static void ini_path(char *out, size_t n) { snprintf(out, n, "%s\\cf4.ini", g_save_dir); }

static int find_data_root(void) {
    char p[MAX_PATH], ini[MAX_PATH + 16];
    int i, pass;
    if (g_data_root[0] && strcmp(g_data_root, ".") && is_disc_root(g_data_root)) return 1;
    /* the exe's folder and up to three folders above it */
    snprintf(p, sizeof p, "%s", g_exe_dir);
    for (i = 0; i < 4; i++) {
        char *s;
        if (is_disc_root(p)) { snprintf(g_data_root, sizeof g_data_root, "%s", p); return 1; }
        if (!(s = strrchr(p, '\\'))) break;
        *s = 0;
    }
    /* the folder chosen last time */
    ini_path(ini, sizeof ini);
    if (GetPrivateProfileStringA("CF4", "DataFolder", "", p, sizeof p, ini) && is_disc_root(p)) {
        snprintf(g_data_root, sizeof g_data_root, "%s", p);
        return 1;
    }
    /* the game CD (or a mounted image) on any drive: CD drives first */
    for (pass = 0; pass < 2; pass++) {
        DWORD drives = GetLogicalDrives();
        for (i = 2; i < 26; i++) {
            char root[4] = { (char)('A' + i), ':', '\\', 0 };
            UINT t;
            if (!(drives & (1u << i))) continue;
            t = GetDriveTypeA(root);
            if ((pass == 0) != (t == DRIVE_CDROM)) continue;
            if (t == DRIVE_REMOTE || t == DRIVE_NO_ROOT_DIR) continue;
            root[2] = 0;
            if (is_disc_root(root)) { snprintf(g_data_root, sizeof g_data_root, "%s", root); return 1; }
        }
    }
    return 0;
}

static int CALLBACK browse_cb(HWND h, UINT m, LPARAM lp, LPARAM data) {
    if (m == BFFM_INITIALIZED) SendMessageA(h, BFFM_SETSELECTIONA, TRUE, data);
    (void)lp;
    return 0;
}

/* ask for the folder: the CD drive, or a copy of the CD on disk */
static int pick_data_root(void) {
    for (;;) {
        BROWSEINFOA bi;
        LPITEMIDLIST id;
        char p[MAX_PATH], ini[MAX_PATH + 16];
        memset(&bi, 0, sizeof bi);
        bi.lpszTitle = "Where is the ClueFinders 4th Grade Adventures CD?\n"
                       "Pick the CD drive, or a folder holding a copy of the CD (it has RSC and scripts folders).";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        bi.lpfn = browse_cb;
        bi.lParam = (LPARAM)g_exe_dir;
        id = SHBrowseForFolderA(&bi);
        if (!id) return 0;
        if (!SHGetPathFromIDListA(id, p)) p[0] = 0;
        CoTaskMemFree(id);
        { size_t n = strlen(p); if (n > 0 && p[n - 1] == '\\') p[n - 1] = 0; }   /* "D:\" -> "D:" */
        if (is_disc_root(p)) {
            snprintf(g_data_root, sizeof g_data_root, "%s", p);
            ini_path(ini, sizeof ini);
            WritePrivateProfileStringA("CF4", "DataFolder", p, ini);
            return 1;
        }
        if (MessageBoxA(NULL, "That folder doesn't hold the game: it needs the RSC and scripts folders from the CD.\n\n"
                              "Try another folder?", APP_TITLE, MB_RETRYCANCEL | MB_ICONEXCLAMATION) != IDRETRY) return 0;
    }
}

static int writable_dir(const char *dir) {
    char p[MAX_PATH + 32];
    HANDLE f;
    snprintf(p, sizeof p, "%s\\cf4_write_test.tmp", dir);
    f = CreateFileA(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(f);
    return 1;
}

static void choose_save_dir(void) {
    char p[MAX_PATH];
    if (writable_dir(g_exe_dir)) { snprintf(g_save_dir, sizeof g_save_dir, "%s", g_exe_dir); return; }
    if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, NULL, 0, p))) {
        p[MAX_PATH - 8] = 0;
        snprintf(g_save_dir, sizeof g_save_dir, "%.250s\\CF4", p);
        CreateDirectoryA(g_save_dir, NULL);
        return;
    }
    snprintf(g_save_dir, sizeof g_save_dir, "%s", g_exe_dir);
}

int plat_find_file_ci(const char *subdir, const char *name, char *out, size_t outsz) {
    /* Windows file names ignore case already: only a missing file gets here */
    char p[1024];
    snprintf(p, sizeof p, "%s\\%s\\%s", g_data_root, subdir, name);
    if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) return 0;
    snprintf(out, outsz, "%s", p);
    return 1;
}

int plat_list_dir(const char *subdir, void (*fn)(const char *name, void *ctx), void *ctx) {
    char pat[1024];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int n = 0;
    snprintf(pat, sizeof pat, "%s\\%s\\*", g_data_root, subdir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.cFileName[0] == '.' || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        fn(fd.cFileName, ctx);
        n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

const char *plat_save_path(void) { return g_save_file; }

/* ---------- logging ---------- */

void plat_vlog(int level, const char *fmt, va_list ap) {
    (void)level;
    if (!g_logf) return;
    vfprintf(g_logf, fmt, ap);
    fflush(g_logf);   /* only errors are logged unless --log is given, so this is cheap */
}

/* ---------- time ---------- */

u32 plat_ticks_ms(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (u32)((t.QuadPart - g_qp0.QuadPart) * 1000 / g_qpf.QuadPart);
}

/* The main loop calls this once a frame: wait until the frame's time is up (so a frame is ~16 ms however
   long its work took), not a further 16 ms. */
void plat_sleep_ms(int ms) {
    static u32 next;
    u32 now = plat_ticks_ms();
    if (ms < 1) ms = 1;
    next += (u32)ms;
    if ((s32)(next - now) > 100 || (s32)(now - next) > 100) next = now + (u32)ms;   /* stalled or first call */
    while ((s32)(next - (now = plat_ticks_ms())) > 0) {
        DWORD left = (DWORD)(next - now);
        MsgWaitForMultipleObjects(0, NULL, FALSE, left, QS_ALLINPUT);   /* wakes early for input */
        {
            MSG msg;
            while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessage(&msg); }
        }
    }
}

/* ---------- audio ---------- */

#define AUD_BUFS 6
#define AUD_FRAMES 768   /* ~35 ms per buffer, ~200 ms in flight */
static HWAVEOUT g_wo;
static WAVEHDR g_wh[AUD_BUFS];
static s16 g_abuf[AUD_BUFS][AUD_FRAMES];
static HANDLE g_aevent, g_athread;
static CRITICAL_SECTION g_alock;
static volatile LONG g_astop;
static plat_audio_fn g_audio;

static DWORD WINAPI audio_thread(LPVOID arg) {
    int i;
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (!g_astop) {
        for (i = 0; i < AUD_BUFS && !g_astop; i++) {
            if (!(g_wh[i].dwFlags & WHDR_DONE)) continue;
            EnterCriticalSection(&g_alock);
            g_audio(g_abuf[i], AUD_FRAMES);
            LeaveCriticalSection(&g_alock);
            g_wh[i].dwFlags &= ~WHDR_DONE;
            waveOutWrite(g_wo, &g_wh[i], sizeof g_wh[i]);
        }
        WaitForSingleObject(g_aevent, 50);
    }
    return 0;
}

void plat_audio_start(plat_audio_fn fn) {
    WAVEFORMATEX wf;
    int i;
    g_audio = fn;
    memset(&wf, 0, sizeof wf);
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 1;
    wf.nSamplesPerSec = 22050;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 2;
    wf.nAvgBytesPerSec = 22050 * 2;
    g_aevent = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (waveOutOpen(&g_wo, WAVE_MAPPER, &wf, (DWORD_PTR)g_aevent, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        LOGE("audio: no sound device, playing without sound\n");
        g_wo = NULL;
        return;
    }
    for (i = 0; i < AUD_BUFS; i++) {
        memset(&g_wh[i], 0, sizeof g_wh[i]);
        g_wh[i].lpData = (LPSTR)g_abuf[i];
        g_wh[i].dwBufferLength = sizeof g_abuf[i];
        waveOutPrepareHeader(g_wo, &g_wh[i], sizeof g_wh[i]);
        g_wh[i].dwFlags |= WHDR_DONE;   /* "free": the thread fills it */
    }
    g_athread = CreateThread(NULL, 0, audio_thread, NULL, 0, NULL);
}

void plat_audio_lock(void) { EnterCriticalSection(&g_alock); }
void plat_audio_unlock(void) { LeaveCriticalSection(&g_alock); }

static void audio_stop(void) {
    int i;
    if (!g_wo) return;
    g_astop = 1;
    SetEvent(g_aevent);
    if (g_athread) { WaitForSingleObject(g_athread, 2000); CloseHandle(g_athread); }
    waveOutReset(g_wo);
    for (i = 0; i < AUD_BUFS; i++) waveOutUnprepareHeader(g_wo, &g_wh[i], sizeof g_wh[i]);
    waveOutClose(g_wo);
    g_wo = NULL;
}

/* ---------- the rest of the interface ---------- */

int plat_poll_event(PlatEvent *e) {
    MSG msg;
    while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessage(&msg); }
    if (g_evh == g_evt) return 0;
    *e = g_evq[g_evh];
    g_evh = (g_evh + 1) % EVQ;
    return 1;
}

void plat_present(const u8 *pixels, const u8 *palette) {
    int i;
    HDC dc;
    for (i = 0; i < 256; i++) {
        g_bmi.pal[i].rgbRed = palette[i * 3];
        g_bmi.pal[i].rgbGreen = palette[i * 3 + 1];
        g_bmi.pal[i].rgbBlue = palette[i * 3 + 2];
        g_bmi.pal[i].rgbReserved = 0;
    }
    /* DIBs are stored bottom-up unless the height is negative */
    memcpy(g_frame, pixels, sizeof g_frame);
    g_have_frame = 1;
    if (IsIconic(g_hwnd)) return;
    dc = GetDC(g_hwnd);
    draw(dc, 0);
    ReleaseDC(g_hwnd, dc);
}

void plat_text_input(int wanted) { (void)wanted; }   /* a real keyboard is there */
void plat_text_open(void) {}

void plat_cursor_drawn(int drawn) {
    if (drawn != g_engine_cursor) {
        POINT p;
        g_engine_cursor = drawn;
        /* refresh the Windows cursor now, not at the next mouse move */
        GetCursorPos(&p);
        if (WindowFromPoint(p) == g_hwnd) SetCursorPos(p.x, p.y);
    }
}

int plat_should_quit(void) { return 0; }   /* the window's close button comes as EV_QUIT */

int plat_init(int argc, char **argv) {
    int i, log_level = 0;
    char *s;
    g_inst = GetModuleHandle(NULL);
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_qp0);
    timeBeginPeriod(1);
    InitializeCriticalSection(&g_alock);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    dpi_aware();

    GetModuleFileNameA(NULL, g_exe_dir, sizeof g_exe_dir);
    if ((s = strrchr(g_exe_dir, '\\'))) *s = 0;
    g_data_root[0] = 0;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) snprintf(g_data_root, sizeof g_data_root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) log_level = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fullscreen")) g_fullscreen = -1;
    }
    choose_save_dir();
    snprintf(g_save_file, sizeof g_save_file, "%s\\4THADV.DAT", g_save_dir);
    {
        char p[MAX_PATH + 16];
        snprintf(p, sizeof p, "%s\\cf4.log", g_save_dir);
        g_logf = fopen(p, "w");
    }
    g_log_level = log_level;

    if (!find_data_root() && !pick_data_root()) {
        MessageBoxA(NULL, "The game's files weren't found.\n\nPut the ClueFinders 4th Grade Adventures CD in the drive, "
                          "or copy its RSC and scripts folders next to this program, and start it again.",
                    APP_TITLE, MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    {
        char ico[MAX_PATH + 16];
        snprintf(ico, sizeof ico, "%s\\4THADV.ICO", g_data_root);
        g_icon = (HICON)LoadImageA(NULL, ico, IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
        if (!g_icon) g_icon = LoadIcon(g_inst, MAKEINTRESOURCE(1));
    }
    if (g_logf) { fprintf(g_logf, "data: %s\nsaves: %s\n", g_data_root, g_save_file); fflush(g_logf); }

    g_bmi.h.biSize = sizeof g_bmi.h;
    g_bmi.h.biWidth = SCREEN_W;
    g_bmi.h.biHeight = -SCREEN_H;   /* top-down */
    g_bmi.h.biPlanes = 1;
    g_bmi.h.biBitCount = 8;
    g_bmi.h.biCompression = BI_RGB;
    g_bmi.h.biClrUsed = 256;
    if (create_window() != 0) {
        MessageBoxA(NULL, "Couldn't open the game window.", APP_TITLE, MB_OK | MB_ICONERROR);
        return 1;
    }
    if (g_fullscreen == -1) { g_fullscreen = 0; set_fullscreen(1); }
    return 0;
}

void plat_shutdown(void) {
    audio_stop();
    if (g_hwnd) { DestroyWindow(g_hwnd); g_hwnd = NULL; }
    if (g_logf) { fclose(g_logf); g_logf = NULL; }
    timeEndPeriod(1);
    CoUninitialize();
}
