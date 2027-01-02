// The context menu, drawn by us, and the file commands it offers. Included by shell.c.
//
// Menus with other programs' extensions run in a short-lived copy of this program, so their
// DLLs never stay in the desktop's memory.

// ---- menu entries and drawing ----------------------------------------------

enum { MENU_CHECKED = 1, MENU_DISABLED = 2, MAX_ENTRIES = 200, EXT_FIRST = 0x1000,
       EXT_LAST = 0x6FFF, MAX_PATHS = 32000 };
enum { EXT_NONE, EXT_SELECTION, EXT_BACKGROUND };

// parent: index of the submenu entry this one belongs to, or -1.
struct entry {
    wchar_t label[80], hint[24];
    wchar_t glyph;
    uint32_t id, flags;
    int parent;
    bool separator, sub;
    HBITMAP bitmap;                   // an extension's icon, in the helper only
};

// What the desktop hands to the helper process, through shared memory.
struct request {
    POINT point;
    int count, extensions;
    uint32_t result;
    struct entry entries[MAX_ENTRIES];
    wchar_t paths[MAX_PATHS];         // selected files, NUL separated, ended by an empty one
};

static struct entry entries[MAX_ENTRIES];
static int entry_count;
static int open_subs[4], depth;
static HBRUSH menu_brush;
static HFONT menu_font, glyph_font;
static POINT menu_point;              // screen position of the next menu
static IContextMenu2 *native_menu2;   // set in the helper while extensions are loaded
static IContextMenu3 *native_menu3;

static bool ours(ULONG_PTR data) {
    return data >= (ULONG_PTR)entries && data < (ULONG_PTR)(entries + MAX_ENTRIES);
}

static struct entry *add_entry(uint32_t id, uint32_t flags, int parent) {
    if (entry_count == MAX_ENTRIES) return NULL;
    struct entry *e = &entries[entry_count++];
    *e = (struct entry){ .id = id, .flags = flags, .parent = parent, .separator = id == 0 };
    return e;
}

static void measure_entry(MEASUREITEMSTRUCT *m) {
    struct entry *e = (struct entry *)m->itemData;
    m->itemWidth = (UINT)scaled(290);
    m->itemHeight = (UINT)scaled(e->separator ? 9 : 32);
}

static void glyph_at(HDC dc, wchar_t glyph, RECT r) {
    HGDIOBJ old = SelectObject(dc, glyph_font);
    DrawTextW(dc, &glyph, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);
}

static void draw_entry(const DRAWITEMSTRUCT *d) {
    const struct entry *e = (const struct entry *)d->itemData;
    HDC dc = d->hDC;
    RECT r = d->rcItem;
    FillRect(dc, &r, menu_brush);
    if (e->separator) {
        RECT line = { r.left + scaled(8), (r.top + r.bottom) / 2, r.right - scaled(8),
                      (r.top + r.bottom) / 2 + 1 };
        HBRUSH grey = CreateSolidBrush(RGB(70, 70, 70));
        FillRect(dc, &line, grey);
        DeleteObject(grey);
        return;
    }
    bool off = e->flags & MENU_DISABLED;
    if ((d->itemState & ODS_SELECTED) && !off) {
        HBRUSH hover = CreateSolidBrush(RGB(62, 62, 62));
        HGDIOBJ old_brush = SelectObject(dc, hover), old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, r.left + scaled(4), r.top + 1, r.right - scaled(4) + 1, r.bottom, scaled(8),
                  scaled(8));
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
        DeleteObject(hover);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, off ? RGB(120, 120, 120) : RGB(255, 255, 255));
    RECT icon = { r.left + scaled(8), r.top, r.left + scaled(36), r.bottom };
    BITMAP size;
    if (e->bitmap && GetObjectW(e->bitmap, sizeof size, &size)) {
        HDC source = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(source, e->bitmap);
        BLENDFUNCTION f = { AC_SRC_OVER, 0, 255, size.bmBitsPixel == 32 ? AC_SRC_ALPHA : 0 };
        AlphaBlend(dc, r.left + scaled(14), (r.top + r.bottom - scaled(16)) / 2, scaled(16),
                   scaled(16), source, 0, 0, size.bmWidth, abs(size.bmHeight), f);
        SelectObject(source, old);
        DeleteDC(source);
    } else if (e->flags & MENU_CHECKED) {
        glyph_at(dc, 0xE73E, icon);
    } else if (e->glyph) {
        glyph_at(dc, e->glyph, icon);
    }

    HGDIOBJ old_font = SelectObject(dc, menu_font);
    RECT text = { r.left + scaled(44), r.top, r.right - scaled(30), r.bottom };
    DrawTextW(dc, e->label, -1, &text, DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SetTextColor(dc, RGB(160, 160, 160));
    text.right = r.right - scaled(14);
    DrawTextW(dc, e->hint, -1, &text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old_font);
    if (e->sub) {
        RECT arrow = { r.right - scaled(28), r.top, r.right - scaled(8), r.bottom };
        glyph_at(dc, 0xE76C, arrow);
        ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);  // hides the system's arrow
    }
}

