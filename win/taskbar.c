// The BloodyDesktop taskbar: its own small program, so its memory can be measured alone.
// Declared in taskbar.blood. Blood groups the windows into buttons; this file finds the
// pinned apps and open windows, paints the buttons and answers clicks.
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
#include <shlwapi.h>
#include <propsys.h>
#include <dwmapi.h>
#include <appmodel.h>
#include <knownfolders.h>
#ifdef _MSC_VER
#pragma comment(lib, "dwmapi")
#endif

#include "alpha.inc"

enum { BAR_QUIT, BAR_REFRESH };
enum { BAR_H = 45, BUTTON_W = 48, ICON = 24, CLOCK_W = 96 };
enum { MAX_PINS = 64, MAX_OPEN = 256, MAX_BUTTONS = 128, MAX_PER_BUTTON = 48, MAX_ICONS = 96 };
enum { CLOCK_TIMER = 1, REFRESH_TIMER = 2, TRIM_TIMER = 3, LATE_TIMER = 4, WM_PUT_AWAY = WM_APP + 11, HOVER_TIMER = 6, WATCH_TIMER = 7, CLOSE_TIMER = 8, WM_APPBAR = WM_APP + 10,
       WM_QUIT_DESKTOP = WM_APP + 3, MENU_TASKS = 1000, MENU_QUIT = 1001 };

static const PROPERTYKEY AUMID_KEY = {
    { 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } }, 5 };

struct pin { PIDLIST_ABSOLUTE id; wchar_t aumid[260], exe[MAX_PATH], name[128]; HBITMAP image; };
struct open { HWND window; wchar_t aumid[260], exe[MAX_PATH], title[128]; };
struct button { int pin, count; HWND windows[MAX_PER_BUTTON]; };
struct image { wchar_t key[MAX_PATH]; HBITMAP bitmap; HICON icon; };

static HWND bar;
static HFONT font;
static UINT dpi = 96;
static struct pin pins[MAX_PINS];
static int pin_count;
static FILETIME pins_changed;
static struct open opened[MAX_OPEN];       // kept in the order first seen
static int open_count;
static struct button buttons[MAX_BUTTONS];
static int button_count;
static struct image images[MAX_ICONS];
static int image_count;
static int hot = -1;
static HWND last_active;                   // the last app in front
static bool helper_refused;                // the user said no to the permission prompt
static HWND closing;                       // asked to close; it may want to ask something
static bool refresh_wanted = true, refresh_pending, appbar, fullscreen;
static RECT old_work_area;
static int shown_minute = -1;

static int scaled(int v) { return MulDiv(v, (int)dpi, 96); }

// ---- pinned apps -----------------------------------------------------------

static void shortcut_info(const wchar_t *file, wchar_t exe[MAX_PATH]) {
    IShellLinkW *link = NULL;
    IPersistFile *loader = NULL;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW,
                                (void **)&link)))
        return;
    if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&loader))) {
        if (SUCCEEDED(IPersistFile_Load(loader, file, STGM_READ)))
            IShellLinkW_GetPath(link, exe, MAX_PATH, NULL, 0);
        IPersistFile_Release(loader);
    }
    IShellLinkW_Release(link);
}

static HBITMAP item_image(IShellItemImageFactory *item) {
    HBITMAP image = NULL;
    SIZE size = { scaled(ICON), scaled(ICON) };
    if (FAILED(IShellItemImageFactory_GetImage(item, size, SIIGBF_ICONONLY, &image))) return NULL;
    fix_alpha(image);
    return image;
}

// A pin is a shortcut file or, for Store apps, an entry of the Apps folder.
static void add_pin(PCIDLIST_ABSOLUTE id) {
    IShellItem2 *item = NULL;
    if (pin_count == MAX_PINS ||
        FAILED(SHCreateItemFromIDList(id, &IID_IShellItem2, (void **)&item)))
        return;
    struct pin *pin = &pins[pin_count];
    *pin = (struct pin){ 0 };
    PWSTR text = NULL;
    if (SUCCEEDED(IShellItem2_GetString(item, &AUMID_KEY, &text)) && text) {
        wcsncpy(pin->aumid, text, 259);
        CoTaskMemFree(text);
    }
    text = NULL;
    if (SUCCEEDED(IShellItem2_GetDisplayName(item, SIGDN_FILESYSPATH, &text)) && text) {
        if (_wcsicmp(PathFindExtensionW(text), L".lnk") == 0) shortcut_info(text, pin->exe);
        else wcsncpy(pin->exe, text, MAX_PATH - 1);
        CoTaskMemFree(text);
    } else if (!pin->aumid[0] &&
               SUCCEEDED(IShellItem2_GetDisplayName(item, SIGDN_PARENTRELATIVEPARSING, &text))) {
        wcsncpy(pin->aumid, text, 259);
        CoTaskMemFree(text);
    }
    text = NULL;
    if (SUCCEEDED(IShellItem2_GetDisplayName(item, SIGDN_NORMALDISPLAY, &text)) && text) {
        wcsncpy(pin->name, text, 127);
        if (_wcsicmp(PathFindExtensionW(pin->name), L".lnk") == 0) *PathFindExtensionW(pin->name) = L'\0';
        CoTaskMemFree(text);
    }
    // File Explorer's shortcut points at a folder, not at a program.
    if (_wcsicmp(pin->aumid, L"Microsoft.Windows.Explorer") == 0 &&
        GetWindowsDirectoryW(pin->exe, MAX_PATH - 16))
        wcscat(pin->exe, L"\\explorer.exe");
    IShellItemImageFactory *factory = NULL;
    if (SUCCEEDED(IShellItem2_QueryInterface(item, &IID_IShellItemImageFactory, (void **)&factory))) {
        pin->image = item_image(factory);
        IShellItemImageFactory_Release(factory);
    }
    IShellItem2_Release(item);
    pin->id = ILCloneFull(id);
    if (pin->id) pin_count++;
    else if (pin->image) DeleteObject(pin->image);
}

