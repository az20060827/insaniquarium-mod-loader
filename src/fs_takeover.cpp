// fs_takeover.cpp -- FULLSCREEN TAKEOVER, owned by the mod loader.
//
// Split out of tankmod (BetterVirtualTank) on 2026-11-21 so the fullscreen
// behaviour no longer depends on which mods are installed:
//   * only StoreRefresh installed  -> the shop buttons are external windows
//     too, so the game must still be kept windowed;
//   * any mod                      -> F11 / Alt+Enter still produce the mod's
//     own (pager-friendly) fullscreen.
// The loader runs before every mod, so the takeover is guaranteed to be in
// place no matter what the mods\ folder contains.
//
// Mods talk to this module through three exported functions (see the bottom):
//   IQModGetFullscreen     -- 1 while the mod fullscreen is active
//   IQModToggleFullscreen  -- request a toggle (async, posted to the ctl window)
//   IQModClampWindow       -- geometry clamp used by tankmod's subclass hook
#include <windows.h>
#include <string.h>
#include <stdio.h>

// provided by wsock32_proxy.cpp (loader log, logs\loader_*.txt)
void WriteNote(const char* msg);

// ---- log shim: the moved code was written against tankmod's LOG() ---------
static void FSLOG(const char* fmt, ...) {
    char buf[1024];
    va_list ap; va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap); va_end(ap);
    WriteNote(buf);
}
#define LOG FSLOG

// ---- image base / version detection ---------------------------------------
static DWORD g_fsBase = 0, g_fsDelta = 0;
#define ADP(va) ((DWORD)((va) + g_fsDelta))
static int  g_fsCN = 1;                 // 1 = Chinese 2009 build, 0 = English
static DWORD g_fsApp = 0;               // app singleton latched by SSM hook
static HWND g_fsGame = NULL;            // the game's main window
static HWND g_fsHkWnd = NULL;           // hidden control window (hotkeys + toggle)
#define WM_FS_TOGGLE (WM_APP + 0x81)

// The Chinese build (2009) and the English retail/Steam build (2007) differ in
// every address.  The discriminator used by tankmod's PickProfile works here
// too: the "vtId < 20" gate starts with the same 4 bytes at two build-specific
// addresses.  Probe both, pick whichever matches.
static void FsDetectVersion(void) {
    const BYTE* cn = (const BYTE*)ADP(0x48F9A8);
    const BYTE* en = (const BYTE*)ADP(0x52F9D8);
    if (cn[0] == 0x83 && cn[1] == 0xF9 && cn[2] == 0x13 && cn[3] == 0x77) {
        g_fsCN = 1;  LOG("fs: profile Chinese build\n");
    } else if (en[0] == 0x83 && en[1] == 0xF9 && en[2] == 0x13 && en[3] == 0x77) {
        g_fsCN = 0;  LOG("fs: profile English build (retail / Steam)\n");
    } else {
        g_fsCN = 1;  LOG("fs: profile UNKNOWN build, assuming Chinese\n");
    }
}

// ================= fullscreen / windowed control =================
// WHY THIS IS NOT LEFT TO THE GAME
// The Chinese build's "ScreenMode=1" makes DDInterface grab an EXCLUSIVE
// DirectDraw fullscreen surface.  Two consequences, both reported by the user:
//   * no other top-level window can be seen on top of it -> the << >> pager
//     strip (a layered popup window) simply disappears;
//   * there is no key to get back out again.
// It only ever worked here because a "run in 640x480" compatibility shim forced
// the desktop down first.
//
// So the mod owns the fullscreen state instead:
//   * the game is kept WINDOWED at all times (registry + a patch on
//     DDInterface::SetCooperativeLevel that refuses "fullscreen"),
//   * F11 / Alt+Enter switches to a borderless window that covers the screen and
//     the desktop is switched to the game's own 640x480 mode, which is
//     pixel-identical to the old exclusive fullscreen but keeps DirectDraw in
//     windowed mode - so our pager keeps working on top of it,
//   * pressing it again restores the old window rect, style and desktop mode.
static int  g_full = 0;
static volatile LONG g_fsBusy = 0;   // cross-thread guard for ToggleFullscreen
// >0 while the mod itself is changing the display mode, so the
// win32u-level block lets our own transitions through.
static volatile LONG g_allowMode = 0;
static BOOL g_modeChanged = FALSE;
static RECT g_winRect;
static LONG g_winStyle = 0, g_winExStyle = 0;
// The style a plain 640x480 game window must have.  g_winStyle above cannot be
// trusted for this: the engine has usually already stretched its window into a
// borderless popup before the mod is asked to toggle, so restoring g_winStyle
// gives back a fullscreen-looking window (that is the "it never shrinks" bug).
static LONG g_stockStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_VISIBLE;
static LONG g_stockExStyle = 0;
static int  g_renderW = 640, g_renderH = 480;
static DWORD g_lastToggle = 0;
static DEVMODEA g_savedMode;
static BOOL g_haveSavedMode = FALSE;

static void SaveCurrentMode(void) {
    if (g_haveSavedMode) return;
    DEVMODEA cur; ZeroMemory(&cur, sizeof(cur)); cur.dmSize = sizeof(cur);
    if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &cur)) return;

    // A crashed session can leave the desktop at 640x480; that must never be
    // recorded as "native", otherwise leaving fullscreen would restore 640x480.
    if (cur.dmPelsWidth >= 1024 && cur.dmPelsHeight >= 700) {
        g_savedMode = cur;
    } else {
        DEVMODEA dm, best; DWORD bestArea = 0, bestHz = 0;
        ZeroMemory(&best, sizeof(best));
        for (DWORD i = 0; ; i++) {
            ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
            if (!EnumDisplaySettingsA(NULL, i, &dm)) break;
            DWORD area = dm.dmPelsWidth * dm.dmPelsHeight;
            if (area > bestArea || (area == bestArea && dm.dmDisplayFrequency > bestHz)) {
                bestArea = area; bestHz = dm.dmDisplayFrequency; best = dm;
            }
        }
        if (bestArea) g_savedMode = best; else g_savedMode = cur;
        LOG("display: stale low desktop %ux%u, native taken as %ux%u@%u\n",
            cur.dmPelsWidth, cur.dmPelsHeight, g_savedMode.dmPelsWidth,
            g_savedMode.dmPelsHeight, g_savedMode.dmDisplayFrequency);
    }
    g_haveSavedMode = TRUE;
    LOG("display: saved desktop %ux%u@%u\n", g_savedMode.dmPelsWidth,
        g_savedMode.dmPelsHeight, g_savedMode.dmDisplayFrequency);
}

// NOTE: ChangeDisplaySettings(NULL, 0) is NOT enough to come back - measured on
// this machine it returned success but left the desktop at 640x480, so the mode
// we started from is stored up front and restored explicitly.
// force=TRUE ignores g_modeChanged, which is what the watchdog needs when the
// desktop was left broken by an earlier run of the game.
// True when the desktop is already back at the mode the game was started on.
static HRESULT WINAPI ModCoopLevel(void* self, HWND h, DWORD flags);
static LONG RealChangeDisplaySettings(DEVMODEA* dm, DWORD flags);
static BOOL DesktopIsNative(void) {
    if (!g_haveSavedMode) return TRUE;
    DEVMODEA cur; ZeroMemory(&cur, sizeof(cur)); cur.dmSize = sizeof(cur);
    if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &cur)) return TRUE;
    return cur.dmPelsWidth == g_savedMode.dmPelsWidth &&
           cur.dmPelsHeight == g_savedMode.dmPelsHeight;
}

// While DirectDraw believes it owns the display mode, a plain
// ChangeDisplaySettings can come back as DISP_CHANGE_SUCCESSFUL without visibly
// doing anything.  Calling RestoreDisplayMode() on the game's DirectDraw object
// would be the textbook fix, but the vtable index differs between
// IDirectDraw/2/4/7 and calling the wrong slot crashed the game outright
// (0xc0000005 in AskDirectDrawToRestore).  So the mode is pushed back with
// GDI only: a forced reset, plus a hop through an intermediate mode which makes
// the driver re-apply the native timing.
static BOOL ForceMode(DEVMODEA* dm, DWORD flags) {
    LONG r = RealChangeDisplaySettings(dm, flags);
    LOG("display: set %ux%u@%u flags=%08X -> %ld\n", dm->dmPelsWidth,
        dm->dmPelsHeight, dm->dmDisplayFrequency, flags, r);
    return r == DISP_CHANGE_SUCCESSFUL;
}