static HFONT make_font(int size, const wchar_t *face) {
    return CreateFontW(-scaled(size), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

// A popup menu with the entries under `parent`.
static HMENU build_menu(int parent) {
    HMENU menu = CreatePopupMenu();
    for (int i = 0; i < entry_count; i++) {
        struct entry *e = &entries[i];
        if (e->parent != parent) continue;
        MENUITEMINFOW info = { .cbSize = sizeof info,
                               .fMask = MIIM_FTYPE | MIIM_ID | MIIM_DATA | MIIM_STATE,
                               .fType = MFT_OWNERDRAW,
                               .fState = (e->flags & MENU_DISABLED) || e->separator ? MFS_DISABLED
                                                                                    : MFS_ENABLED,
                               .wID = e->id, .dwItemData = (ULONG_PTR)e };
        if (e->sub) {
            info.fMask |= MIIM_SUBMENU;
            info.hSubMenu = build_menu(i);
        }
        InsertMenuItemW(menu, (UINT)GetMenuItemCount(menu), TRUE, &info);
    }
    return menu;
}

// Shows the entries as a menu owned by `owner` and returns the chosen id.
static UINT track(HWND owner) {
    menu_font = make_font(13, L"Segoe UI");
    glyph_font = make_font(15, L"Segoe MDL2 Assets");
    menu_brush = CreateSolidBrush(RGB(44, 44, 44));
    HMENU menu = build_menu(-1);
    MENUINFO look = { .cbSize = sizeof look,
                      .fMask = MIM_BACKGROUND | MIM_STYLE | MIM_APPLYTOSUBMENUS,
                      .dwStyle = MNS_NOCHECK, .hbrBack = menu_brush };
    SetMenuInfo(menu, &look);
    SetForegroundWindow(owner);
    UINT id = (UINT)TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, menu_point.x,
                                     menu_point.y, owner, NULL);
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(menu);
    DeleteObject(menu_font);
    DeleteObject(glyph_font);
    DeleteObject(menu_brush);
    return id;
}

void bd_win_menu_begin(void) {
    entry_count = 0;
    depth = 0;
    open_subs[0] = -1;
}

void bd_win_menu_item(uint32_t id, const uint8_t *label, size_t label_len, const uint8_t *hint,
                      size_t hint_len, uint32_t glyph, uint32_t flags) {
    struct entry *e = add_entry(id, flags, open_subs[depth]);
    if (e == NULL) return;
    to_wide(label, label_len, e->label, 80);
    to_wide(hint, hint_len, e->hint, 24);
    e->glyph = (wchar_t)glyph;
}

void bd_win_menu_separator(void) { add_entry(0, 0, open_subs[depth]); }

void bd_win_menu_open(const uint8_t *label, size_t len, uint32_t glyph) {
    if (depth >= 3) return;
    struct entry *e = add_entry(0, 0, open_subs[depth]);
    if (e == NULL) return;
    e->separator = false;
    e->sub = true;
    e->glyph = (wchar_t)glyph;
    to_wide(label, len, e->label, 80);
    open_subs[++depth] = entry_count - 1;
}

void bd_win_menu_close(void) {
    if (depth > 0) depth--;
}

// ---- the selection as shell objects ----------------------------------------

// Papelera, Este equipo and the like are not files.
static bool is_virtual(const wchar_t *path) { return wcsncmp(path, L"shell:", 6) == 0; }

static int first_selected(void) {
    for (int i = 0; i < icon_count; i++)
        if (icons[i].selected && wcsncmp(icons[i].path, L"shell:", 6) != 0) return i;
    return -1;
}

static bool usable(int i, bool virtual_too) {
    return icons[i].selected && (virtual_too || !is_virtual(icons[i].path));
}

// One array holding every selected item, from either Desktop folder.
static IShellItemArray *selection(bool virtual_too) {
    PIDLIST_ABSOLUTE *ids = calloc((size_t)icon_count + 1, sizeof *ids);
    IShellItemArray *array = NULL;
    UINT n = 0;
    if (ids == NULL) return NULL;
    for (int i = 0; i < icon_count; i++)
        if (usable(i, virtual_too) &&
            SUCCEEDED(SHParseDisplayName(icons[i].path, NULL, &ids[n], 0, NULL)))
            n++;
    if (n > 0) SHCreateShellItemArrayFromIDLists(n, (PCIDLIST_ABSOLUTE_ARRAY)ids, &array);
    for (UINT i = 0; i < n; i++) CoTaskMemFree(ids[i]);
    free(ids);
    return array;
}

static IDataObject *selection_data(bool virtual_too) {
    IShellItemArray *array = selection(virtual_too);
    IDataObject *data = NULL;
    if (array == NULL) return NULL;
    IShellItemArray_BindToHandler(array, NULL, &BHID_DataObject, &IID_IDataObject, (void **)&data);
    IShellItemArray_Release(array);
    return data;
}

static bool desktop_path(wchar_t *out, size_t room) {
    PWSTR path = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Desktop, 0, NULL, &path)) &&
              wcslen(path) < room;
    if (ok) wcscpy(out, path);
    CoTaskMemFree(path);
    return ok;
}