// Whether `size` bytes hold one complete item list.
static bool whole_list(const BYTE *data, DWORD size) {
    DWORD at = 0;
    while (at + 2 <= size) {
        WORD len = (WORD)(data[at] | data[at + 1] << 8);
        if (len == 0) return true;
        if (len < 2) return false;
        at += len;
    }
    return false;
}

#define TASKBAND L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Taskband"

// Windows keeps the pins, in order, as a list of [0][size][item list] ended by 0xFF.
static void read_taskband(void) {
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, TASKBAND, L"Favorites", RRF_RT_REG_BINARY, NULL, NULL,
                     &size) != ERROR_SUCCESS || size == 0 || size > (1 << 20))
        return;
    BYTE *data = malloc(size);
    if (data && RegGetValueW(HKEY_CURRENT_USER, TASKBAND, L"Favorites", RRF_RT_REG_BINARY, NULL,
                             data, &size) == ERROR_SUCCESS) {
        for (DWORD at = 0; at + 5 <= size && data[at] == 0;) {
            DWORD len;
            memcpy(&len, data + at + 1, 4);
            at += 5;
            if (len < 2 || len > size - at || !whole_list(data + at, len)) break;
            add_pin((PCIDLIST_ABSOLUTE)(data + at));
            at += len;
        }
    }
    free(data);
}

// Used when the registry list cannot be read: the pinned shortcuts, by name.
static void read_pinned_folder(void) {
    wchar_t folder[MAX_PATH], path[MAX_PATH * 2];
    PWSTR roaming = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_RoamingAppData, 0, NULL, &roaming))) return;
    swprintf(folder, MAX_PATH,
             L"%ls\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar", roaming);
    CoTaskMemFree(roaming);
    swprintf(path, MAX_PATH * 2, L"%ls\\*.lnk", folder);
    WIN32_FIND_DATAW found;
    HANDLE find = FindFirstFileW(path, &found);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        PIDLIST_ABSOLUTE id = NULL;
        swprintf(path, MAX_PATH * 2, L"%ls\\%ls", folder, found.cFileName);
        if (SUCCEEDED(SHParseDisplayName(path, NULL, &id, 0, NULL))) {
            add_pin(id);
            CoTaskMemFree(id);
        }
    } while (FindNextFileW(find, &found));
    FindClose(find);
}

// Reads the pins again only when Windows has changed them.
static void load_pins(void) {
    HKEY key = NULL;
    FILETIME changed = { 0 };
    if (RegOpenKeyExW(HKEY_CURRENT_USER, TASKBAND, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &changed);
        RegCloseKey(key);
    }
    static bool loaded;
    if (loaded && CompareFileTime(&changed, &pins_changed) == 0) return;
    loaded = true;
    pins_changed = changed;
    button_count = 0;  // they point at the pins being replaced
    for (int i = 0; i < pin_count; i++) {
        CoTaskMemFree(pins[i].id);
        if (pins[i].image) DeleteObject(pins[i].image);
    }
    pin_count = 0;
    read_taskband();
    if (pin_count == 0) read_pinned_folder();
}

// ---- open windows ----------------------------------------------------------

// The windows Windows itself would put on the taskbar.
static bool belongs_on_bar(HWND w) {
    if (w == bar || !IsWindowVisible(w) || GetWindowTextLengthW(w) == 0) return false;
    LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    if (!(ex & WS_EX_APPWINDOW) && (GetWindow(w, GW_OWNER) || (ex & WS_EX_NOACTIVATE))) return false;
    DWORD cloaked = 0;  // suspended Store apps and other virtual desktops
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked)
        return false;
    wchar_t name[32] = L"";
    GetClassNameW(w, name, 32);
    return wcscmp(name, L"Progman") != 0;
}

static void describe(struct open *o) {
    o->aumid[0] = o->exe[0] = o->title[0] = L'\0';
    GetWindowTextW(o->window, o->title, 128);
    IPropertyStore *store = NULL;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(o->window, &IID_IPropertyStore, (void **)&store))) {
        PROPVARIANT value;
        PropVariantInit(&value);
        if (SUCCEEDED(IPropertyStore_GetValue(store, &AUMID_KEY, &value)) && value.vt == VT_LPWSTR)
            wcsncpy(o->aumid, value.pwszVal, 259);
        PropVariantClear(&value);
        IPropertyStore_Release(store);
    }
    DWORD pid = 0, size = MAX_PATH;
    GetWindowThreadProcessId(o->window, &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
        if (!QueryFullProcessImageNameW(process, 0, o->exe, &size)) o->exe[0] = L'\0';
        // Store and Xbox apps (WhatsApp, Minecraft) carry their id on the process.
        UINT32 room = 260;
        if (!o->aumid[0] && GetApplicationUserModelId(process, &room, o->aumid) != ERROR_SUCCESS)
            o->aumid[0] = L'\0';
        CloseHandle(process);
    }
    // One host shows many Store apps; only their ids tell them apart.
    if (_wcsicmp(PathFindFileNameW(o->exe), L"ApplicationFrameHost.exe") == 0) o->exe[0] = L'\0';
}

static int find_open(HWND w) {
    for (int i = 0; i < open_count; i++)
        if (opened[i].window == w) return i;
    return -1;
}

static BOOL CALLBACK collect(HWND w, LPARAM lp) {
    (void)lp;
    if (open_count < MAX_OPEN && find_open(w) < 0 && belongs_on_bar(w)) {
        struct open *o = &opened[open_count];
        *o = (struct open){ .window = w };
        describe(o);
        open_count++;
    }
    return TRUE;
}

// Some apps set their identity a moment after showing their window, so it is read every
// time, and once more shortly after a window appears.
static void load_windows(void) {
    int kept = 0;
    for (int i = 0; i < open_count; i++) {
        if (!IsWindow(opened[i].window) || !belongs_on_bar(opened[i].window)) continue;
        opened[kept] = opened[i];
        describe(&opened[kept++]);
    }
    open_count = kept;
    EnumWindows(collect, 0);
    if (open_count > kept) SetTimer(bar, LATE_TIMER, 2000, NULL);
}

// ---- icons of apps that are not pinned -------------------------------------

static void forget_images(void) {
    for (int i = 0; i < image_count; i++) {
        if (images[i].bitmap) DeleteObject(images[i].bitmap);
        if (images[i].icon) DestroyIcon(images[i].icon);
    }
    image_count = 0;
}

