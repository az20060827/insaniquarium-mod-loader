// wsock32.dll proxy  --  generic MOD LOADER, auto-runs when the game starts.
//
// Windows resolves imports against the exe's own folder before System32 and
// wsock32 is NOT in the KnownDLLs list, so dropping this file next to
// 怪怪水族箱.exe makes it load automatically, with no launcher and no manual
// injection.
//
// Every wsock32 export is forwarded to the same-named function in ws2_32 /
// mswsock through a naked jmp stub (generated in fwd_stubs.inc), so the game's
// Winsock imports behave exactly like the system DLL.
//
// MOD LAYOUT (this loader is generic -- it knows nothing about any one mod):
//   <game>\mods\<ModFolder>\mod.dll      <- one folder per mod, entry = mod.dll
//   <game>\mods\<ModFolder>\...          <- that mod's own data files
// Every subfolder of mods\ that contains a mod.dll is loaded.  To add a mod,
// just drop its folder in.  Legacy layouts (mods\tankmod.dll and a root
// tankmod.dll) are still recognised for older installs.
//
// Uninstall: delete wsock32.dll (and the mods\ folder) from the game folder.
#include <windows.h>
#include <string.h>
#include <stdio.h>
#include <shellapi.h>

#include "fwd_stubs.inc"

// ------------------------------------------------------------------
// In-game MOD list: a small topmost overlay window ("MOD x2" badge,
// click to expand, entries open the mod's GitHub release page).
// It does NOT subclass the game window and does NOT hook anything --
// tankmod subclasses the game window too, and two subclassers fighting
// corrupt the wndproc (USER32 c0000005 crash).
// ------------------------------------------------------------------
// fs_takeover.cpp writes through the same log; the definition below is
// deliberately non-static so both translation units share it.
void WriteNote(const char* msg);
void FsInstall(void);                   // fullscreen takeover (fs_takeover.cpp)
static void DetInit(void);
static BOOL DetGameplay(DWORD* dbg);
struct ModEntry { wchar_t name_en[96]; wchar_t name_cn[96]; wchar_t url[300]; };
static int g_en = -1;          // 1 = English game, 0 = Chinese, -1 = unknown
static ModEntry g_mods[16];
static int      g_nmods = 0;

// mod.txt 可能是 GBK 也可能是 UTF-8: 先按严格 UTF-8 试解码,
// 失败或纯 ASCII 再按 GBK (GBK 串几乎不可能同时是合法 UTF-8)
static void SmartToWide(const char* in, wchar_t* out, int outn) {
    if (!in || !*in) { out[0] = 0; return; }
    int n8 = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, in, -1, NULL, 0);
    if (n8 > 0) {
        MultiByteToWideChar(CP_UTF8, 0, in, -1, out, outn);
        out[outn - 1] = 0;
        // 全 ASCII 时两种编码等价, 走哪条都一样
        return;
    }
    MultiByteToWideChar(936, 0, in, -1, out, outn);
    out[outn - 1] = 0;
}