// ---- extensions (helper process only) --------------------------------------

// Windows' own commands, which BloodyDesktop already has or does not want.
static bool standard_verb(const wchar_t *verb) {
    static const wchar_t *list[] = {
        L"open", L"opennewwindow", L"opennewprocess", L"explore", L"find", L"runas", L"runasuser",
        L"cut", L"copy", L"paste", L"pastelink", L"delete", L"rename", L"properties", L"link",
        L"openas", L"undo", L"redo", L"refresh", L"copyaspath", L"PreviousVersions", L"pintohome",
        L"pintostartscreen", L"pintotaskbar", L"taskbarpin", L"NewFolder",
    };
    if (_wcsnicmp(verb, L"Windows.", 8) == 0) return true;
    for (size_t i = 0; i < sizeof list / sizeof *list; i++)
        if (_wcsicmp(verb, list[i]) == 0) return true;
    return false;
}

static bool standard_submenu(const wchar_t *label) {
    static const wchar_t *list[] = {
        L"Nuevo", L"New", L"Enviar a", L"Send to", L"Ver", L"View", L"Ordenar por", L"Sort by",
        L"Agrupar por", L"Group by", L"Dar acceso a", L"Give access to",
        L"Incluir en biblioteca", L"Include in library",
    };
    for (size_t i = 0; i < sizeof list / sizeof *list; i++)
        if (_wcsicmp(label, list[i]) == 0) return true;
    return false;
}

// Copies the extensions' items of `menu` into our entries, under `parent`.
static void copy_extensions(IContextMenu *context, HMENU menu, int parent, int level) {
    int count = GetMenuItemCount(menu);
    for (int i = 0; i < count; i++) {
        wchar_t text[80] = L"", verb[64] = L"";
        MENUITEMINFOW info = { .cbSize = sizeof info,
                               .fMask = MIIM_FTYPE | MIIM_ID | MIIM_STATE | MIIM_SUBMENU |
                                        MIIM_STRING | MIIM_BITMAP,
                               .dwTypeData = text, .cch = 80 };
        if (!GetMenuItemInfoW(menu, (UINT)i, TRUE, &info) || (info.fType & MFT_SEPARATOR)) continue;
        // "&" marks a shortcut letter and a tab starts the key hint.
        int used = 0;
        for (const wchar_t *c = text; *c && *c != L'\t'; c++)
            if (*c != L'&') text[used++] = *c;
        text[used] = L'\0';
        if (used == 0) continue;
        if (info.hSubMenu) {
            if (level >= 2 || (level == 0 && standard_submenu(text))) continue;
        } else if (info.wID >= EXT_FIRST && info.wID <= EXT_LAST) {
            IContextMenu_GetCommandString(context, info.wID - EXT_FIRST, GCS_VERBW, NULL,
                                          (CHAR *)verb, 64);
            if (level == 0 && (standard_verb(verb) || wcsncmp(text, L"Anclar", 6) == 0)) continue;
        } else {
            continue;
        }
        struct entry *e = add_entry(info.hSubMenu ? 0 : info.wID,
                                    info.fState & MFS_DISABLED ? MENU_DISABLED : 0, parent);
        if (e == NULL) return;
        wcscpy(e->label, text);
        e->separator = false;
        // Values up to 11 are Windows' placeholders, not bitmaps.
        if ((INT_PTR)info.hbmpItem > 11) e->bitmap = info.hbmpItem;
        if (info.hSubMenu) {
            e->sub = true;
            int index = entry_count - 1;
            // Some extensions fill their submenu only when it is about to open.
            if (native_menu3)
                IContextMenu3_HandleMenuMsg(native_menu3, WM_INITMENUPOPUP, (WPARAM)info.hSubMenu, i);
            else if (native_menu2)
                IContextMenu2_HandleMenuMsg(native_menu2, WM_INITMENUPOPUP, (WPARAM)info.hSubMenu, i);
            copy_extensions(context, info.hSubMenu, index, level + 1);
        }
    }
}

