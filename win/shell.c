// The desktop window for BloodyDesktop, drawn with GDI to keep memory low.
// Declared in win32.blood. Blood decides where icons go; this file paints them.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <wchar.h>
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <wincodec.h>

enum { EV_QUIT, EV_OPEN, EV_DROP, EV_BUTTON, EV_LAYOUT };
enum { IDLE_TIMER = 1, CLOCK_TIMER = 2, BAR_H = 40, BUTTONS = 4, MAX_EVENTS = 16 };

static const wchar_t *BUTTON_TEXT[BUTTONS] = { L"Explorador", L"Tareas", L"Actualizar", L"Salir" };

struct icon { wchar_t *label; HBITMAP image; int x, y; };
struct event { uint32_t kind; int32_t a, b; };

static HWND window;
static HFONT font;
static UINT dpi = 96;
static struct icon *icons;
static int icon_count, icon_room;
static int cell_w = 92, cell_h = 96, icon_px = 48;
static HBITMAP wallpaper;            // cached only while the desktop is being repainted
static bool wallpaper_missing;
static int selected = -1, dragged = -1;
static bool dragging;
static POINT press, drag_offset;
static struct event queue[MAX_EVENTS];
static int queued;

static int scaled(int v) { return MulDiv(v, (int)dpi, 96); }

static void push(uint32_t kind, int32_t a, int32_t b) {
    if (queued < MAX_EVENTS) queue[queued++] = (struct event){ kind, a, b };
}

// UTF-8 bytes (not NUL-terminated) to a NUL-terminated wide string.
static bool to_wide(const uint8_t *text, size_t len, wchar_t *out, int cap) {
    if (len == 0 || len >= (size_t)cap) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, out, cap - 1);
    if (n <= 0) return false;
    out[n] = L'\0';
    return true;
}

// ---- wallpaper -------------------------------------------------------------

