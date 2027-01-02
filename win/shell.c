// The desktop window for BloodyDesktop, drawn with GDI to keep memory low.
// Declared in win32.blood. Blood decides where icons go; this file paints them.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlguid.h>
#include <shlwapi.h>
#include <exdisp.h>
#include <servprov.h>
#include <knownfolders.h>
#include <wincodec.h>

enum { EV_QUIT, EV_OPEN, EV_DROP, EV_BUTTON, EV_LAYOUT, EV_MENU, EV_RENAMED, EV_COMMAND };
// Command ids, as numbered in menu.blood.
enum { CMD_REFRESH = 20, CMD_PASTE = 21, CMD_PASTE_LINK = 22, CMD_UNDO = 24, CMD_REDO = 25, CMD_PASTE_INTO = 23, CMD_TERMINAL = 42,
       CMD_OPEN_WITH = 51, CMD_RUN_AS_ADMIN = 52, CMD_OPEN_LOCATION = 53,
       CMD_CUT = 54, CMD_COPY = 55, CMD_RENAME = 56, CMD_DELETE = 57, CMD_COMPRESS = 58,
       CMD_COPY_PATH = 59, CMD_PROPERTIES = 60, CMD_DELETE_FOREVER = 62, CMD_EMPTY_BIN = 63 };
enum { WM_FILES_CHANGED = WM_APP + 1, WM_RENAME_DONE = WM_APP + 2, RELOAD_TIMER = 3, TRIM_TIMER = 4 };
enum { IDLE_TIMER = 1, CLOCK_TIMER = 2, BAR_H = 40, BUTTONS = 4, MAX_EVENTS = 16 };
enum { TILE_W = 320, TILE_H = 192 };  // the only paint buffer, whatever is repainted
enum mode { IDLE, PRESSED, DRAGGING, BAND };

static const wchar_t *BUTTON_TEXT[BUTTONS] = { L"Explorador", L"Tareas", L"Actualizar", L"Salir" };

// ox/oy: position before a drag. was: selected before the selection box started.
struct icon { wchar_t *label, *path; long long stamp; HBITMAP image; int x, y, ox, oy; bool selected, was; };
struct event { uint32_t kind; int32_t a, b; };

static HWND window;
static HFONT font;
static UINT dpi = 96;
static struct icon *icons;
static int icon_count, icon_room;
static struct icon *old_icons;       // the previous list, while a new one arrives
static int old_count;
static bool icons_resized;
static int hot = -1;                 // the icon under the pointer
static HBITMAP glow;                 // one faint white pixel
static int cell_w = 92, cell_h = 96, icon_px = 48;
// The scaled wallpaper lives in a file mapped into memory, so it costs no private RAM.
static HANDLE wall_file = INVALID_HANDLE_VALUE, wall_map;
static HBITMAP wallpaper;            // a view of that file, while repainting
static int wall_w, wall_h;
static bool wallpaper_missing;
static HBITMAP tint;                 // one translucent blue pixel
static enum mode mode;
static int anchor = -1;
static POINT press;
static RECT band;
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

static void repaint_icon(int i);
static void select_only(int only);
static void trim_soon(void);

// ---- wallpaper -------------------------------------------------------------

// Decodes the wallpaper into w x h pixels, scaled to cover and cropped to the centre.
static bool decode_wallpaper(void *pixels, int w, int h) {
    wchar_t path[MAX_PATH] = { 0 };
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, path, 0) || path[0] == L'\0')
        return false;

    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *converter = NULL;
    UINT sw = 0, sh = 0;
    bool ok = false;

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

    WICRect crop = { (INT)(tw - w) / 2, (INT)(th - h) / 2, w, h };
    ok = SUCCEEDED(IWICFormatConverter_CopyPixels(converter, &crop, (UINT)w * 4,
                                                  (UINT)w * h * 4, pixels));

done:
    if (converter) IWICFormatConverter_Release(converter);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (factory) IWICImagingFactory_Release(factory);
    return ok;
}

// Releases the view; the decoded file stays ready.
static void unmap_wallpaper(void) {
    if (wallpaper) DeleteObject(wallpaper);
    wallpaper = NULL;
}

static void forget_wallpaper(void) {
    unmap_wallpaper();
    if (wall_map) CloseHandle(wall_map);
    if (wall_file != INVALID_HANDLE_VALUE) CloseHandle(wall_file);
    wall_map = NULL;
    wall_file = INVALID_HANDLE_VALUE;
    wall_w = wall_h = 0;
    wallpaper_missing = false;
}