// Windows' context menu object for the selected files, or for the Desktop itself.
static IContextMenu *shell_context(HWND owner, const wchar_t *paths, int extensions) {
    IContextMenu *context = NULL;
    if (extensions == EXT_BACKGROUND) {
        wchar_t desktop[MAX_PATH];
        IShellFolder *root = NULL, *folder = NULL;
        PIDLIST_ABSOLUTE id = NULL;
        if (desktop_path(desktop, MAX_PATH) && SUCCEEDED(SHParseDisplayName(desktop, NULL, &id, 0, NULL)) &&
            SUCCEEDED(SHGetDesktopFolder(&root)) &&
            SUCCEEDED(IShellFolder_BindToObject(root, (PCUIDLIST_RELATIVE)id, NULL, &IID_IShellFolder,
                                                (void **)&folder)))
            IShellFolder_CreateViewObject(folder, owner, &IID_IContextMenu, (void **)&context);
        if (folder) IShellFolder_Release(folder);
        if (root) IShellFolder_Release(root);
        CoTaskMemFree(id);
        return context;
    }
    // Windows takes files from one folder: those next to the first one.
    const wchar_t *end = wcsrchr(paths, L'\\');
    if (end == NULL) return NULL;
    size_t dir = (size_t)(end - paths) + 1;
    static PIDLIST_ABSOLUTE ids[512];
    static PCUITEMID_CHILD children[512];
    IShellFolder *folder = NULL;
    UINT n = 0;
    for (const wchar_t *path = paths; *path && n < 512; path += wcslen(path) + 1) {
        if (_wcsnicmp(path, paths, dir) != 0 || wcschr(path + dir, L'\\') != NULL ||
            FAILED(SHParseDisplayName(path, NULL, &ids[n], 0, NULL)))
            continue;
        IShellFolder *parent = NULL;
        if (SUCCEEDED(SHBindToParent(ids[n], &IID_IShellFolder, (void **)&parent, &children[n]))) {
            if (folder) IShellFolder_Release(parent);
            else folder = parent;
            n++;
        } else {
            CoTaskMemFree(ids[n]);
        }
    }
    if (folder) {
        IShellFolder_GetUIObjectOf(folder, owner, n, children, &IID_IContextMenu, NULL,
                                   (void **)&context);
        IShellFolder_Release(folder);
    }
    return context;
}

static LRESULT CALLBACK helper_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MEASUREITEM && ours(((MEASUREITEMSTRUCT *)lp)->itemData)) {
        measure_entry((MEASUREITEMSTRUCT *)lp);
        return TRUE;
    }
    if (msg == WM_DRAWITEM && ours(((DRAWITEMSTRUCT *)lp)->itemData)) {
        draw_entry((DRAWITEMSTRUCT *)lp);
        return TRUE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static BOOL CALLBACK any_visible(HWND hwnd, LPARAM found) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd)) *(bool *)found = true;
    return TRUE;
}

// Keeps the helper alive while an extension's command is still working.
static void linger(void) {
    DWORD start = GetTickCount();
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        bool visible = false;
        EnumWindows(any_visible, (LPARAM)&visible);
        if (!visible && GetTickCount() - start > 5000) return;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 200, QS_ALLINPUT);
    }
}

