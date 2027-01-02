// Undo and redo of the file changes made here. Windows keeps Explorer's history to itself,
// so each operation is watched and what it actually did is written down. Included by menu.inc.

enum { MOVED = 1, DELETED, CREATED };  // renaming is a move
enum { HISTORY = 16 };

// DELETED: `after` is the file inside the Recycle Bin. CREATED: `before` is, once undone.
struct pair { wchar_t *before, *after; };
struct action { int kind; const wchar_t *name; struct pair *pairs; int count; };

static struct action undo_stack[HISTORY], redo_stack[HISTORY];
static int undo_count, redo_count;
static struct action pending;         // what the running operation has done so far
static wchar_t last_moves[8192];      // "from\tto\n" of the last undo or redo

static void forget(struct action *a) {
    for (int i = 0; i < a->count; i++) {
        free(a->pairs[i].before);
        free(a->pairs[i].after);
    }
    free(a->pairs);
    *a = (struct action){ 0 };
}

static wchar_t *item_path(IShellItem *item) {
    PWSTR name = NULL;
    wchar_t *copy = NULL;
    if (item && SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_DESKTOPABSOLUTEPARSING, &name)))
        copy = _wcsdup(name);
    CoTaskMemFree(name);
    return copy;
}

static void add_pair(wchar_t *before, wchar_t *after) {
    struct pair *grown = realloc(pending.pairs, (size_t)(pending.count + 1) * sizeof *grown);
    if (grown == NULL) {
        free(before);
        free(after);
        return;
    }
    pending.pairs = grown;
    pending.pairs[pending.count++] = (struct pair){ before, after };
}

static void note(IShellItem *source, HRESULT result, IShellItem *made) {
    if (!pending.kind || FAILED(result) || !made) return;  // skipped, or deleted for good
    add_pair(pending.kind == CREATED ? NULL : item_path(source), item_path(made));
}

