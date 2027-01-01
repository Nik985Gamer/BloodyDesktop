// Win32 calls for BloodyDesktop. Declared in win32.blood.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <wincodec.h>

static WNDPROC previous_proc;

// UTF-8 bytes (not NUL-terminated) to a NUL-terminated wide string.
static bool to_wide(const uint8_t *text, size_t len, wchar_t *out, int cap) {
    if (len == 0 || len >= (size_t)cap) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, out, cap - 1);
    if (n <= 0) return false;
    out[n] = L'\0';
    return true;
}

// The window to insert after so that we sit at the back. While Explorer's desktop
// exists we stay just above it; as the only shell we go to the very bottom.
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
                 area.bottom - area.top, SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}

static LRESULT CALLBACK desktop_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_WINDOWPOSCHANGING) {
        WINDOWPOS *pos = (WINDOWPOS *)lp;
        if (!(pos->flags & SWP_NOZORDER)) pos->hwndInsertAfter = back_of_stack(hwnd);
    } else if (msg == WM_SYSCOMMAND) {
        WPARAM command = wp & 0xFFF0;
        if (command == SC_MINIMIZE || command == SC_MAXIMIZE || command == SC_MOVE ||
            command == SC_SIZE || command == SC_CLOSE)
            return 0;
    }
    LRESULT result = CallWindowProcW(previous_proc, hwnd, msg, wp, lp);
    if (msg == WM_DISPLAYCHANGE || (msg == WM_SETTINGCHANGE && wp == SPI_SETWORKAREA))
        fit_work_area(hwnd);
    return result;
}

struct search { const wchar_t *title; HWND found; };

static BOOL CALLBACK match_window(HWND hwnd, LPARAM lp) {
    struct search *s = (struct search *)lp;
    DWORD pid = 0;
    wchar_t title[128];
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() && GetWindowTextW(hwnd, title, 128) > 0 &&
        wcscmp(title, s->title) == 0) {
        s->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

bool bd_win_attach(const uint8_t *title, size_t len) {
    wchar_t wide[128];
    if (!to_wide(title, len, wide, 128)) return false;
    struct search s = { wide, NULL };
    EnumWindows(match_window, (LPARAM)&s);
    if (s.found == NULL) return false;
    previous_proc = (WNDPROC)SetWindowLongPtrW(s.found, GWLP_WNDPROC, (LONG_PTR)desktop_proc);
    LONG_PTR ex = GetWindowLongPtrW(s.found, GWL_EXSTYLE);
    SetWindowLongPtrW(s.found, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
    SetWindowLongPtrW(s.found, GWL_EXSTYLE, (ex & ~(LONG_PTR)WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW);
    fit_work_area(s.found);
    FreeConsole();  // the shell should not leave a terminal window behind
    return true;
}

void bd_win_screen(uint32_t *w, uint32_t *h) {
    RECT area = { 0 };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    *w = (uint32_t)(area.right - area.left);
    *h = (uint32_t)(area.bottom - area.top);
}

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

// Decodes the wallpaper, scales it to cover w x h and crops the centre.
bool bd_win_wallpaper(uint8_t *rgba, size_t len, uint32_t w, uint32_t h) {
    wchar_t path[MAX_PATH] = { 0 };
    if (w == 0 || h == 0 || len != (size_t)w * h * 4) return false;
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, path, 0) || path[0] == L'\0')
        return false;

    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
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
    if (tw < w) tw = w;
    if (th < h) th = h;

    if (FAILED(IWICImagingFactory_CreateBitmapScaler(factory, &scaler))) goto done;
    if (FAILED(IWICBitmapScaler_Initialize(scaler, (IWICBitmapSource *)frame, tw, th,
                                           WICBitmapInterpolationModeFant))) goto done;
    if (FAILED(IWICImagingFactory_CreateFormatConverter(factory, &converter))) goto done;
    if (FAILED(IWICFormatConverter_Initialize(
            converter, (IWICBitmapSource *)scaler, &GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) goto done;

    WICRect crop = { (INT)(tw - w) / 2, (INT)(th - h) / 2, (INT)w, (INT)h };
    ok = SUCCEEDED(IWICFormatConverter_CopyPixels(converter, &crop, w * 4, (UINT)len, rgba));

done:
    if (converter) IWICFormatConverter_Release(converter);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}