static void RestoreDesktopModeEx(BOOL force) {
    if (!force && !g_modeChanged) return;
    SaveCurrentMode();
    if (!g_haveSavedMode) { g_modeChanged = FALSE; return; }
    DEVMODEA native = g_savedMode;
    native.dmFields |= DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;

    if (!DesktopIsNative()) ForceMode(&native, 0);
    Sleep(150);

    if (!DesktopIsNative()) {
        // Hop through a harmless mode; this reliably kicks the driver out of a
        // stale 640x480 application mode.
        DEVMODEA mid; ZeroMemory(&mid, sizeof(mid)); mid.dmSize = sizeof(mid);
        mid.dmPelsWidth = 1024; mid.dmPelsHeight = 768;
        mid.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        ForceMode(&mid, 0);
        Sleep(120);
        ForceMode(&native, CDS_RESET);
        Sleep(150);
    }

    if (!DesktopIsNative()) {
        DEVMODEA noHz = g_savedMode;
        noHz.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        ForceMode(&noHz, CDS_RESET);
        Sleep(150);
    }

    if (!DesktopIsNative()) {
        RealChangeDisplaySettings(NULL, 0);
        Sleep(150);
    }

    if (!DesktopIsNative())
        LOG("display: STILL not native (%dx%d)\n",
            GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    else if (g_modeChanged)
        LOG("display: desktop back at %ux%u\n", g_savedMode.dmPelsWidth,
            g_savedMode.dmPelsHeight);
    g_modeChanged = FALSE;
}

static void RestoreDesktopMode(void) { RestoreDesktopModeEx(FALSE); }

static BOOL ApplyDisplayMode(int w, int h) {
    SaveCurrentMode();
    DEVMODEA dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
    dm.dmPelsWidth = w; dm.dmPelsHeight = h;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    LONG r = RealChangeDisplaySettings(&dm, CDS_FULLSCREEN);
    if (r != DISP_CHANGE_SUCCESSFUL) {
        LOG("display: %dx%d failed (%ld), retry @32bpp\n", w, h, r);
        ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
        dm.dmPelsWidth = w; dm.dmPelsHeight = h; dm.dmBitsPerPel = 32;
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        r = RealChangeDisplaySettings(&dm, CDS_FULLSCREEN);
    }
    if (r != DISP_CHANGE_SUCCESSFUL) {
        LOG("display: %dx%d unavailable (%ld)\n", w, h, r);
        return FALSE;
    }
    g_modeChanged = TRUE;
    LOG("display: mode -> %dx%d (screen now %dx%d)\n", w, h,
        GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    return TRUE;
}

// The engine stretches its own window to cover the desktop while initialising
// its "fullscreen" path, and the mod never gets a chance to undo that.  The
// result is a desktop-sized window with a 640x480 client area - which the player
// reads as "still in fullscreen" (the artwork sits in one corner).
static void NormalizeWindow(void) {
    if (!g_fsGame || g_full || g_fsBusy) return;
    LONG st = GetWindowLongA(g_fsGame, GWL_STYLE);
    LONG ex = GetWindowLongA(g_fsGame, GWL_EXSTYLE);
    BOOL popup = (st & WS_POPUP) != 0;
    RECT r; GetWindowRect(g_fsGame, &r);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    // A borderless (WS_POPUP) window is always wrong here: its client area is
    // the whole frame, so a 662x536 popup shows the 640x480 artwork with a black
    // band on the right and bottom.  Size alone does not catch it.
    if (!popup && ww <= 700 && wh <= 580) return;         // already a normal window
    if (popup) {
        st = g_stockStyle;
        ex = g_stockExStyle;
        SetWindowLongA(g_fsGame, GWL_STYLE, st);
        SetWindowLongA(g_fsGame, GWL_EXSTYLE, ex);
    }
    int cw = 640, ch = 480;
    RECT wr = { 0, 0, cw, ch };
    AdjustWindowRectEx(&wr, st, FALSE, ex);
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    if (w < cw) w = cw;
    if (h < ch) h = ch;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    LOG("window: %dx%d popup=%d at (%d,%d) -> normal %dx%d at (%d,%d)\n",
        ww, wh, popup, (int)r.left, (int)r.top, w, h, x, y);
    SetWindowPos(g_fsGame, HWND_TOP, x, y, w, h,
                 SWP_FRAMECHANGED | SWP_NOACTIVATE);
}

static void ToggleFullscreen(void);

// The engine's client area is not always a display mode.  Measured on the
// Chinese build: GetClientRect says 640x490 (ten pixels taller than the art),
// and ChangeDisplaySettings(640x490) fails with DISP_CHANGE_BADMODE - which is
// why F11 answered "no usable display mode, staying windowed" on every press.
// Before switching, snap the requested size to a mode the driver really has.
static BOOL SnapToMode(int* pw, int* ph) {
    DEVMODEA dm;
    int i, n;
    ZeroMemory(&dm, sizeof(dm));
    dm.dmSize = sizeof(dm);
    for (n = 0; EnumDisplaySettingsA(NULL, n, &dm); n++) {
        if ((int)dm.dmPelsWidth == *pw && (int)dm.dmPelsHeight == *ph) return TRUE;
        ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
    }
    static const int cand[4][2] = { {640,480}, {800,600}, {640,0}, {0,480} };
    for (i = 0; i < 4; i++) {
        int cw = cand[i][0] ? cand[i][0] : *pw;
        int ch = cand[i][1] ? cand[i][1] : *ph;
        for (n = 0; EnumDisplaySettingsA(NULL, n, &dm); n++) {
            if ((int)dm.dmPelsWidth == cw && (int)dm.dmPelsHeight == ch) {
                LOG("fs: %dx%d is not a display mode, using %dx%d\n", *pw, *ph, cw, ch);
                *pw = cw; *ph = ch;
                return TRUE;
            }
            ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
        }
    }
    return FALSE;
}

// First run on a machine: go fullscreen without making the player hunt for F11.
// Runs once per installation (hidden marker), so a player who prefers a window
// is never fought afterwards.  `config.txt` with `fullscreen=off` opts out.
static void AutoFullscreenOnce(void) {
    static int state = 0;              // 0 undecided, 1 done, 2 disabled
    if (state) return;
    // English build: the pager strip is a layered popup, so the game has to stay
    // windowed; a real 640x480 mode switch hides it.  Never switch on our own.
    if (!g_fsCN) { state = 2; return; }
    char mark[MAX_PATH], cfg[MAX_PATH], dir[MAX_PATH];
    GetModuleFileNameA(NULL, dir, MAX_PATH);
    { char* s = strrchr(dir, '\\'); if (s) *(s + 1) = 0; }
    // Legacy path (mod data lived next to BetterVirtualTank) still honoured so
    // existing installs keep their "already done" state; new installs use the
    // loader root so the feature works with ANY mod combination.
    char mark2[MAX_PATH], cfg2[MAX_PATH];
    sprintf_s(mark,  MAX_PATH, "%sfs_auto_done", dir);
    sprintf_s(mark2, MAX_PATH, "%smods\\BetterVirtualTank\\.fs_auto_done", dir);
    sprintf_s(cfg,   MAX_PATH, "%sfs_config.txt", dir);
    sprintf_s(cfg2,  MAX_PATH, "%smods\\BetterVirtualTank\\config.txt", dir);
    if (GetFileAttributesA(mark)  != INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesA(mark2) != INVALID_FILE_ATTRIBUTES) { state = 1; return; }
    {
        int want = 1;
        const char* cfgs[2] = { cfg, cfg2 };
        for (int ci = 0; ci < 2 && want; ci++) {
            HANDLE cf = CreateFileA(cfgs[ci], GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (cf == INVALID_HANDLE_VALUE) continue;
            char buf[256] = { 0 }; DWORD got = 0;
            ReadFile(cf, buf, sizeof(buf) - 1, &got, NULL);
            CloseHandle(cf);
            if (strstr(buf, "fullscreen=off")) want = 0;
        }
        if (!want) { state = 2; LOG("fs: auto fullscreen disabled by config.txt\n"); return; }
    }
    if (!g_fsGame || g_full || g_fsBusy) return;
    if (GetForegroundWindow() != g_fsGame) return;   // wait until the player is in the game
    LOG("fs: auto fullscreen (first run on this install)\n");
    ToggleFullscreen();
    if (g_full) {                       // only remember a switch that worked
        state = 1;
        HANDLE m = CreateFileA(mark, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_NORMAL, NULL);
        if (m != INVALID_HANDLE_VALUE) CloseHandle(m);
    }
}


// After a display-mode change the game's thread can be stuck for a while
// inside DirectDraw holding the window lock, during which it does not pump
// sent messages.  Every cross-thread window call below (SetWindowLong /
// SetWindowPos / SetForegroundWindow) would then block FOREVER -- observed
// live on the Chinese build right after the 640x480 switch.  Probe first:
// WM_NULL via SendMessageTimeout only completes once the game pumps again.
static BOOL FsGamePumpReady(int tries) {
    for (int i = 0; i < tries; i++) {
        DWORD_PTR res = 0;
        if (SendMessageTimeoutA(g_fsGame, WM_NULL, 0, 0,
                                SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, &res))
            return TRUE;
        Sleep(120);
    }
    LOG("fs: game thread did not resume pumping (%d tries)\n", tries);
    return FALSE;
}

static void ToggleFullscreen(void) {
    if (!g_fsGame) return;
    // The strip, the game window and the game's own Alt+Enter can all reach
    // here from different threads; without an atomic guard two of them would
    // enter and immediately leave again, which looked like endless flicker.
    if (InterlockedCompareExchange(&g_fsBusy, 1, 0) != 0) return;
    DWORD now = GetTickCount();
    if (now - g_lastToggle < 700) { g_fsBusy = 0; return; }   // key auto-repeat
    g_lastToggle = now;
    LOG("=== toggle fullscreen (was full=%d) ===\n", g_full);

    if (!g_full) {
        SaveCurrentMode();
        // Heal a desktop left stuck at 640x480 by an earlier crashed run before
        // we start measuring/positioning anything.
        {
            DEVMODEA cur; ZeroMemory(&cur, sizeof(cur)); cur.dmSize = sizeof(cur);
            if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &cur) &&
                (cur.dmPelsWidth != g_savedMode.dmPelsWidth ||
                 cur.dmPelsHeight != g_savedMode.dmPelsHeight)) {
                LOG("fs: desktop is %ux%u, healing to %ux%u first\n",
                    cur.dmPelsWidth, cur.dmPelsHeight,
                    g_savedMode.dmPelsWidth, g_savedMode.dmPelsHeight);
                RestoreDesktopModeEx(TRUE);
                Sleep(150);
            }
        }
        GetWindowRect(g_fsGame, &g_winRect);
        g_winStyle = GetWindowLongA(g_fsGame, GWL_STYLE);
        g_winExStyle = GetWindowLongA(g_fsGame, GWL_EXSTYLE);
        RECT cr; GetClientRect(g_fsGame, &cr);
        int w = cr.right - cr.left, h = cr.bottom - cr.top;
        // Anything bigger than the game's own art means a stale fullscreen-style
        // window is left over; the real render size is 640x480.
        if (w < 320 || h < 200 || w > 800 || h > 600) { w = 640; h = 480; }
        // 640x490 is not a mode anybody has; snap before touching the driver.
        if (!SnapToMode(&w, &h)) {
            LOG("fs: no display mode close enough to %dx%d, staying windowed\n", w, h);
            g_fsBusy = 0;
            return;
        }
        g_renderW = w; g_renderH = h;
        LOG("fs: client=%dx%d rect=(%d,%d,%d,%d) style=%08X ex=%08X\n",
            w, h, (int)g_winRect.left, (int)g_winRect.top,
            (int)g_winRect.right, (int)g_winRect.bottom, g_winStyle, g_winExStyle);

        // Mode first: at 640x480 the desktop is 1:1 with the game art (measured:
        // GetSystemMetrics reports exactly 640x480 there), so the window placed
        // afterwards fills it without any DPI scaling surprises.
        g_full = 1;                  // claim the state before touching the mode,
                                     // otherwise the watchdog "heals" it back
        BOOL ok = ApplyDisplayMode(w, h);
        if (!ok) {
            // No matching display mode: a 640x480 window on a 2560x1600 desktop
            // would just be a tiny corner - stay windowed instead of faking it.
            LOG("fs: no usable display mode, staying windowed\n");
            g_full = 0;
            g_fsBusy = 0;
            return;
        }
        LONG st = (g_winStyle & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU |
                                  WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                  WS_BORDER | WS_DLGFRAME)) | WS_POPUP | WS_VISIBLE;
        LOG("fs: t1 style\n");
        FsGamePumpReady(50);
        SetWindowLongA(g_fsGame, GWL_STYLE, st);
        SetWindowLongA(g_fsGame, GWL_EXSTYLE,
                       g_winExStyle & ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE |
                                        WS_EX_DLGMODALFRAME));
        LOG("fs: t2 swp1\n");
        FsGamePumpReady(50);
        SetWindowPos(g_fsGame, HWND_TOP, 0, 0, w, h,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        // Some drivers apply the mode asynchronously; re-assert once so the
        // window really does cover the whole (now 640x480) screen.
        Sleep(120);
        LOG("fs: t3 swp2\n");
        FsGamePumpReady(50);
        SetWindowPos(g_fsGame, HWND_TOP, 0, 0, w, h,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        // The window must own the keyboard: without this the player is in a
        // borderless fullscreen that receives no key presses at all, which is
        // exactly the "I cannot get out of fullscreen" report.
        LOG("fs: t4 fg\n");
        FsGamePumpReady(50);
        SetForegroundWindow(g_fsGame);
        SetActiveWindow(g_fsGame);
        SetFocus(g_fsGame);
        RECT nc; GetClientRect(g_fsGame, &nc);
        LOG("fs: window client now %dx%d, screen %dx%d, fg=%d\n", (int)nc.right,
            (int)nc.bottom, GetSystemMetrics(SM_CXSCREEN),
            GetSystemMetrics(SM_CYSCREEN), GetForegroundWindow() == g_fsGame);
    } else {
        // Restore a *known good* window style rather than g_winStyle: the engine
        // had already turned the window into a borderless popup before the mod
        // ever saw it, so g_winStyle is a fullscreen style and restoring it left
        // the "cannot get back to a small window" symptom.
        FsGamePumpReady(50);
        SetWindowLongA(g_fsGame, GWL_STYLE, g_stockStyle);
        SetWindowLongA(g_fsGame, GWL_EXSTYLE, g_stockExStyle);
        RestoreDesktopModeEx(TRUE);           // desktop first, then the window
        // RestoreDesktopModeEx returns as soon as the registry-side mode is back,
        // but GetSystemMetrics (which is what centres the window) can lag a few
        // frames behind.  Waiting here is what stops the window from being placed
        // with 640x480 maths and ending up off-centre.
        for (int i = 0; i < 20 && GetSystemMetrics(SM_CXSCREEN) <= 800; i++)
            Sleep(50);
        int cw = 640, ch = 480;
        RECT wr = { 0, 0, cw, ch };
        AdjustWindowRectEx(&wr, g_stockStyle, FALSE, g_stockExStyle);
        int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
        if (ww < cw) ww = cw;
        if (wh < ch) wh = ch;
        int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
        int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;
        if (sx < 0) sx = 0;
        if (sy < 0) sy = 0;
        FsGamePumpReady(50);
        SetWindowPos(g_fsGame, HWND_TOP, sx, sy, ww, wh,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        FsGamePumpReady(50);
        SetForegroundWindow(g_fsGame);
        g_winRect.left = sx; g_winRect.top = sy;
        g_winRect.right = sx + ww; g_winRect.bottom = sy + wh;
        g_full = 0;                           // after the desktop is back: the
                                              // watchdog must not race us here
        RECT nc2; GetClientRect(g_fsGame, &nc2);
        LOG("fs: windowed again rect=(%d,%d,%d,%d) client=%dx%d screen=%dx%d\n",
            sx, sy, sx + ww, sy + wh, (int)nc2.right, (int)nc2.bottom,
            GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    }
    // (flash fix) The strip no longer belongs here: mods reposition and
    // z-order their own windows from their own timers, and the visibility
    // decision is made by the mod that owns the window.  Forcing the pager
    // strip visible here is what made it flash over the aquarium on every
    // fullscreen entry.
    g_fsBusy = 0;
}

// Keep the game windowed no matter what it asks DirectDraw for.  Without this
// the options dialog's "全屏" checkbox would grab an exclusive surface again and
// the pager would vanish for good.
static DWORD g_cl_resume = 0;
__declspec(naked) static void CoopLevelHook() {
    __asm {
        ; thiscall: [esp+4] = this, [esp+8] = fullscreen, [esp+0xC] = reset.
        ; Writing [esp+4] (as this used to) zeroed the low byte of the object
        ; pointer instead of clearing the flag - the engine happily went
        ; exclusive fullscreen and the object was corrupted on every call.
        mov  byte ptr [esp + 8], 0        ; fullscreen = false
        push ebp
        mov  ebp, esp
        push -1
        jmp  dword ptr [g_cl_resume]      ; 0x5A5B15
    }
}

// SexyAppBase::SwitchScreenMode(bool wantFullScreen, bool, bool force) at
// 0x5A0240.  Vetoing SetCooperativeLevel alone is not enough: the framework
// still re-styles the window into a topmost popup covering the whole desktop,
// which is exactly the "game stuck in a corner" look.  Forcing the first
// argument to false makes it leave the window alone as well.
//
// The options dialog's "全屏" checkbox also ends up here.  Its request is not
// thrown away any more: it is remembered in g_wantFullReq and the watchdog turns
// it into the mod's own (pixel identical, pager-friendly) fullscreen, so both
// F11 and the in-game menu produce the very same state.
static DWORD g_ssm_resume = 0;
static volatile LONG g_wantFullReq = 0;
static volatile LONG g_wantWinReq = 0;
__declspec(naked) static void SwitchScreenModeHook() {
    __asm {
        ; Same thiscall layout as above: argument 1 lives at [esp+8], not
        ; [esp+4].  Reading [esp+4] compared the object pointer, so *every*
        ; call looked like "please go fullscreen" and the write zeroed the low
        ; byte of `this` - which is why the window state behaved randomly.
        cmp  byte ptr [esp + 8], 0
        je   short ssm_windowed
        mov  dword ptr [g_wantFullReq], 1
        jmp  short ssm_veto
    ssm_windowed:
        mov  dword ptr [g_wantWinReq], 1
    ssm_veto:
        ; ecx is `this` == the app singleton; latch it here so the watchdog can
        ; clear the engine's fullscreen bytes long before Fish Setup is opened.
        mov  dword ptr [g_fsApp], ecx
        mov  byte ptr [esp + 8], 0        ; wantFullScreen = false
        push ebp
        mov  ebp, esp
        push ecx
        mov  dword ptr [ebp - 4], ecx
        jmp  dword ptr [g_ssm_resume]     ; 0x5A0247
    }
}

// The game also changes the display mode through USER32 directly.  An IAT patch
// at a hardcoded slot was tried and never fired (wrong slot / Ex variant), which
// is why the desktop still ended up at 640x480.  This hooks the real USER32
// entry points instead, so it catches every caller - the game itself, the
// framework and anything DirectDraw does on its behalf.
static void* MakeTrampoline(BYTE* target, int n);
typedef LONG (WINAPI* PFN_CDS)(DEVMODEA*, DWORD);
typedef LONG (WINAPI* PFN_CDSEXA)(LPCSTR, DEVMODEA*, HWND, DWORD, void*);
static PFN_CDS   g_cdsA = NULL;      // real (trampolined) ChangeDisplaySettingsA
static PFN_CDSEXA g_cdsExA = NULL;   // real ChangeDisplaySettingsExA

static LONG RealChangeDisplaySettings(DEVMODEA* dm, DWORD flags) {
    // Our own switches must pass the win32u-level block installed below.
    InterlockedIncrement(&g_allowMode);
    LONG r = g_cdsA ? g_cdsA(dm, flags) : ChangeDisplaySettingsA(dm, flags);
    InterlockedDecrement(&g_allowMode);
    return r;
}

static volatile LONG g_cdsLogN = 0;
static void LogCds(const char* tag, DEVMODEA* dm, DWORD flags) {
    if (InterlockedIncrement(&g_cdsLogN) > 80) return;
    if (!dm) { LOG("cds%s: dm=NULL flags=%08X (forwarded)\n", tag, flags); return; }
    LOG("cds%s: %ux%u %ubpp flags=%08X (BLOCKED)\n", tag,
        dm->dmPelsWidth, dm->dmPelsHeight, dm->dmBitsPerPel, flags);
}

static LONG WINAPI ModChangeDisplaySettings(DEVMODEA* dm, DWORD flags) {
    // Our own ApplyDisplayMode/ForceMode chain raises g_allowMode around the
    // real ChangeDisplaySettingsA call.  Windows implements A on top of ExA,
    // so that inner ExA call re-enters our hook: it MUST be allowed through or
    // every F11 switch is vetoed by our own second layer (the (BLOCKED) spam).
    if (g_allowMode) return g_cdsA ? g_cdsA(dm, flags) : DISP_CHANGE_BADMODE;
    LogCds("A", dm, flags);
    if (!dm) return RealChangeDisplaySettings(NULL, flags);   // "back to default"
    return DISP_CHANGE_BADMODE;
}

static LONG WINAPI ModChangeDisplaySettingsEx(LPCSTR dev, DEVMODEA* dm, HWND hwnd,
                                              DWORD flags, void* param) {
    if (g_allowMode) return g_cdsExA ? g_cdsExA(dev, dm, hwnd, flags, param)
                                     : DISP_CHANGE_BADMODE;
    LogCds("ExA", dm, flags);
    if (!dm) return g_cdsExA ? g_cdsExA(dev, NULL, hwnd, flags, param) : 0;
    return DISP_CHANGE_BADMODE;
}

typedef LONG (WINAPI* PFN_CDSEXW)(LPCWSTR, DEVMODEW*, HWND, DWORD, void*);
static PFN_CDSEXW g_cdsExW = NULL;
static LONG WINAPI ModChangeDisplaySettingsExW(LPCWSTR dev, DEVMODEW* dm, HWND hwnd,
                                               DWORD flags, void* param) {
    if (g_allowMode) return g_cdsExW ? g_cdsExW(dev, dm, hwnd, flags, param)
                                     : DISP_CHANGE_BADMODE;
    if (dm) {
        if (InterlockedIncrement(&g_cdsLogN) <= 80)
            LOG("cdsExW: %ux%u %ubpp flags=%08X (BLOCKED)\n",
                dm->dmPelsWidth, dm->dmPelsHeight, dm->dmBitsPerPel, flags);
    } else if (InterlockedIncrement(&g_cdsLogN) <= 80) {
        LOG("cdsExW: dm=NULL flags=%08X (forwarded)\n", flags);
    }
    if (!dm) return g_cdsExW ? g_cdsExW(dev, NULL, hwnd, flags, param) : 0;
    return DISP_CHANGE_BADMODE;
}

// Inline-patches a USER32 export.  Returns the trampoline (real function) so the
// mod can still change the mode itself, or NULL when the prologue is not the
// usual 8B FF 55 8B EC and patching would corrupt the instruction stream.
static void* HookUser32Inline(const char* name, void* handler) {
    HMODULE h = GetModuleHandleA("user32.dll");
    if (!h) return NULL;
    BYTE* fn = (BYTE*)GetProcAddress(h, name);
    if (!fn) { LOG("user32: %s missing\n", name); return NULL; }
    if (fn[0] != 0x8B || fn[1] != 0xFF || fn[2] != 0x55 || fn[3] != 0x8B || fn[4] != 0xEC) {
        LOG("user32: %s prologue %02X %02X %02X %02X %02X -> IAT only\n",
            name, fn[0], fn[1], fn[2], fn[3], fn[4]);
        return NULL;
    }
    void* t = MakeTrampoline(fn, 5);
    if (!t) return NULL;
    DWORD old;
    if (!VirtualProtect(fn, 5, PAGE_EXECUTE_READWRITE, &old)) return NULL;
    fn[0] = 0xE9;
    *(DWORD*)(fn + 1) = (DWORD)handler - ((DWORD)fn + 5);
    VirtualProtect(fn, 5, old, &old);
    LOG("user32: %s hooked at %08X (tramp %08X)\n", name, (DWORD)fn, (DWORD)t);
    return t;
}

// The ANSI entry points are not the only way in: the Unicode variants are hit by
// DirectDraw's own emulation layer and by anything that talks to win32u
// directly.  Blocking them too is what keeps the desktop pinned while the game
// runs - a mid-run mode change invalidates the primary surface, which is exactly
// the skewed, colour-shifted picture that scared the player.
static BYTE* ResolveForwarder(BYTE* fn);

typedef LONG (WINAPI* PFN_CDSW)(DEVMODEW*, DWORD);
static PFN_CDSW g_cdsW = NULL;
static LONG WINAPI ModChangeDisplaySettingsW(DEVMODEW* dm, DWORD flags) {
    if (g_allowMode) return g_cdsW ? g_cdsW(dm, flags) : DISP_CHANGE_BADMODE;
    if (!dm) {
        if (InterlockedIncrement(&g_cdsLogN) <= 80)
            LOG("cdsW: dm=NULL flags=%08X (forwarded)\n", flags);
        return g_cdsW ? g_cdsW(NULL, flags) : DISP_CHANGE_SUCCESSFUL;
    }
    if (InterlockedIncrement(&g_cdsLogN) <= 80)
        LOG("cdsW: %ux%u %ubpp flags=%08X (BLOCKED)\n",
            dm->dmPelsWidth, dm->dmPelsHeight, dm->dmBitsPerPel, flags);
    return DISP_CHANGE_BADMODE;
}

// Every remaining path - DirectDraw's emulation layer, d3d8, win32u itself -
// funnels through win32u!NtUserChangeDisplaySettings, which is a 5-byte
// "mov eax,<syscall>" stub and therefore trivial to patch.  Blocking it is what
// finally stops the three desktop flickers seen on every launch: the game asks
// for 640x480 while starting, the mod pushes 2560x1600 back, and the round trip
// repeats on each DirectDraw re-init.  The mod's own switches raise g_allowMode.
typedef LONG (WINAPI* PFN_NTUCDS)(LPCWSTR, DEVMODEW*, HWND, DWORD, void*);
static PFN_NTUCDS g_ntucdsReal = NULL;
static LONG WINAPI ModNtUserChangeDisplaySettings(LPCWSTR dev, DEVMODEW* dm,
                                                  HWND hwnd, DWORD flags, void* param) {
    if (!g_allowMode && dm) {
        static LONG once = 0;
        if (InterlockedExchange(&once, 1) == 0)
            LOG("blocked NtUserChangeDisplaySettings -> %ux%u flags=%08X\n",
                dm->dmPelsWidth, dm->dmPelsHeight, flags);
        return -1;                          // DISP_CHANGE_FAILED
    }
    // dm == NULL means "restore the default desktop mode".  DirectDraw's
    // re-initialisation storm (right after our own 640x480 switch triggers
    // WM_DISPLAYCHANGE in the game) ends with exactly that call, silently
    // putting the desktop back at 2560x1600 in the middle of the mod's
    // fullscreen.  While the mod fullscreen is up the desktop stays put.
    if (!g_allowMode && !dm && g_full) {
        static LONG onceN = 0;
        if (InterlockedExchange(&onceN, 1) == 0)
            LOG("blocked NtUserChangeDisplaySettings dm=NULL (mode restore while fullscreen)\n");
        return 0;                           // DISP_CHANGE_SUCCESSFUL (pretend)
    }
    return g_ntucdsReal ? g_ntucdsReal(dev, dm, hwnd, flags, param) : -1;
}

static void HookWin32uDisplayChange(void) {
    HMODULE h = GetModuleHandleA("win32u.dll");
    if (!h) h = LoadLibraryA("win32u.dll");
    if (!h) { LOG("win32u: module missing\n"); return; }
    BYTE* fn = (BYTE*)GetProcAddress(h, "NtUserChangeDisplaySettings");
    if (!fn) { LOG("win32u: NtUserChangeDisplaySettings missing\n"); return; }
    BYTE* real = ResolveForwarder(fn);
    if (!real) real = fn;
    if (real[0] != 0xB8 && !(real[0] == 0x8B && real[1] == 0xFF)) {
        LOG("win32u: unexpected prologue %02X %02X %02X\n", real[0], real[1], real[2]);
        return;
    }
    void* t = MakeTrampoline(real, 5);
    DWORD old;
    if (!t || !VirtualProtect(real, 5, PAGE_EXECUTE_READWRITE, &old)) {
        LOG("win32u: patch failed\n");
        return;
    }
    real[0] = 0xE9;
    *(DWORD*)(real + 1) = (DWORD)ModNtUserChangeDisplaySettings - ((DWORD)real + 5);
    VirtualProtect(real, 5, old, &old);
    g_ntucdsReal = (PFN_NTUCDS)t;
    LOG("win32u: NtUserChangeDisplaySettings hooked at %08X\n", (DWORD)real);
}

static void HookGameDisplayChange(void) {
    g_cdsW = (PFN_CDSW)HookUser32Inline("ChangeDisplaySettingsW",
                                        (void*)ModChangeDisplaySettingsW);
    g_cdsA = (PFN_CDS)HookUser32Inline("ChangeDisplaySettingsA", (void*)ModChangeDisplaySettings);
    g_cdsExA = (PFN_CDSEXA)HookUser32Inline("ChangeDisplaySettingsExA",
                                            (void*)ModChangeDisplaySettingsEx);
    // The one that was missing.  The engine switches to 640x480x16 through the
    // Unicode Ex variant while starting; leaving it unhooked is why the desktop
    // still dropped to 640x480 and DirectDraw then rebuilt nine times (black
    // screen).
    g_cdsExW = (PFN_CDSEXW)HookUser32Inline("ChangeDisplaySettingsExW",
                                            (void*)ModChangeDisplaySettingsExW);
    if (!g_cdsA) {
        // Could not patch the code: fall back to the import table of the exe.
        // Walk every imported name instead of trusting one hardcoded slot.
        HMODULE base = GetModuleHandleA(NULL);
        BYTE* p = (BYTE*)base;
        IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)p;
        IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(p + dos->e_lfanew);
        DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        if (rva) {
            IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(p + rva);
            for (; imp->Name; imp++) {
                const char* dll = (const char*)(p + imp->Name);
                if (_stricmp(dll, "user32.dll") != 0) continue;
                IMAGE_THUNK_DATA* thunk = (IMAGE_THUNK_DATA*)(p + imp->FirstThunk);
                IMAGE_THUNK_DATA* orig = imp->OriginalFirstThunk
                    ? (IMAGE_THUNK_DATA*)(p + imp->OriginalFirstThunk) : thunk;
                for (; orig->u1.AddressOfData; thunk++, orig++) {
                    if (orig->u1.Ordinal & IMAGE_ORDINAL_FLAG) continue;
                    const char* nm = (const char*)((BYTE*)p + orig->u1.AddressOfData + 2);
                    if (_stricmp(nm, "ChangeDisplaySettingsA") != 0) continue;
                    DWORD old;
                    if (!VirtualProtect(&thunk->u1.Function, 4, PAGE_READWRITE, &old)) continue;
                    if (!g_cdsA) g_cdsA = (PFN_CDS)thunk->u1.Function;
                    thunk->u1.Function = (DWORD)ModChangeDisplaySettings;
                    VirtualProtect(&thunk->u1.Function, 4, old, &old);
                    LOG("IAT hook (scan): ChangeDisplaySettingsA -> %08X\n",
                        (DWORD)ModChangeDisplaySettings);
                }
            }
        }
    }
    // NOTE: win32u!NtUserChangeDisplaySettings is deliberately NOT patched.
    // Its 5-byte syscall stub is shared by every display call inside user32;
    // returning -1 from the hook made user32 crash inside its own message
    // pump (DdeSetUserHandle+E2).  Mode changes are vetoed at the user32 /
    // ddraw layer instead, which is enough now that the process is DPI aware.
    LOG("display: hooks ready (inline A=%d, ExA=%d, ExW=%d, W=%d)\n",
        g_cdsA != NULL, g_cdsExA != NULL, g_cdsExW != NULL, g_cdsW != NULL);
}

// ---- Window size clamp ------------------------------------------------------
// The engine keeps re-applying its own fullscreen window layout (borderless
// popup covering the whole desktop) every time it rebuilds a screen - opening
// the menu, paging, leaving fullscreen.  Undoing that once from our watchdog is
// a race we lose, and it is exactly why "F11 again" never produced a small
// window: the mod set 640x480 and the engine immediately stretched it back.
//
// So the clamp is installed at the API level instead: while the mod is not in
// fullscreen, every attempt to give the game window a frame bigger than the
// 640x480 artwork is rewritten into a normal, centred 640x480 window.  Requests
// coming from the mod itself (g_fsBusy) and fullscreen sessions are untouched.
typedef BOOL (WINAPI* PFN_SWP)(HWND, HWND, int, int, int, int, UINT);
typedef BOOL (WINAPI* PFN_MW)(HWND, int, int, int, int, BOOL);
static PFN_SWP g_realSWP = NULL;
static PFN_MW  g_realMW  = NULL;
static volatile LONG g_clampDepth = 0;      // re-entrancy guard

static void ClampGameWindow(HWND h) {
    LONG st = GetWindowLongA(h, GWL_STYLE);
    if (st & WS_POPUP) {
        SetWindowLongA(h, GWL_STYLE, g_stockStyle);
        SetWindowLongA(h, GWL_EXSTYLE, g_stockExStyle);
    }
    if (IsZoomed(h)) ShowWindow(h, SW_RESTORE);
}

// Returns the clamped geometry for a windowed game window.
static void ClampGeometry(HWND h, int* px, int* py, int* pcx, int* pcy) {
    LONG st = GetWindowLongA(h, GWL_STYLE);
    LONG ex = GetWindowLongA(h, GWL_EXSTYLE);
    if (st & WS_POPUP) { st = g_stockStyle; ex = g_stockExStyle; }
    RECT wr = { 0, 0, 640, 480 };
    AdjustWindowRectEx(&wr, st, FALSE, ex);
    int w = wr.right - wr.left, hh = wr.bottom - wr.top;
    if (w < 640) w = 640;
    if (hh < 480) hh = 480;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - hh) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    *px = x; *py = y; *pcx = w; *pcy = hh;
}

static BOOL WINAPI ModSetWindowPos(HWND h, HWND after, int x, int y,
                                   int cx, int cy, UINT flags) {
    if (!g_realSWP) return FALSE;
    if (h && h == g_fsGame && !g_full && !g_fsBusy &&
        !(flags & SWP_NOSIZE) && (cx > 700 || cy > 580) && !g_clampDepth) {
        int nx, ny, nw, nh;
        ClampGeometry(h, &nx, &ny, &nw, &nh);
        RECT cur; GetWindowRect(h, &cur);
        BOOL popup = (GetWindowLongA(h, GWL_STYLE) & WS_POPUP) != 0;
        if (!popup && cur.left == nx && cur.top == ny &&
            cur.right - cur.left == nw && cur.bottom - cur.top == nh) {
            // The window already is the small one; swallow the engine's request
            // instead of re-positioning it, so it cannot flicker every frame.
            return TRUE;
        }
        g_clampDepth = 1;
        ClampGameWindow(h);
        BOOL r = g_realSWP(h, after, nx, ny, nw, nh,
                           (flags & ~SWP_NOMOVE) | SWP_FRAMECHANGED);
        static LONG once = 0;
        if (InterlockedExchange(&once, 1) == 0)
            LOG("clamp: engine asked %dx%d -> windowed %dx%d at (%d,%d)\n",
                cx, cy, nw, nh, nx, ny);
        g_clampDepth = 0;
        return r;
    }
    return g_realSWP(h, after, x, y, cx, cy, flags);
}

static BOOL WINAPI ModMoveWindow(HWND h, int x, int y, int cx, int cy,
                                 BOOL repaint) {
    if (!g_realMW) return FALSE;
    if (h && h == g_fsGame && !g_full && !g_fsBusy &&
        (cx > 700 || cy > 580) && !g_clampDepth) {
        int nx, ny, nw, nh;
        ClampGeometry(h, &nx, &ny, &nw, &nh);
        RECT cur; GetWindowRect(h, &cur);
        BOOL popup = (GetWindowLongA(h, GWL_STYLE) & WS_POPUP) != 0;
        if (!popup && cur.left == nx && cur.top == ny &&
            cur.right - cur.left == nw && cur.bottom - cur.top == nh)
            return TRUE;
        g_clampDepth = 1;
        ClampGameWindow(h);
        BOOL r = g_realMW(h, nx, ny, nw, nh, repaint);
        g_clampDepth = 0;
        return r;
    }
    return g_realMW(h, x, y, cx, cy, repaint);
}

// Rewrites one entry of the exe's own import table.  On Windows 10/11 the USER32
// exports are forwarders (`FF 25 <addr>`), so the usual prologue check in
// HookUser32Inline refuses to patch them and the clamp never got installed
// (log: "SetWindowPos prologue FF 25 50 4D 42 -> IAT only").  The game is
// statically linked, so every window call it makes goes through this table -
// patching the slot is both safe and sufficient.
static BOOL HookExeIat(const char* dllName, const char* fnName, void* handler,
                       void** origOut) {
    HMODULE base = GetModuleHandleA(NULL);
    if (!base) return FALSE;
    BYTE* p = (BYTE*)base;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)p;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(p + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return FALSE;
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva) return FALSE;
    BOOL done = FALSE;
    IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(p + rva);
    for (; imp->Name; imp++) {
        const char* dll = (const char*)(p + imp->Name);
        if (_stricmp(dll, dllName) != 0) continue;
        IMAGE_THUNK_DATA* thunk = (IMAGE_THUNK_DATA*)(p + imp->FirstThunk);
        IMAGE_THUNK_DATA* orig = imp->OriginalFirstThunk
            ? (IMAGE_THUNK_DATA*)(p + imp->OriginalFirstThunk) : thunk;
        for (; orig->u1.AddressOfData; thunk++, orig++) {
            if (orig->u1.Ordinal & IMAGE_ORDINAL_FLAG) continue;
            const char* nm = (const char*)((BYTE*)p + orig->u1.AddressOfData + 2);
            if (_stricmp(nm, fnName) != 0) continue;
            DWORD old;
            if (!VirtualProtect(&thunk->u1.Function, 4, PAGE_READWRITE, &old)) continue;
            if (origOut && !*origOut) *origOut = (void*)thunk->u1.Function;
            thunk->u1.Function = (DWORD)handler;
            VirtualProtect(&thunk->u1.Function, 4, old, &old);
            done = TRUE;
        }
    }
    return done;
}

