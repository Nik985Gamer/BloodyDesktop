// What the original Windows desktop shows: its special icons and where everything sits.
// Included by shell.c.

// Whether the user has a special icon such as the Recycle Bin turned on.
bool bd_win_desktop_icon_enabled(const uint8_t *clsid, size_t len) {
    wchar_t name[64];
    if (!to_wide(clsid, len, name, 64)) return false;
    DWORD hidden = 0, size = sizeof hidden;
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\HideDesktopIcons\\NewStartPanel",
                     name, RRF_RT_REG_DWORD, NULL, &hidden, &size) == ERROR_SUCCESS)
        return hidden == 0;
    // With no setting, only the Recycle Bin is shown.
    return _wcsicmp(name, L"{645FF040-5081-101B-9F08-00AA002F954E}") == 0;
}

// The name Windows shows, in the user's language.
uint32_t bd_win_display_name(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    wchar_t wide[512];
    IShellItem *item = NULL;
    PWSTR name = NULL;
    int n = 0;
    if (to_wide(path, len, wide, 512) &&
        SUCCEEDED(SHCreateItemFromParsingName(wide, NULL, &IID_IShellItem, (void **)&item))) {
        if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_NORMALDISPLAY, &name)))
            n = WideCharToMultiByte(CP_UTF8, 0, name, -1, (char *)out, (int)cap, NULL, NULL);
        CoTaskMemFree(name);
        IShellItem_Release(item);
    }
    return n > 0 ? (uint32_t)(n - 1) : 0;
}

struct placed { wchar_t *name; int col, row; };
static struct placed *layout;
static int layout_count, layout_cols, layout_rows;

// Explorer's desktop view, reached the documented way through the shell windows list.
static IFolderView *desktop_view(void) {
    IShellWindows *windows = NULL;
    IDispatch *dispatch = NULL;
    IServiceProvider *provider = NULL;
    IShellBrowser *browser = NULL;
    IShellView *shell_view = NULL;
    IFolderView *view = NULL;
    VARIANT location = { .vt = VT_I4 }, empty = { .vt = VT_EMPTY };
    long hwnd = 0;
    location.lVal = CSIDL_DESKTOP;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_ALL, &IID_IShellWindows,
                                   (void **)&windows)) &&
        IShellWindows_FindWindowSW(windows, &location, &empty, SWC_DESKTOP, &hwnd,
                                   SWFO_NEEDDISPATCH, &dispatch) == S_OK &&
        SUCCEEDED(IDispatch_QueryInterface(dispatch, &IID_IServiceProvider, (void **)&provider)) &&
        SUCCEEDED(IServiceProvider_QueryService(provider, &SID_STopLevelBrowser, &IID_IShellBrowser,
                                                (void **)&browser)) &&
        SUCCEEDED(IShellBrowser_QueryActiveShellView(browser, &shell_view)))
        IShellView_QueryInterface(shell_view, &IID_IFolderView, (void **)&view);
    if (shell_view) IShellView_Release(shell_view);
    if (browser) IShellBrowser_Release(browser);
    if (provider) IServiceProvider_Release(provider);
    if (dispatch) IDispatch_Release(dispatch);
    if (windows) IShellWindows_Release(windows);
    return view;
}

void bd_win_layout_release(void) {
    for (int i = 0; i < layout_count; i++) free(layout[i].name);
    free(layout);
    layout = NULL;
    layout_count = 0;
    trim_soon();
}

// Reads every position once. False when Explorer's desktop is not there.
bool bd_win_layout_read(void) {
    IFolderView *view = desktop_view();
    if (view == NULL) return false;
    IShellFolder *folder = NULL;
    POINT space = { 0, 0 };
    RECT area = { 0 };
    int count = 0;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    if (SUCCEEDED(IFolderView_GetFolder(view, &IID_IShellFolder, (void **)&folder)) &&
        SUCCEEDED(IFolderView_GetSpacing(view, &space)) && space.x > 0 && space.y > 0 &&
        SUCCEEDED(IFolderView_ItemCount(view, SVGIO_ALLVIEW, &count)) && count > 0 &&
        (layout = calloc((size_t)count, sizeof *layout)) != NULL) {
        layout_cols = (area.right - area.left) / space.x;
        layout_rows = (area.bottom - area.top) / space.y;
        for (int i = 0; i < count; i++) {
            PITEMID_CHILD id = NULL;
            STRRET text = { 0 };
            wchar_t name[MAX_PATH * 2] = L"";
            POINT at;
            if (FAILED(IFolderView_Item(view, i, &id))) continue;
            if (SUCCEEDED(IShellFolder_GetDisplayNameOf(folder, id, SHGDN_FORPARSING, &text)) &&
                SUCCEEDED(StrRetToBufW(&text, id, name, MAX_PATH * 2)) &&
                SUCCEEDED(IFolderView_GetItemPosition(view, id, &at))) {
                wchar_t *copy = _wcsdup(name);
                if (copy)
                    layout[layout_count++] = (struct placed){
                        copy, at.x > 0 ? at.x / space.x : 0, at.y > 0 ? at.y / space.y : 0 };
            }
            CoTaskMemFree(id);
        }
    }
    if (folder) IShellFolder_Release(folder);
    IFolderView_Release(view);
    return layout_count > 0;
}

// Where Windows had `path`, as a column and row of its own grid.
bool bd_win_layout_cell(const uint8_t *path, size_t len, uint32_t *col, uint32_t *row,
                        uint32_t *cols, uint32_t *rows) {
    static wchar_t wide[4096];
    if (!to_wide(path, len, wide, 4096)) return false;
    // Windows names special icons "::{...}", without our "shell:" in front.
    const wchar_t *name = is_virtual(wide) ? wide + 6 : wide;
    for (int i = 0; i < layout_count; i++) {
        if (_wcsicmp(layout[i].name, name) != 0) continue;
        *col = (uint32_t)layout[i].col;
        *row = (uint32_t)layout[i].row;
        *cols = layout_cols > 0 ? (uint32_t)layout_cols : 1;
        *rows = layout_rows > 0 ? (uint32_t)layout_rows : 1;
        return true;
    }
    return false;
}