// modpath points at ...\mods\<Folder>\mod.dll -- read the sibling mod.txt
// and pick up "名称:" and any "http..." line for the GitHub link.
static void RecordMod(const char* modpath, const char* foldername) {
    if (g_nmods >= 16) return;
    char txt[MAX_PATH];
    strcpy_s(txt, MAX_PATH, modpath);
    char* s = strrchr(txt, '\\');
    if (s) strcpy_s(s + 1, MAX_PATH - (s + 1 - txt), "mod.txt");

    char name_en[96] = {0}, name_cn[96] = {0}, url[300] = {0};
    FILE* f = fopen(txt, "rb");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof(line), f)) {
            // " MOD: English (Chinese)" line wins; else a 名称 line
            if (!name_en[0] && strstr(line, "MOD:")) {
                char* c = strstr(line, "MOD:") + 4;
                while (*c == ' ') c++;
                char* p = strchr(c, '(');
                char* q = strrchr(line, ')');
                if (p && q && q > p) {
                    size_t n = p - c;                            // English part
                    while (n && c[n-1] == ' ') n--;
                    if (n >= sizeof(name_en)) n = sizeof(name_en)-1;
                    memcpy(name_en, c, n); name_en[n] = 0;
                    p++;
                    n = q - p;                                   // Chinese part
                    if (n >= sizeof(name_cn)) n = sizeof(name_cn)-1;
                    memcpy(name_cn, p, n); name_cn[n] = 0;
                } else {
                    char* e = c + strlen(c);
                    while (e > c && (e[-1]=='\r'||e[-1]=='\n'||e[-1]==' ')) *--e = 0;
                    if (*c) { strncpy(name_en, c, sizeof(name_en)-1); name_en[sizeof(name_en)-1]=0; }
                }
            }
            if (!name_cn[0] && strstr(line, "\xC3\xFB\xB3\xC6")) {   // 名称 (GBK)
                char* c = strchr(line, ':');
                if (c) { while (*++c == ' ') ; char* e = c + strlen(c);
                          while (e > c && (e[-1]=='\r'||e[-1]=='\n'||e[-1]==' ')) *--e = 0;
                          if (*c) { strncpy(name_cn, c, sizeof(name_cn)-1); name_cn[sizeof(name_cn)-1]=0; } }
            }
            if (!url[0]) {                                        // first http link
                char* h = strstr(line, "http://");
                if (!h) h = strstr(line, "https://");
                if (h) { char* e = h; while (*e && *e!=' ' && *e!='\r' && *e!='\n') e++;
                         size_t n = e - h; if (n >= sizeof(url)) n = sizeof(url)-1;
                         memcpy(url, h, n); url[n] = 0; }
            }
        }
        fclose(f);
    }
    ModEntry& e = g_mods[g_nmods];
    if (name_en[0]) SmartToWide(name_en, e.name_en, 96);
    else            SmartToWide(foldername, e.name_en, 96);
    if (name_cn[0]) SmartToWide(name_cn, e.name_cn, 96);
    else            lstrcpyW(e.name_cn, e.name_en);          // fallback: same
    SmartToWide(url, e.url, 300);
    g_nmods++;
}

// ---- independent overlay window -----------------------------------
// A small topmost popup window floats over the game window's corner.
// It never subclasses the game window (tankmod subclasses it too, and
// two subclassers fighting corrupt the wndproc -> USER32 c0000005) and
// never touches the game's input.  Clicks land on this window only.
static HWND g_hGame = NULL;
static HWND g_hOv   = NULL;
static BOOL g_open  = FALSE;
static HFONT  g_fontBadge = NULL, g_fontItem = NULL;
static HBRUSH g_hbrDark = NULL, g_hbrBar = NULL, g_hbrEdge = NULL;
static RECT   g_rcBadge = {0,0,70,24};    // window-local coords
static RECT   g_rcPanel = {0,0,300,100};
static int    g_ovW = 70, g_ovH = 24;
static const int OVERLAY_ROW = 26;
static const int PANEL_W     = 300;
static wchar_t g_loaderUrl[] =
    L"https://github.com/az20060827/insaniquarium-mod-loader/releases";