// Follows `FF 25 disp32` export forwarders down to the real implementation, so a
// slot that the IAT scan could not find can still be clamped inline.
static BYTE* ResolveForwarder(BYTE* fn) {
    for (int i = 0; i < 8 && fn; i++) {
        if (fn[0] != 0xFF || fn[1] != 0x25) break;
        DWORD* slot = *(DWORD**)(fn + 2);
        if (!slot) break;
        BYTE* next = (BYTE*)*slot;
        if (!next || next == fn) break;
        fn = next;
    }
    return fn;
}

static void HookGameWindowResize(void) {
    void* origSWP = NULL;
    void* origMW  = NULL;
    BOOL a = HookExeIat("user32.dll", "SetWindowPos", (void*)ModSetWindowPos, &origSWP);
    BOOL b = HookExeIat("user32.dll", "MoveWindow",   (void*)ModMoveWindow,   &origMW);
    LOG("window: IAT SetWindowPos=%d MoveWindow=%d (orig %08X %08X)\n",
        a, b, (DWORD)origSWP, (DWORD)origMW);
    if (!a) {
        // The exe never imports SetWindowPos, so there is nothing to clamp on
        // that path.  Do NOT inline-patch it: the previous build did, and the
        // patched entry point then silently ignored the mod's own SetWindowPos
        // calls (the window stayed 1707x1067 with a 640x480 picture in the
        // corner).  WM_WINDOWPOSCHANGING covers this case instead.
        HMODULE hu = GetModuleHandleA("user32.dll");
        origSWP = hu ? (void*)GetProcAddress(hu, "SetWindowPos") : NULL;
        LOG("window: SetWindowPos not in exe IAT, using WM_WINDOWPOSCHANGING\n");
    }
    if (!b) {
        HMODULE hu = GetModuleHandleA("user32.dll");
        BYTE* fn = hu ? ResolveForwarder((BYTE*)GetProcAddress(hu, "MoveWindow")) : NULL;
        if (fn && fn[0] == 0x8B && fn[1] == 0xFF && fn[2] == 0x55) {
            void* t = MakeTrampoline(fn, 5);
            DWORD old;
            if (t && VirtualProtect(fn, 5, PAGE_EXECUTE_READWRITE, &old)) {
                fn[0] = 0xE9;
                *(DWORD*)(fn + 1) = (DWORD)ModMoveWindow - ((DWORD)fn + 5);
                VirtualProtect(fn, 5, old, &old);
                origMW = t; b = TRUE;
                LOG("window: MoveWindow inline at %08X\n", (DWORD)fn);
            }
        }
    }
    if (!origSWP) origSWP = (void*)GetProcAddress(GetModuleHandleA("user32.dll"), "SetWindowPos");
    if (!origMW)  origMW  = (void*)GetProcAddress(GetModuleHandleA("user32.dll"), "MoveWindow");
    g_realSWP = (PFN_SWP)origSWP;
    g_realMW  = (PFN_MW)origMW;
    LOG("window: clamp ready SWP=%d MW=%d\n", g_realSWP != NULL, g_realMW != NULL);
}