// %LOCALAPPDATA%\BloodyDesktop\wallpaper.bin, removed when the program ends.
static HANDLE cache_file(void) {
    PWSTR base = NULL;
    wchar_t path[MAX_PATH];
    HANDLE file = INVALID_HANDLE_VALUE;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &base))) {
        if (swprintf(path, MAX_PATH, L"%ls\\BloodyDesktop", base) > 0) {
            CreateDirectoryW(path, NULL);
            if (swprintf(path, MAX_PATH, L"%ls\\BloodyDesktop\\wallpaper.bin", base) > 0)
                file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
        }
    }
    CoTaskMemFree(base);
    return file;
}

static HBITMAP view_wallpaper(int w, int h, void **pixels) {
    BITMAPINFO info = { .bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    return CreateDIBSection(NULL, &info, DIB_RGB_COLORS, pixels, wall_map, 0);
}

// Makes `wallpaper` ready for a w x h desktop, decoding only when it changed.
static void need_wallpaper(int w, int h) {
    void *pixels = NULL;
    if (w != wall_w || h != wall_h) forget_wallpaper();
    if (wallpaper || wallpaper_missing) return;
    if (wall_map == NULL) {
        wall_w = w;
        wall_h = h;
        wall_file = cache_file();
        if (wall_file != INVALID_HANDLE_VALUE)
            wall_map = CreateFileMappingW(wall_file, NULL, PAGE_READWRITE, 0, (DWORD)w * h * 4, NULL);
        // With no file (a second copy is running) the bitmap uses ordinary memory.
        wallpaper = view_wallpaper(w, h, &pixels);
        if (wallpaper == NULL || !decode_wallpaper(pixels, w, h)) {
            unmap_wallpaper();
            wallpaper_missing = true;
            return;
        }
        if (wall_map == NULL) return;
        unmap_wallpaper();  // drop the pages touched while decoding
        CoFreeUnusedLibraries();
    }
    wallpaper = view_wallpaper(w, h, &pixels);
}

// ---- painting --------------------------------------------------------------

// Draws the `size` x `size` pixels of `image` stretched over the given rectangle.
static void blend(HDC dc, int x, int y, int w, int h, HBITMAP image, int size) {
    HDC source = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(source, image);
    BLENDFUNCTION f = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    AlphaBlend(dc, x, y, w, h, source, 0, 0, size, size, f);
    SelectObject(source, old);
    DeleteDC(source);
}

static RECT icon_rect(int i) {
    RECT r = { icons[i].x, icons[i].y, icons[i].x + cell_w, icons[i].y + cell_h };
    return r;
}

static void paint_icon(HDC dc, int i) {
    RECT cell = icon_rect(i);
    if (icons[i].selected) {
        blend(dc, cell.left, cell.top, cell_w, cell_h, tint, 1);
        HBRUSH frame = CreateSolidBrush(RGB(120, 180, 255));
        FrameRect(dc, &cell, frame);
        DeleteObject(frame);
    } else if (i == hot) {
        blend(dc, cell.left, cell.top, cell_w, cell_h, glow, 1);
    }
    if (icons[i].image)
        blend(dc, cell.left + (cell_w - icon_px) / 2, cell.top + scaled(6), icon_px, icon_px,
              icons[i].image, icon_px);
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

// Draws everything that falls inside `area`.
static void paint_area(HDC dc, HDC wall, const RECT *client, const RECT *area) {
    RECT hit;
    int bar_top = client->bottom - scaled(BAR_H);
    if (area->top < bar_top) {
        if (wallpaper)
            BitBlt(dc, area->left, area->top, area->right - area->left, area->bottom - area->top,
                   wall, area->left, area->top, SRCCOPY);
        else
            FillRect(dc, area, GetSysColorBrush(COLOR_DESKTOP));
        // Dragged icons go on top of the others.
        for (int pass = 0; pass < 2; pass++) {
            for (int i = 0; i < icon_count; i++) {
                bool lifted = mode == DRAGGING && icons[i].selected;
                RECT r = icon_rect(i);
                if (lifted == (pass == 1) && IntersectRect(&hit, &r, area)) paint_icon(dc, i);
            }
        }
        if (mode == BAND && IntersectRect(&hit, &band, area)) {
            blend(dc, hit.left, hit.top, hit.right - hit.left, hit.bottom - hit.top, tint, 1);
            HBRUSH frame = CreateSolidBrush(RGB(0, 120, 215));
            FrameRect(dc, &band, frame);
            DeleteObject(frame);
        }
    }
    if (area->bottom > bar_top) paint_bar(dc, client);
}

// Repaints the invalid region tile by tile through one small buffer.
static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    RECT client;
    GetClientRect(hwnd, &client);
    HDC screen = BeginPaint(hwnd, &ps);
    RECT dirty = ps.rcPaint;
    HDC dc = CreateCompatibleDC(screen);
    HDC wall = CreateCompatibleDC(screen);
    HBITMAP buffer = CreateCompatibleBitmap(screen, TILE_W, TILE_H);
    HGDIOBJ old = SelectObject(dc, buffer);
    HGDIOBJ old_font = SelectObject(dc, font);
    HGDIOBJ old_wall = NULL;
    SetBkMode(dc, TRANSPARENT);

    if (dirty.top < client.bottom - scaled(BAR_H)) {
        need_wallpaper(client.right, client.bottom);
        if (wallpaper) {
            old_wall = SelectObject(wall, wallpaper);
            SetTimer(hwnd, IDLE_TIMER, 3000, NULL);  // unmap it once things are quiet
        }
    }
    for (int y = dirty.top; y < dirty.bottom; y += TILE_H) {
        for (int x = dirty.left; x < dirty.right; x += TILE_W) {
            RECT tile = { x, y, x + TILE_W < dirty.right ? x + TILE_W : dirty.right,
                          y + TILE_H < dirty.bottom ? y + TILE_H : dirty.bottom };
            if (!RectVisible(screen, &tile)) continue;
            SetViewportOrgEx(dc, -tile.left, -tile.top, NULL);
            paint_area(dc, wall, &client, &tile);
            SetViewportOrgEx(dc, 0, 0, NULL);
            BitBlt(screen, tile.left, tile.top, tile.right - tile.left, tile.bottom - tile.top,
                   dc, 0, 0, SRCCOPY);
        }
    }
    if (old_wall) SelectObject(wall, old_wall);
    SelectObject(dc, old_font);
    SelectObject(dc, old);
    DeleteObject(buffer);
    DeleteDC(wall);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

static void repaint_icon(int i) {
    if (i < 0 || i >= icon_count) return;
    RECT r = icon_rect(i);
    InvalidateRect(window, &r, FALSE);
}

static void trim_soon(void) { SetTimer(window, TRIM_TIMER, 2000, NULL); }

// Hands back memory that loading icons and file operations left behind.
static void trim_memory(void) {
    unmap_wallpaper();
    CoFreeUnusedLibraries();
    HeapCompact(GetProcessHeap(), 0);
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

// Icons are drawn as premultiplied alpha. Some come without it (bright speckles) or with
// no alpha at all, so they are put right here.
static void fix_alpha(HBITMAP image) {
    BITMAP b;
    if (!image || !GetObjectW(image, sizeof b, &b) || b.bmBitsPixel != 32 || b.bmWidth <= 0 ||
        b.bmWidth > 512 || abs(b.bmHeight) > 512)
        return;
    int w = b.bmWidth, h = abs(b.bmHeight);
    BITMAPINFO info = { .bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    uint8_t *pixels = malloc((size_t)w * h * 4);
    HDC dc = GetDC(NULL);
    if (pixels && GetDIBits(dc, image, 0, (UINT)h, pixels, &info, DIB_RGB_COLORS) == h) {
        bool any_alpha = false, straight = false;
        for (uint8_t *p = pixels, *end = pixels + (size_t)w * h * 4; p < end; p += 4) {
            if (p[3]) any_alpha = true;
            if (p[0] > p[3] || p[1] > p[3] || p[2] > p[3]) straight = true;
        }
        if (straight) {
            for (uint8_t *p = pixels, *end = pixels + (size_t)w * h * 4; p < end; p += 4) {
                if (!any_alpha) p[3] = 255;
                else
                    for (int k = 0; k < 3; k++) p[k] = (uint8_t)((p[k] * p[3] + 127) / 255);
            }
            SetDIBits(dc, image, 0, (UINT)h, pixels, &info, DIB_RGB_COLORS);
        }
    }
    ReleaseDC(NULL, dc);
    free(pixels);
}

#include "menu.inc"
#include "windows.inc"

// ---- renaming --------------------------------------------------------------

static HWND rename_box;
static WNDPROC edit_proc;
static int renaming = -1;
static wchar_t new_name[512];

static void finish_rename(bool keep) {
    if (rename_box == NULL) return;
    HWND box = rename_box;
    rename_box = NULL;  // destroying it sends WM_KILLFOCUS back here
    if (keep) {
        GetWindowTextW(box, new_name, 512);
        if (renaming < icon_count && wcscmp(new_name, icons[renaming].label) != 0)
            push(EV_RENAMED, renaming, 0);
    }
    DestroyWindow(box);
    SetFocus(window);
}

static LRESULT CALLBACK rename_proc(HWND box, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        PostMessageW(window, WM_RENAME_DONE, wp == VK_RETURN, (LPARAM)box);
        return 0;
    }
    if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
    if (msg == WM_KILLFOCUS) PostMessageW(window, WM_RENAME_DONE, TRUE, (LPARAM)box);
    return CallWindowProcW(edit_proc, box, msg, wp, lp);
}

void bd_win_rename_begin(uint32_t index) {
    if (index >= (uint32_t)icon_count || is_virtual(icons[index].path)) return;
    finish_rename(false);
    select_only((int)index);
    renaming = (int)index;
    struct icon *icon = &icons[index];
    rename_box = CreateWindowExW(0, L"EDIT", icon->label,
                                 WS_CHILD | WS_VISIBLE | WS_BORDER | ES_CENTER | ES_AUTOHSCROLL,
                                 icon->x, icon->y + scaled(10) + icon_px, cell_w, scaled(22), window,
                                 NULL, GetModuleHandleW(NULL), NULL);
    if (rename_box == NULL) return;
    SendMessageW(rename_box, WM_SETFONT, (WPARAM)font, TRUE);
    edit_proc = (WNDPROC)SetWindowLongPtrW(rename_box, GWLP_WNDPROC, (LONG_PTR)rename_proc);
    // Select the name but not the extension, as Explorer does.
    const wchar_t *dot = wcsrchr(icon->label, L'.');
    SendMessageW(rename_box, EM_SETSEL, 0, dot && dot != icon->label ? (LPARAM)(dot - icon->label) : -1);
    SetForegroundWindow(window);
    SetFocus(rename_box);
}

uint32_t bd_win_rename_text(uint8_t *out, size_t cap) {
    int n = WideCharToMultiByte(CP_UTF8, 0, new_name, -1, (char *)out, (int)cap, NULL, NULL);
    return n > 0 ? (uint32_t)(n - 1) : 0;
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

static void set_selected(int i, bool on) {
    if (icons[i].selected == on) return;
    icons[i].selected = on;
    repaint_icon(i);
}

// Selects only icon `only`, or nothing when it is -1.
static void select_only(int only) {
    for (int i = 0; i < icon_count; i++) set_selected(i, i == only);
}

static void hover(int i) {
    if (i == hot) return;
    repaint_icon(hot);
    hot = i;
    repaint_icon(hot);
}

static void select_all(void) {
    for (int i = 0; i < icon_count; i++) set_selected(i, true);
}

// Invalidates what differs between two selection boxes: the area and both outlines.
static void repaint_band(RECT from, RECT to) {
    HRGN changed = CreateRectRgnIndirect(&from);
    HRGN other = CreateRectRgnIndirect(&to);
    CombineRgn(changed, changed, other, RGN_XOR);
    const RECT *both[2] = { &from, &to };
    for (int i = 0; i < 2; i++) {
        RECT r = *both[i], inner = r;
        InflateRect(&inner, -1, -1);
        SetRectRgn(other, r.left, r.top, r.right, r.bottom);
        HRGN hole = CreateRectRgnIndirect(&inner);
        CombineRgn(other, other, hole, RGN_DIFF);
        CombineRgn(changed, changed, other, RGN_OR);
        DeleteObject(hole);
    }
    InvalidateRgn(window, changed, FALSE);
    DeleteObject(other);
    DeleteObject(changed);
}

static void stretch_band(POINT p) {
    RECT next = { p.x < press.x ? p.x : press.x, p.y < press.y ? p.y : press.y,
                  (p.x > press.x ? p.x : press.x) + 1, (p.y > press.y ? p.y : press.y) + 1 };
    repaint_band(band, next);
    band = next;
    for (int i = 0; i < icon_count; i++) {
        RECT r = icon_rect(i), hit;
        InflateRect(&r, -scaled(10), -scaled(6));  // touch the icon, not just its cell
        set_selected(i, icons[i].was || IntersectRect(&hit, &r, &band));
    }
}

static void mouse_down(HWND hwnd, POINT p, bool ctrl) {
    SetFocus(hwnd);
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
    press = p;
    if (i >= 0) {
        if (ctrl) {
            set_selected(i, !icons[i].selected);
            if (!icons[i].selected) return;
        } else if (!icons[i].selected) {
            select_only(i);
        }
        anchor = i;
        for (int j = 0; j < icon_count; j++) {
            icons[j].ox = icons[j].x;
            icons[j].oy = icons[j].y;
        }
        mode = PRESSED;
    } else {
        if (!ctrl) select_only(-1);
        for (int j = 0; j < icon_count; j++) icons[j].was = icons[j].selected;
        band = (RECT){ p.x, p.y, p.x, p.y };
        mode = BAND;
    }
    SetCapture(hwnd);
}

static void mouse_move(POINT p) {
    if (mode == IDLE) {
        hover(icon_at(p));
        TRACKMOUSEEVENT leave = { sizeof leave, TME_LEAVE, window, 0 };
        TrackMouseEvent(&leave);
        return;
    }
    hover(-1);
    if (mode == BAND) {
        stretch_band(p);
        return;
    }
    if (mode == PRESSED) {
        if (abs(p.x - press.x) < GetSystemMetrics(SM_CXDRAG) &&
            abs(p.y - press.y) < GetSystemMetrics(SM_CYDRAG))
            return;
        mode = DRAGGING;
    }
    if (mode != DRAGGING) return;
    for (int i = 0; i < icon_count; i++) {
        if (!icons[i].selected) continue;
        repaint_icon(i);
        icons[i].x = icons[i].ox + p.x - press.x;
        icons[i].y = icons[i].oy + p.y - press.y;
        repaint_icon(i);
    }
}

static void mouse_up(bool ctrl) {
    enum mode was = mode;
    mode = IDLE;
    if (was == DRAGGING) {
        int x = icons[anchor].x, y = icons[anchor].y;
        x = x < 0 ? 0 : x > 0x7fff ? 0x7fff : x;
        y = y < 0 ? 0 : y > 0x7fff ? 0x7fff : y;
        push(EV_DROP, anchor, (int32_t)((uint32_t)y << 16 | (uint32_t)x));
    } else if (was == PRESSED && !ctrl) {
        select_only(anchor);  // a plain click on one of several
    } else if (was == BAND) {
        InvalidateRect(window, &band, FALSE);
    }
    if (was != IDLE) ReleaseCapture();
}

// Something else took the mouse: put dragged icons back.
static void cancel_mouse(void) {
    if (mode == IDLE) return;
    if (mode == DRAGGING) {
        for (int i = 0; i < icon_count; i++) {
            icons[i].x = icons[i].ox;
            icons[i].y = icons[i].oy;
        }
    }
    mode = IDLE;
    InvalidateRect(window, NULL, FALSE);
}

static uint32_t pack(POINT p) {
    int x = p.x < 0 ? 0 : p.x > 0x7fff ? 0x7fff : p.x;
    int y = p.y < 0 ? 0 : p.y > 0x7fff ? 0x7fff : p.y;
    return (uint32_t)y << 16 | (uint32_t)x;
}

// Asks Blood for the context menu of icon `i` (-1: the desktop) at client point `p`.
static void open_menu(int i, POINT p) {
    menu_point = p;
    ClientToScreen(window, &menu_point);
    push(EV_MENU, i, (int32_t)pack(p));
}

static void right_down(HWND hwnd, POINT p) {
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    int i = icon_at(p);
    if (i < 0) select_only(-1);
    else if (!icons[i].selected) select_only(i);
}

static void keyboard_menu(void) {
    int i = first_selected();
    POINT p = { scaled(40), scaled(40) };
    if (i >= 0) p = (POINT){ icons[i].x + cell_w / 2, icons[i].y + cell_h / 2 };
    open_menu(i, p);
}

static void command(int id) { push(EV_COMMAND, id, first_selected()); }

static void key_down(WPARAM key) {
    bool shift = GetKeyState(VK_SHIFT) < 0;
    if (GetKeyState(VK_CONTROL) < 0) {
        if (key == 'A' || key == 'E') select_all();  // English and Spanish
        if (key == 'C') command(shift ? CMD_COPY_PATH : CMD_COPY);
        if (key == 'X') command(CMD_CUT);
        if (key == 'V') command(CMD_PASTE);
        if (key == 'Z') command(shift ? CMD_REDO : CMD_UNDO);
        if (key == 'Y') command(CMD_REDO);
    } else if (key == VK_DELETE) {
        command(shift ? CMD_DELETE_FOREVER : CMD_DELETE);
    } else if (key == VK_F2) {
        if (first_selected() >= 0) command(CMD_RENAME);
    } else if (key == VK_F5) {
        command(CMD_REFRESH);
    } else if (key == VK_APPS) {
        keyboard_menu();
    } else if (key == VK_ESCAPE) {
        select_only(-1);
    } else if (key == VK_RETURN) {
        for (int i = 0; i < icon_count; i++)
            if (icons[i].selected) push(EV_OPEN, i, 0);  // at most MAX_EVENTS at once
    }
}

static int client_height(HWND hwnd) {
    RECT r;
    GetClientRect(hwnd, &r);
    return r.bottom;
}

// Tells us when something on either Desktop changes.
static void watch_desktops(void) {
    const KNOWNFOLDERID *folders[3] = { &FOLDERID_Desktop, &FOLDERID_PublicDesktop,
                                        &FOLDERID_RecycleBinFolder };
    for (int i = 0; i < 3; i++) {
        PIDLIST_ABSOLUTE id = NULL;
        if (FAILED(SHGetKnownFolderIDList(folders[i], 0, NULL, &id))) continue;
        SHChangeNotifyEntry entry = { id, FALSE };
        SHChangeNotifyRegister(window, SHCNRF_ShellLevel | SHCNRF_InterruptLevel,
                               SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR |
                                   SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER | SHCNE_UPDATEDIR,
                               WM_FILES_CHANGED, 1, &entry);
        CoTaskMemFree(id);
    }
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
    case WM_LBUTTONDOWN: mouse_down(hwnd, p, wp & MK_CONTROL); return 0;
    case WM_MOUSEMOVE: mouse_move(p); return 0;
    case WM_LBUTTONUP: mouse_up(wp & MK_CONTROL); return 0;
    case WM_CAPTURECHANGED: cancel_mouse(); return 0;
    case WM_LBUTTONDBLCLK: {
        int i = icon_at(p);
        if (i >= 0) {
            select_only(i);
            push(EV_OPEN, i, 0);
        } else {
            mouse_down(hwnd, p, wp & MK_CONTROL);
        }
        return 0;
    }
    case WM_KEYDOWN: key_down(wp); return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_F10 && GetKeyState(VK_SHIFT) < 0) {
            keyboard_menu();
            return 0;
        }
        if (wp == VK_RETURN) {  // Alt+Enter
            command(CMD_PROPERTIES);
            return 0;
        }
        break;
    case WM_RBUTTONDOWN: right_down(hwnd, p); return 0;
    case WM_RBUTTONUP:
        if (mode == IDLE && p.y < client_height(hwnd) - scaled(BAR_H)) open_menu(icon_at(p), p);
        return 0;
    case WM_MOUSELEAVE: hover(-1); return 0;
    case WM_MEASUREITEM:
        if (ours(((MEASUREITEMSTRUCT *)lp)->itemData)) {
            measure_entry((MEASUREITEMSTRUCT *)lp);
            return TRUE;
        }
        break;
    case WM_DRAWITEM:
        if (ours(((DRAWITEMSTRUCT *)lp)->itemData)) {
            draw_entry((DRAWITEMSTRUCT *)lp);
            return TRUE;
        }
        break;
    case WM_RENAME_DONE:
        if ((HWND)lp == rename_box) finish_rename(wp != 0);
        return 0;
    case WM_FILES_CHANGED:
        SetTimer(hwnd, RELOAD_TIMER, 150, NULL);  // several changes make one reload
        return 0;
    case WM_TIMER:
        if (wp == RELOAD_TIMER) {
            if (mode == IDLE && rename_box == NULL) {
                KillTimer(hwnd, RELOAD_TIMER);
                push(EV_LAYOUT, 0, 0);
            }
        } else if (wp == TRIM_TIMER && mode == IDLE) {
            KillTimer(hwnd, TRIM_TIMER);
            trim_memory();
        } else if (wp == IDLE_TIMER && mode == IDLE && wall_map) {
            KillTimer(hwnd, IDLE_TIMER);
            unmap_wallpaper();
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
            if (wp == SPI_SETDESKWALLPAPER || msg == WM_DISPLAYCHANGE) forget_wallpaper();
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
    // Started by ask_helper: show one menu and leave.
    const wchar_t *helper = wcsstr(GetCommandLineW(), L" --bd-menu ");
    if (helper) {
        helper_main(helper + wcslen(L" --bd-menu "));
        ExitProcess(0);
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(OleInitialize(NULL))) return false;  // also needed by the clipboard
    dpi = GetDpiForSystem();
    font = CreateFontW(-MulDiv(9, (int)dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    BITMAPINFO one = { .bmiHeader = { sizeof(BITMAPINFOHEADER), 1, 1, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    void *pixel = NULL;
    tint = CreateDIBSection(NULL, &one, DIB_RGB_COLORS, &pixel, NULL, 0);
    if (tint) *(uint32_t *)pixel = 0x50253850;  // premultiplied ARGB
    glow = CreateDIBSection(NULL, &one, DIB_RGB_COLORS, &pixel, NULL, 0);
    if (glow) *(uint32_t *)pixel = 0x28282828;
    WNDCLASSEXW wc = { .cbSize = sizeof wc, .style = CS_DBLCLKS, .lpfnWndProc = desktop_proc,
                       .hInstance = GetModuleHandleW(NULL),
                       .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                       .lpszClassName = L"BloodyDesktop" };
    if (!RegisterClassExW(&wc)) return false;
    window = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"BloodyDesktop",
                             WS_POPUP | WS_CLIPCHILDREN,
                             0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (window == NULL) return false;
    fit_work_area(window);
    watch_desktops();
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

static void free_icon(struct icon *icon) {
    free(icon->label);
    free(icon->path);
    if (icon->image) DeleteObject(icon->image);
}

// Starts a new list of icons; bd_win_done ends it.
void bd_win_clear(uint32_t w, uint32_t h, uint32_t icon) {
    finish_rename(false);
    if (mode != IDLE) {
        mode = IDLE;
        ReleaseCapture();
    }
    icons_resized = icon_px != (int)icon;
    old_icons = icons;
    old_count = icon_count;
    icons = NULL;
    icon_count = icon_room = 0;
    anchor = hot = -1;
    cell_w = (int)w;
    cell_h = (int)h;
    icon_px = (int)icon;
    InvalidateRect(window, NULL, FALSE);
}

void bd_win_done(void) {
    for (int i = 0; i < old_count; i++) free_icon(&old_icons[i]);
    free(old_icons);
    old_icons = NULL;
    old_count = 0;
    if (icons_resized) trim_soon();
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
    fix_alpha(image);
    return image;
}

// `stamp` changes when the file does; a negative one means "always load the icon again".
void bd_win_add(const uint8_t *label, size_t label_len, const uint8_t *path, size_t path_len,
                int32_t x, int32_t y, int64_t stamp) {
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
    struct icon next = { .label = _wcsdup(name), .path = _wcsdup(file), .stamp = stamp, .x = x, .y = y };
    if (next.label == NULL || next.path == NULL) {
        free_icon(&next);
        return;
    }
    // Reuse the bitmap and the selection of the same file: no disk reading.
    for (int i = 0; i < old_count; i++) {
        struct icon *old = &old_icons[i];
        if (old->path == NULL || wcscmp(old->path, file) != 0) continue;
        next.selected = old->selected;
        if (!icons_resized && stamp >= 0 && old->stamp == stamp) {
            next.image = old->image;
            old->image = NULL;
        }
        break;
    }
    if (next.image == NULL) next.image = load_icon(file);
    icons[icon_count++] = next;
}

void bd_win_place(uint32_t index, int32_t x, int32_t y) {
    if (index >= (uint32_t)icon_count) return;
    repaint_icon((int)index);
    icons[index].x = x;
    icons[index].y = y;
    repaint_icon((int)index);
}

bool bd_win_selected(uint32_t index) {
    return index < (uint32_t)icon_count && icons[index].selected;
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