static HBITMAP path_image(const wchar_t *path) {
    IShellItemImageFactory *item = NULL;
    HBITMAP image = NULL;
    if (path[0] && SUCCEEDED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItemImageFactory,
                                                         (void **)&item))) {
        image = item_image(item);
        IShellItemImageFactory_Release(item);
    }
    return image;
}

static HBITMAP app_image(const wchar_t *aumid) {
    IShellItemImageFactory *item = NULL;
    HBITMAP image = NULL;
    if (aumid[0] && SUCCEEDED(SHCreateItemInKnownFolder(&FOLDERID_AppsFolder, 0, aumid,
                                                        &IID_IShellItemImageFactory,
                                                        (void **)&item))) {
        image = item_image(item);
        IShellItemImageFactory_Release(item);
    }
    return image;
}

// The icon the window itself shows. A copy, since it dies with its app.
static HICON window_icon(HWND w) {
    DWORD_PTR icon = 0;
    const WPARAM kinds[3] = { ICON_BIG, ICON_SMALL2, ICON_SMALL };
    for (int i = 0; !icon && i < 3; i++)
        SendMessageTimeoutW(w, WM_GETICON, kinds[i], 0, SMTO_ABORTIFHUNG, 100, &icon);
    if (!icon) icon = GetClassLongPtrW(w, GCLP_HICON);
    if (!icon) icon = GetClassLongPtrW(w, GCLP_HICONSM);
    return icon ? CopyIcon((HICON)icon) : NULL;
}

// Best first: the installed app's own icon, the window's, the program file's. Nothing is
// remembered when all fail, so a later repaint tries again.
static const struct image *image_for(const struct open *o) {
    const wchar_t *key = o->aumid[0] ? o->aumid : o->exe;
    for (int i = 0; i < image_count; i++)
        if (_wcsnicmp(images[i].key, key, MAX_PATH - 1) == 0) return &images[i];
    struct image next = { 0 };
    wcsncpy(next.key, key, MAX_PATH - 1);
    next.bitmap = app_image(o->aumid);
    if (!next.bitmap) next.icon = window_icon(o->window);
    if (!next.bitmap && !next.icon) next.bitmap = path_image(o->exe);
    if (!next.bitmap && !next.icon) return NULL;
    if (image_count == MAX_ICONS) forget_images();
    images[image_count] = next;
    return &images[image_count++];
}

// ---- which window is in front ----------------------------------------------

// An app's dialogs and helper windows count as the app.
static bool in_front(HWND w) {
    HWND front = GetForegroundWindow();
    if (!front || front == bar) front = last_active;  // clicking the bar may leave none
    return front && GetAncestor(front, GA_ROOTOWNER) == GetAncestor(w, GA_ROOTOWNER);
}

// ---- painting --------------------------------------------------------------

static RECT button_rect(int i) {
    RECT client;
    GetClientRect(bar, &client);
    int room = client.right - scaled(CLOCK_W);
    int width = scaled(BUTTON_W);
    if (button_count && width * button_count > room) width = room / button_count;
    DWORD align = 1, size = sizeof align;  // Windows 11 centres unless told otherwise
    static DWORD centred = 2;
    if (centred == 2) {
        RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                     L"TaskbarAl", RRF_RT_REG_DWORD, NULL, &align, &size);
        centred = align != 0;
    }
    int left = centred ? (client.right - width * button_count) / 2 : scaled(4);
    if (left + width * button_count > room) left = room - width * button_count;
    if (left < 0) left = 0;
    RECT r = { left + i * width, 0, left + (i + 1) * width, client.bottom };
    return r;
}

static void box(HDC dc, int left, int top, int right, int bottom, COLORREF color, int round) {
    HBRUSH brush = CreateSolidBrush(color);
    HGDIOBJ old_brush = SelectObject(dc, brush), old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, left, top, right + 1, bottom + 1, round, round);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(brush);
}

static void draw_image(HDC dc, HBITMAP bitmap, HICON icon, int x, int y) {
    int size = scaled(ICON);
    BITMAP b;
    if (bitmap && GetObjectW(bitmap, sizeof b, &b)) {
        HDC source = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(source, bitmap);
        BLENDFUNCTION f = { AC_SRC_OVER, 0, 255, b.bmBitsPixel == 32 ? AC_SRC_ALPHA : 0 };
        AlphaBlend(dc, x, y, size, size, source, 0, 0, b.bmWidth, abs(b.bmHeight), f);
        SelectObject(source, old);
        DeleteDC(source);
    } else {
        if (!icon) icon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
        DrawIconEx(dc, x, y, icon, size, size, 0, NULL, DI_NORMAL);
    }
}

static void paint_button(HDC dc, int i) {
    const struct button *b = &buttons[i];
    RECT r = button_rect(i);
    bool current = false;
    for (int k = 0; k < b->count; k++) current = current || in_front(b->windows[k]);
    if (i == hot || current)
        box(dc, r.left + scaled(2), scaled(4), r.right - scaled(2), r.bottom - scaled(4),
            i == hot ? RGB(62, 62, 68) : RGB(50, 50, 56), scaled(8));
    int x = (r.left + r.right - scaled(ICON)) / 2, y = (r.bottom - scaled(ICON)) / 2 - scaled(1);
    // A pin whose icon did not load gets another chance.
    if (b->pin >= 0 && !pins[b->pin].image) {
        pins[b->pin].image = app_image(pins[b->pin].aumid);
        if (!pins[b->pin].image) pins[b->pin].image = path_image(pins[b->pin].exe);
    }
    if (b->pin >= 0 && pins[b->pin].image) {
        draw_image(dc, pins[b->pin].image, NULL, x, y);
    } else if (b->count) {
        int at = find_open(b->windows[0]);
        const struct image *image = at >= 0 ? image_for(&opened[at]) : NULL;
        draw_image(dc, image ? image->bitmap : NULL, image ? image->icon : NULL, x, y);
    } else {
        draw_image(dc, NULL, NULL, x, y);
    }
    if (!b->count) return;
    // A line under open apps; a second, short one when several windows are grouped.
    int middle = (r.left + r.right) / 2, half = scaled(current ? 8 : 3), top = r.bottom - scaled(6);
    COLORREF color = current ? RGB(76, 194, 255) : RGB(150, 150, 155);
    int shift = b->count > 1 ? scaled(3) : 0;
    box(dc, middle - half - shift, top, middle + half - shift, top + scaled(3), color, scaled(3));
    if (b->count > 1)
        box(dc, middle + half - shift + scaled(2), top, middle + half + shift + scaled(2),
            top + scaled(3), color, scaled(3));
}