// ---- DirectDraw layer -------------------------------------------------------
// The game loads ddraw.dll at runtime through GetProcAddress and then calls
// IDirectDraw::SetDisplayMode, which really does change the desktop resolution
// even at the "normal" cooperative level (DirectDraw is emulated on modern
// Windows).  That is the path that dragged the desktop to 640x480 on every
// launch and could not be undone.  We wrap the created interface: cooperative
// level loses its exclusive/fullscreen bits and SetDisplayMode becomes a no-op
// that reports success, so the game keeps running - but only the mod can ever
// change the display mode.
typedef HRESULT (WINAPI* PFN_DDCREATE)(void*, void**, void*);
typedef HRESULT (WINAPI* PFN_DDCREATEEX)(void*, void**, const void*, void*);
typedef HRESULT (WINAPI* PFN_COOP)(void*, HWND, DWORD);
typedef HRESULT (WINAPI* PFN_SDM)(void*, DWORD, DWORD, DWORD);
typedef FARPROC (WINAPI* PFN_GPA)(HMODULE, LPCSTR);

typedef HRESULT (WINAPI* PFN_QI)(void*, const void*, void**);
typedef HRESULT (WINAPI* PFN_CCI)(const void*, void*, DWORD, const void*, void**);

static PFN_DDCREATE   g_realDDCreate = NULL;
static PFN_DDCREATEEX g_realDDCreateEx = NULL;
static PFN_COOP       g_origCoop = NULL;
static PFN_SDM        g_origSdm = NULL;
static PFN_GPA        g_gpaReal = NULL;
static void*          g_origQI = NULL;
static PFN_CCI        g_realCCI = NULL;
static DWORD          g_lastPatchedVt = 0;
static PFN_DDCREATE   g_ddCreateTramp = NULL;
static PFN_DDCREATEEX g_ddCreateExTramp = NULL;