// The whole life of the helper: show the menu, report the choice, run an extension.
static void helper_main(const wchar_t *name) {
    wchar_t done_name[96];
    swprintf(done_name, 96, L"%ls-done", name);
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    HANDLE done = OpenEventW(EVENT_MODIFY_STATE, FALSE, done_name);
    struct request *ask = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof *ask) : NULL;
    if (ask == NULL || done == NULL) return;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(OleInitialize(NULL))) return;
    dpi = GetDpiForSystem();
    WNDCLASSEXW wc = { .cbSize = sizeof wc, .lpfnWndProc = helper_proc,
                       .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"BloodyDesktopMenu" };
    RegisterClassExW(&wc);
    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0,
                                 NULL, NULL, wc.hInstance, NULL);
    entry_count = ask->count;
    memcpy(entries, ask->entries, sizeof(struct entry) * (size_t)entry_count);
    menu_point = ask->point;

    IContextMenu *context = shell_context(owner, ask->paths, ask->extensions);
    HMENU native = CreatePopupMenu();
    if (context && SUCCEEDED(IContextMenu_QueryContextMenu(context, native, 0, EXT_FIRST, EXT_LAST,
                                                           CMF_NORMAL))) {
        IContextMenu_QueryInterface(context, &IID_IContextMenu2, (void **)&native_menu2);
        IContextMenu_QueryInterface(context, &IID_IContextMenu3, (void **)&native_menu3);
        int before = entry_count;
        add_entry(0, 0, -1);
        copy_extensions(context, native, -1, 0);
        if (entry_count == before + 1) entry_count = before;  // nothing to separate
    }
    ShowWindow(owner, SW_SHOW);  // it has no size; Windows needs it to close the menu properly
    UINT id = track(owner);
    ShowWindow(owner, SW_HIDE);
    ask->result = id < EXT_FIRST ? id : 0;
    SetEvent(done);  // the desktop carries on
    if (id >= EXT_FIRST && context) {
        wchar_t desktop[MAX_PATH] = L"";
        char desktop_a[MAX_PATH] = "";
        desktop_path(desktop, MAX_PATH);
        WideCharToMultiByte(CP_ACP, 0, desktop, -1, desktop_a, MAX_PATH, NULL, NULL);
        CMINVOKECOMMANDINFOEX call = { .cbSize = sizeof call,
                                       .fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE,
                                       .hwnd = owner,
                                       .lpVerb = MAKEINTRESOURCEA(id - EXT_FIRST),
                                       .lpVerbW = MAKEINTRESOURCEW(id - EXT_FIRST),
                                       .lpDirectory = desktop_a, .lpDirectoryW = desktop,
                                       .nShow = SW_SHOWNORMAL, .ptInvoke = menu_point };
        IContextMenu_InvokeCommand(context, (CMINVOKECOMMANDINFO *)&call);
        linger();
        OleFlushClipboard();  // keep what an extension copied after we exit
    }
}

// Starts the helper and waits for its answer, still painting the desktop meanwhile.
static UINT ask_helper(int extensions) {
    wchar_t name[64], done_name[96], exe[MAX_PATH], line[MAX_PATH + 128];
    static unsigned turn;
    swprintf(name, 64, L"Local\\BloodyDesktop-%lu-%u", GetCurrentProcessId(), ++turn);
    swprintf(done_name, 96, L"%ls-done", name);
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                    sizeof(struct request), name);
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, done_name);
    struct request *ask = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof *ask) : NULL;
    UINT result = 0;
    bool started = false;
    if (ask && done && GetModuleFileNameW(NULL, exe, MAX_PATH)) {
        ask->point = menu_point;
        ask->extensions = extensions;
        ask->count = entry_count;
        memcpy(ask->entries, entries, sizeof(struct entry) * (size_t)entry_count);
        size_t used = 0;
        for (int i = 0; i < icon_count; i++) {
            if (!usable(i, false)) continue;
            size_t len = wcslen(icons[i].path) + 1;
            if (used + len >= MAX_PATHS) break;
            wmemcpy(ask->paths + used, icons[i].path, len);
            used += len;
        }
        ask->paths[used] = L'\0';
        swprintf(line, MAX_PATH + 128, L"\"%ls\" --bd-menu %ls", exe, name);
        STARTUPINFOW start = { .cb = sizeof start };
        PROCESS_INFORMATION process;
        if (CreateProcessW(exe, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &start,
                           &process)) {
            started = true;
            AllowSetForegroundWindow(process.dwProcessId);
            HANDLE wait[2] = { done, process.hProcess };
            while (MsgWaitForMultipleObjects(2, wait, FALSE, INFINITE, QS_ALLINPUT) ==
                   WAIT_OBJECT_0 + 2) {
                MSG msg;
                while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            result = ask->result;
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
    }
    if (ask) UnmapViewOfFile(ask);
    if (done) CloseHandle(done);
    if (map) CloseHandle(map);
    return started ? result : track(window);  // without a helper, our own items still work
}

uint32_t bd_win_menu_show(uint32_t extensions) {
    return extensions == EXT_NONE ? track(window) : ask_helper((int)extensions);
}

// ---- clipboard -------------------------------------------------------------

static CLIPFORMAT drop_effect_format(void) {
    return (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
}

// Cut and copy, in the format Explorer and other programs understand.
static void to_clipboard(DWORD effect) {
    IDataObject *data = selection_data(false);
    if (data == NULL) return;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, sizeof effect);
    if (memory) {
        *(DWORD *)GlobalLock(memory) = effect;
        GlobalUnlock(memory);
        FORMATETC format = { drop_effect_format(), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medium = { .tymed = TYMED_HGLOBAL, .hGlobal = memory };
        if (FAILED(IDataObject_SetData(data, &format, &medium, TRUE))) GlobalFree(memory);
    }
    if (SUCCEEDED(OleSetClipboard(data))) OleFlushClipboard();
    IDataObject_Release(data);
}

static void copy_paths(void) {
    size_t room = 1;
    for (int i = 0; i < icon_count; i++)
        if (usable(i, false)) room += wcslen(icons[i].path) + 4;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, room * sizeof(wchar_t));
    if (memory == NULL) return;
    wchar_t *out = GlobalLock(memory);
    size_t used = 0;
    out[0] = L'\0';
    for (int i = 0; i < icon_count; i++) {
        if (!usable(i, false)) continue;
        int n = swprintf(out + used, room - used, L"%ls\"%ls\"", used ? L"\r\n" : L"", icons[i].path);
        if (n > 0) used += (size_t)n;
    }
    GlobalUnlock(memory);
    if (OpenClipboard(window)) {
        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
        CloseClipboard();
    } else {
        GlobalFree(memory);
    }
}

bool bd_win_can_paste(void) { return IsClipboardFormatAvailable(CF_HDROP); }

static IFileOperation *file_operation(DWORD flags) {
    IFileOperation *op = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_ALL, &IID_IFileOperation,
                                (void **)&op)))
        return NULL;
    IFileOperation_SetOperationFlags(op, flags);
    IFileOperation_SetOwnerWindow(op, window);
    return op;
}

