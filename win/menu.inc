// The context menu, drawn by us, and the file commands it offers. Included by shell.c.

// ---- drawing the menu ------------------------------------------------------

enum { MENU_CHECKED = 1, MENU_DISABLED = 2, MAX_ENTRIES = 64 };

struct entry { wchar_t label[64], hint[24]; wchar_t glyph; uint32_t flags; bool separator, sub; };

static struct entry entries[MAX_ENTRIES];
static int entry_count;
static HMENU menu_stack[4];
static int menu_depth;
static HBRUSH menu_brush;
static HFONT menu_font, glyph_font;
static POINT menu_point;              // screen position of the next menu
static IContextMenu2 *native_menu2;   // set while Windows' own menu is open
static IContextMenu3 *native_menu3;

static bool ours(ULONG_PTR data) {
    return data >= (ULONG_PTR)entries && data < (ULONG_PTR)(entries + MAX_ENTRIES);
}

static struct entry *add_entry(UINT id, HMENU sub, uint32_t flags) {
    if (entry_count == MAX_ENTRIES || menu_stack[0] == NULL) return NULL;
    struct entry *e = &entries[entry_count++];
    *e = (struct entry){ .flags = flags, .sub = sub != NULL, .separator = id == 0 && sub == NULL };
    MENUITEMINFOW info = { .cbSize = sizeof info,
                           .fMask = MIIM_FTYPE | MIIM_ID | MIIM_DATA | MIIM_STATE,
                           .fType = MFT_OWNERDRAW,
                           .fState = (flags & MENU_DISABLED) || e->separator ? MFS_DISABLED : MFS_ENABLED,
                           .wID = id, .dwItemData = (ULONG_PTR)e };
    if (sub) {
        info.fMask |= MIIM_SUBMENU;
        info.hSubMenu = sub;
    }
    HMENU menu = menu_stack[menu_depth];
    InsertMenuItemW(menu, (UINT)GetMenuItemCount(menu), TRUE, &info);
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
    if (e->flags & MENU_CHECKED) glyph_at(dc, 0xE73E, icon);
    else if (e->glyph) glyph_at(dc, e->glyph, icon);

    HGDIOBJ old_font = SelectObject(dc, menu_font);
    RECT text = { r.left + scaled(44), r.top, r.right - scaled(14), r.bottom };
    DrawTextW(dc, e->label, -1, &text, DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SetTextColor(dc, RGB(160, 160, 160));
    DrawTextW(dc, e->hint, -1, &text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old_font);
    if (e->sub) {
        RECT arrow = { r.right - scaled(28), r.top, r.right - scaled(8), r.bottom };
        glyph_at(dc, 0xE76C, arrow);
        ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);  // hides the system's arrow
    }
}

static void free_menu(void) {
    if (menu_stack[0]) DestroyMenu(menu_stack[0]);
    menu_stack[0] = NULL;
    menu_depth = 0;
    entry_count = 0;
    if (menu_font) DeleteObject(menu_font);
    if (glyph_font) DeleteObject(glyph_font);
    if (menu_brush) DeleteObject(menu_brush);
    menu_font = glyph_font = NULL;
    menu_brush = NULL;
}