static HRESULT WINAPI ModCoopLevel(void* self, HWND h, DWORD flags) {
    // The mod renders in a plain window and owns the window shape itself, so a
    // fullscreen cooperative level is refused outright.  Downgrading it to
    // DDSCL_NORMAL and returning success left the engine convinced it owned a
    // fullscreen device; it then flipped a primary surface that did not exist
    // and the process died (that was the F11 crash).
    if (!g_full && (flags & (0x00000001u | 0x00000010u))) {
        static volatile LONG nd = 0;
        if (InterlockedIncrement(&nd) <= 12)
            LOG("ddraw: coop DENIED fullscreen self=%08X hwnd=%08X flags=%08X\n",
                (DWORD)self, (DWORD)h, flags);
        return (HRESULT)0x88760116L;                   // DDERR_UNSUPPORTEDMODE
    }
    static volatile LONG n = 0;
    if (InterlockedIncrement(&n) <= 20)
        LOG("ddraw: coop #%d self=%08X hwnd=%08X flags=%08X\n",
            n, (DWORD)self, (DWORD)h, flags);
    return g_origCoop ? g_origCoop(self, h, flags) : 0;
}

static HRESULT WINAPI ModSetDisplayMode(void* self, DWORD w, DWORD h, DWORD bpp) {
    static volatile LONG n = 0;
    if (!g_full) {
        DEVMODEA cur; ZeroMemory(&cur, sizeof(cur)); cur.dmSize = sizeof(cur);
        if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &cur) &&
            w == cur.dmPelsWidth && h == cur.dmPelsHeight) {
            if (InterlockedIncrement(&n) <= 20)
                LOG("ddraw: SetDisplayMode %ux%u == desktop, ok\n", w, h);
            return 0;
        }
        if (InterlockedIncrement(&n) <= 12)
            LOG("ddraw: blocked SetDisplayMode %ux%u@%u (windowed)\n", w, h, bpp);
        return (HRESULT)0x88760116L;               // desktop untouched
    }
    if (InterlockedIncrement(&n) <= 20)
        LOG("ddraw: SetDisplayMode %ux%u@%u allowed (mod fullscreen)\n", w, h, bpp);
    return g_origSdm ? g_origSdm(self, w, h, bpp) : 0;
}

static HRESULT WINAPI ModQueryInterface(void* self, const void* iid, void** ppv);

// Each DirectDraw version has its own QueryInterface implementation, so the real
// one must be remembered per vtable - reusing IDirectDraw7's QI on an IDirectDraw
// object would answer for interfaces the older one does not support.
struct QiSlot { DWORD vt; void* orig; };
static QiSlot g_qiTab[16];
static volatile LONG g_qiN = 0;

static void* OrigQiFor(DWORD vt) {
    LONG n = g_qiN;
    for (LONG i = 0; i < n && i < 16; i++)
        if (g_qiTab[i].vt == vt) return g_qiTab[i].orig;
    return NULL;
}

// Only IDirectDraw / 2 / 4 / 7 have SetCooperativeLevel at slot 20 and
// SetDisplayMode at slot 21.  Surfaces, palettes and clippers live in the same
// DLL and have completely different methods there, so the vtable must never be
// touched without knowing which interface it belongs to.
static BOOL IsDirectDrawIID(const GUID* g) {
    static const GUID ids[4] = {
        { 0x6C14DB80, 0xA733, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } },
        { 0xB3A6F3E0, 0x2B43, 0x11CF, { 0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56 } },
        { 0x9C59509A, 0x39BD, 0x11D1, { 0x8C, 0x4A, 0x00, 0xC0, 0x4F, 0xD9, 0x30, 0xC5 } },
        { 0x15E65EC0, 0x3B9C, 0x11D2, { 0xB9, 0x2F, 0x00, 0x60, 0x97, 0x97, 0xEA, 0x5B } },
    };
    if (!g) return FALSE;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(g, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return FALSE;
    for (int i = 0; i < 4; i++) if (memcmp(g, &ids[i], sizeof(GUID)) == 0) return TRUE;
    return FALSE;
}

static int g_coopN = 0;             // set by the implementation hooks below

static void PatchDDrawVtable(void* pDD, const GUID* iid) {
    if (!pDD) return;
    // Once the implementations themselves are hooked (HookDDrawImpl), patching
    // a vtable is both redundant and dangerous: ModCoopLevel always forwards to
    // the single g_origCoop, but IDirectDraw and IDirectDraw7 have *different*
    // implementations, so forwarding a DD7 call into the DD1 function corrupts
    // the object (the process died a few seconds after leaving fullscreen).
    if (g_coopN > 0) return;
    void** vt = *(void***)pDD;
    if (!vt) return;
    if (g_lastPatchedVt == (DWORD)vt) return;    // already done
    // ISOLATION SWITCH: with this on we only log, we do not touch the vtable.
    if (GetEnvironmentVariableA("TANKMOD_NOVTPATCH", NULL, 0) > 0) {
        LOG("ddraw: vtable %08X left alone (TANKMOD_NOVTPATCH)\n", (DWORD)vt);
        g_lastPatchedVt = (DWORD)vt;
        return;
    }
    // iid == NULL means DirectDrawCreate, which is documented to hand back
    // IDirectDraw.  Anything else has to prove it is a DirectDraw interface.
    if (iid && !IsDirectDrawIID(iid)) {
        LOG("ddraw: vtable %08X skipped (not IDirectDraw)\n", (DWORD)vt);
        return;
    }
    // The IID test above is the reliable part.  Both slots must at least look
    // like distinct, readable code pointers; do not require them to live in
    // ddraw.dll - on this machine they are forwarded through another module.
    if (!vt[20] || !vt[21] || vt[20] == vt[21]) {
        LOG("ddraw: vtable %08X skipped (bad slots %08X/%08X)\n",
            (DWORD)vt, (DWORD)vt[20], (DWORD)vt[21]);
        return;
    }
    DWORD old;
    if (!VirtualProtect(vt, 0x60, PAGE_READWRITE, &old)) return;
    if (!g_origQI && (DWORD)vt[0] != (DWORD)ModQueryInterface) g_origQI = vt[0];
    // remember this vtable's own QueryInterface before replacing it
    if ((DWORD)vt[0] != (DWORD)ModQueryInterface && OrigQiFor((DWORD)vt) == NULL) {
        LONG n = InterlockedIncrement(&g_qiN) - 1;
        if (n < 16) { g_qiTab[n].vt = (DWORD)vt; g_qiTab[n].orig = vt[0]; }
    }
    if (!g_origCoop && (DWORD)vt[20] != (DWORD)ModCoopLevel) g_origCoop = (PFN_COOP)vt[20];
    if (!g_origSdm && (DWORD)vt[21] != (DWORD)ModSetDisplayMode) g_origSdm = (PFN_SDM)vt[21];
    vt[0]  = (void*)ModQueryInterface;   // only re-patches DirectDraw interfaces
    vt[20] = (void*)ModCoopLevel;
    vt[21] = (void*)ModSetDisplayMode;
    VirtualProtect(vt, 0x60, old, &old);
    g_lastPatchedVt = (DWORD)vt;
    LOG("ddraw: vtable %08X hooked (coop %08X, setmode %08X)\n",
        (DWORD)vt, (DWORD)g_origCoop, (DWORD)g_origSdm);
}

static HRESULT WINAPI ModQueryInterface(void* self, const void* iid, void** ppv) {
    if (!g_origQI) return (HRESULT)0x80004002L;
    void* vt = self ? *(void**)self : NULL;
    PFN_QI real = vt ? (PFN_QI)OrigQiFor((DWORD)vt) : NULL;
    if (!real) real = (PFN_QI)g_origQI;
    HRESULT hr = real(self, iid, ppv);
    if (FAILED(hr) || !ppv || !*ppv) return hr;
    // QueryInterface also hands out the OTHER DirectDraw versions, and each
    // version has its own vtable.  The engine asks for IDirectDraw4/IDirectDraw7
    // and then calls SetCooperativeLevel on that one - which used to be
    // unpatched, so DirectDraw switched the desktop to 640x480 behind our back
    // (the "sometimes black, always flashing" start).  Patching is safe here
    // because the IID tells us exactly what came back: surfaces, palettes and
    // clippers are rejected by IsDirectDrawIID and never touched.
    if (IsDirectDrawIID((const GUID*)iid)) {
        LOG("ddraw: QI -> other DirectDraw version %08X, patching\n", (DWORD)*ppv);
        PatchDDrawVtable(*ppv, (const GUID*)iid);
    }
    return hr;
}