// To the Recycle Bin, or for good when `forever` (Windows then asks first).
static void delete_selection(bool forever) {
    IShellItemArray *array = selection(false);
    if (array == NULL) return;
    IFileOperation *op = file_operation(forever ? 0 : FOF_ALLOWUNDO);
    if (op) {
        if (SUCCEEDED(IFileOperation_DeleteItems(op, (IUnknown *)array)))
            IFileOperation_PerformOperations(op);
        IFileOperation_Release(op);
    }
    IShellItemArray_Release(array);
}

// Files on the clipboard: their paths, one at a time.
static UINT clipboard_files(IDataObject *data, STGMEDIUM *medium) {
    FORMATETC format = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (FAILED(IDataObject_GetData(data, &format, medium))) return 0;
    return DragQueryFileW((HDROP)medium->hGlobal, 0xFFFFFFFF, NULL, 0);
}

static void make_link(const wchar_t *target, const wchar_t *file) {
    IShellLinkW *link = NULL;
    IPersistFile *saver = NULL;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW,
                                (void **)&link)))
        return;
    IShellLinkW_SetPath(link, target);
    if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&saver))) {
        IPersistFile_Save(saver, file, TRUE);
        IPersistFile_Release(saver);
    }
    IShellLinkW_Release(link);
}

static void paste(bool as_link) {
    IDataObject *data = NULL;
    if (FAILED(OleGetClipboard(&data))) return;
    wchar_t desktop[MAX_PATH], source[MAX_PATH];
    STGMEDIUM files = { 0 };
    UINT count = clipboard_files(data, &files);
    if (count > 0 && desktop_path(desktop, MAX_PATH)) {
        if (as_link) {
            for (UINT i = 0; i < count; i++) {
                if (!DragQueryFileW((HDROP)files.hGlobal, i, source, MAX_PATH)) continue;
                const wchar_t *name = wcsrchr(source, L'\\');
                wchar_t file[MAX_PATH];
                name = name ? name + 1 : source;
                if (swprintf(file, MAX_PATH, L"%ls\\%ls - Acceso directo.lnk", desktop, name) > 0)
                    make_link(source, file);
            }
        } else {
            DWORD effect = DROPEFFECT_COPY;
            FORMATETC format = { drop_effect_format(), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            STGMEDIUM medium = { 0 };
            if (SUCCEEDED(IDataObject_GetData(data, &format, &medium))) {
                DWORD *value = GlobalLock(medium.hGlobal);
                if (value) effect = *value;
                GlobalUnlock(medium.hGlobal);
                ReleaseStgMedium(&medium);
            }
            bool move = effect & DROPEFFECT_MOVE;
            // A copy pasted where it came from gets a new name instead of asking.
            DWORD flags = FOF_ALLOWUNDO;
            if (!move && DragQueryFileW((HDROP)files.hGlobal, 0, source, MAX_PATH)) {
                wchar_t *cut = wcsrchr(source, L'\\');
                if (cut) *cut = L'\0';
                if (_wcsicmp(source, desktop) == 0) flags |= FOF_RENAMEONCOLLISION;
            }
            IShellItem *folder = NULL;
            IFileOperation *op = file_operation(flags);
            if (op && SUCCEEDED(SHCreateItemFromParsingName(desktop, NULL, &IID_IShellItem,
                                                            (void **)&folder))) {
                HRESULT queued_ok = move
                    ? IFileOperation_MoveItems(op, (IUnknown *)data, folder)
                    : IFileOperation_CopyItems(op, (IUnknown *)data, folder);
                if (SUCCEEDED(queued_ok)) IFileOperation_PerformOperations(op);
                if (move && OpenClipboard(window)) {
                    EmptyClipboard();
                    CloseClipboard();
                }
            }
            if (folder) IShellItem_Release(folder);
            if (op) IFileOperation_Release(op);
        }
    }
    if (files.tymed) ReleaseStgMedium(&files);
    IDataObject_Release(data);
}

// ---- other commands --------------------------------------------------------

static void run(const wchar_t *verb, const wchar_t *file, const wchar_t *args, const wchar_t *dir) {
    ShellExecuteW(window, verb, file, args, dir, SW_SHOWNORMAL);
}

static void open_location(const wchar_t *path) {
    wchar_t target[MAX_PATH] = L"", args[MAX_PATH + 16];
    IShellLinkW *link = NULL;
    IPersistFile *loader = NULL;
    // A shortcut points at what it opens.
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW,
                                   (void **)&link))) {
        if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&loader))) {
            if (SUCCEEDED(IPersistFile_Load(loader, path, STGM_READ)))
                IShellLinkW_GetPath(link, target, MAX_PATH, NULL, 0);
            IPersistFile_Release(loader);
        }
        IShellLinkW_Release(link);
    }
    if (swprintf(args, MAX_PATH + 16, L"/select,\"%ls\"", target[0] ? target : path) > 0)
        run(NULL, L"explorer.exe", args, NULL);
}