static HFONT make_font(int size, const wchar_t *face) {
    return CreateFontW(-scaled(size), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

void bd_win_menu_begin(void) {
    free_menu();
    menu_font = make_font(13, L"Segoe UI");
    glyph_font = make_font(15, L"Segoe MDL2 Assets");
    menu_brush = CreateSolidBrush(RGB(44, 44, 44));
    menu_stack[0] = CreatePopupMenu();
}

void bd_win_menu_item(uint32_t id, const uint8_t *label, size_t label_len, const uint8_t *hint,
                      size_t hint_len, uint32_t glyph, uint32_t flags) {
    struct entry *e = add_entry(id, NULL, flags);
    if (e == NULL) return;
    to_wide(label, label_len, e->label, 64);
    to_wide(hint, hint_len, e->hint, 24);
    e->glyph = (wchar_t)glyph;
}

void bd_win_menu_separator(void) { add_entry(0, NULL, 0); }

void bd_win_menu_open(const uint8_t *label, size_t len, uint32_t glyph) {
    if (menu_depth >= 3) return;
    HMENU sub = CreatePopupMenu();
    struct entry *e = add_entry(0, sub, 0);
    if (e == NULL) {
        DestroyMenu(sub);
        return;
    }
    to_wide(label, len, e->label, 64);
    e->glyph = (wchar_t)glyph;
    menu_stack[++menu_depth] = sub;
}

void bd_win_menu_close(void) {
    if (menu_depth > 0) menu_depth--;
}

static UINT track(HMENU menu) {
    SetForegroundWindow(window);
    UINT id = (UINT)TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, menu_point.x,
                                     menu_point.y, window, NULL);
    PostMessageW(window, WM_NULL, 0, 0);
    return id;
}

uint32_t bd_win_menu_show(void) {
    if (menu_stack[0] == NULL) return 0;
    MENUINFO look = { .cbSize = sizeof look,
                      .fMask = MIM_BACKGROUND | MIM_STYLE | MIM_APPLYTOSUBMENUS,
                      .dwStyle = MNS_NOCHECK, .hbrBack = menu_brush };
    SetMenuInfo(menu_stack[0], &look);
    UINT id = track(menu_stack[0]);
    free_menu();
    return id;
}

// ---- the selection as shell objects ----------------------------------------

// One array holding every selected file, from either Desktop folder.
static IShellItemArray *selection(void) {
    PIDLIST_ABSOLUTE *ids = calloc((size_t)icon_count + 1, sizeof *ids);
    IShellItemArray *array = NULL;
    UINT n = 0;
    if (ids == NULL) return NULL;
    for (int i = 0; i < icon_count; i++)
        if (icons[i].selected && SUCCEEDED(SHParseDisplayName(icons[i].path, NULL, &ids[n], 0, NULL)))
            n++;
    if (n > 0) SHCreateShellItemArrayFromIDLists(n, (PCIDLIST_ABSOLUTE_ARRAY)ids, &array);
    for (UINT i = 0; i < n; i++) CoTaskMemFree(ids[i]);
    free(ids);
    return array;
}

static IDataObject *selection_data(void) {
    IShellItemArray *array = selection();
    IDataObject *data = NULL;
    if (array == NULL) return NULL;
    IShellItemArray_BindToHandler(array, NULL, &BHID_DataObject, &IID_IDataObject, (void **)&data);
    IShellItemArray_Release(array);
    return data;
}

static int first_selected(void) {
    for (int i = 0; i < icon_count; i++)
        if (icons[i].selected) return i;
    return -1;
}

// ---- clipboard -------------------------------------------------------------

static CLIPFORMAT drop_effect_format(void) {
    return (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
}

// Cut and copy, in the format Explorer and other programs understand.
static void to_clipboard(DWORD effect) {
    IDataObject *data = selection_data();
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
        if (icons[i].selected) room += wcslen(icons[i].path) + 4;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, room * sizeof(wchar_t));
    if (memory == NULL) return;
    wchar_t *out = GlobalLock(memory);
    size_t used = 0;
    out[0] = L'\0';
    for (int i = 0; i < icon_count; i++) {
        if (!icons[i].selected) continue;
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
    IShellItemArray *array = selection();
    if (array == NULL) return;
    IFileOperation *op = file_operation(forever ? 0 : FOF_ALLOWUNDO);
    if (op) {
        if (SUCCEEDED(IFileOperation_DeleteItems(op, (IUnknown *)array)))
            IFileOperation_PerformOperations(op);
        IFileOperation_Release(op);
    }
    IShellItemArray_Release(array);
}

static bool desktop_path(wchar_t *out, size_t room) {
    PWSTR path = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Desktop, 0, NULL, &path)) &&
              wcslen(path) < room;
    if (ok) wcscpy(out, path);
    CoTaskMemFree(path);
    return ok;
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

// Uses the tar.exe that ships with Windows, without showing a console.
static void compress_selection(void) {
    int first = first_selected();
    if (first < 0) return;
    static wchar_t line[32000];
    wchar_t zip[MAX_PATH], stem[MAX_PATH], tar[MAX_PATH];
    if (wcslen(icons[first].path) >= MAX_PATH - 16) return;
    wcscpy(stem, icons[first].path);
    wchar_t *slash = wcsrchr(stem, L'\\'), *dot = wcsrchr(stem, L'.');
    if (dot && slash && dot > slash + 1) *dot = L'\0';
    swprintf(zip, MAX_PATH, L"%ls.zip", stem);
    for (int n = 2; GetFileAttributesW(zip) != INVALID_FILE_ATTRIBUTES && n < 100; n++)
        swprintf(zip, MAX_PATH, L"%ls (%d).zip", stem, n);
    if (!GetSystemDirectoryW(tar, MAX_PATH - 10)) return;
    wcscat(tar, L"\\tar.exe");
    int used = swprintf(line, 32000, L"\"%ls\" -a -c -f \"%ls\"", tar, zip);
    for (int i = 0; i < icon_count && used > 0; i++) {
        if (!icons[i].selected) continue;
        const wchar_t *name = wcsrchr(icons[i].path, L'\\');
        if (name == NULL) continue;
        int n = swprintf(line + used, (size_t)(32000 - used), L" -C \"%.*ls\" \"%ls\"",
                         (int)(name - icons[i].path), icons[i].path, name + 1);
        if (n < 0) return;  // too many files for one command line
        used += n;
    }
    STARTUPINFOW start = { .cb = sizeof start };
    PROCESS_INFORMATION process;
    if (CreateProcessW(tar, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &start, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

// "Mostrar más opciones": Windows' classic menu, with whatever other programs added to it.
static void classic_menu(bool background) {
    IContextMenu *context = NULL;
    if (background) {
        wchar_t desktop[MAX_PATH];
        IShellFolder *root = NULL, *folder = NULL;
        PIDLIST_ABSOLUTE id = NULL;
        if (desktop_path(desktop, MAX_PATH) && SUCCEEDED(SHParseDisplayName(desktop, NULL, &id, 0, NULL)) &&
            SUCCEEDED(SHGetDesktopFolder(&root)) &&
            SUCCEEDED(IShellFolder_BindToObject(root, (PCUIDLIST_RELATIVE)id, NULL, &IID_IShellFolder,
                                                (void **)&folder)))
            IShellFolder_CreateViewObject(folder, window, &IID_IContextMenu, (void **)&context);
        if (folder) IShellFolder_Release(folder);
        if (root) IShellFolder_Release(root);
        CoTaskMemFree(id);
    } else {
        // The classic menu takes files from one folder: those next to the first selected one.
        int first = first_selected();
        if (first < 0) return;
        const wchar_t *end = wcsrchr(icons[first].path, L'\\');
        if (end == NULL) return;
        size_t dir = (size_t)(end - icons[first].path) + 1;
        PIDLIST_ABSOLUTE *ids = calloc((size_t)icon_count, sizeof *ids);
        PCUITEMID_CHILD *children = calloc((size_t)icon_count, sizeof *children);
        IShellFolder *folder = NULL;
        UINT n = 0;
        for (int i = 0; ids && children && i < icon_count; i++) {
            const wchar_t *path = icons[i].path;
            if (!icons[i].selected || _wcsnicmp(path, icons[first].path, dir) != 0 ||
                wcschr(path + dir, L'\\') != NULL ||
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
            IShellFolder_GetUIObjectOf(folder, window, n, children, &IID_IContextMenu, NULL,
                                       (void **)&context);
            IShellFolder_Release(folder);
        }
        for (UINT i = 0; i < n; i++) CoTaskMemFree(ids[i]);
        free(children);
        free(ids);
    }
    if (context == NULL) return;

    HMENU menu = CreatePopupMenu();
    if (SUCCEEDED(IContextMenu_QueryContextMenu(context, menu, 0, 1, 0x7FFF,
                                                CMF_NORMAL | CMF_CANRENAME))) {
        IContextMenu_QueryInterface(context, &IID_IContextMenu2, (void **)&native_menu2);
        IContextMenu_QueryInterface(context, &IID_IContextMenu3, (void **)&native_menu3);
        UINT id = track(menu);
        if (native_menu2) IContextMenu2_Release(native_menu2);
        if (native_menu3) IContextMenu3_Release(native_menu3);
        native_menu2 = NULL;
        native_menu3 = NULL;
        if (id > 0) {
            wchar_t verb[64] = L"";
            IContextMenu_GetCommandString(context, id - 1, GCS_VERBW, NULL, (CHAR *)verb, 64);
            if (wcscmp(verb, L"rename") == 0) {
                push(EV_COMMAND, CMD_RENAME, first_selected());
            } else {
                CMINVOKECOMMANDINFOEX call = { .cbSize = sizeof call,
                                               .fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE,
                                               .hwnd = window,
                                               .lpVerb = MAKEINTRESOURCEA(id - 1),
                                               .lpVerbW = MAKEINTRESOURCEW(id - 1),
                                               .nShow = SW_SHOWNORMAL,
                                               .ptInvoke = menu_point };
                IContextMenu_InvokeCommand(context, (CMINVOKECOMMANDINFO *)&call);
            }
        }
    }
    DestroyMenu(menu);
    IContextMenu_Release(context);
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
    case CMD_MORE_BACKGROUND: classic_menu(true); break;
    case CMD_MORE_ITEM: classic_menu(false); break;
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
    case CMD_PROPERTIES: {
        IDataObject *data = selection_data();
        if (data) {
            SHMultiFileProperties(data, 0);
            IDataObject_Release(data);
        }
        break;
    }
    }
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
    return GetFileAttributesW(b) != INVALID_FILE_ATTRIBUTES;
}