static HRESULT WINAPI ModDDCreate(void* guid, void** ppDD, void* outer) {
    PFN_DDCREATE fn = g_ddCreateTramp ? g_ddCreateTramp : g_realDDCreate;
    if (!fn) return (HRESULT)0x80004005L;
    HRESULT hr = fn(guid, ppDD, outer);
    LOG("ddraw: DirectDrawCreate -> hr=%08X obj=%08X\n", (DWORD)hr,
        (ppDD && *ppDD) ? (DWORD)*ppDD : 0);
    if (SUCCEEDED(hr) && ppDD && *ppDD) PatchDDrawVtable(*ppDD, NULL);
    return hr;
}

static HRESULT WINAPI ModDDCreateEx(void* guid, void** ppDD, const void* iid, void* outer) {
    PFN_DDCREATEEX fn = g_ddCreateExTramp ? g_ddCreateExTramp : g_realDDCreateEx;
    if (!fn) return (HRESULT)0x80004005L;
    HRESULT hr = fn(guid, ppDD, iid, outer);
    LOG("ddraw: DirectDrawCreateEx -> hr=%08X obj=%08X\n", (DWORD)hr,
        (ppDD && *ppDD) ? (DWORD)*ppDD : 0);
    if (SUCCEEDED(hr) && ppDD && *ppDD) PatchDDrawVtable(*ppDD, (const GUID*)iid);
    return hr;
}

static FARPROC WINAPI ModGetProcAddress(HMODULE m, LPCSTR name) {
    FARPROC p = g_gpaReal ? g_gpaReal(m, name) : NULL;
    if (name && p) {
        if (!strcmp(name, "DirectDrawCreate")) {
            if (!g_realDDCreate) g_realDDCreate = (PFN_DDCREATE)p;
            LOG("ddraw: GetProcAddress(%s) wrapped\n", name);
            return (FARPROC)ModDDCreate;
        }
        if (!strcmp(name, "DirectDrawCreateEx")) {
            if (!g_realDDCreateEx) g_realDDCreateEx = (PFN_DDCREATEEX)p;
            LOG("ddraw: GetProcAddress(%s) wrapped\n", name);
            return (FARPROC)ModDDCreateEx;
        }
    }
    return p;
}

// This build obtains DirectDraw with CoCreateInstance (not DirectDrawCreate),
// which is the path that actually ran and dragged the desktop to 640x480.
static HRESULT WINAPI ModCoCreateInstance(const void* clsid, void* outer,
                                          DWORD ctx, const void* iid, void** ppv) {
    if (!g_realCCI) return (HRESULT)0x80004005L;
    HRESULT hr = g_realCCI(clsid, outer, ctx, iid, ppv);
    if (SUCCEEDED(hr) && ppv && *ppv) {
        void** vt = *(void***)*ppv;
        if (vt) {
            MEMORY_BASIC_INFORMATION mbi;
            HMODULE ddraw = GetModuleHandleA("ddraw.dll");
            if (ddraw && VirtualQuery((void*)vt[21], &mbi, sizeof(mbi)) &&
                (HMODULE)mbi.AllocationBase == ddraw) {
                LOG("ddraw: CoCreateInstance -> %08X (ddraw interface)\n", (DWORD)*ppv);
                PatchDDrawVtable(*ppv, (const GUID*)iid);
            }
        }
    }
    return hr;
}

static void HookCoCreateInstance(void) {
    DWORD* slot = (DWORD*)ADP(0x673468);
    g_realCCI = (PFN_CCI)*slot;
    DWORD old;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) {
        LOG("IAT hook FAILED (CoCreateInstance)\n");
        return;
    }
    *slot = (DWORD)ModCoCreateInstance;
    VirtualProtect(slot, 4, old, &old);
    LOG("IAT hook: CoCreateInstance %08X -> %08X\n", (DWORD)g_realCCI,
        (DWORD)ModCoCreateInstance);
}

// ---- ddraw export hooks -----------------------------------------------------
// The game never calls ChangeDisplaySettingsA (that IAT hook never fired) and it
// never went through the GetProcAddress wrapper either, yet the desktop kept
// jumping to 640x480: DirectDraw itself is doing it.  So the exports are patched
// in the loaded ddraw.dll - that catches the call no matter how it was resolved.
// Every ddraw export on this machine starts with 8B FF 55 8B EC
// (mov edi,edi / push ebp / mov ebp,esp), i.e. exactly five relocatable bytes.
static void* MakeTrampoline(BYTE* target, int n) {
    BYTE* t = (BYTE*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE,
                                  PAGE_EXECUTE_READWRITE);
    if (!t) return NULL;
    memcpy(t, target, n);
    t[n] = 0xE9;
    *(DWORD*)(t + n + 1) = (DWORD)(target + n) - ((DWORD)t + n + 5);
    return t;
}

static void HookDDrawExport(const char* name, void* handler, void** trampOut) {
    HMODULE h = GetModuleHandleA("ddraw.dll");
    if (!h) h = LoadLibraryA("ddraw.dll");
    if (!h) { LOG("ddraw: module missing, %s not hooked\n", name); return; }
    BYTE* fn = (BYTE*)GetProcAddress(h, name);
    if (!fn) { LOG("ddraw: %s missing\n", name); return; }
    if (fn[0] != 0x8B || fn[1] != 0xFF || fn[2] != 0x55 || fn[3] != 0x8B || fn[4] != 0xEC) {
        LOG("ddraw: %s prologue %02X %02X %02X %02X %02X -> skipped\n",
            name, fn[0], fn[1], fn[2], fn[3], fn[4]);
        return;
    }
    void* t = MakeTrampoline(fn, 5);
    if (!t) { LOG("ddraw: %s trampoline failed\n", name); return; }
    *trampOut = t;
    DWORD old;
    if (!VirtualProtect(fn, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    fn[0] = 0xE9;
    *(DWORD*)(fn + 1) = (DWORD)handler - ((DWORD)fn + 5);
    VirtualProtect(fn, 5, old, &old);
    LOG("ddraw: %s hooked at %08X (tramp %08X)\n", name, (DWORD)fn, (DWORD)t);
}

static void HookDDrawExports(void) {
    HookDDrawExport("DirectDrawCreate", (void*)ModDDCreate, (void**)&g_ddCreateTramp);
    HookDDrawExport("DirectDrawCreateEx", (void*)ModDDCreateEx, (void**)&g_ddCreateExTramp);
}

// ---- DirectDraw *implementation* hooks --------------------------------------
// Patching the vtable only works if we catch the object at creation time.  On
// this build we never see DirectDrawCreate / DirectDrawCreateEx / CoCreateInstance
// / GetProcAddress fire, yet the desktop still drops to 640x480x16 - so ddraw's
// own SetCooperativeLevel really runs, through a path we cannot see.
//
// So stop chasing the object and patch the code instead: create a throw-away
// IDirectDraw and IDirectDraw7 ourselves, read slots 20/21 out of their vtables
// and inline-hook those two implementations.  Every DirectDraw version forwards
// to one of them, so no creation path can slip past.
//
// These are COM methods, but on x86 the DirectDraw vtables use STDMETHODCALLTYPE,
// i.e. plain __stdcall with `this` pushed as the first stack argument -- NOT
// thiscall/ECX.  Getting that wrong silently shifts every argument by one slot
// (the log showed self=00000008 because it read the flags dword as `this`).
typedef HRESULT (WINAPI* PFN_FAST_COOP)(void*, HWND, DWORD);
typedef HRESULT (WINAPI* PFN_FAST_SDM)(void*, DWORD, DWORD, DWORD, DWORD, DWORD);

static HRESULT WINAPI ImplCoopCommon(void* self, HWND h, DWORD flags, PFN_FAST_COOP real) {
    static volatile LONG n = 0;
    // Only refuse a fullscreen device while the mod itself is windowed: the
    // desktop must stay native then.  During the mod's own fullscreen (g_full)
    // the desktop is already 640x480, so letting the engine build its real
    // fullscreen device keeps it consistent - refusing there made its rebuild
    // fall over a few seconds after leaving fullscreen.
    if (!g_full && (flags & (0x00000001u | 0x00000010u))) {
        if (InterlockedIncrement(&n) <= 12)
            LOG("ddraw: impl coop DENIED fullscreen self=%08X hwnd=%08X flags=%08X\n",
                (DWORD)self, (DWORD)h, flags);
        // Hand the request to the watchdog.  On the Steam build the Options
        // dialog's FULLSCREEN checkbox reaches DirectDraw directly, so this is
        // the only place the player's intent is visible: refuse the exclusive
        // surface, then replay the wish as the mod's own (pager-friendly)
        // fullscreen.  Without this the tick would silently do nothing.
        InterlockedExchange(&g_wantFullReq, 1);
        return (HRESULT)0x88760116L;                   // DDERR_UNSUPPORTEDMODE
    }
    if (InterlockedIncrement(&n) <= 20)
        LOG("ddraw: impl coop self=%08X hwnd=%08X flags=%08X full=%d\n",
            (DWORD)self, (DWORD)h, flags, g_full);
    return real ? real(self, h, flags) : 0;
}

static HRESULT WINAPI ImplSdmCommon(void* self, DWORD w, DWORD h, DWORD bpp, DWORD rate,
                                    DWORD flags, PFN_SDM real) {
    static volatile LONG n = 0;
    if (!g_full) {
        // Saying "no" to a mode that is already current is what kills the
        // engine: after leaving fullscreen it re-initialises DirectDraw and asks
        // for the desktop mode again, then treats the failure as fatal and
        // shuts the game down silently.  Accept the request when it matches the
        // desktop - nothing has to change - and only refuse real mode switches.
        DEVMODEA cur; ZeroMemory(&cur, sizeof(cur)); cur.dmSize = sizeof(cur);
        if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &cur) &&
            w == cur.dmPelsWidth && h == cur.dmPelsHeight) {
            if (InterlockedIncrement(&n) <= 20)
                LOG("ddraw: impl SetDisplayMode %ux%u == desktop, ok\n", w, h);
            return 0;
        }
        if (InterlockedIncrement(&n) <= 12)
            LOG("ddraw: impl SetDisplayMode %ux%u@%u rate=%u flags=%08X denied\n",
                w, h, bpp, rate, flags);
        return (HRESULT)0x88760116L;                   // desktop untouched
    }
    if (InterlockedIncrement(&n) <= 20)
        LOG("ddraw: impl SetDisplayMode %ux%u@%u (mod fullscreen, allowed)\n",
            w, h, bpp);
    return real ? real(self, w, h, bpp) : 0;
}

static DWORD g_coopAddr[4];
static void* g_coopTramp[4];
static DWORD g_sdmAddr[4];
static void* g_sdmTramp[4];
static int   g_sdmN = 0;

#define DEF_COOP(k) \
    static HRESULT WINAPI ImplCoop##k(void* s, HWND h, DWORD fl) { \
        return ImplCoopCommon(s, h, fl, (PFN_FAST_COOP)g_coopTramp[k]); }
DEF_COOP(0) DEF_COOP(1) DEF_COOP(2) DEF_COOP(3)

#define DEF_SDM(k) \
    static HRESULT WINAPI ImplSdm##k(void* s, DWORD w, DWORD h, DWORD b, \
                                     DWORD r, DWORD fl) { \
        return ImplSdmCommon(s, w, h, b, r, fl, (PFN_SDM)g_sdmTramp[k]); }
DEF_SDM(0) DEF_SDM(1) DEF_SDM(2) DEF_SDM(3)

