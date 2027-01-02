// The programs that can open or act on the selection: the "Abrir con" list and the
// Windows 11 commands of packaged apps. Included by menu.inc; runs in the helper only.

enum { MAX_HANDLERS = 64, MAX_COMMANDS = 128 };

static IAssocHandler *handlers[MAX_HANDLERS];
static IExplorerCommand *commands[MAX_COMMANDS];
static int handler_count, command_count;

// Drops the "&" that marks a shortcut letter, and the key hint after a tab.
static void tidy(wchar_t *text) {
    int used = 0;
    for (const wchar_t *c = text; *c && *c != L'\t'; c++)
        if (*c != L'&') text[used++] = *c;
    text[used] = L'\0';
}

// Commands nobody asked for, or that the menu already has.
static bool unwanted(const wchar_t *label) {
    // Whole names only: "Abrir con Code" stays.
    static const wchar_t *names[] = {
        L"Abrir con", L"Open with", L"Abrir en Terminal", L"Open in Terminal",
        L"Ejecutar como administrador", L"Run as administrator",
        L"Desanclar de la barra de tareas", L"Unpin from taskbar",
    };
    size_t len = wcslen(label);
    while (len && (label[len - 1] == L'.' || label[len - 1] == L'\x2026')) len--;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (wcslen(names[i]) == len && _wcsnicmp(label, names[i], len) == 0) return true;
    // Windows words it "Abrir la ubicación del archivo" or without "la".
    return StrStrIW(label, L"ubicación del archivo") || StrStrIW(label, L"file location") ||
           StrStrIW(label, L"favoritos") || StrStrIW(label, L"favorites") || StrStrIW(label, L"Defender") || StrStrIW(label, L"compatibilidad") ||
           StrStrIW(label, L"compatibility");
}

static bool listed(const wchar_t *label) {
    for (int i = 0; i < entry_count; i++)
        if (_wcsicmp(entries[i].label, label) == 0) return true;
    return false;
}

// An icon given as "file,index" or as an image file.
static void entry_icon(struct entry *e, const wchar_t *file, int index) {
    wchar_t path[1024];
    if (file[0] == L'@') {
        if (FAILED(SHLoadIndirectString(file, path, 1024, NULL))) return;
    } else if (!ExpandEnvironmentStringsW(file, path, 1024)) {
        return;
    }
    PathUnquoteSpacesW(path);
    const wchar_t *ext = PathFindExtensionW(path);
    if (_wcsicmp(ext, L".png") == 0) {
        // Packages often ship only scaled versions: "logo.png" is "logo.scale-200.png".
        static const wchar_t *sizes[] = { L".targetsize-16_altform-unplated", L".targetsize-16",
                                          L".targetsize-32", L".scale-100", L".scale-200",
                                          L".scale-400" };
        for (int i = 0; GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES && i < 6; i++) {
            wchar_t other[1024];
            if (swprintf(other, 1024, L"%.*ls%ls.png", (int)(ext - path), path, sizes[i]) > 0 &&
                GetFileAttributesW(other) != INVALID_FILE_ATTRIBUTES) {
                wcscpy(path, other);
                break;
            }
        }
        IShellItemImageFactory *image = NULL;
        SIZE size = { scaled(16), scaled(16) };
        if (SUCCEEDED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItemImageFactory,
                                                  (void **)&image))) {
            if (SUCCEEDED(IShellItemImageFactory_GetImage(image, size, SIIGBF_RESIZETOFIT, &e->bitmap)))
                fix_alpha(e->bitmap);
            IShellItemImageFactory_Release(image);
        }
    } else {
        SHDefExtractIconW(path, index, 0, &e->icon, NULL, (UINT)scaled(16));
    }
}

// ---- "Abrir con" -----------------------------------------------------------