// Windows reports progress through this object.
static HRESULT STDMETHODCALLTYPE sink_query(IFileOperationProgressSink *s, REFIID id, void **out) {
    if (IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IFileOperationProgressSink)) {
        *out = s;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE sink_ref(IFileOperationProgressSink *s) { (void)s; return 1; }
static HRESULT STDMETHODCALLTYPE sink_start(IFileOperationProgressSink *s) { (void)s; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_finish(IFileOperationProgressSink *s, HRESULT r) {
    (void)s, (void)r;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_pre_rename(IFileOperationProgressSink *s, DWORD f,
                                                 IShellItem *item, LPCWSTR name) {
    (void)s, (void)f, (void)item, (void)name;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_post_rename(IFileOperationProgressSink *s, DWORD f,
                                                  IShellItem *item, LPCWSTR name, HRESULT r,
                                                  IShellItem *made) {
    (void)s, (void)f, (void)name;
    note(item, r, made);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_pre_move(IFileOperationProgressSink *s, DWORD f,
                                               IShellItem *item, IShellItem *to, LPCWSTR name) {
    (void)s, (void)f, (void)item, (void)to, (void)name;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_post_move(IFileOperationProgressSink *s, DWORD f,
                                                IShellItem *item, IShellItem *to, LPCWSTR name,
                                                HRESULT r, IShellItem *made) {
    (void)s, (void)f, (void)to, (void)name;
    note(item, r, made);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_pre_delete(IFileOperationProgressSink *s, DWORD f,
                                                 IShellItem *item) {
    (void)s, (void)f, (void)item;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_post_delete(IFileOperationProgressSink *s, DWORD f,
                                                  IShellItem *item, HRESULT r, IShellItem *made) {
    (void)s, (void)f;
    note(item, r, made);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_pre_new(IFileOperationProgressSink *s, DWORD f,
                                              IShellItem *to, LPCWSTR name) {
    (void)s, (void)f, (void)to, (void)name;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_post_new(IFileOperationProgressSink *s, DWORD f,
                                               IShellItem *to, LPCWSTR name, LPCWSTR model,
                                               DWORD attributes, HRESULT r, IShellItem *made) {
    (void)s, (void)f, (void)to, (void)name, (void)model, (void)attributes, (void)r, (void)made;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_progress(IFileOperationProgressSink *s, UINT total, UINT done) {
    (void)s, (void)total, (void)done;
    return S_OK;
}

static IFileOperationProgressSinkVtbl sink_table = {
    sink_query, sink_ref, sink_ref, sink_start, sink_finish, sink_pre_rename, sink_post_rename,
    sink_pre_move, sink_post_move, sink_pre_move, sink_post_move, sink_pre_delete,
    sink_post_delete, sink_pre_new, sink_post_new, sink_progress, sink_start, sink_start, sink_start,
};
static IFileOperationProgressSink sink = { &sink_table };

// Runs the queued operation while taking notes.
static void perform(IFileOperation *op) {
    DWORD cookie = 0;
    bool watching = SUCCEEDED(IFileOperation_Advise(op, &sink, &cookie));
    IFileOperation_PerformOperations(op);
    if (watching) IFileOperation_Unadvise(op, cookie);
}

static void begin(int kind, const wchar_t *name) {
    forget(&pending);
    pending.kind = kind;
    pending.name = name;
}

static const wchar_t *key_of(const struct pair *p) {
    return pending.kind == CREATED ? p->after : p->before;
}

static void remember(struct action *stack, int *count, struct action a) {
    if (*count == HISTORY) {
        forget(&stack[0]);
        memmove(stack, stack + 1, (HISTORY - 1) * sizeof *stack);
        --*count;
    }
    stack[(*count)++] = a;
}

static void commit(void) {
    // Folders also report what is inside them; only the top ones are kept.
    int kept = 0;
    for (int i = 0; i < pending.count; i++) {
        const wchar_t *mine = key_of(&pending.pairs[i]);
        bool inside = !mine || !pending.pairs[i].after;
        for (int j = 0; !inside && j < pending.count; j++) {
            const wchar_t *other = key_of(&pending.pairs[j]);
            size_t len = other ? wcslen(other) : 0;
            inside = len && _wcsnicmp(mine, other, len) == 0 && mine[len] == L'\\';
        }
        if (inside) {
            free(pending.pairs[i].before);
            free(pending.pairs[i].after);
            pending.pairs[i] = (struct pair){ 0 };
        }
    }
    for (int i = 0; i < pending.count; i++)
        if (pending.pairs[i].after) pending.pairs[kept++] = pending.pairs[i];
    pending.count = kept;
    if (!kept) {
        forget(&pending);
        return;
    }
    remember(undo_stack, &undo_count, pending);
    pending = (struct action){ 0 };
    while (redo_count) forget(&redo_stack[--redo_count]);
}

// One file created without a file operation (a new folder, a shortcut...).
static void record(const wchar_t *name, const wchar_t *path) {
    begin(CREATED, name);
    add_pair(NULL, _wcsdup(path));
    commit();
}

// Sends one file to the Recycle Bin and returns where it ended up.
static wchar_t *recycle(const wchar_t *path) {
    IShellItem *item = NULL;
    IFileOperation *op = file_operation(FOF_ALLOWUNDO);
    wchar_t *bin = NULL;
    begin(DELETED, L"");
    if (op && SUCCEEDED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item)) &&
        SUCCEEDED(IFileOperation_DeleteItem(op, item, NULL)))
        perform(op);
    for (int i = 0; i < pending.count; i++)
        if (pending.pairs[i].before && _wcsicmp(pending.pairs[i].before, path) == 0) {
            bin = pending.pairs[i].after;
            pending.pairs[i].after = NULL;
        }
    forget(&pending);
    if (item) IShellItem_Release(item);
    if (op) IFileOperation_Release(op);
    return bin;
}

static bool exists(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

// Moves a file back or forth, never over another one.
static bool relocate(const wchar_t *from, const wchar_t *to) {
    bool same = _wcsicmp(from, to) == 0;  // only the letter case changes
    const wchar_t *name = wcsrchr(to, L'\\');
    if (name == NULL || (!same && exists(to)) || (size_t)(name - to) >= 4096) return false;
    static wchar_t dir[4096];
    wmemcpy(dir, to, (size_t)(name - to));
    dir[name - to] = L'\0';
    IShellItem *item = NULL, *folder = NULL;
    IFileOperation *op = file_operation(FOF_ALLOWUNDO);
    if (op && SUCCEEDED(SHCreateItemFromParsingName(from, NULL, &IID_IShellItem, (void **)&item)) &&
        SUCCEEDED(SHCreateItemFromParsingName(dir, NULL, &IID_IShellItem, (void **)&folder)) &&
        SUCCEEDED(IFileOperation_MoveItem(op, item, folder, name + 1, NULL)))
        IFileOperation_PerformOperations(op);
    if (item) IShellItem_Release(item);
    if (folder) IShellItem_Release(folder);
    if (op) IFileOperation_Release(op);
    return exists(to) && (same || !exists(from));
}

static void step(bool undo) {
    struct action *from = undo ? undo_stack : redo_stack, *to = undo ? redo_stack : undo_stack;
    int *from_count = undo ? &undo_count : &redo_count, *to_count = undo ? &redo_count : &undo_count;
    last_moves[0] = L'\0';
    if (!*from_count) return;
    struct action a = from[--*from_count];
    int done = 0;
    size_t used = 0;
    for (int i = 0; i < a.count; i++) {
        struct pair p = a.pairs[i];
        bool ok = false;
        if (a.kind == CREATED && undo) {
            p.before = recycle(p.after);
            ok = p.before != NULL;
        } else if (a.kind == DELETED && !undo) {
            wchar_t *bin = recycle(p.before);
            ok = bin != NULL;
            if (ok) {
                free(p.after);
                p.after = bin;
            }
        } else {
            const wchar_t *source = undo ? p.after : p.before, *target = undo ? p.before : p.after;
            ok = relocate(source, target);
            if (ok && a.kind == MOVED) {
                int n = swprintf(last_moves + used, 8192 - used, L"%ls\t%ls\n", source, target);
                if (n > 0) used += (size_t)n;
                else last_moves[used] = L'\0';
            }
            if (ok && a.kind == CREATED) {
                free(p.before);
                p.before = NULL;
            }
        }
        if (ok) {
            a.pairs[done++] = p;
        } else {
            free(p.before);
            free(p.after);
        }
    }
    a.count = done;
    if (done) remember(to, to_count, a);
    else forget(&a);
}

// The menu text for the next undo or redo, such as "Deshacer eliminar"; 0 when there is none.
uint32_t bd_win_history(uint32_t redo, uint8_t *out, size_t cap) {
    int count = redo ? redo_count : undo_count;
    if (!count) return 0;
    wchar_t text[64];
    swprintf(text, 64, L"%ls %ls", redo ? L"Rehacer" : L"Deshacer",
             (redo ? redo_stack : undo_stack)[count - 1].name);
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, (char *)out, (int)cap, NULL, NULL);
    return n > 0 ? (uint32_t)(n - 1) : 0;
}

uint32_t bd_win_moves(uint8_t *out, size_t cap) {
    int n = WideCharToMultiByte(CP_UTF8, 0, last_moves, -1, (char *)out, (int)cap, NULL, NULL);
    return n > 0 ? (uint32_t)(n - 1) : 0;
}

void bd_win_record_new(const uint8_t *path, size_t len) {
    static wchar_t file[4096];
    if (to_wide(path, len, file, 4096) && exists(file)) record(L"crear", file);
}