static void* const g_coopHandler[4] = {
    (void*)ImplCoop0, (void*)ImplCoop1, (void*)ImplCoop2, (void*)ImplCoop3 };
static void* const g_sdmHandler[4] = {
    (void*)ImplSdm0, (void*)ImplSdm1, (void*)ImplSdm2, (void*)ImplSdm3 };

// Enough of a length decoder to find a safe 5+-byte patch point.  Only the
// prologues compilers actually emit for COM methods are recognised; anything
// else is reported and left alone rather than risk splitting an instruction.
static int ImplPrologueLen(BYTE* p) {
    if (p[0] == 0x8B && p[1] == 0xFF) {                       // mov edi,edi
        if (p[2] == 0x55 && p[3] == 0x8B && p[4] == 0xEC) return 5;
        return 0;
    }
    if (p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC) {        // push ebp / mov ebp,esp
        if (p[3] == 0x83 && p[4] == 0xEC) return 7;            // sub esp,imm8
        if (p[3] == 0x81 && p[4] == 0xEC) return 10;           // sub esp,imm32
        // The ddraw runtime on Win10/11 (and any dxwrapper in front of it)
        // loads its first argument straight away: push ebp / mov ebp,esp /
        // mov eax,[ebp+8].  That is 6 whole bytes, so it is just as safe a
        // patch point as the two cases above - without it every hook was
        // reported as "prologue 55 8B EC 8B 45 -> skipped" and the DirectDraw
        // layer stayed completely unguarded on the Steam build.
        if (p[3] == 0x8B && p[4] == 0x45) return 6;            // mov eax,[ebp+d8]
        if (p[3] == 0x8B && p[4] == 0x4D) return 6;            // mov ecx,[ebp+d8]
        if (p[3] == 0x8B && p[4] == 0x55) return 6;            // mov edx,[ebp+d8]
        if (p[3] == 0x8B && p[4] == 0x75) return 6;            // mov esi,[ebp+d8]
        if (p[3] == 0x8B && (p[4] & 0xC7) == 0x85) return 7;   // mov r,[ebp+d32]
        if (p[3] == 0x8B && (p[4] & 0xC7) == 0x8D) return 7;   // mov r,[ebp+d32]
    }
    return 0;
}

static void HookImplCoop(DWORD addr) {
    if (!addr) return;
    for (int i = 0; i < g_coopN; i++) if (g_coopAddr[i] == addr) return;
    if (g_coopN >= 4) return;
    BYTE* fn = (BYTE*)addr;
    int n = ImplPrologueLen(fn);
    if (!n) {
        LOG("ddraw: impl coop %08X prologue %02X %02X %02X %02X %02X -> skipped\n",
            addr, fn[0], fn[1], fn[2], fn[3], fn[4]);
        return;
    }
    void* t = MakeTrampoline(fn, n);
    if (!t) return;
    DWORD old;
    if (!VirtualProtect(fn, n, PAGE_EXECUTE_READWRITE, &old)) return;
    int idx = g_coopN;
    g_coopTramp[idx] = t;
    g_coopAddr[idx] = addr;
    g_coopN++;
    fn[0] = 0xE9;
    *(DWORD*)(fn + 1) = (DWORD)g_coopHandler[idx] - ((DWORD)fn + 5);
    for (int k = 5; k < n; k++) fn[k] = 0x90;
    VirtualProtect(fn, n, old, &old);
    LOG("ddraw: impl coop hooked at %08X (tramp %08X)\n", addr, (DWORD)t);
}

static void HookImplSdm(DWORD addr) {
    if (!addr) return;
    for (int i = 0; i < g_sdmN; i++) if (g_sdmAddr[i] == addr) return;
    if (g_sdmN >= 4) return;
    BYTE* fn = (BYTE*)addr;
    int n = ImplPrologueLen(fn);
    if (!n) {
        LOG("ddraw: impl sdm %08X prologue %02X %02X %02X %02X %02X -> skipped\n",
            addr, fn[0], fn[1], fn[2], fn[3], fn[4]);
        return;
    }
    void* t = MakeTrampoline(fn, n);
    if (!t) return;
    DWORD old;
    if (!VirtualProtect(fn, n, PAGE_EXECUTE_READWRITE, &old)) return;
    int idx = g_sdmN;
    g_sdmTramp[idx] = t;
    g_sdmAddr[idx] = addr;
    g_sdmN++;
    fn[0] = 0xE9;
    *(DWORD*)(fn + 1) = (DWORD)g_sdmHandler[idx] - ((DWORD)fn + 5);
    for (int k = 5; k < n; k++) fn[k] = 0x90;
    VirtualProtect(fn, n, old, &old);
    LOG("ddraw: impl sdm hooked at %08X (tramp %08X)\n", addr, (DWORD)t);
}

static void HookDDrawImpl(void) {
    HMODULE h = GetModuleHandleA("ddraw.dll");
    if (!h) h = LoadLibraryA("ddraw.dll");
    if (!h) { LOG("ddraw: impl hooks skipped (module missing)\n"); return; }
    PFN_DDCREATE   pCreate   = (PFN_DDCREATE)GetProcAddress(h, "DirectDrawCreate");
    PFN_DDCREATEEX pCreateEx = (PFN_DDCREATEEX)GetProcAddress(h, "DirectDrawCreateEx");
    static const GUID iid7 =
        { 0x15E65EC0, 0x3B9C, 0x11D2, { 0xB9, 0x2F, 0x00, 0x60, 0x97, 0x97, 0xEA, 0x5B } };
    void* objs[2] = { NULL, NULL };
    HRESULT hr1 = (HRESULT)0x80004005L, hr2 = (HRESULT)0x80004005L;
    LOG("ddraw: impl probe begin\n");
    // Creating a DirectDraw object loads dxgi / d3d and touches the loader, so
    // it must never run under the loader lock (that is what killed the last
    // attempt).  This function only runs from ImplInstallThread.
    __try {
        if (pCreate)   hr1 = pCreate(NULL, &objs[0], NULL);
        if (pCreateEx) hr2 = pCreateEx(NULL, &objs[1], &iid7, NULL);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG("ddraw: impl probe faulted, ignored\n");
    }
    LOG("ddraw: probe create hr=%08X/%08X obj=%08X/%08X\n",
        (DWORD)hr1, (DWORD)hr2, (DWORD)objs[0], (DWORD)objs[1]);
    for (int i = 0; i < 2; i++) {
        if (!objs[i]) continue;
        void** vt = *(void***)objs[i];
        if (!vt) continue;
        DWORD c20 = (DWORD)vt[20], c21 = (DWORD)vt[21];
        // Our own create went through the export hook, so these may already be
        // our trampolines' replacements; fall back to the saved originals.
        if (c20 == (DWORD)ModCoopLevel && g_origCoop) c20 = (DWORD)g_origCoop;
        if (c21 == (DWORD)ModSetDisplayMode && g_origSdm) c21 = (DWORD)g_origSdm;
        LOG("ddraw: probe vt=%08X coop=%08X sdm=%08X\n", (DWORD)vt, c20, c21);
        HookImplCoop(c20);
        HookImplSdm(c21);
        typedef ULONG (WINAPI* PFN_REL)(void*);
        PFN_REL rel = (PFN_REL)vt[2];
        __try { if (rel) rel(objs[i]); }
        __except (EXCEPTION_EXECUTE_HANDLER) { LOG("ddraw: probe release faulted\n"); }
    }
    LOG("ddraw: impl hooks installed (%d coop, %d sdm)\n", g_coopN, g_sdmN);
}

// Runs outside DllMain: the object probe loads half of DirectX, which is not
// safe under the loader lock.
static DWORD WINAPI ImplInstallThread(LPVOID) {
    for (int i = 0; i < 600 && !GetModuleHandleA("ddraw.dll"); i++) Sleep(5);
    LOG("ddraw: impl thread start\n");
    HookDDrawImpl();
    return 0;
}

static void HookGetProcAddress(void) {
    DWORD* slot = (DWORD*)ADP(0x6730D4);
    g_gpaReal = (PFN_GPA)*slot;
    DWORD old;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) {
        LOG("IAT hook FAILED (GetProcAddress)\n");
        return;
    }
    *slot = (DWORD)ModGetProcAddress;
    VirtualProtect(slot, 4, old, &old);
    LOG("IAT hook: GetProcAddress %08X -> %08X\n", (DWORD)g_gpaReal,
        (DWORD)ModGetProcAddress);
}

// ================= startup environment fixes (moved from tankmod) ====

static void PatchAppInitWindowed(void) {
    BYTE* p = (BYTE*)ADP(0x4BE229);
    if (p[0] != 0xC6 || p[1] != 0x86) {
        LOG("init: branch prologue %02X %02X -> not patched\n", p[0], p[1]);
        return;
    }
    DWORD old;
    if (!VirtualProtect(p, 7, PAGE_EXECUTE_READWRITE, &old)) {
        LOG("init: VirtualProtect failed\n");
        return;
    }
    p[0] = 0xEB; p[1] = 0x0E;                 // jmp 4BE239 (windowed branch)
    for (int i = 2; i < 7; i++) p[i] = 0x90;
    VirtualProtect(p, 7, old, &old);
    LOG("init: forced windowed branch @004BE229\n");
}

static void FixCompatLayers(void) {
    HKEY k;
    if (RegOpenKeyExA(HKEY_CURRENT_USER,
            "Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers",
            0, KEY_QUERY_VALUE | KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    char exe[MAX_PATH] = { 0 };
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    char buf[512] = { 0 }; DWORD sz = sizeof(buf), type = 0;
    if (RegQueryValueExA(k, exe, NULL, &type, (BYTE*)buf, &sz) == ERROR_SUCCESS &&
        type == REG_SZ && buf[0]) {
        char out[512] = { 0 };
        BOOL changed = FALSE;
        char* p = buf;
        while (*p) {
            while (*p == ' ') p++;
            if (!*p) break;
            char* e = p; while (*e && *e != ' ') e++;
            size_t n = (size_t)(e - p);
            char tok[64];
            if (n > 0 && n < sizeof(tok)) {
                memcpy(tok, p, n); tok[n] = 0;
                if (_stricmp(tok, "640X480") == 0) changed = TRUE;   // drop
                else {
                    if (out[0]) strcat_s(out, sizeof(out), " ");
                    strcat_s(out, sizeof(out), tok);
                }
            }
            p = e;
        }
        if (changed) {
            if (!out[0] || strcmp(out, "~") == 0) RegDeleteValueA(k, exe);
            else RegSetValueExA(k, exe, 0, REG_SZ, (BYTE*)out,
                                (DWORD)strlen(out) + 1);
            LOG("compat: 640X480 shim removed, left '%s'\n", out);
        }
    }
    RegCloseKey(k);
}

static void ForceWindowedRegistry(void) {
    HKEY k;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\PopCap\\Insaniquarium",
                        0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS)
        return;
    DWORD v = 0;
    RegSetValueExA(k, "ScreenMode", 0, REG_DWORD, (BYTE*)&v, sizeof(v));
    RegCloseKey(k);
    LOG("registry: ScreenMode=0 (start windowed)\n");
}

// ================= loader-specific glue =====================================

static DWORD WINAPI FsWatchThread(LPVOID);
static DWORD WINAPI FsHotThread(LPVOID);

// 5-byte E9 patch with byte verification (same policy as tankmod's SafePatch5):
// never patch a function whose bytes do not match what was reverse-engineered.
static void FsPatch5(DWORD va, const BYTE* expect, void* target, DWORD* resumeAfter) {
    BYTE* p = (BYTE*)va;
    if (memcmp(p, expect, 5) != 0) {
        LOG("fs: PATCH SKIP @%08X: got %02X %02X %02X %02X %02X\n", va,
            p[0], p[1], p[2], p[3], p[4]);
        return;
    }
    DWORD old;
    VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old);
    p[0] = 0xE9;
    *(DWORD*)(p + 1) = (DWORD)target - (va + 5);
    VirtualProtect(p, 5, old, &old);
    if (resumeAfter) *resumeAfter = va + 5;
    LOG("fs: PATCH OK   @%08X -> %08X\n", va, (DWORD)target);
}