// Appends text to a PowerShell single-quoted string, doubling anything that would end it.
static bool quote(wchar_t *out, size_t room, size_t *used, const wchar_t *text) {
    if (*used + 2 * wcslen(text) + 4 >= room) return false;
    out[(*used)++] = L'\'';
    for (; *text; text++) {
        // PowerShell also treats the typographic quotes U+2018 to U+201B as quotes.
        if (*text == L'\'' || (*text >= 0x2018 && *text <= 0x201B)) out[(*used)++] = *text;
        out[(*used)++] = *text;
    }
    out[(*used)++] = L'\'';
    out[*used] = L'\0';
    return true;
}

static bool append(wchar_t *out, size_t room, size_t *used, const wchar_t *text) {
    size_t len = wcslen(text);
    if (*used + len + 1 >= room) return false;
    wmemcpy(out + *used, text, len + 1);
    *used += len;
    return true;
}

// Compress-Archive ships with Windows. The ZIP goes on your Desktop, which is always
// writable (the Public one is not), and any error is shown.
static void compress_selection(void) {
    static wchar_t line[32000];
    wchar_t desktop[MAX_PATH], stem[MAX_PATH], zip[MAX_PATH * 2], shell[MAX_PATH + 64];
    int first = -1;
    for (int i = 0; i < icon_count && first < 0; i++)
        if (usable(i, false)) first = i;
    if (first < 0 || !desktop_path(desktop, MAX_PATH)) return;
    const wchar_t *name = wcsrchr(icons[first].path, L'\\');
    if (name == NULL || wcslen(name) >= MAX_PATH) return;
    wcscpy(stem, name + 1);
    wchar_t *dot = wcsrchr(stem, L'.');
    if (dot && dot != stem) *dot = L'\0';
    swprintf(zip, MAX_PATH * 2, L"%ls\\%ls.zip", desktop, stem);
    for (int n = 2; GetFileAttributesW(zip) != INVALID_FILE_ATTRIBUTES && n < 100; n++)
        swprintf(zip, MAX_PATH * 2, L"%ls\\%ls (%d).zip", desktop, stem, n);

    size_t used = 0, room = 32000;
    bool ok = append(line, room, &used, L"powershell.exe -NoProfile -NonInteractive -Command \""
                                        L"try { Compress-Archive -ErrorAction Stop -LiteralPath ");
    bool more = false;
    for (int i = 0; ok && i < icon_count; i++) {
        if (!usable(i, false)) continue;
        if (more) ok = append(line, room, &used, L",");
        ok = ok && quote(line, room, &used, icons[i].path);
        more = true;
    }
    ok = ok && append(line, room, &used, L" -DestinationPath ") && quote(line, room, &used, zip) &&
         append(line, room, &used, L" } catch { (New-Object -ComObject WScript.Shell).Popup("
                                   L"$_.Exception.Message, 0, 'BloodyDesktop') }\"");
    if (!ok) {
        MessageBoxW(window, L"Demasiados archivos para comprimir a la vez.", L"BloodyDesktop", MB_OK);
        return;
    }
    if (!GetSystemDirectoryW(shell, MAX_PATH)) return;
    wcscat(shell, L"\\WindowsPowerShell\\v1.0\\powershell.exe");
    STARTUPINFOW start = { .cb = sizeof start };
    PROCESS_INFORMATION process;
    if (CreateProcessW(shell, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &start,
                       &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    } else {
        MessageBoxW(window, L"No se pudo iniciar PowerShell.", L"BloodyDesktop", MB_OK);
    }
}

void bd_win_command(uint32_t id) {
    int first = first_selected();
    const wchar_t *path = first >= 0 ? icons[first].path : NULL;
    wchar_t desktop[MAX_PATH], args[MAX_PATH + 8];
    switch (id) {
    case CMD_PASTE: paste(false); break;
    case CMD_PASTE_LINK: paste(true); break;
    case CMD_TERMINAL:
        if (desktop_path(desktop, MAX_PATH)) {
            swprintf(args, MAX_PATH + 8, L"-d \"%ls\"", desktop);
            if ((INT_PTR)ShellExecuteW(window, NULL, L"wt.exe", args, NULL, SW_SHOWNORMAL) <= 32)
                run(NULL, L"powershell.exe", NULL, desktop);
        }
        break;
    case CMD_OPEN_WITH:
        if (path) {
            OPENASINFO info = { path, NULL, OAIF_ALLOW_REGISTRATION | OAIF_EXEC };
            SHOpenWithDialog(window, &info);
        }
        break;
    case CMD_RUN_AS_ADMIN: if (path) run(L"runas", path, NULL, NULL); break;
    case CMD_OPEN_LOCATION: if (path) open_location(path); break;
    case CMD_CUT: to_clipboard(DROPEFFECT_MOVE); break;
    case CMD_COPY: to_clipboard(DROPEFFECT_COPY | DROPEFFECT_LINK); break;
    case CMD_DELETE: delete_selection(false); break;
    case CMD_DELETE_FOREVER: delete_selection(true); break;
    case CMD_COMPRESS: compress_selection(); break;
    case CMD_COPY_PATH: copy_paths(); break;
    case CMD_EMPTY_BIN: SHEmptyRecycleBinW(window, NULL, 0); break;
    case CMD_PROPERTIES: {
        IDataObject *data = selection_data(true);
        if (data) {
            SHMultiFileProperties(data, 0);
            IDataObject_Release(data);
        }
        break;
    }
    }
    // Show the result at once instead of waiting for Windows' notification.
    if (id == CMD_PASTE || id == CMD_PASTE_LINK || id == CMD_DELETE || id == CMD_DELETE_FOREVER ||
        id == CMD_EMPTY_BIN)
        push(EV_LAYOUT, 0, 0);
    if (id != CMD_CUT && id != CMD_COPY && id != CMD_COPY_PATH) trim_soon();
}

// Runs Windows' "New shortcut" assistant on an empty .lnk file.
void bd_win_new_shortcut(const uint8_t *path, size_t len) {
    static wchar_t file[MAX_PATH], args[MAX_PATH + 32];
    if (!to_wide(path, len, file, MAX_PATH)) return;
    swprintf(args, MAX_PATH + 32, L"appwiz.cpl,NewLinkHere %ls", file);
    run(NULL, L"rundll32.exe", args, NULL);
}

// Renames like Explorer, asking for permission where needed (the Public Desktop).
bool bd_win_move_file(const uint8_t *from, size_t from_len, const uint8_t *to, size_t to_len) {
    static wchar_t a[4096], b[4096];
    if (!to_wide(from, from_len, a, 4096) || !to_wide(to, to_len, b, 4096)) return false;
    // Never overwrite; changing only the letter case is the same file.
    if (_wcsicmp(a, b) != 0 && GetFileAttributesW(b) != INVALID_FILE_ATTRIBUTES) return false;
    const wchar_t *name = wcsrchr(b, L'\\');
    if (name == NULL) return false;
    IShellItem *item = NULL;
    IFileOperation *op = file_operation(FOF_ALLOWUNDO);
    if (op && SUCCEEDED(SHCreateItemFromParsingName(a, NULL, &IID_IShellItem, (void **)&item)) &&
        SUCCEEDED(IFileOperation_RenameItem(op, item, name + 1, NULL)))
        IFileOperation_PerformOperations(op);
    if (item) IShellItem_Release(item);
    if (op) IFileOperation_Release(op);
    trim_soon();
    return GetFileAttributesW(b) != INVALID_FILE_ATTRIBUTES;
}