static RECT clock_rect(void) {
    RECT r;
    GetClientRect(bar, &r);
    r.left = r.right - scaled(CLOCK_W);
    return r;
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    RECT client;
    GetClientRect(hwnd, &client);
    HDC screen = BeginPaint(hwnd, &ps);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP buffer = CreateCompatibleBitmap(screen, client.right, client.bottom);
    HGDIOBJ old = SelectObject(dc, buffer);
    HGDIOBJ old_font = SelectObject(dc, font);
    HBRUSH back = CreateSolidBrush(RGB(28, 28, 32));
    FillRect(dc, &client, back);
    DeleteObject(back);
    for (int i = 0; i < button_count; i++) paint_button(dc, i);

    wchar_t time[32] = L"", date[32] = L"";
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, NULL, NULL, time, 32);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, NULL, NULL, date, 32, NULL);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT r = clock_rect();
    r.right -= scaled(10);
    RECT upper = { r.left, scaled(6), r.right, r.bottom / 2 + scaled(1) };
    RECT lower = { r.left, r.bottom / 2 + scaled(1), r.right, r.bottom - scaled(5) };
    DrawTextW(dc, time, -1, &upper, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(dc, date, -1, &lower, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    BitBlt(screen, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_font);
    SelectObject(dc, old);
    DeleteObject(buffer);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

// ---- menus -----------------------------------------------------------------

struct row { wchar_t text[120]; };

static UINT show_menu(struct row *rows, const UINT *ids, int count, int x) {
    HMENU menu = CreatePopupMenu();
    HBRUSH back = CreateSolidBrush(RGB(44, 44, 44));
    for (int i = 0; i < count; i++) {
        MENUITEMINFOW info = { .cbSize = sizeof info, .fMask = MIIM_FTYPE | MIIM_ID | MIIM_DATA,
                               .fType = MFT_OWNERDRAW, .wID = ids[i],
                               .dwItemData = (ULONG_PTR)&rows[i] };
        InsertMenuItemW(menu, (UINT)i, TRUE, &info);
    }
    MENUINFO look = { .cbSize = sizeof look, .fMask = MIM_BACKGROUND | MIM_STYLE,
                      .dwStyle = MNS_NOCHECK, .hbrBack = back };
    SetMenuInfo(menu, &look);
    RECT r;
    GetWindowRect(bar, &r);
    HWND before = GetForegroundWindow();
    SetForegroundWindow(bar);
    UINT id = (UINT)TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_BOTTOMALIGN | TPM_CENTERALIGN,
                                     x, r.top, bar, NULL);
    PostMessageW(bar, WM_NULL, 0, 0);
    if (!id && before) SetForegroundWindow(before);
    DestroyMenu(menu);
    DeleteObject(back);
    SetTimer(bar, TRIM_TIMER, 3000, NULL);
    return id;
}

static void draw_row(const DRAWITEMSTRUCT *d) {
    const struct row *row = (const struct row *)d->itemData;
    RECT r = d->rcItem;
    HBRUSH back = CreateSolidBrush(d->itemState & ODS_SELECTED ? RGB(62, 62, 62) : RGB(44, 44, 44));
    FillRect(d->hDC, &r, back);
    DeleteObject(back);
    HGDIOBJ old = SelectObject(d->hDC, font);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, RGB(255, 255, 255));
    r.left += scaled(14);
    r.right -= scaled(14);
    DrawTextW(d->hDC, row->text, -1, &r, DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(d->hDC, old);
}

// ---- bringing windows forward ----------------------------------------------

static void activate(HWND w) {
    if (IsIconic(w)) ShowWindowAsync(w, SW_RESTORE);
    HWND target = GetLastActivePopup(w);
    if (!IsWindowVisible(target)) target = w;
    // Windows sometimes refuses this, above all around programs run as administrator;
    // the task switcher's own call gets through in more cases.
    if (!SetForegroundWindow(target) || GetForegroundWindow() != target)
        SwitchToThisWindow(target, TRUE);
}

// ---- programs run as administrator -----------------------------------------

// Windows does not let a normal program minimize or close their windows. Rather than running
// the whole bar (and all it opens) as administrator, a second copy is, which does only that.

// Whether a process runs with administrator rights. Being denied a look means it does.
static bool elevated(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), token = NULL;
    TOKEN_ELEVATION level = { 0 };
    DWORD size = 0;
    bool high = true;
    if (process && OpenProcessToken(process, TOKEN_QUERY, &token) &&
        GetTokenInformation(token, TokenElevation, &level, sizeof level, &size))
        high = level.TokenIsElevated != 0;
    if (token) CloseHandle(token);
    if (process) CloseHandle(process);
    return high;
}

// `action` is SC_MINIMIZE or SC_CLOSE.
static void ask_elevated(HWND w, WPARAM action) {
    HWND helper = FindWindowExW(HWND_MESSAGE, NULL, L"BloodyMinimizer", NULL);
    if (helper) {
        PostMessageW(helper, WM_PUT_AWAY, (WPARAM)w, (LPARAM)action);
        return;
    }
    if (helper_refused) return;
    wchar_t exe[MAX_PATH], args[80];
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return;
    swprintf(args, 80, L"--bd-minimizer %lu %llu %llu", GetCurrentProcessId(),
             (unsigned long long)(uintptr_t)w, (unsigned long long)action);
    SHELLEXECUTEINFOW run = { .cbSize = sizeof run, .lpVerb = L"runas", .lpFile = exe,
                              .lpParameters = args, .nShow = SW_HIDE };
    if (!ShellExecuteExW(&run)) helper_refused = true;  // asked once per session
}