// Install everything.  Order mirrors the proven tankmod startup sequence:
// registry/compat fixes and the desktop heal BEFORE any hook is installed, so
// the real (unhooked) APIs are used for the initial state repair.
void FsInstall(void) {
    g_fsBase = (DWORD)GetModuleHandleA(NULL);
    g_fsDelta = (int)g_fsBase - 0x400000;
    LOG("=== fs takeover (loader) start === base=%08X\n", g_fsBase);

    // DPI awareness must happen before any window maths (see tankmod history:
    // a DPI-unaware process sees 1707x1067 instead of 2560x1600 at 150%).
    {
        typedef BOOL (WINAPI* PFN_SPDAC)(void*);
        HMODULE hu = GetModuleHandleA("user32.dll");
        PFN_SPDAC spdac = hu ? (PFN_SPDAC)GetProcAddress(
                                   hu, "SetProcessDpiAwarenessContext") : NULL;
        BOOL dpiOk = FALSE;
        if (spdac) dpiOk = spdac((void*)-4);   // PER_MONITOR_AWARE_V2
        if (!dpiOk) dpiOk = SetProcessDPIAware();
        LOG("fs: dpi aware=%d screen %dx%d\n", dpiOk,
            GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    }

    FsDetectVersion();
    FixCompatLayers();
    ForceWindowedRegistry();

    // A previous crash can leave the desktop at 640x480.  Fix the mode BEFORE
    // the engine creates anything and before the hooks are installed.
    SaveCurrentMode();
    if (g_haveSavedMode) {
        DEVMODEA now; ZeroMemory(&now, sizeof(now)); now.dmSize = sizeof(now);
        if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &now) &&
            (now.dmPelsWidth != g_savedMode.dmPelsWidth ||
             now.dmPelsHeight != g_savedMode.dmPelsHeight)) {
            DEVMODEA dm = g_savedMode;
            dm.dmFields |= DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
            LONG r = ChangeDisplaySettingsA(&dm, 0);
            LOG("fs: start heal desktop %ux%u -> %ux%u (%ld)\n",
                now.dmPelsWidth, now.dmPelsHeight,
                dm.dmPelsWidth, dm.dmPelsHeight, r);
        }
    }

    // ---- exe-internal patches: Chinese build only.  The Steam build honours
    // its "start windowed" registry flag and its fullscreen functions were
    // inlined differently by the 2007 compiler, so there is nothing to patch.
    if (g_fsCN) {
        static const BYTE e_coop[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
        g_cl_resume = ADP(0x5A5B15);
        FsPatch5(ADP(0x5A5B10), e_coop, (void*)CoopLevelHook, NULL);

        static const BYTE e_ssm[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89 };
        g_ssm_resume = ADP(0x5A0247);
        FsPatch5(ADP(0x5A0240), e_ssm, (void*)SwitchScreenModeHook, NULL);

        PatchAppInitWindowed();
        // IAT slots that only exist at Chinese virtual addresses (documented
        // as never firing; kept for the Chinese build only).
        HookGetProcAddress();
        HookCoCreateInstance();
    }

    // ---- version independent: user32/win32u CDS veto, ddraw wrap, IAT clamp
    HookGameDisplayChange();
    HookDDrawExports();
    CloseHandle(CreateThread(NULL, 0, ImplInstallThread, NULL, 0, NULL));
    HookGameWindowResize();

    CreateThread(NULL, 0, FsWatchThread, NULL, 0, NULL);
    CreateThread(NULL, 0, FsHotThread, NULL, 0, NULL);
    LOG("fs: takeover installed\n");
}

// Hidden message window: owns the F11 / Alt+Enter hotkeys and serialises all
// ToggleFullscreen calls onto one thread (ChangeDisplaySettings broadcasts
// WM_DISPLAYCHANGE, which must never run inside the game's wndproc thread).
#define HK_FS_F11  1
#define HK_FS_AE   2
static LRESULT CALLBACK FsCtlProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_FS_TOGGLE) { ToggleFullscreen(); return 0; }
    if (m == WM_HOTKEY) { ToggleFullscreen(); return 0; }
    if (m == WM_CLOSE || m == WM_DESTROY) {
        if (g_modeChanged) RestoreDesktopModeEx(TRUE);
    }
    return DefWindowProc(h, m, w, l);
}

static BOOL CALLBACK FsEnumCb(HWND h, LPARAM lp) {
    DWORD pid; GetWindowThreadProcessId(h, &pid);
    if (pid == (DWORD)lp && IsWindowVisible(h) && GetParent(h) == NULL) {
        char cls[64]; GetClassNameA(h, cls, 64);
        LOG("fs: enum window cls=%s h=%08X\n", cls, (DWORD)h);
        g_fsGame = h; return FALSE;
    }
    return TRUE;
}

// Everything the old tankmod watchdog did for fullscreen, now mod-independent:
// find/track the game window, replay the engine's fullscreen wishes, poll F11
// as the last-resort escape hatch, normalize the window and heal the desktop.
static DWORD WINAPI FsWatchThread(LPVOID) {
    int tick = 0, healTries = 0;
    int prevF11 = 0;
    while (1) {
        Sleep(120);
        tick++;

        // The game destroys/recreates its main window on display changes.
        if (g_fsGame && !IsWindow(g_fsGame)) {
            LOG("fs: game window died -> desktop restore\n");
            g_fsGame = NULL;
            if (g_modeChanged) RestoreDesktopModeEx(TRUE);
        }
        if (!g_fsGame && (tick % 3) == 0)
            EnumWindows(FsEnumCb, (LPARAM)GetCurrentProcessId());

        // The in-game Options dialog's fullscreen request is replayed as the
        // mod's own fullscreen (g_wantFullReq, set by the veto hooks).  Only
        // "go fullscreen" is honoured: the engine asks for windowed on every
        // menu visit, which used to throw the player out of fullscreen.
        if (g_wantFullReq || g_wantWinReq) {
            LONG wantFull = g_wantFullReq;
            g_wantFullReq = 0;
            g_wantWinReq = 0;
            if (wantFull && !g_fsBusy && !g_full) {
                LOG("fs: menu asked for fullscreen\n");
                if (g_fsHkWnd) PostMessage(g_fsHkWnd, WM_FS_TOGGLE, 0, 0);
            }
        }

        // Escape hatch: poll the physical key state, so F11 works even when
        // neither the hotkey nor the window message arrives (DirectInput).
        if (g_fsGame && !g_fsBusy) {
            int now11 = (GetAsyncKeyState(VK_F11) & 0x8000) ? 1 : 0;
            if (now11 && !prevF11) {
                LOG("fs: F11 seen by polling\n");
                if (g_fsHkWnd) PostMessage(g_fsHkWnd, WM_FS_TOGGLE, 0, 0);
            }
            prevF11 = now11;
        }

        // Convert a desktop-sized popup back into a normal 640x480 window.
        if (g_fsGame && !g_full && !g_fsBusy && (tick % 3) == 0)
            NormalizeWindow();

        // Heal a desktop that some other code path left at 640x480.
        if (!g_full && !g_fsBusy && g_fsGame && g_haveSavedMode && healTries < 12) {
            if (!DesktopIsNative()) {
                DEVMODEA cur; ZeroMemory(&cur, sizeof(cur)); cur.dmSize = sizeof(cur);
                EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &cur);
                healTries++;
                LOG("fs: desktop is %ux%u while windowed, restoring (try %d)\n",
                    cur.dmPelsWidth, cur.dmPelsHeight, healTries);
                RestoreDesktopModeEx(TRUE);
            }
        }

        // While the mod fullscreen is up, keep re-asserting the borderless
        // 640x480 window: the engine re-lays-out and re-styles its window on
        // every screen rebuild / DirectDraw re-init and would otherwise poke a
        // captioned window into the fullscreen session.  Same trick the pager
        // strip uses (re-assert twice a second).
        if (g_full && !g_fsBusy && g_fsGame && IsWindow(g_fsGame)) {
            LONG st = GetWindowLongA(g_fsGame, GWL_STYLE);
            RECT r; GetWindowRect(g_fsGame, &r);
            int scrW = GetSystemMetrics(SM_CXSCREEN);
            int scrH = GetSystemMetrics(SM_CYSCREEN);
            if ((st & WS_POPUP) == 0 || r.left != 0 || r.top != 0 ||
                (r.right - r.left) != scrW || (r.bottom - r.top) != scrH) {
                if (FsGamePumpReady(10)) {
                    if ((st & WS_POPUP) == 0) {
                        SetWindowLongA(g_fsGame, GWL_STYLE,
                                       (st & ~(WS_CAPTION | WS_THICKFRAME |
                                               WS_SYSMENU | WS_MINIMIZEBOX |
                                               WS_MAXIMIZEBOX | WS_BORDER |
                                               WS_DLGFRAME)) | WS_POPUP | WS_VISIBLE);
                        SetWindowLongA(g_fsGame, GWL_EXSTYLE,
                                       GetWindowLongA(g_fsGame, GWL_EXSTYLE) &
                                       ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE |
                                         WS_EX_DLGMODALFRAME));
                    }
                    SetWindowPos(g_fsGame, HWND_TOP, 0, 0, scrW, scrH,
                                 SWP_FRAMECHANGED | SWP_SHOWWINDOW |
                                 SWP_ASYNCWINDOWPOS);
                }
            }
        }

        // First launch on this install: fullscreen by itself, once (Chinese
        // build only -- the English build must stay windowed for its overlays).
        if (!g_full && !g_fsBusy && g_fsGame) AutoFullscreenOnce();
    }
    return 0;
}

static DWORD WINAPI FsHotThread(LPVOID) {
    WNDCLASSA wc; ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = FsCtlProc;
    wc.hInstance = (HINSTANCE)GetModuleHandleA(NULL);
    wc.lpszClassName = "IQModFsCtl";
    RegisterClassA(&wc);
    g_fsHkWnd = CreateWindowExA(WS_EX_TOOLWINDOW, "IQModFsCtl", "", WS_POPUP,
                                0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (!g_fsHkWnd) { LOG("fs: ctl window failed\n"); return 0; }
    BOOL hk1 = RegisterHotKey(g_fsHkWnd, HK_FS_F11, 0, VK_F11);
    BOOL hk2 = RegisterHotKey(g_fsHkWnd, HK_FS_AE, MOD_ALT, VK_RETURN);
    LOG("fs: hotkeys F11=%d Alt+Enter=%d\n", hk1, hk2);
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return 0;
}

// ----------------------------- exported API --------------------------------
// Mods call these through GetModuleHandleA("wsock32.dll") + GetProcAddress.
// Exported the same way as the wsock32 forwarders (linker /export pragmas in
// fwd_stubs.inc) so the plain, undecorated names land in the export table.

extern "C" int __stdcall IQModGetFullscreen(void) {
    return g_full;
}
#pragma comment(linker, "/export:IQModGetFullscreen=_IQModGetFullscreen@0")

extern "C" void __stdcall IQModToggleFullscreen(void) {
    if (g_fsHkWnd) PostMessage(g_fsHkWnd, WM_FS_TOGGLE, 0, 0);
    else ToggleFullscreen();              // ctl window missing: do it inline
}
#pragma comment(linker, "/export:IQModToggleFullscreen=_IQModToggleFullscreen@0")

// Geometry clamp for a windowed game window.  Returns TRUE and fills the out
// parameters when the requested size exceeds the 640x480 artwork while the
// mod is windowed; returns FALSE when the request must pass untouched
// (fullscreen session, transition in progress, or a small window).
extern "C" BOOL __stdcall IQModClampWindow(
        HWND h, int cx, int cy, BOOL popupStyle,
        int* px, int* py, int* pcx, int* pcy) {
    if (g_full || g_fsBusy || g_clampDepth) return FALSE;
    if (!h || h != g_fsGame) return FALSE;
    if (!popupStyle && cx <= 700 && cy <= 580) return FALSE;
    ClampGeometry(h, px, py, pcx, pcy);
    return TRUE;
}
#pragma comment(linker, "/export:IQModClampWindow=_IQModClampWindow@32")