// Decodes the wallpaper, scaled to cover w x h and cropped to the centre.
static HBITMAP load_wallpaper(int w, int h) {
    wchar_t path[MAX_PATH] = { 0 };
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, path, 0) || path[0] == L'\0')
        return NULL;

    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *converter = NULL;
    HBITMAP bitmap = NULL;
    void *pixels = NULL;
    UINT sw = 0, sh = 0;

    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory))) goto done;
    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(
            factory, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) goto done;
    if (FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame))) goto done;
    if (FAILED(IWICBitmapFrameDecode_GetSize(frame, &sw, &sh)) || sw == 0 || sh == 0) goto done;

    double scale = (double)w / sw;
    if ((double)h / sh > scale) scale = (double)h / sh;
    UINT tw = (UINT)(sw * scale + 0.5), th = (UINT)(sh * scale + 0.5);
    if (tw < (UINT)w) tw = (UINT)w;
    if (th < (UINT)h) th = (UINT)h;

    if (FAILED(IWICImagingFactory_CreateBitmapScaler(factory, &scaler))) goto done;
    if (FAILED(IWICBitmapScaler_Initialize(scaler, (IWICBitmapSource *)frame, tw, th,
                                           WICBitmapInterpolationModeFant))) goto done;
    if (FAILED(IWICImagingFactory_CreateFormatConverter(factory, &converter))) goto done;
    if (FAILED(IWICFormatConverter_Initialize(
            converter, (IWICBitmapSource *)scaler, &GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) goto done;

    BITMAPINFO info = { .bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    bitmap = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
    if (bitmap != NULL) {
        WICRect crop = { (INT)(tw - w) / 2, (INT)(th - h) / 2, w, h };
        if (FAILED(IWICFormatConverter_CopyPixels(converter, &crop, (UINT)w * 4,
                                                  (UINT)w * h * 4, pixels))) {
            DeleteObject(bitmap);
            bitmap = NULL;
        }
    }

done:
    if (converter) IWICFormatConverter_Release(converter);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (factory) IWICImagingFactory_Release(factory);
    return bitmap;
}

static void drop_wallpaper(void) {
    if (wallpaper) DeleteObject(wallpaper);
    wallpaper = NULL;
    wallpaper_missing = false;
}

// ---- painting --------------------------------------------------------------

static void blend(HDC dc, int x, int y, int w, int h, HBITMAP image) {
    HDC source = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(source, image);
    BLENDFUNCTION f = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    AlphaBlend(dc, x, y, w, h, source, 0, 0, w, h, f);
    SelectObject(source, old);
    DeleteDC(source);
}

static RECT icon_rect(int i) {
    RECT r = { icons[i].x, icons[i].y, icons[i].x + cell_w, icons[i].y + cell_h };
    return r;
}

static void paint_icon(HDC dc, int i) {
    RECT cell = icon_rect(i);
    if (i == selected) {
        HBRUSH frame = CreateSolidBrush(RGB(120, 180, 255));
        FrameRect(dc, &cell, frame);
        DeleteObject(frame);
    }
    if (icons[i].image)
        blend(dc, cell.left + (cell_w - icon_px) / 2, cell.top + scaled(6), icon_px, icon_px,
              icons[i].image);
    RECT text = { cell.left + 2, cell.top + scaled(10) + icon_px, cell.right - 2, cell.bottom };
    UINT flags = DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL | DT_END_ELLIPSIS | DT_NOPREFIX;
    RECT shadow = text;
    OffsetRect(&shadow, 1, 1);
    SetTextColor(dc, RGB(0, 0, 0));
    DrawTextW(dc, icons[i].label, -1, &shadow, flags);
    SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, icons[i].label, -1, &text, flags);
}

static RECT button_rect(int i, const RECT *client) {
    RECT r = { scaled(8 + i * 104), client->bottom - scaled(BAR_H - 6),
               scaled(104 + i * 104), client->bottom - scaled(6) };
    return r;
}

static void paint_bar(HDC dc, const RECT *client) {
    RECT bar = { 0, client->bottom - scaled(BAR_H), client->right, client->bottom };
    HBRUSH back = CreateSolidBrush(RGB(28, 28, 32));
    HBRUSH button = CreateSolidBrush(RGB(55, 55, 62));
    FillRect(dc, &bar, back);
    SetTextColor(dc, RGB(255, 255, 255));
    for (int i = 0; i < BUTTONS; i++) {
        RECT r = button_rect(i, client);
        FillRect(dc, &r, button);
        DrawTextW(dc, BUTTON_TEXT[i], -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    wchar_t clock[32] = L"";
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, NULL, NULL, clock, 32);
    RECT r = { client->right - scaled(120), bar.top, client->right - scaled(12), bar.bottom };
    DrawTextW(dc, clock, -1, &r, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(button);
    DeleteObject(back);
}

// Paints only the invalid rectangle, through a temporary buffer of that size.
static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(hwnd, &ps);
    RECT client, dirty = ps.rcPaint, hit;
    GetClientRect(hwnd, &client);
    int w = dirty.right - dirty.left, h = dirty.bottom - dirty.top;
    if (w > 0 && h > 0) {
        HDC dc = CreateCompatibleDC(screen);
        HBITMAP buffer = CreateCompatibleBitmap(screen, w, h);
        HGDIOBJ old = SelectObject(dc, buffer);
        SetViewportOrgEx(dc, -dirty.left, -dirty.top, NULL);
        HGDIOBJ old_font = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);

        int bar_top = client.bottom - scaled(BAR_H);
        if (dirty.top < bar_top) {
            if (!wallpaper && !wallpaper_missing) {
                wallpaper = load_wallpaper(client.right, client.bottom);
                wallpaper_missing = wallpaper == NULL;
            }
            if (wallpaper) {
                HDC source = CreateCompatibleDC(screen);
                HGDIOBJ previous = SelectObject(source, wallpaper);
                BitBlt(dc, dirty.left, dirty.top, w, h, source, dirty.left, dirty.top, SRCCOPY);
                SelectObject(source, previous);
                DeleteDC(source);
                SetTimer(hwnd, IDLE_TIMER, 3000, NULL);  // free it once things are quiet
            } else {
                FillRect(dc, &dirty, GetSysColorBrush(COLOR_DESKTOP));
            }
            for (int i = 0; i < icon_count; i++) {
                RECT r = icon_rect(i);
                if (i != dragged && IntersectRect(&hit, &r, &dirty)) paint_icon(dc, i);
            }
            if (dragged >= 0) paint_icon(dc, dragged);  // on top of the others
        }
        if (dirty.bottom > bar_top) paint_bar(dc, &client);

        BitBlt(screen, dirty.left, dirty.top, w, h, dc, dirty.left, dirty.top, SRCCOPY);
        SelectObject(dc, old_font);
        SelectObject(dc, old);
        DeleteObject(buffer);
        DeleteDC(dc);
    }
    EndPaint(hwnd, &ps);
}

static void repaint_icon(int i) {
    if (i < 0 || i >= icon_count) return;
    RECT r = icon_rect(i);
    InvalidateRect(window, &r, FALSE);
}

// ---- window ----------------------------------------------------------------

// While Explorer's desktop exists we stay just above it; alone we go to the bottom.
static HWND back_of_stack(HWND self) {
    HWND shell = GetShellWindow();
    if (shell == NULL) return HWND_BOTTOM;
    HWND above = GetWindow(shell, GW_HWNDPREV);
    if (above == self) above = GetWindow(above, GW_HWNDPREV);
    return above != NULL ? above : HWND_TOP;
}

static void fit_work_area(HWND hwnd) {
    RECT area;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0)) return;
    SetWindowPos(hwnd, back_of_stack(hwnd), area.left, area.top, area.right - area.left,
                 area.bottom - area.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static int icon_at(POINT p) {
    for (int i = icon_count - 1; i >= 0; i--) {
        RECT r = icon_rect(i);
        if (PtInRect(&r, p)) return i;
    }
    return -1;
}

static void select_icon(int i) {
    repaint_icon(selected);
    selected = i;
    repaint_icon(selected);
}

static void end_drag(void) {
    if (dragged < 0) return;
    dragged = -1;
    dragging = false;
    InvalidateRect(window, NULL, FALSE);
}

static void mouse_down(HWND hwnd, POINT p) {
    RECT client;
    GetClientRect(hwnd, &client);
    for (int i = 0; i < BUTTONS; i++) {
        RECT r = button_rect(i, &client);
        if (PtInRect(&r, p)) {
            push(EV_BUTTON, i, 0);
            return;
        }
    }
    int i = icon_at(p);
    select_icon(i);
    if (i >= 0) {
        dragged = i;
        press = p;
        drag_offset = (POINT){ p.x - icons[i].x, p.y - icons[i].y };
        SetCapture(hwnd);
    }
}

static void mouse_move(POINT p) {
    if (dragged < 0) return;
    if (!dragging && abs(p.x - press.x) < GetSystemMetrics(SM_CXDRAG) &&
        abs(p.y - press.y) < GetSystemMetrics(SM_CYDRAG))
        return;
    dragging = true;
    repaint_icon(dragged);
    icons[dragged].x = p.x - drag_offset.x;
    icons[dragged].y = p.y - drag_offset.y;
    repaint_icon(dragged);
}

static void mouse_up(void) {
    if (dragged < 0) return;
    if (dragging) {
        int x = icons[dragged].x, y = icons[dragged].y;
        x = x < 0 ? 0 : x > 0x7fff ? 0x7fff : x;
        y = y < 0 ? 0 : y > 0x7fff ? 0x7fff : y;
        push(EV_DROP, dragged, (int32_t)((uint32_t)y << 16 | (uint32_t)x));
    }
    dragging = false;
    dragged = -1;
    ReleaseCapture();
}

static LRESULT CALLBACK desktop_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    switch (msg) {
    case WM_PAINT: paint(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_WINDOWPOSCHANGING: {
        WINDOWPOS *pos = (WINDOWPOS *)lp;
        if (!(pos->flags & SWP_NOZORDER)) pos->hwndInsertAfter = back_of_stack(hwnd);
        break;
    }
    case WM_CLOSE: return 0;  // only "Salir" closes the desktop
    case WM_LBUTTONDOWN: mouse_down(hwnd, p); return 0;
    case WM_MOUSEMOVE: mouse_move(p); return 0;
    case WM_LBUTTONUP: mouse_up(); return 0;
    case WM_CAPTURECHANGED: end_drag(); return 0;
    case WM_LBUTTONDBLCLK: {
        int i = icon_at(p);
        if (i >= 0) push(EV_OPEN, i, 0);
        else mouse_down(hwnd, p);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_RETURN && selected >= 0) push(EV_OPEN, selected, 0);
        return 0;
    case WM_TIMER:
        if (wp == IDLE_TIMER && dragged < 0) {
            KillTimer(hwnd, IDLE_TIMER);
            drop_wallpaper();
        } else if (wp == CLOCK_TIMER) {
            RECT r;
            GetClientRect(hwnd, &r);
            r.left = r.right - scaled(130);
            r.top = r.bottom - scaled(BAR_H);
            InvalidateRect(hwnd, &r, FALSE);
        }
        return 0;
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        if (msg == WM_DISPLAYCHANGE || wp == SPI_SETWORKAREA || wp == SPI_SETDESKWALLPAPER) {
            drop_wallpaper();
            fit_work_area(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            if (wp != SPI_SETDESKWALLPAPER) push(EV_LAYOUT, 0, 0);
        }
        break;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool bd_win_create(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return false;
    dpi = GetDpiForSystem();
    font = CreateFontW(-MulDiv(9, (int)dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    WNDCLASSEXW wc = { .cbSize = sizeof wc, .style = CS_DBLCLKS, .lpfnWndProc = desktop_proc,
                       .hInstance = GetModuleHandleW(NULL),
                       .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                       .lpszClassName = L"BloodyDesktop" };
    if (!RegisterClassExW(&wc)) return false;
    window = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"BloodyDesktop", WS_POPUP,
                             0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (window == NULL) return false;
    fit_work_area(window);
    SetTimer(window, CLOCK_TIMER, 1000, NULL);
    FreeConsole();  // the shell should not leave a terminal window behind
    return true;
}

void bd_win_area(uint32_t *w, uint32_t *h, uint32_t *out_dpi) {
    RECT r = { 0 };
    GetClientRect(window, &r);
    *w = (uint32_t)r.right;
    *h = r.bottom > scaled(BAR_H) ? (uint32_t)(r.bottom - scaled(BAR_H)) : 0;
    *out_dpi = dpi;
}

uint32_t bd_win_next(int32_t *a, int32_t *b) {
    MSG msg;
    while (queued == 0) {
        if (GetMessageW(&msg, NULL, 0, 0) <= 0) return EV_QUIT;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    struct event e = queue[0];
    for (int i = 1; i < queued; i++) queue[i - 1] = queue[i];
    queued--;
    *a = e.a;
    *b = e.b;
    return e.kind;
}

// ---- icons -----------------------------------------------------------------

void bd_win_clear(uint32_t w, uint32_t h, uint32_t icon) {
    for (int i = 0; i < icon_count; i++) {
        free(icons[i].label);
        if (icons[i].image) DeleteObject(icons[i].image);
    }
    icon_count = 0;
    selected = dragged = -1;
    dragging = false;
    cell_w = (int)w;
    cell_h = (int)h;
    icon_px = (int)icon;
    InvalidateRect(window, NULL, FALSE);
}

// The icon Explorer would show, at exactly icon_px, with per-pixel alpha.
static HBITMAP load_icon(const wchar_t *path) {
    IShellItemImageFactory *item = NULL;
    HBITMAP image = NULL;
    if (FAILED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItemImageFactory, (void **)&item)))
        return NULL;
    SIZE size = { icon_px, icon_px };
    if (FAILED(IShellItemImageFactory_GetImage(item, size, SIIGBF_ICONONLY, &image))) image = NULL;
    IShellItemImageFactory_Release(item);
    return image;
}

void bd_win_add(const uint8_t *label, size_t label_len, const uint8_t *path, size_t path_len,
                int32_t x, int32_t y) {
    static wchar_t name[512], file[4096];
    if (!to_wide(label, label_len, name, 512) || !to_wide(path, path_len, file, 4096)) {
        name[0] = file[0] = L'\0';  // keep indexes in step with Blood's list
    }
    if (icon_count == icon_room) {
        int room = icon_room ? icon_room * 2 : 32;
        struct icon *grown = realloc(icons, (size_t)room * sizeof *icons);
        if (grown == NULL) return;
        icons = grown;
        icon_room = room;
    }
    wchar_t *copy = _wcsdup(name);
    if (copy == NULL) return;
    icons[icon_count++] = (struct icon){ copy, load_icon(file), x, y };
}

void bd_win_place(uint32_t index, int32_t x, int32_t y) {
    if (index >= (uint32_t)icon_count) return;
    repaint_icon((int)index);
    icons[index].x = x;
    icons[index].y = y;
    repaint_icon((int)index);
}

// ---- shell helpers ---------------------------------------------------------

uint32_t bd_win_desktop_dir(uint32_t which, uint8_t *out, size_t cap) {
    PWSTR path = NULL;
    int n = 0;
    if (SUCCEEDED(SHGetKnownFolderPath(which == 0 ? &FOLDERID_Desktop : &FOLDERID_PublicDesktop,
                                       0, NULL, &path)))
        n = WideCharToMultiByte(CP_UTF8, 0, path, -1, (char *)out, (int)cap, NULL, NULL);
    CoTaskMemFree(path);
    return n > 0 ? (uint32_t)(n - 1) : 0;
}

bool bd_win_open(const uint8_t *target, size_t len) {
    static wchar_t wide[4096];
    if (!to_wide(target, len, wide, 4096)) return false;
    return (INT_PTR)ShellExecuteW(NULL, NULL, wide, NULL, NULL, SW_SHOWNORMAL) > 32;
}