static bool out_of_reach(HWND w) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    return elevated(pid) && !elevated(GetCurrentProcessId());
}

static void minimize(HWND w) {
    last_active = NULL;
    if (out_of_reach(w)) ask_elevated(w, SC_MINIMIZE);
    else ShowWindowAsync(w, SW_MINIMIZE);
}

static void close_window(HWND w) {
    if (out_of_reach(w)) ask_elevated(w, SC_CLOSE);
    else PostMessageW(w, WM_SYSCOMMAND, SC_CLOSE, 0);
    closing = w;
    SetTimer(bar, CLOSE_TIMER, 600, NULL);
}

static void put_away(HWND w, WPARAM action) {
    if (!IsWindow(w)) return;
    if (action == SC_MINIMIZE) ShowWindowAsync(w, SW_MINIMIZE);
    if (action == SC_CLOSE) PostMessageW(w, WM_SYSCOMMAND, SC_CLOSE, 0);
}

static LRESULT CALLBACK minimizer_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PUT_AWAY) {
        put_away((HWND)wp, (WPARAM)lp);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// The whole life of the helper: do what the bar asks, and leave when the bar does.
static void minimizer_main(const wchar_t *args) {
    wchar_t *next = NULL;
    DWORD pid = wcstoul(args, &next, 10);
    HWND first = (HWND)(uintptr_t)wcstoull(next, &next, 10);
    WPARAM action = (WPARAM)wcstoull(next, NULL, 10);
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, pid);
    FreeConsole();
    WNDCLASSEXW wc = { .cbSize = sizeof wc, .lpfnWndProc = minimizer_proc,
                       .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"BloodyMinimizer" };
    RegisterClassExW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL,
                                  wc.hInstance, NULL);
    if (!parent || !window) return;
    ChangeWindowMessageFilterEx(window, WM_PUT_AWAY, MSGFLT_ALLOW, NULL);  // the bar is not elevated
    PostMessageW(window, WM_PUT_AWAY, (WPARAM)first, (LPARAM)action);
    while (MsgWaitForMultipleObjects(1, &parent, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    }
}

// ---- window previews -------------------------------------------------------

// Cards above a button: title, close button and a live picture of each window. Windows
// draws the pictures itself (DWM thumbnails), so no images are kept here.

enum { CARD_W = 224, CARD_TITLE = 32, CARD_THUMB = 126, CARD_PAD = 8 };

static HWND preview;
static HFONT glyphs;
static HWND shown_windows[MAX_PER_BUTTON];
static HTHUMBNAIL thumbs[MAX_PER_BUTTON];
static bool thumb_empty[MAX_PER_BUTTON];   // nothing to show: the icon stands in
static int shown_count, card_width, card_hot = -1, away;
static bool close_hot;

static void drop_thumbs(void) {
    for (int i = 0; i < shown_count; i++) {
        if (thumbs[i]) DwmUnregisterThumbnail(thumbs[i]);
        thumbs[i] = NULL;
    }
    shown_count = 0;
}

static void hide_preview(void) {
    KillTimer(bar, HOVER_TIMER);
    KillTimer(bar, WATCH_TIMER);
    if (!shown_count) return;
    drop_thumbs();
    card_hot = -1;
    ShowWindow(preview, SW_HIDE);
    SetTimer(bar, TRIM_TIMER, 3000, NULL);
}

static RECT card_rect(int i) {
    RECT r = { i * card_width, 0, (i + 1) * card_width,
               scaled(CARD_TITLE + CARD_THUMB + 2 * CARD_PAD) };
    return r;
}

static RECT close_rect(int i) {
    RECT card = card_rect(i);
    RECT r = { card.right - scaled(34), scaled(5), card.right - scaled(6), scaled(33) };
    return r;
}

static RECT thumb_area(int i) {
    RECT card = card_rect(i);
    RECT r = { card.left + scaled(CARD_PAD), scaled(CARD_PAD + CARD_TITLE),
               card.right - scaled(CARD_PAD), card.bottom - scaled(CARD_PAD) };
    return r;
}

// Fits the window's picture in its card, keeping its shape.
static void place_thumb(int i) {
    thumb_empty[i] = true;
    SIZE size = { 0, 0 };
    if (!thumbs[i] || FAILED(DwmQueryThumbnailSourceSize(thumbs[i], &size))) return;
    RECT area = thumb_area(i);
    int w = area.right - area.left, h = area.bottom - area.top;
    // A minimized window may offer only the strip of its title bar.
    if (size.cx <= 0 || size.cy < scaled(48)) return;
    int fit_w = w, fit_h = MulDiv(size.cy, w, size.cx);
    if (fit_h > h) {
        fit_h = h;
        fit_w = MulDiv(size.cx, h, size.cy);
    }
    DWM_THUMBNAIL_PROPERTIES p = { .dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE |
                                              DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY,
                                   .opacity = 255, .fVisible = TRUE,
                                   .fSourceClientAreaOnly = FALSE };
    p.rcDestination.left = area.left + (w - fit_w) / 2;
    p.rcDestination.top = area.top + (h - fit_h) / 2;
    p.rcDestination.right = p.rcDestination.left + fit_w;
    p.rcDestination.bottom = p.rcDestination.top + fit_h;
    thumb_empty[i] = FAILED(DwmUpdateThumbnailProperties(thumbs[i], &p));
}