static void OvEnsureGDI(void) {
    if (g_fontBadge) return;
    g_fontBadge = CreateFontW(-15, 0,0,0, FW_SEMIBOLD, 0,0,0, DEFAULT_CHARSET,
                              0,0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei");
    g_fontItem  = CreateFontW(-16, 0,0,0, FW_NORMAL, 0,0,0, DEFAULT_CHARSET,
                              0,0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei");
    g_hbrDark = CreateSolidBrush(RGB(28, 30, 34));
    g_hbrBar  = CreateSolidBrush(RGB(52, 58, 66));
    g_hbrEdge = CreateSolidBrush(RGB(120, 130, 140));
}

// badge rect (window-local).  Expanded layout: panel grows UPWARD from
// the badge so the badge never moves on screen.
static void OvComputeBadge(int* bw, int* bh) {
    wchar_t txt[48];
    wsprintfW(txt, L"MOD x%d", g_nmods);
    OvEnsureGDI();
    HDC hdc = GetDC(g_hOv);
    HFONT of = (HFONT)SelectObject(hdc, g_fontBadge);
    SIZE sz; GetTextExtentPoint32W(hdc, txt, lstrlenW(txt), &sz);
    SelectObject(hdc, of);
    ReleaseDC(g_hOv, hdc);
    *bw = sz.cx + 18;
    *bh = sz.cy + 10;
}

// move/resize the overlay to the game window's bottom-left? no: top-left
// corner offset (8, 6).  When expanded the panel sits above the badge.
static void OvResize(void) {
    if (!g_hOv || !IsWindow(g_hOv)) return;
    int bw, bh;
    OvComputeBadge(&bw, &bh);
    int x = 8, y = 6;
    if (g_hGame && IsWindow(g_hGame)) {
        POINT pt = { 8, 6 };
        ClientToScreen(g_hGame, &pt);
        x = pt.x; y = pt.y;
    }
    if (!g_open) {
        g_rcBadge = { 0, 0, bw, bh };
        g_ovW = bw; g_ovH = bh;
    } else {
        int ph = 6 + (g_nmods + 1) * OVERLAY_ROW + 6;
        g_rcPanel = { 0, 0, (bw > PANEL_W ? bw : PANEL_W), ph };
        g_rcBadge = { 0, ph + 4, bw, ph + 4 + bh };
        g_ovW = g_rcPanel.right;
        g_ovH = ph + 4 + bh;
        y -= ph;                              // grow upward
        if (y < 0) y = 0;
    }
    // Owned by the game window (same trick as the pager strip): Windows
    // clips an owned popup together with its owner and keeps it just above
    // it in z-order, so it can never sit on top of other applications.
    SetWindowPos(g_hOv, NULL, x, y, g_ovW, g_ovH,
                 SWP_NOACTIVATE | SWP_NOZORDER);
    InvalidateRect(g_hOv, NULL, FALSE);
}

static void OvPaint(HDC hdc) {
    OvEnsureGDI();
    SetBkMode(hdc, TRANSPARENT);
    RECT rcAll = { 0, 0, g_ovW, g_ovH };
    FillRect(hdc, &rcAll, g_hbrDark);
    FrameRect(hdc, &rcAll, g_hbrEdge);
    wchar_t txt[48];
    wsprintfW(txt, L"MOD x%d", g_nmods);
    // badge strip (in expanded mode it is the header at the bottom)
    RECT rb = g_rcBadge;
    FillRect(hdc, &rb, g_open ? g_hbrBar : g_hbrDark);
    FrameRect(hdc, &rb, g_hbrEdge);
    HFONT of = (HFONT)SelectObject(hdc, g_fontBadge);
    SetTextColor(hdc, g_open ? RGB(255,255,255) : RGB(178,188,198));
    TextOutW(hdc, rb.left + 9, rb.top + 5, txt, lstrlenW(txt));
    SelectObject(hdc, of);

    if (g_open) {
        SelectObject(hdc, g_fontItem);
        SetTextColor(hdc, RGB(120, 200, 255));
        const wchar_t* loaderItem = g_en
            ? L"MOD Loader (release page)"
            : L"MOD \u52a0\u8f7d\u5668 (\u53d1\u5e03\u9875)";
        TextOutW(hdc, 10, 6 + 0 * OVERLAY_ROW + 3,
                 loaderItem, lstrlenW(loaderItem));
        for (int i = 0; i < g_nmods; i++) {
            SetTextColor(hdc, RGB(230, 230, 230));
            const wchar_t* nm = g_en ? g_mods[i].name_en : g_mods[i].name_cn;
            TextOutW(hdc, 10, 6 + (i + 1) * OVERLAY_ROW + 3,
                     nm, lstrlenW(nm));
        }
    }
}

static void OvClick(int x, int y) {
    if (!g_open) {
        g_open = TRUE;
        OvResize();
        return;
    }
    if (PtInRect(&g_rcBadge, POINT{x, y})) {   // header toggles closed
        g_open = FALSE;
        OvResize();
        return;
    }
    if (x < g_rcPanel.right && y >= 0 && y < g_rcPanel.bottom) {
        int row = (y - 6) / OVERLAY_ROW;
        if (row >= 0 && row <= g_nmods) {
            const wchar_t* url = (row == 0) ? g_loaderUrl : g_mods[row - 1].url;
            if (url[0])
                ShellExecuteW(g_hOv, L"open", url, NULL, NULL, SW_SHOWNORMAL);
            g_open = FALSE;
            OvResize();
        }
    }
}

static LRESULT CALLBACK OvWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        if (hdc) OvPaint(hdc);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_LBUTTONDOWN) {
        OvClick((short)LOWORD(l), (short)HIWORD(l));
        return 0;
    }
    if (m == WM_TIMER) {                        // keep glued to the game
        static BOOL s_shown = FALSE;
        BOOL ok = g_hGame && IsWindow(g_hGame) && !IsIconic(g_hGame)
                  && IsWindowVisible(g_hGame);
        DWORD dbg[3] = {0, 0, 0};
        BOOL gameplay = ok && DetGameplay(dbg);
        if (ok && !gameplay) {
            OvResize();
            ShowWindow(g_hOv, SW_SHOWNA);
            if (!s_shown) {
                WriteNote("[overlay] show (menu)\n");
                s_shown = TRUE;
            }
        } else {
            ShowWindow(g_hOv, SW_HIDE);
            if (s_shown || (ok && gameplay)) {
                char note[160];
                strcpy_s(note, sizeof(note),
                         "[overlay] hide (gameplay) mb=");
                char tmp[16];
                _ultoa_s(dbg[0], tmp, 16, 16); strcat_s(note, sizeof(note), tmp);
                strcat_s(note, sizeof(note), " sim=");
                _ultoa_s(dbg[1], tmp, 16, 16); strcat_s(note, sizeof(note), tmp);
                strcat_s(note, sizeof(note), " tank=");
                _ultoa_s(dbg[2], tmp, 16, 16); strcat_s(note, sizeof(note), tmp);
                strcat_s(note, sizeof(note), "\n");
                WriteNote(note);
                s_shown = FALSE;
            }
        }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

struct FindCtx { DWORD pid; HWND h; };
// fires for every window move/size in this process; keep the badge glued
// to the game window while it is being dragged
static void CALLBACK OvWinEvent(HWINEVENTHOOK, DWORD, HWND hwnd,
                                LONG idObject, LONG, DWORD, DWORD) {
    if (hwnd == g_hGame && idObject == OBJID_WINDOW && g_hOv && IsWindow(g_hOv))
        OvResize();
}
static BOOL CALLBACK OverlayEnumProc(HWND h, LPARAM lp) {
    FindCtx* c = (FindCtx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || !IsWindowVisible(h) || IsIconic(h)) return TRUE;
    if (GetWindow(h, GW_OWNER)) return TRUE;
    wchar_t t[64];
    if (!GetWindowTextW(h, t, 64) || !t[0]) return TRUE;
    c->h = h;
    return FALSE;                               // found
}

static DWORD WINAPI OverlayThread(LPVOID) {
    // wait for the game window (game may still be booting)
    for (int i = 0; i < 150; i++) {
        FindCtx c; c.pid = GetCurrentProcessId(); c.h = NULL;
        EnumWindows(OverlayEnumProc, (LPARAM)&c);
        if (c.h) { g_hGame = c.h; break; }
        Sleep(200);
    }
    if (!g_hGame) { WriteNote("[overlay] game window not found\n"); return 0; }

    // language: CJK chars in the game window title = Chinese build
    wchar_t title[96];
    g_en = 1;
    if (GetWindowTextW(g_hGame, title, 96)) {
        for (wchar_t* c = title; *c; c++)
            if (*c >= 0x80) { g_en = 0; break; }
    }
    WriteNote(g_en ? "[overlay] lang=en\n" : "[overlay] lang=cn\n");
    DetInit();

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc   = OvWndProc;
    wc.hInstance     = (HINSTANCE)GetModuleHandleA(NULL);
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = L"IQModLoaderOverlay";
    RegisterClassW(&wc);
    // Owned by the game window: follows the game's z-order instead of
    // fighting for global topmost (same design as the pager strip window).
    g_hOv = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            wc.lpszClassName, L"",
                            WS_POPUP, 8, 6, 70, 24, g_hGame, NULL, wc.hInstance, NULL);
    if (!g_hOv) { WriteNote("[overlay] create window failed\n"); return 0; }
    SetLayeredWindowAttributes(g_hOv, 0, 235, LWA_ALPHA);
    OvResize();
    ShowWindow(g_hOv, SW_SHOWNA);
    SetTimer(g_hOv, 1, 100, NULL);
    // Glue during window drag: the pager strip repositions synchronously in
    // the game's wndproc (WM_MOVE); the loader must not subclass that window,
    // so use a non-invasive in-process WinEvent hook instead -- every
    // location change of the game window repositions the badge immediately.
    SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
                    NULL, OvWinEvent, GetCurrentProcessId(), 0,
                    WINEVENT_OUTOFCONTEXT);
    char note[128];
    strcpy_s(note, sizeof(note), "[overlay] badge window on, mods=");
    _itoa_s(g_nmods, note + strlen(note), 16, 10);
    strcat_s(note, sizeof(note), "\n");
    WriteNote(note);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
// ---- gameplay detection: hide the badge while a tank is running ----
// From the decompiled WinFish source: WinFishApp::mBoard (adventure
// aquarium) is NULL on every menu and set during adventure gameplay;
// mSimFishScreen / mTankScreen are the virtual-tank screens.  Hide the
// badge exactly when any of them is non-NULL.  Layout: EN mBoard=+0x730,
// CN = EN layout + 0x100.  gSexyAppBase: CN static 0x71A65C; EN FIXED slot
// 0x5E8F28 -- verified live 2026-11-21: main() does
// `mov [0x5E8F28],eax` right after `call WinFishApp::WinFishApp`
// (new(0x8C0) -> ctor -> Init -> Start).  The old .data structural scan
// kept landing on heap-pointer-table entries (mb=3040506 garbage) and was
// the cause of the badge showing/hiding at random ("乱跑").
static DWORD g_imgBase = 0, g_imgSize = 0;
static DWORD g_detSlot = 0;          // address of the gSexyAppBase slot
static DWORD g_oboard = 0;
static BOOL  g_detOn = FALSE;
static BOOL  g_lastHide = FALSE;

static BOOL SRead32(DWORD a, DWORD* o) {
    __try { *o = *(volatile DWORD*)a; return TRUE; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return FALSE; }
}
static BOOL InImg(DWORD p) {
    return p >= g_imgBase + 0x1000 && p < g_imgBase + g_imgSize;
}
static BOOL HeapPtr(DWORD p) {
    return p >= 0x10000 && p < 0x7FFF0000 && !InImg(p);
}

// EN app validation: vtable in image, 640x480 window (mWidth/mHeight at
// +0xC0/+0xC4, copied into every screen's ctor), live WidgetManager at
// +0x320 with an in-image vtable.
static BOOL AppLooksValidEN(DWORD p) {
    if (!HeapPtr(p)) return FALSE;
    DWORD vt, w, hh, wm, wmv;
    if (!SRead32(p, &vt) || !InImg(vt)) return FALSE;
    if (!SRead32(p + 0xC0, &w) || !SRead32(p + 0xC4, &hh)) return FALSE;
    if (w != 640 || hh != 480) return FALSE;
    if (!SRead32(p + 0x320, &wm) || !HeapPtr(wm)) return FALSE;
    if (!SRead32(wm, &wmv) || !InImg(wmv)) return FALSE;
    return TRUE;
}

// a candidate gSexyAppBase looks right when, right now, the game sits at
// the main menu: mBoard == 0 and mTitleScreen is a live heap object.
// This is the "main menu only" state nothing else in the game produces.
static BOOL AppLooksValid(DWORD p) {
    if (!HeapPtr(p)) return FALSE;
    DWORD vt, mb, ts;
    if (!SRead32(p, &vt) || !InImg(vt)) return FALSE;          // vtable in image
    if (!SRead32(p + 0x730, &mb) || mb != 0) return FALSE;     // mBoard empty
    if (!SRead32(p + 0x734, &ts) || !HeapPtr(ts)) return FALSE; // mTitleScreen set
    return TRUE;
}

static void DetInit(void) {
    DWORD base = (DWORD)GetModuleHandleA(NULL);
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (IsBadReadPtr(dos, sizeof(*dos)) || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (IsBadReadPtr(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE) return;
    g_imgBase = base;
    g_imgSize = nt->OptionalHeader.SizeOfImage;
    if (!g_imgSize || g_imgSize > 0x2000000) return;

    // 1) CN: known static slot.  NOTE: the old code-byte signature check
    //    does NOT work here -- tankmod hooks the very same address before
    //    we run, so the bytes are already patched.  Validate by state.
    DWORD slot = base + (0x71A65C - 0x400000);
    DWORD p1 = 0, p2 = 0;
    for (int i = 0; i < 24; i++) {                 // ~4s while the menu is up
        if (SRead32(slot, &p1) && AppLooksValid(p1)) {
            Sleep(150);
            SRead32(slot, &p2);
            if (p2 == p1 && AppLooksValid(p2)) {   // stable across two reads
                g_detSlot = slot;
                g_oboard  = 0x830;                 // CN layout = EN + 0x100
                WriteNote("[overlay] det: CN app slot validated at menu\n");
                g_detOn = TRUE;
                return;
            }
        }
        Sleep(150);
    }

    // 2) EN / unknown layout: the verified fixed global slot.  Validated by
    //    live state (vtable/640x480/WM) instead of the old bogus .data scan.
    {
        DWORD eslot = base + (0x5E8F28 - 0x400000);
        for (int t = 0; t < 3; t++) {
            DWORD p1 = 0, p2 = 0;
            if (SRead32(eslot, &p1) && AppLooksValidEN(p1)) {
                Sleep(150);
                SRead32(eslot, &p2);
                if (p2 == p1 && AppLooksValidEN(p2)) {   // stable across two reads
                    g_detSlot = eslot;
                    g_oboard = 0x730;
                    WriteNote("[overlay] det: EN app slot 5E8F28 validated\n");
                    g_detOn = TRUE;
                    return;
                }
            }
            Sleep(400);
        }
    }
    WriteNote("[overlay] det: no app slot found, badge always visible\n");
    g_detOn = FALSE;
}

// returns TRUE when a gameplay screen is active (badge should hide)
static BOOL DetGameplay(DWORD* dbg) {
    if (!g_detOn) return FALSE;
    DWORD app = 0;
    if (!SRead32(g_detSlot, &app) || !HeapPtr(app)) return FALSE;
    DWORD mb = 0, sim = 0, tank = 0;
    SRead32(app + g_oboard, &mb);
    // mSimFishScreen / mTankScreen, measured per build from the live exes
    // (SwitchToSimFishScreen: CN `mov [esi+0x948],eax`, EN `...+0x828`):
    //   CN mBoard 0x830 -> sim +0x118, tank +0x11C
    //   EN mBoard 0x730 -> sim +0x0F8, tank +0x0FC
    if (g_oboard == 0x830) {
        SRead32(app + 0x948, &sim);
        SRead32(app + 0x94C, &tank);
    } else {
        SRead32(app + 0x828, &sim);
        SRead32(app + 0x82C, &tank);
    }
    dbg[0] = mb; dbg[1] = sim; dbg[2] = tank;
    return (mb != 0) || (sim != 0) || (tank != 0);
}

// ------------------------------------------------------------------ overlay end

// One log path per launch, fixed at startup: logs\loader_YYYYMMDD_HHMMSS.txt
static char g_notePath[MAX_PATH] = { 0 };
static void InitNotePath() {
    if (g_notePath[0]) return;
    GetModuleFileNameA(NULL, g_notePath, MAX_PATH);
    char* s = strrchr(g_notePath, '\\'); if (s) *(s + 1) = 0;
    strcat_s(g_notePath, MAX_PATH, "logs");
    CreateDirectoryA(g_notePath, NULL);
    SYSTEMTIME t; GetLocalTime(&t);
    char stamp[64];
    sprintf_s(stamp, sizeof(stamp), "\\loader_%04d%02d%02d_%02d%02d%02d.txt",
              t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    strcat_s(g_notePath, MAX_PATH, stamp);
}
void WriteNote(const char* msg) {
    InitNotePath();
    HANDLE f = CreateFileA(g_notePath, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        SetFilePointer(f, 0, NULL, FILE_END);
        DWORD w; WriteFile(f, msg, (DWORD)strlen(msg), &w, NULL); CloseHandle(f);
    }
}

// Load one mod entry point if present; returns TRUE if LoadLibrary succeeded.
static BOOL TryLoadMod(const char* fullpath, const char* label) {
    if (GetFileAttributesA(fullpath) == INVALID_FILE_ATTRIBUTES) return FALSE;
    HMODULE m = LoadLibraryA(fullpath);
    if (m) {
        char note[512];
        strcpy_s(note, sizeof(note), "[proxy] loaded ");
        strcat_s(note, sizeof(note), label);
        strcat_s(note, sizeof(note), "\n");
        WriteNote(note);
        return TRUE;
    }
    return FALSE;
}

static DWORD WINAPI LoadMod(LPVOID self) {
    Sleep(150);                              // let the loader finish with us
    char dir[MAX_PATH];
    GetModuleFileNameA((HMODULE)self, dir, MAX_PATH);   // this DLL sits next to the exe
    char* s = strrchr(dir, '\\');
    if (!s) return 0;
    *(s + 1) = 0;                            // dir = game folder, trailing '\'

    char modsDir[MAX_PATH];
    strcpy_s(modsDir, MAX_PATH, dir); strcat_s(modsDir, MAX_PATH, "mods");

    for (int i = 0; i < 30; i++) {
        BOOL any = FALSE;

        // GENERIC: every immediate subfolder of mods\ that has a mod.dll.
        char pattern[MAX_PATH];
        strcpy_s(pattern, MAX_PATH, modsDir); strcat_s(pattern, MAX_PATH, "\\*");
        WIN32_FIND_DATAA fd;
        HANDLE hFind = FindFirstFileA(pattern, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (fd.cFileName[0] == '.') continue;      // skip . and ..
                char modpath[MAX_PATH], note[512];
                strcpy_s(modpath, MAX_PATH, modsDir);
                strcat_s(modpath, MAX_PATH, "\\");
                strcat_s(modpath, MAX_PATH, fd.cFileName);
                strcat_s(modpath, MAX_PATH, "\\mod.dll");
                strcpy_s(note, sizeof(note), "mod [");
                strcat_s(note, sizeof(note), fd.cFileName);
                strcat_s(note, sizeof(note), "]");
                if (TryLoadMod(modpath, note)) { RecordMod(modpath, fd.cFileName); any = TRUE; }
            } while (FindNextFileA(hFind, &fd));
            FindClose(hFind);
        }

        // Legacy layouts, kept so older installs keep working.
        char legacyMods[MAX_PATH], legacyRoot[MAX_PATH];
        strcpy_s(legacyMods, MAX_PATH, dir); strcat_s(legacyMods, MAX_PATH, "mods\\tankmod.dll");
        strcpy_s(legacyRoot, MAX_PATH, dir); strcat_s(legacyRoot, MAX_PATH, "tankmod.dll");
        if (TryLoadMod(legacyMods, "mods\\tankmod.dll (legacy)"))
            { RecordMod(legacyMods, "tankmod"); any = TRUE; }
        if (TryLoadMod(legacyRoot, "root tankmod.dll (legacy)"))
            { RecordMod(legacyRoot, "tankmod"); any = TRUE; }

        if (any) break;                      // at least one mod is running
        Sleep(200);
    }
    WriteNote("[proxy] mod scan done\n");
    CreateThread(NULL, 0, OverlayThread, NULL, 0, NULL);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        InitProxyPtrs();                     // ws2_32 / mswsock forwards
        // Fullscreen takeover runs FIRST -- before any mod and before the
        // game initialises DirectDraw -- so the windowed forcing and the
        // mode-change vetoes are in place no matter which mods exist.
        FsInstall();
        CreateThread(NULL, 0, LoadMod, (LPVOID)h, 0, NULL);
    }
    return TRUE;
}