// Turns the plain "Abrir con..." entry into the list Windows recommends for this type.
// With nothing to list (several files, a folder, a shortcut...) the entry is hidden.
static void add_open_with(const wchar_t *file) {
    int at = -1;
    for (int i = 0; i < entry_count; i++)
        if (entries[i].id == CMD_OPEN_WITH) at = i;
    if (at < 0) return;
    int parent = entries[at].parent;
    entries[at].parent = HIDDEN;  // until there is something to offer
    if (file == NULL) return;
    const wchar_t *ext = PathFindExtensionW(file);
    DWORD attributes = GetFileAttributesW(file);
    if (!*ext || _wcsicmp(ext, L".lnk") == 0 || _wcsicmp(ext, L".exe") == 0 ||
        attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
        return;
    IEnumAssocHandlers *list = NULL;
    if (FAILED(SHAssocEnumHandlers(ext, ASSOC_FILTER_RECOMMENDED, &list))) return;
    IAssocHandler *handler = NULL;
    ULONG got = 0;
    while (handler_count < MAX_HANDLERS && IEnumAssocHandlers_Next(list, 1, &handler, &got) == S_OK) {
        PWSTR name = NULL, icon = NULL;
        int index = 0;
        struct entry *e = NULL;
        if (SUCCEEDED(IAssocHandler_GetUIName(handler, &name)))
            e = add_entry(HANDLER_FIRST + (uint32_t)handler_count, 0, at);
        if (e) {
            wcsncpy(e->label, name, 79);
            if (SUCCEEDED(IAssocHandler_GetIconLocation(handler, &icon, &index)))
                entry_icon(e, icon, index);
            handlers[handler_count++] = handler;
        } else {
            IAssocHandler_Release(handler);
        }
        CoTaskMemFree(name);
        CoTaskMemFree(icon);
    }
    IEnumAssocHandlers_Release(list);
    if (handler_count == 0) return;
    entries[at].parent = parent;
    add_entry(0, 0, at);
    struct entry *other = add_entry(CMD_OPEN_WITH, 0, at);
    if (other) wcscpy(other->label, L"Elegir otra aplicación...");
    entries[at].sub = true;
    entries[at].id = 0;
    wcscpy(entries[at].label, L"Abrir con");
}

static void open_with(int index, const wchar_t *file) {
    IShellItem *item = NULL;
    IDataObject *data = NULL;
    if (index < 0 || index >= handler_count) return;
    if (SUCCEEDED(SHCreateItemFromParsingName(file, NULL, &IID_IShellItem, (void **)&item)) &&
        SUCCEEDED(IShellItem_BindToHandler(item, NULL, &BHID_DataObject, &IID_IDataObject,
                                           (void **)&data)))
        IAssocHandler_Invoke(handlers[index], data);
    if (data) IDataObject_Release(data);
    if (item) IShellItem_Release(item);
}

// ---- packaged apps ---------------------------------------------------------

// Windows 11 apps declare their commands in their package manifest, not in the classic
// menu. The declarations are collected once and cached until a package comes or goes.
#define PACKAGES L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\" \
                 L"CurrentVersion\\AppModel\\Repository\\Packages"

static void scan_manifest(const wchar_t *folder, FILE *out) {
    wchar_t path[1024];
    if (swprintf(path, 1024, L"%ls\\AppxManifest.xml", folder) <= 0) return;
    FILE *file = _wfopen(path, L"rb");
    if (file == NULL) return;
    enum { ROOM = 1 << 20 };
    char *text = malloc(ROOM);
    if (text == NULL) {
        fclose(file);
        return;
    }
    size_t n = fread(text, 1, ROOM - 1, file);
    fclose(file);
    text[n] = '\0';
    // <desktop4:ItemType Type="*"><desktop4:Verb Clsid="..."/></desktop4:ItemType>
    for (const char *at = text; (at = strstr(at, "ItemType Type=\"")) != NULL;) {
        at += strlen("ItemType Type=\"");
        const char *type_end = strchr(at, '"'), *block_end = strstr(at, "ItemType>");
        if (type_end == NULL || block_end == NULL) break;
        for (const char *id = at; (id = strstr(id, "Clsid=\"")) != NULL && id < block_end;) {
            id += strlen("Clsid=\"");
            const char *id_end = strchr(id, '"');
            if (id_end == NULL) break;
            fprintf(out, "%.*s\t%.*s\n", (int)(type_end - at), at, (int)(id_end - id), id);
        }
        at = block_end;
    }
    free(text);
}

static FILE *packaged_list(void) {
    wchar_t folder[MAX_PATH], path[MAX_PATH + 32];
    PWSTR local = NULL;
    HKEY packages = NULL;
    FILETIME changed = { 0 };
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local))) return NULL;
    swprintf(folder, MAX_PATH, L"%ls\\BloodyDesktop", local);
    swprintf(path, MAX_PATH + 32, L"%ls\\extensions.txt", folder);
    CoTaskMemFree(local);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, PACKAGES, 0, KEY_READ, &packages) != ERROR_SUCCESS)
        return NULL;
    RegQueryInfoKeyW(packages, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &changed);
    char stamp[40], line[40] = "";
    snprintf(stamp, sizeof stamp, "%08lx%08lx\n", changed.dwHighDateTime, changed.dwLowDateTime);

    FILE *cache = _wfopen(path, L"rb");
    if (cache && fgets(line, sizeof line, cache) && strcmp(line, stamp) == 0) {
        RegCloseKey(packages);
        return cache;
    }
    if (cache) fclose(cache);
    CreateDirectoryW(folder, NULL);
    wchar_t partial[MAX_PATH + 40];
    swprintf(partial, MAX_PATH + 40, L"%ls.tmp", path);
    FILE *out = _wfopen(partial, L"wb");
    if (out) {
        fputs(stamp, out);
        wchar_t name[512], root[1024];
        for (DWORD i = 0;; i++) {
            DWORD len = 512, size = sizeof root;
            if (RegEnumKeyExW(packages, i, name, &len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (RegGetValueW(packages, name, L"PackageRootFolder", RRF_RT_REG_SZ, NULL, root,
                             &size) == ERROR_SUCCESS)
                scan_manifest(root, out);
        }
        fclose(out);
        MoveFileExW(partial, path, MOVEFILE_REPLACE_EXISTING);
    }
    RegCloseKey(packages);
    cache = _wfopen(path, L"rb");
    if (cache) fgets(line, sizeof line, cache);
    return cache;
}

static void add_command(IExplorerCommand *command, IShellItemArray *items, int parent, int level) {
    EXPCMDSTATE state = 0;
    EXPCMDFLAGS flags = 0;
    PWSTR title = NULL, icon = NULL;
    IExplorerCommand_GetFlags(command, &flags);
    if (SUCCEEDED(IExplorerCommand_GetState(command, items, TRUE, &state)) && (state & ECS_HIDDEN))
        goto drop;
    if (FAILED(IExplorerCommand_GetTitle(command, items, &title)) || title == NULL) goto drop;
    tidy(title);
    if (!*title || unwanted(title) || listed(title) || command_count == MAX_COMMANDS)
        goto drop;
    bool group = flags & ECF_HASSUBCOMMANDS;
    struct entry *e = add_entry(group ? 0 : PACKAGED_FIRST + (uint32_t)command_count,
                                state & ECS_DISABLED ? MENU_DISABLED : 0, parent);
    if (e == NULL) goto drop;
    wcsncpy(e->label, title, 79);
    e->separator = false;
    if (SUCCEEDED(IExplorerCommand_GetIcon(command, items, &icon)) && icon) {
        int index = PathParseIconLocationW(icon);
        entry_icon(e, icon, index);
    }
    commands[command_count++] = command;  // kept alive for Invoke
    if (group) {
        e->sub = true;
        int at = entry_count - 1;
        IEnumExplorerCommand *list = NULL;
        IExplorerCommand *child = NULL;
        ULONG got = 0;
        if (level < 1 && SUCCEEDED(IExplorerCommand_EnumSubCommands(command, &list))) {
            while (IEnumExplorerCommand_Next(list, 1, &child, &got) == S_OK && got == 1)
                add_command(child, items, at, level + 1);
            IEnumExplorerCommand_Release(list);
        }
    }
    CoTaskMemFree(title);
    CoTaskMemFree(icon);
    return;
drop:
    CoTaskMemFree(title);
    IExplorerCommand_Release(command);
}

// The kinds of item a manifest can name, matched against what was clicked.
static bool applies(const char *type, const wchar_t *file, bool background) {
    if (background) return _stricmp(type, "Directory\\Background") == 0;
    DWORD attributes = GetFileAttributesW(file);
    if (attributes == INVALID_FILE_ATTRIBUTES) return false;
    if (attributes & FILE_ATTRIBUTE_DIRECTORY)
        return _stricmp(type, "Directory") == 0 || _stricmp(type, "Folder") == 0;
    if (strcmp(type, "*") == 0) return true;
    wchar_t wide[64] = L"";
    MultiByteToWideChar(CP_UTF8, 0, type, -1, wide, 64);
    return wide[0] == L'.' && _wcsicmp(PathFindExtensionW(file), wide) == 0;
}

static void add_packaged(IShellItemArray *items, const wchar_t *file, bool background, int parent) {
    FILE *list = packaged_list();
    if (list == NULL) return;
    char line[256];
    static CLSID seen[MAX_COMMANDS];
    int seen_count = 0;
    while (seen_count < MAX_COMMANDS && fgets(line, sizeof line, list)) {
        char *id = strchr(line, '\t');
        if (id == NULL) continue;
        *id++ = '\0';
        id[strcspn(id, "\r\n")] = '\0';
        if (!applies(line, file, background)) continue;
        wchar_t wide[64] = L"{";
        MultiByteToWideChar(CP_UTF8, 0, id[0] == '{' ? id + 1 : id, -1, wide + 1, 60);
        if (wide[wcslen(wide) - 1] != L'}') wcscat(wide, L"}");
        CLSID clsid;
        if (FAILED(CLSIDFromString(wide, &clsid))) continue;
        bool repeated = false;
        for (int i = 0; i < seen_count; i++) repeated = repeated || IsEqualCLSID(&seen[i], &clsid);
        if (repeated) continue;
        seen[seen_count++] = clsid;
        IExplorerCommand *command = NULL;
        if (SUCCEEDED(CoCreateInstance(&clsid, NULL, CLSCTX_ALL, &IID_IExplorerCommand,
                                       (void **)&command)))
            add_command(command, items, parent, 0);
    }
    fclose(list);
}

// ---- VS Code ---------------------------------------------------------------

static wchar_t code_exe[MAX_PATH];

// Newer VS Code installs put "Open with Code" in a package of their own, which is not
// always found above. The program registers itself, so the entry is added directly.
static void add_code(int parent) {
    DWORD size = MAX_PATH;
    for (int i = 0; i < entry_count; i++)
        if (StrStrIW(entries[i].label, L"with Code") || StrStrIW(entries[i].label, L"con Code"))
            return;
    if (FAILED(AssocQueryStringW(ASSOCF_INIT_BYEXENAME, ASSOCSTR_EXECUTABLE, L"Code.exe", NULL,
                                 code_exe, &size)) ||
        _wcsicmp(PathFindFileNameW(code_exe), L"Code.exe") != 0 ||
        GetFileAttributesW(code_exe) == INVALID_FILE_ATTRIBUTES)
        return;
    struct entry *e = add_entry(CODE_ID, 0, parent);
    if (e == NULL) return;
    wcscpy(e->label, L"Abrir con Code");
    entry_icon(e, code_exe, 0);
}

// `paths` is the NUL-separated selection, or just the Desktop folder.
static void open_in_code(const wchar_t *paths, bool one) {
    static wchar_t args[32000];
    size_t used = 0;
    for (const wchar_t *path = paths; *path; path += wcslen(path) + 1) {
        int n = swprintf(args + used, 32000 - used, L"\"%ls\" ", path);
        if (n <= 0) break;
        used += (size_t)n;
        if (one) break;
    }
    ShellExecuteW(NULL, NULL, code_exe, args, NULL, SW_SHOWNORMAL);
}

// ---- our own copy of every icon --------------------------------------------

// A program's icon drawn over one solid colour.
static bool draw_over(const struct entry *e, int size, uint32_t color, uint32_t *out) {
    BITMAPINFO format = { .bmiHeader = { sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    uint32_t *pixels = NULL;
    HBITMAP canvas = CreateDIBSection(NULL, &format, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    if (canvas == NULL) return false;
    for (int i = 0; i < size * size; i++) pixels[i] = color;
    HDC dc = CreateCompatibleDC(NULL), source = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(dc, canvas);
    bool drawn = false;
    BITMAP b;
    if (e->icon) {
        drawn = DrawIconEx(dc, 0, 0, e->icon, size, size, 0, NULL, DI_NORMAL);
    } else if (e->bitmap && GetObjectW(e->bitmap, sizeof b, &b)) {
        HGDIOBJ before = SelectObject(source, e->bitmap);
        BLENDFUNCTION f = { AC_SRC_OVER, 0, 255, b.bmBitsPixel == 32 ? AC_SRC_ALPHA : 0 };
        drawn = before && AlphaBlend(dc, 0, 0, size, size, source, 0, 0, b.bmWidth, abs(b.bmHeight), f);
        if (before) SelectObject(source, before);
    }
    GdiFlush();
    memcpy(out, pixels, (size_t)size * size * 4);
    SelectObject(dc, old);
    DeleteDC(dc);
    DeleteDC(source);
    DeleteObject(canvas);
    return drawn;
}

static bool icon_file(const wchar_t *label, int size, wchar_t *path, size_t room) {
    PWSTR local = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local))) return false;
    uint32_t hash = 2166136261u;  // FNV-1a
    for (const wchar_t *c = label; *c; c++) hash = (hash ^ *c) * 16777619u;
    swprintf(path, room, L"%ls\\BloodyDesktop", local);
    CreateDirectoryW(path, NULL);
    wcscat(path, L"\\icons");
    CreateDirectoryW(path, NULL);
    swprintf(path + wcslen(path), room - wcslen(path), L"\\%08x-%d.bin", (unsigned)hash, size);
    CoTaskMemFree(local);
    return true;
}

// Programs hand over icons that may be freed, filled late or left empty. Each one is
// copied at once and saved; when one fails to arrive, the saved copy is shown.
static void keep_icon(struct entry *e) {
    int size = scaled(16);
    if (size <= 0 || size > 64) return;
    static uint32_t black[64 * 64], white[64 * 64];
    size_t bytes = (size_t)size * size * 4;
    bool visible = false;
    if ((e->icon || e->bitmap) && draw_over(e, size, 0, black) && draw_over(e, size, 0x00FFFFFF, white)) {
        // How much of the background shows through gives the transparency.
        for (int i = 0; i < size * size; i++) {
            int through = (int)((white[i] >> 8) & 0xFF) - (int)((black[i] >> 8) & 0xFF);
            uint32_t alpha = (uint32_t)(255 - (through < 0 ? 0 : through));
            black[i] = (black[i] & 0x00FFFFFF) | alpha << 24;
            visible = visible || alpha > 16;
        }
    }
    e->icon = NULL;
    e->bitmap = NULL;
    wchar_t path[MAX_PATH + 64];
    if (!icon_file(e->label, size, path, MAX_PATH + 64)) path[0] = L'\0';
    FILE *file = path[0] ? _wfopen(path, visible ? L"wb" : L"rb") : NULL;
    if (file) {
        if (visible) fwrite(black, 1, bytes, file);
        else visible = fread(black, 1, bytes, file) == bytes;
        fclose(file);
    }
    if (!visible) return;
    BITMAPINFO format = { .bmiHeader = { sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    void *pixels = NULL;
    e->bitmap = CreateDIBSection(NULL, &format, DIB_RGB_COLORS, &pixels, NULL, 0);
    if (e->bitmap) memcpy(pixels, black, bytes);
}