// Shows the cards for the windows of button `index`.
static void show_preview(int index) {
    KillTimer(bar, HOVER_TIMER);
    if (index < 0 || index >= button_count || !buttons[index].count) {
        hide_preview();
        return;
    }
    const struct button *b = &buttons[index];
    drop_thumbs();
    shown_count = b->count;
    memcpy(shown_windows, b->windows, (size_t)b->count * sizeof *shown_windows);
    int screen = GetSystemMetrics(SM_CXSCREEN);
    card_width = scaled(CARD_W);
    if (card_width * shown_count > screen) card_width = screen / shown_count;
    int width = card_width * shown_count;
    RECT button = button_rect(index), strip;
    POINT middle = { (button.left + button.right) / 2, 0 };
    ClientToScreen(bar, &middle);
    GetWindowRect(bar, &strip);
    int left = middle.x - width / 2, height = card_rect(0).bottom;
    if (left + width > screen) left = screen - width;
    if (left < 0) left = 0;
    SetWindowPos(preview, HWND_TOPMOST, left, strip.top - height, width, height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    for (int i = 0; i < shown_count; i++) {
        if (SUCCEEDED(DwmRegisterThumbnail(preview, shown_windows[i], &thumbs[i]))) place_thumb(i);
        else thumb_empty[i] = true;
    }
    card_hot = -1;
    away = 0;
    InvalidateRect(preview, NULL, FALSE);
    SetTimer(bar, WATCH_TIMER, 150, NULL);
}

// Which button has the windows on show, or -1.
static int preview_button(void) {
    for (int i = 0; i < button_count; i++)
        for (int k = 0; k < buttons[i].count; k++)
            for (int j = 0; j < shown_count; j++)
                if (buttons[i].windows[k] == shown_windows[j]) return i;
    return -1;
}

// After the buttons are rebuilt: windows may have opened, closed or been renamed.
static void refresh_preview(void) {
    if (!shown_count) return;
    int i = preview_button();
    if (i < 0) {
        hide_preview();
    } else if (buttons[i].count != shown_count ||
               memcmp(buttons[i].windows, shown_windows, (size_t)shown_count * sizeof *shown_windows)) {
        show_preview(i);
    } else {
        InvalidateRect(preview, NULL, FALSE);
    }
}

// Closes the cards once the pointer has left both them and their button.
static void watch_pointer(void) {
    POINT p;
    RECT cards;
    GetCursorPos(&p);
    GetWindowRect(preview, &cards);
    bool inside = PtInRect(&cards, p);
    int i = preview_button();
    if (!inside && i >= 0) {
        RECT r = button_rect(i);
        MapWindowPoints(bar, NULL, (POINT *)&r, 2);
        inside = PtInRect(&r, p);
    }
    away = inside ? 0 : away + 1;
    if (away >= 2 || fullscreen) hide_preview();
}

static void paint_preview(HWND hwnd) {
    PAINTSTRUCT ps;
    RECT client;
    GetClientRect(hwnd, &client);
    HDC screen = BeginPaint(hwnd, &ps);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP buffer = CreateCompatibleBitmap(screen, client.right, client.bottom);
    HGDIOBJ old = SelectObject(dc, buffer);
    HBRUSH back = CreateSolidBrush(RGB(36, 36, 40));
    FillRect(dc, &client, back);
    DeleteObject(back);
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < shown_count; i++) {
        RECT card = card_rect(i);
        if (i == card_hot)
            box(dc, card.left + scaled(2), scaled(2), card.right - scaled(2), card.bottom - scaled(2),
                RGB(58, 58, 64), scaled(8));
        int at = find_open(shown_windows[i]);
        SetTextColor(dc, RGB(255, 255, 255));
        HGDIOBJ old_font = SelectObject(dc, font);
        RECT title = { card.left + scaled(12), scaled(CARD_PAD), card.right - scaled(38),
                       scaled(CARD_PAD + CARD_TITLE - 8) };
        DrawTextW(dc, at >= 0 ? opened[at].title : L"", -1, &title,
                  DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (i == card_hot) {
            RECT x = close_rect(i);
            if (close_hot) box(dc, x.left, x.top, x.right, x.bottom, RGB(196, 43, 28), scaled(6));
            SelectObject(dc, glyphs);
            DrawTextW(dc, L"\xE8BB", 1, &x, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        SelectObject(dc, old_font);
        if (thumb_empty[i] && at >= 0) {
            const struct image *image = image_for(&opened[at]);
            RECT area = thumb_area(i);
            draw_image(dc, image ? image->bitmap : NULL, image ? image->icon : NULL,
                       (area.left + area.right - scaled(ICON)) / 2,
                       (area.top + area.bottom - scaled(ICON)) / 2);
        }
    }
    BitBlt(screen, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(buffer);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK preview_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    int card = card_width > 0 && p.x >= 0 && p.x / card_width < shown_count ? p.x / card_width : -1;
    switch (msg) {
    case WM_PAINT: paint_preview(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        RECT x = card >= 0 ? close_rect(card) : (RECT){ 0 };
        bool over = card >= 0 && PtInRect(&x, p);
        if (card != card_hot || over != close_hot) {
            card_hot = card;
            close_hot = over;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (card >= 0) {
            HWND target = shown_windows[card];
            RECT x = close_rect(card);
            if (PtInRect(&x, p)) {
                close_window(target);
            } else {
                hide_preview();
                activate(target);
            }
        }
        return 0;
    case WM_MBUTTONUP:  // as on Windows' taskbar
        if (card >= 0) close_window(shown_windows[card]);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void create_preview(HINSTANCE instance) {
    WNDCLASSEXW wc = { .cbSize = sizeof wc, .lpfnWndProc = preview_proc, .hInstance = instance,
                       .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                       .lpszClassName = L"BloodyPreview" };
    RegisterClassExW(&wc);
    preview = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                              wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, instance, NULL);
    DWORD rounded = 2;  // DWMWCP_ROUND; ignored before Windows 11
    DwmSetWindowAttribute(preview, 33, &rounded, sizeof rounded);
    glyphs = CreateFontW(-scaled(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                         L"Segoe MDL2 Assets");
}

// ---- clicks ----------------------------------------------------------------

static void click(int i) {
    struct button *b = &buttons[i];
    if (b->count == 0) {
        hide_preview();
        if (b->pin < 0 || b->pin >= pin_count) return;
        SHELLEXECUTEINFOW run = { .cbSize = sizeof run, .fMask = SEE_MASK_IDLIST,
                                  .lpIDList = pins[b->pin].id, .nShow = SW_SHOWNORMAL };
        ShellExecuteExW(&run);
    } else if (b->count == 1) {
        HWND w = b->windows[0];
        hide_preview();
        if (!IsIconic(w) && in_front(w)) minimize(w);
        else activate(w);
    } else {
        show_preview(i);  // several windows: choose one by its picture
    }
}

static void bar_menu(int x) {
    static struct row rows[2] = { { L"Administrador de tareas" }, { L"Salir de BloodyDesktop" } };
    const UINT ids[2] = { MENU_TASKS, MENU_QUIT };
    UINT id = show_menu(rows, ids, 2, x);
    if (id == MENU_TASKS) ShellExecuteW(NULL, NULL, L"taskmgr.exe", NULL, NULL, SW_SHOWNORMAL);
    if (id == MENU_QUIT) {
        HWND desktop = FindWindowW(L"BloodyDesktop", NULL);
        if (desktop) PostMessageW(desktop, WM_QUIT_DESKTOP, 0, 0);
        PostMessageW(bar, WM_CLOSE, 0, 0);
    }
}

static int button_at(POINT p) {
    for (int i = 0; i < button_count; i++) {
        RECT r = button_rect(i);
        if (PtInRect(&r, p)) return i;
    }
    return -1;
}

// ---- the window and its place on screen ------------------------------------

// With Explorer running the bar is an app bar stacked above Windows' own; without it,
// the bar reserves its strip of the screen itself.
static void place(void) {
    int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
    RECT r = { 0, height - scaled(BAR_H), width, height };
    if (appbar) {
        APPBARDATA data = { .cbSize = sizeof data, .hWnd = bar, .uEdge = ABE_BOTTOM, .rc = r };
        SHAppBarMessage(ABM_QUERYPOS, &data);
        data.rc.top = data.rc.bottom - scaled(BAR_H);
        SHAppBarMessage(ABM_SETPOS, &data);
        r = data.rc;
    } else {
        RECT work = { 0, 0, width, r.top };
        SystemParametersInfoW(SPI_SETWORKAREA, 0, &work, SPIF_SENDCHANGE);
    }
    SetWindowPos(bar, fullscreen ? HWND_BOTTOM : HWND_TOPMOST, r.left, r.top, r.right - r.left,
                 r.bottom - r.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void give_back_space(void) {
    if (appbar) {
        APPBARDATA data = { .cbSize = sizeof data, .hWnd = bar };
        SHAppBarMessage(ABM_REMOVE, &data);
    } else {
        SystemParametersInfoW(SPI_SETWORKAREA, 0, &old_work_area, SPIF_SENDCHANGE);
    }
}

// Games and videos that fill the screen go over the bar.
static void check_fullscreen(void) {
    HWND w = GetForegroundWindow();
    RECT r = { 0 };
    wchar_t name[32] = L"";
    if (w) GetClassNameW(w, name, 32);
    bool full = w && w != bar && wcscmp(name, L"BloodyDesktop") != 0 && wcscmp(name, L"Progman") != 0 &&
                wcscmp(name, L"WorkerW") != 0 && GetWindowRect(w, &r) && r.left <= 0 && r.top <= 0 &&
                r.right >= GetSystemMetrics(SM_CXSCREEN) && r.bottom >= GetSystemMetrics(SM_CYSCREEN);
    if (full == fullscreen) return;
    fullscreen = full;
    SetWindowPos(bar, full ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
}

// Windows tells us when windows appear, vanish, are renamed or gain the focus.
static void CALLBACK window_event(HWINEVENTHOOK hook, DWORD event, HWND w, LONG object,
                                  LONG child, DWORD thread, DWORD time) {
    (void)hook, (void)thread, (void)time;
    if (!w || object != OBJID_WINDOW || child != CHILDID_SELF) return;
    if (event == EVENT_SYSTEM_FOREGROUND) {
        check_fullscreen();
        if (w != bar && belongs_on_bar(GetAncestor(w, GA_ROOTOWNER))) last_active = w;
        InvalidateRect(bar, NULL, FALSE);
    }
    int at = find_open(w);
    bool known = at >= 0;
    if (event == EVENT_OBJECT_NAMECHANGE && known) {
        // A new title can be what ties a start-up window to its pin.
        wchar_t title[128] = L"";
        GetWindowTextW(w, title, 128);
        if (wcscmp(title, opened[at].title) == 0) return;
    }
    if (!known && (GetAncestor(w, GA_ROOT) != w || !belongs_on_bar(w))) return;
    if (!refresh_pending) refresh_pending = SetTimer(bar, REFRESH_TIMER, 120, NULL) != 0;
}

static LRESULT CALLBACK bar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    switch (msg) {
    case WM_PAINT: paint(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        int i = button_at(p);
        if (i != hot) {
            hot = i;
            InvalidateRect(hwnd, NULL, FALSE);
            // Once cards are open they follow the pointer at once; the first wait a little.
            KillTimer(hwnd, HOVER_TIMER);
            if (shown_count && i >= 0) show_preview(i);
            else if (i >= 0 && buttons[i].count) SetTimer(hwnd, HOVER_TIMER, 400, NULL);
        }
        TRACKMOUSEEVENT leave = { sizeof leave, TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&leave);
        return 0;
    }
    case WM_MOUSELEAVE:
        KillTimer(hwnd, HOVER_TIMER);
        hot = -1;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        int i = button_at(p);
        if (i >= 0) click(i);
        return 0;
    }
    case WM_RBUTTONUP:
        hide_preview();
        ClientToScreen(hwnd, &p);
        bar_menu(p.x);
        return 0;
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *m = (MEASUREITEMSTRUCT *)lp;
        m->itemWidth = (UINT)scaled(280);
        m->itemHeight = (UINT)scaled(32);
        return TRUE;
    }
    case WM_DRAWITEM: draw_row((const DRAWITEMSTRUCT *)lp); return TRUE;
    case WM_TIMER:
        if (wp == REFRESH_TIMER) {
            KillTimer(hwnd, REFRESH_TIMER);
            refresh_pending = false;
            refresh_wanted = true;
        } else if (wp == HOVER_TIMER) {
            show_preview(hot);
        } else if (wp == WATCH_TIMER) {
            watch_pointer();
        } else if (wp == CLOSE_TIMER) {
            KillTimer(hwnd, CLOSE_TIMER);
            // Still there: it is probably asking whether to save, so show it.
            if (closing && IsWindow(closing) && IsWindowVisible(closing)) {
                hide_preview();
                activate(closing);
            }
            closing = NULL;
        } else if (wp == LATE_TIMER) {
            KillTimer(hwnd, LATE_TIMER);
            refresh_wanted = true;
        } else if (wp == CLOCK_TIMER) {
            SYSTEMTIME now;
            GetLocalTime(&now);
            if (now.wMinute != shown_minute) {
                shown_minute = now.wMinute;
                RECT r = clock_rect();
                InvalidateRect(hwnd, &r, FALSE);
            }
        } else if (wp == TRIM_TIMER) {
            KillTimer(hwnd, TRIM_TIMER);
            CoFreeUnusedLibraries();
            HeapCompact(GetProcessHeap(), 0);
            SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
        }
        return 0;
    case WM_APPBAR:
        if (wp == ABN_POSCHANGED) place();
        if (wp == ABN_FULLSCREENAPP) {
            fullscreen = lp != 0;
            SetWindowPos(hwnd, fullscreen ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
        }
        return 0;
    case WM_DISPLAYCHANGE: place(); InvalidateRect(hwnd, NULL, FALSE); return 0;
    case WM_ENDSESSION: if (wp) give_back_space(); return 0;
    case WM_DESTROY:
        give_back_space();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---- called from Blood -----------------------------------------------------

bool bd_bar_create(void) {
    // Started by minimize_elevated, with administrator rights.
    const wchar_t *helper = wcsstr(GetCommandLineW(), L" --bd-minimizer ");
    if (helper) {
        minimizer_main(helper + wcslen(L" --bd-minimizer "));
        ExitProcess(0);
    }
    if (FindWindowW(L"BloodyTaskbar", NULL)) return false;  // one bar is enough
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(OleInitialize(NULL))) return false;
    dpi = GetDpiForSystem();
    font = CreateFontW(-MulDiv(9, (int)dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    WNDCLASSEXW wc = { .cbSize = sizeof wc, .lpfnWndProc = bar_proc,
                       .hInstance = GetModuleHandleW(NULL),
                       .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                       .lpszClassName = L"BloodyTaskbar" };
    if (!RegisterClassExW(&wc)) return false;
    bar = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, wc.lpszClassName,
                          L"BloodyTaskbar", WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (bar == NULL) return false;
    appbar = FindWindowW(L"Shell_TrayWnd", NULL) != NULL;
    if (appbar) {
        APPBARDATA data = { .cbSize = sizeof data, .hWnd = bar, .uCallbackMessage = WM_APPBAR };
        SHAppBarMessage(ABM_NEW, &data);
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &old_work_area, 0);
        // Without Explorer, minimized windows would pile up as little bars on screen.
        MINIMIZEDMETRICS metrics = { .cbSize = sizeof metrics };
        if (SystemParametersInfoW(SPI_GETMINIMIZEDMETRICS, sizeof metrics, &metrics, 0)) {
            metrics.iArrange |= ARW_HIDE;
            SystemParametersInfoW(SPI_SETMINIMIZEDMETRICS, sizeof metrics, &metrics, 0);
        }
    }
    place();
    create_preview(wc.hInstance);
    const DWORD ranges[4][2] = {
        { EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND },
        { EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE },
        { EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE },
        { EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED },
    };
    for (int i = 0; i < 4; i++)
        SetWinEventHook(ranges[i][0], ranges[i][1], NULL, window_event, 0, 0,
                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    SetTimer(bar, CLOCK_TIMER, 1000, NULL);
    SetTimer(bar, TRIM_TIMER, 3000, NULL);
    FreeConsole();
    return true;
}

// Waits until the buttons must be rebuilt.
uint32_t bd_bar_next(void) {
    MSG msg;
    while (!refresh_wanted) {
        if (GetMessageW(&msg, NULL, 0, 0) <= 0) return BAR_QUIT;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    refresh_wanted = false;
    return BAR_REFRESH;
}

static void add_line(uint8_t *out, size_t cap, size_t *used, const wchar_t *line) {
    int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, (char *)out + *used, (int)(cap - *used),
                                NULL, NULL);
    if (n > 0) *used += (size_t)n - 1;
}

// Tabs and line breaks separate the fields, so none may be inside one.
static void plain(wchar_t *text) {
    for (; *text; text++)
        if (*text == L'\t' || *text == L'\r' || *text == L'\n') *text = L' ';
}

// "id<TAB>program<TAB>name" for each pin, in order.
uint32_t bd_bar_pins(uint8_t *out, size_t cap) {
    load_pins();
    size_t used = 0;
    wchar_t line[760];
    for (int i = 0; i < pin_count; i++) {
        plain(pins[i].name);
        swprintf(line, 760, L"%ls\t%ls\t%ls\n", pins[i].aumid, pins[i].exe, pins[i].name);
        add_line(out, cap, &used, line);
    }
    return (uint32_t)used;
}

// "window<TAB>id<TAB>program<TAB>title" for each window, oldest first.
uint32_t bd_bar_windows(uint8_t *out, size_t cap) {
    load_windows();
    size_t used = 0;
    wchar_t line[800], title[128];
    for (int i = 0; i < open_count; i++) {
        wcscpy(title, opened[i].title);
        plain(title);
        swprintf(line, 800, L"%llu\t%ls\t%ls\t%ls\n",
                 (unsigned long long)(uintptr_t)opened[i].window, opened[i].aumid, opened[i].exe, title);
        add_line(out, cap, &used, line);
    }
    return (uint32_t)used;
}

void bd_bar_begin(void) { button_count = 0; }

void bd_bar_button(int32_t pin) {
    if (button_count < MAX_BUTTONS)
        buttons[button_count++] = (struct button){ .pin = pin < pin_count ? pin : -1 };
}

// Adds a window to the last button.
void bd_bar_window(uint64_t w) {
    if (!button_count) return;
    struct button *b = &buttons[button_count - 1];
    if (b->count < MAX_PER_BUTTON) b->windows[b->count++] = (HWND)(uintptr_t)w;
}

void bd_bar_done(void) {
    if (hot >= button_count) hot = -1;
    check_fullscreen();
    refresh_preview();
    InvalidateRect(bar, NULL, FALSE);
}
