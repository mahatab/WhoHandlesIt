/*
 * Find Handles or DLLs - the full window, and the app's entry point.
 *
 * Derived from System Informer (SystemInformer/findobj.c).
 * Copyright (c) 2022 Winsider Seminars & Solutions, Inc.
 * MIT license, see LICENSE.txt.
 */
#include "apps.h"
#include "describe.h"
#include "engine.h"
#include "explorer.h"
#include "files.h"
#include "log.h"
#include "popup.h"
#include "resource.h"
#include "settings.h"
#include "shell.h"
#include "ui.h"
#include "version.h"

#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define APP_TITLE          L"Find Handles or DLLs"
#define DETAILS_CLASS      L"WhoHandlesIt.Details"

#define WM_SEARCH_FINISHED (WM_APP + 1)
#define WM_RESTARTED       (WM_APP + 2)
#define WM_SIGNED          (WM_APP + 3)
#define WM_TRAY            (WM_APP + 4)
#define WM_DETAILS_UPDATE  (WM_APP + 5)

#define TIMER_RESULTS      1
#define TIMER_EXIT         2
#define TIMER_TYPE         3  /* searching as you type */
#define TIMER_ANIM         4

#define HOTKEY_CHECK       1
#define TRAY_ID            7
#define MAX_TEXT_LENGTH    32767
#define MAX_CHIPS          6
#define MAX_KEYS           512
#define TYPE_DELAY         450
#define DETAILS_WIDTH      320

enum
{
    COL_PROCESS, COL_TYPE, COL_NAME, COL_HANDLE,
    COL_ACCESS, COL_ATTRIBUTES, COL_ORIGINAL, COL_OBJECT,
    COL_COUNT
};

static const struct { const WCHAR *title; int width; BOOL shown; } g_columns[COL_COUNT] =
{
    { L"Process", 240, TRUE }, { L"Type", 110, TRUE }, { L"Name", 460, TRUE },
    { L"Handle", 180, TRUE }, { L"Access", 140, FALSE }, { L"Attributes", 110, FALSE },
    { L"Original name", 300, FALSE }, { L"Object address", 160, FALSE },
};

typedef struct Item
{
    const FindResult *r;
    AppInfo *app;
} Item;

typedef struct Group
{
    AppInfo *app;
    const FindResult *first;
    int count, handles;
    BOOL collapsed;
} Group;

typedef struct Row
{
    int item;  /* -1 for a group's own row */
    int group; /* -1 when not grouped */
} Row;

typedef struct SelectionKey
{
    AppInfo *app;          /* a group's row */
    const FindResult *r;   /* a result's row */
} SelectionKey;

static HWND g_dialog, g_list, g_details, g_tooltip;
static FindSearch *g_search;      /* owns every result */
static BOOL g_searching, g_elevated;
static ULONGLONG g_searchStarted, g_searchTime;

static Item *g_items;
static size_t g_itemCount, g_itemCapacity, g_fetched;
static Row *g_rows;
static size_t g_rowCount, g_rowCapacity;
static Group *g_groups;
static size_t g_groupCount, g_groupCapacity;
static AppInfo **g_toggled;       /* groups opened or closed by hand */
static size_t g_toggledCount, g_toggledCapacity;

static int g_sortColumn = -1;     /* -1: by app, or in the order found */
static BOOL g_sortDescending;
static BOOL g_grouped = TRUE, g_showDetails = TRUE, g_tray;
static BOOL g_columnShown[COL_COUNT];
static WCHAR g_filter[64];        /* the type chip, or empty for all */

/* The current search, so that it can be repeated after an action even if the
 * controls have been changed since. */
static WCHAR *g_text;             /* NULL: nothing has been searched for yet */
static WCHAR g_typeOption[64];    /* --type, which the engine filters by */
static BOOL g_matchCase, g_exact, g_folder, g_cancelled;
static BOOL g_optionCase, g_optionExact; /* for the next search */

static WCHAR g_done[256];         /* what the last action did, or empty */
static HANDLE g_exitProcess;      /* the app being waited for, or NULL */
static WCHAR g_exitName[128];
static BOOL g_restarting;

/* Drawn by the window, around the controls */
static RECT g_searchFrame, g_statusFrame, g_listFrame, g_chipRow, g_statusBar, g_timeoutRect;
static int g_hotRow = -1;
static int g_anim;
static UINT g_dpi;
static BOOL g_hotkey;

static HWND g_chips[MAX_CHIPS + 1], g_moreChip;
static int g_chipCount;
static WCHAR g_chipTypes[MAX_CHIPS + 1][64];
static WCHAR **g_moreTypes;
static size_t g_moreTypeCount;

static RecentSearch g_recent[RECENT_MAX];
static int g_recentCount;
static RECT g_recentRects[RECENT_MAX];

/* Details panel */
static HWND g_detailButtons[5];
static int g_detailsScroll, g_detailsHeight;
static const AppInfo *g_commandApp;
static WCHAR g_commandLine[2048];

static void LayoutControls(void);
static void FitNameColumn(void);
static void Rebuild(void);
static void UpdateDetails(void);
static void ShowMain(const ShellArgs *args);
static void MaybeQuit(void);

#define S(value) Ui_Scale(g_dialog, value)

/* ------------------------------------------------------------------------ */
/* Results                                                                   */
/* ------------------------------------------------------------------------ */

static BOOL IsHeader(int row)
{
    return row >= 0 && (size_t)row < g_rowCount && g_rows[row].item < 0;
}

/* The result a row stands for: a group's row stands for its first result. */
static const FindResult *RowResult(int row)
{
    if (row < 0 || (size_t)row >= g_rowCount)
        return NULL;
    if (g_rows[row].item < 0)
        return g_groups[g_rows[row].group].first;
    return g_items[g_rows[row].item].r;
}

static AppInfo *RowApp(int row)
{
    if (row < 0 || (size_t)row >= g_rowCount)
        return NULL;
    if (g_rows[row].item < 0)
        return g_groups[g_rows[row].group].app;
    return g_items[g_rows[row].item].app;
}

static void GetCellText(int row, int column, WCHAR *text, size_t length)
{
    const FindResult *r = RowResult(row);
    const AppInfo *app = RowApp(row);

    if (!length)
        return;
    text[0] = 0;
    if (!r)
        return;

    if (IsHeader(row))
    {
        const Group *g = &g_groups[g_rows[row].group];

        if (column == COL_PROCESS)
            _snwprintf_s(text, length, _TRUNCATE, L"%s (%s, %lu), %d result%s", app->name,
                         app->exeName, r->pid, g->count, g->count == 1 ? L"" : L"s");
        return;
    }

    switch (column)
    {
    case COL_PROCESS:
        _snwprintf_s(text, length, _TRUNCATE, L"%s (%lu)", r->processName, r->pid);
        break;
    case COL_TYPE:
        wcsncpy_s(text, length, r->typeName, _TRUNCATE);
        break;
    case COL_NAME:
        wcsncpy_s(text, length, r->name, _TRUNCATE);
        break;
    case COL_HANDLE:
        _snwprintf_s(text, length, _TRUNCATE, L"0x%llx", (ULONGLONG)r->handle);
        break;
    case COL_ACCESS:
        if (r->kind == FIND_HANDLE)
        {
            WCHAR words[64];
            Describe_Access(r, words, ARRAYSIZE(words));
            _snwprintf_s(text, length, _TRUNCATE, L"%s (0x%lx)", words, r->access);
        }
        break;
    case COL_ATTRIBUTES:
        _snwprintf_s(text, length, _TRUNCATE, L"%s%s%s",
                     r->attributes & FIND_ATTR_PROTECT_CLOSE ? L"Protected" : L"",
                     (r->attributes & FIND_ATTR_PROTECT_CLOSE) &&
                     (r->attributes & FIND_ATTR_INHERIT) ? L", " : L"",
                     r->attributes & FIND_ATTR_INHERIT ? L"Inherit" : L"");
        break;
    case COL_ORIGINAL:
        wcsncpy_s(text, length, r->originalName, _TRUNCATE);
        break;
    case COL_OBJECT:
        if (r->object)
            _snwprintf_s(text, length, _TRUNCATE, L"0x%llx", (ULONGLONG)r->object);
        break;
    }
}

#define COMPARE(x, y) (((x) > (y)) - ((x) < (y)))

static int __cdecl CompareItems(const void *a, const void *b)
{
    const Item *ix = &g_items[*(const int *)a], *iy = &g_items[*(const int *)b];
    const FindResult *x = ix->r, *y = iy->r;
    int result = 0, column = g_sortColumn;

    /* Grouped, the default is by app. */
    if (column < 0 && g_grouped)
        column = COL_PROCESS;

    switch (column)
    {
    case COL_PROCESS:    result = _wcsicmp(ix->app->name, iy->app->name); break;
    case COL_TYPE:       result = _wcsicmp(x->typeName, y->typeName); break;
    case COL_NAME:       result = _wcsicmp(x->name, y->name); break;
    case COL_ACCESS:     result = COMPARE(x->access, y->access); break;
    case COL_ATTRIBUTES: result = COMPARE(x->attributes & 3, y->attributes & 3); break;
    case COL_ORIGINAL:   result = _wcsicmp(x->originalName, y->originalName); break;
    case COL_OBJECT:     result = COMPARE(x->object, y->object); break;
    }

    if (g_sortDescending && column != COL_HANDLE)
        result = -result;

    /* Break ties in a fixed order: qsort is not stable. */
    if (!result && column >= 0 && column != COL_HANDLE)
        result = COMPARE(x->pid, y->pid);
    if (!result && column >= 0)
        result = COMPARE(x->handle, y->handle);
    if (g_sortDescending && column == COL_HANDLE)
        result = -result;
    if (!result)
        result = COMPARE(*(const int *)a, *(const int *)b); /* the order found */
    return result;
}

static BOOL Grow(void **array, size_t *capacity, size_t needed, size_t size)
{
    void *grown;
    size_t next;

    if (needed <= *capacity)
        return TRUE;
    next = max(needed, *capacity * 2);
    next = max(next, 64);
    if ((grown = realloc(*array, next * size)) == NULL)
        return FALSE;
    *array = grown;
    *capacity = next;
    return TRUE;
}

static BOOL IsToggled(const AppInfo *app)
{
    size_t i;

    for (i = 0; i < g_toggledCount; i++)
    {
        if (g_toggled[i] == app)
            return TRUE;
    }
    return FALSE;
}

static void Toggle(AppInfo *app)
{
    size_t i;

    for (i = 0; i < g_toggledCount; i++)
    {
        if (g_toggled[i] == app)
        {
            g_toggled[i] = g_toggled[--g_toggledCount];
            return;
        }
    }
    if (Grow((void **)&g_toggled, &g_toggledCapacity, g_toggledCount + 1, sizeof(*g_toggled)))
        g_toggled[g_toggledCount++] = app;
}

static size_t SaveSelection(SelectionKey *keys, SelectionKey *focus)
{
    size_t count = 0;
    int index = -1, focused = ListView_GetNextItem(g_list, -1, LVNI_FOCUSED);

    ZeroMemory(focus, sizeof(*focus));
    if (focused >= 0 && (size_t)focused < g_rowCount)
    {
        focus->app = IsHeader(focused) ? RowApp(focused) : NULL;
        focus->r = IsHeader(focused) ? NULL : RowResult(focused);
    }
    while ((index = ListView_GetNextItem(g_list, index, LVNI_SELECTED)) >= 0 &&
           (size_t)index < g_rowCount)
    {
        if (count == MAX_KEYS)
            return 0; /* too many to keep */
        keys[count].app = IsHeader(index) ? RowApp(index) : NULL;
        keys[count].r = IsHeader(index) ? NULL : RowResult(index);
        count++;
    }
    return count;
}

static BOOL SameKey(int row, const SelectionKey *key)
{
    if (IsHeader(row))
        return key->app && key->app == RowApp(row);
    return key->r && key->r == RowResult(row);
}

static void RestoreSelection(const SelectionKey *keys, size_t count, const SelectionKey *focus)
{
    size_t row, k;

    /* A virtual list selects by position, so a selection would silently move
     * to other rows - dangerous with "Close handle" around. */
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (!count && !focus->app && !focus->r)
        return;

    for (row = 0; row < g_rowCount; row++)
    {
        for (k = 0; k < count; k++)
        {
            if (SameKey((int)row, &keys[k]))
            {
                ListView_SetItemState(g_list, (int)row, LVIS_SELECTED, LVIS_SELECTED);
                break;
            }
        }
        if ((focus->app || focus->r) && SameKey((int)row, focus))
            ListView_SetItemState(g_list, (int)row, LVIS_FOCUSED, LVIS_FOCUSED);
    }
}

static int GroupOf(AppInfo *app, int *map, size_t mapSize)
{
    size_t slot = ((ULONG_PTR)app >> 4) % mapSize;

    for (;;)
    {
        if (map[slot] < 0)
        {
            Group *g;

            if (!Grow((void **)&g_groups, &g_groupCapacity, g_groupCount + 1, sizeof(*g_groups)))
                return -1;
            g = &g_groups[g_groupCount];
            ZeroMemory(g, sizeof(*g));
            g->app = app;
            map[slot] = (int)g_groupCount++;
            return map[slot];
        }
        if (g_groups[map[slot]].app == app)
            return map[slot];
        slot = (slot + 1) % mapSize;
    }
}

/* Builds the rows from the results: filtered by the chosen type, sorted, and
 * grouped by app. The selection is kept by what is selected, not where. */
static void Rebuild(void)
{
    static SelectionKey keys[MAX_KEYS];
    SelectionKey focus;
    size_t keyCount = SaveSelection(keys, &focus), i, filtered = 0, mapSize;
    int *order = malloc((g_itemCount + 1) * sizeof(int)), *map = NULL, *start = NULL, *fill = NULL;
    int g;

    if (!order)
        return;

    for (i = 0; i < g_itemCount; i++)
    {
        if (!g_filter[0] || _wcsicmp(g_items[i].r->typeName, g_filter) == 0)
            order[filtered++] = (int)i;
    }
    qsort(order, filtered, sizeof(*order), CompareItems);

    g_groupCount = 0;
    g_rowCount = 0;

    if (!g_grouped)
    {
        if (Grow((void **)&g_rows, &g_rowCapacity, filtered, sizeof(*g_rows)))
        {
            for (i = 0; i < filtered; i++)
            {
                g_rows[i].item = order[i];
                g_rows[i].group = -1;
            }
            g_rowCount = filtered;
        }
        free(order);
        ListView_SetItemCountEx(g_list, (int)min(g_rowCount, 100000000), LVSICF_NOSCROLL);
        RestoreSelection(keys, keyCount, &focus);
        FitNameColumn();
        InvalidateRect(g_list, NULL, FALSE);
        return;
    }

    /* Groups, in the order their first result is in */
    mapSize = 1;
    while (mapSize < filtered * 2 + 16)
        mapSize *= 2;
    map = malloc(mapSize * sizeof(int));
    if (map)
    {
        int *groupOf = malloc((filtered + 1) * sizeof(int));

        memset(map, 0xFF, mapSize * sizeof(int));
        for (i = 0; groupOf && i < filtered; i++)
        {
            Item *item = &g_items[order[i]];

            g = GroupOf(item->app, map, mapSize);
            groupOf[i] = g;
            if (g < 0)
                continue;
            if (!g_groups[g].count)
                g_groups[g].first = item->r;
            g_groups[g].count++;
            if (item->r->kind == FIND_HANDLE)
                g_groups[g].handles++;
        }

        /* Many groups start closed, a few start open. */
        for (g = 0; groupOf && g < (int)g_groupCount; g++)
            g_groups[g].collapsed = (g_groupCount > 8) != IsToggled(g_groups[g].app);

        start = calloc(g_groupCount + 1, sizeof(int));
        fill = calloc(g_groupCount + 1, sizeof(int));
        if (groupOf && start && fill)
        {
            int *bucket = malloc((filtered + 1) * sizeof(int));
            size_t rows = g_groupCount;

            for (g = 0; g < (int)g_groupCount; g++)
            {
                start[g + 1] = start[g] + g_groups[g].count;
                if (!g_groups[g].collapsed)
                    rows += (size_t)g_groups[g].count;
            }
            if (bucket && Grow((void **)&g_rows, &g_rowCapacity, rows, sizeof(*g_rows)))
            {
                for (i = 0; i < filtered; i++)
                {
                    if (groupOf[i] >= 0)
                        bucket[start[groupOf[i]] + fill[groupOf[i]]++] = order[i];
                }
                for (g = 0; g < (int)g_groupCount; g++)
                {
                    int k;

                    g_rows[g_rowCount].item = -1;
                    g_rows[g_rowCount].group = g;
                    g_rowCount++;
                    if (g_groups[g].collapsed)
                        continue;
                    for (k = start[g]; k < start[g + 1]; k++)
                    {
                        g_rows[g_rowCount].item = bucket[k];
                        g_rows[g_rowCount].group = g;
                        g_rowCount++;
                    }
                }
            }
            free(bucket);
        }
        free(groupOf);
    }

    free(start);
    free(fill);
    free(map);
    free(order);
    ListView_SetItemCountEx(g_list, (int)min(g_rowCount, 100000000), LVSICF_NOSCROLL);
    RestoreSelection(keys, keyCount, &focus);
    FitNameColumn(); /* the scroll bar may have come or gone */
    InvalidateRect(g_list, NULL, FALSE);
}

/* Picks up results found since the last call. */
static void FetchResults(void)
{
    size_t total = Find_Count(g_search);

    if (g_fetched == total)
        return;
    if (!Grow((void **)&g_items, &g_itemCapacity, g_itemCount + (total - g_fetched), sizeof(*g_items)))
        return;

    while (g_fetched < total)
    {
        const FindResult *r = Find_Get(g_search, g_fetched++);
        AppInfo *app = App_Get(r);

        if (!app)
            continue;
        g_items[g_itemCount].r = r;
        g_items[g_itemCount].app = app;
        g_itemCount++;
    }
    Rebuild();
}

static int FocusedRow(void)
{
    int row = ListView_GetNextItem(g_list, -1, LVNI_FOCUSED);

    if (row < 0 || !(ListView_GetItemState(g_list, row, LVIS_SELECTED) & LVIS_SELECTED))
        row = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    return row >= 0 && (size_t)row < g_rowCount ? row : -1;
}

static const FindResult *GetSelected(void)
{
    return RowResult(ListView_GetNextItem(g_list, -1, LVNI_SELECTED));
}

static void SelectOnly(int row)
{
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(g_list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(g_list, row, FALSE);
}

/* ------------------------------------------------------------------------ */
/* Type chips                                                                */
/* ------------------------------------------------------------------------ */

typedef struct TypeCount
{
    const WCHAR *type;
    size_t count;
} TypeCount;

static int __cdecl CompareCounts(const void *a, const void *b)
{
    const TypeCount *x = a, *y = b;

    if (x->count != y->count)
        return x->count < y->count ? 1 : -1;
    return _wcsicmp(x->type, y->type);
}

static void FreeChips(void)
{
    int i;

    for (i = 0; i < g_chipCount; i++)
        DestroyWindow(g_chips[i]);
    if (g_moreChip)
        DestroyWindow(g_moreChip);
    g_chipCount = 0;
    g_moreChip = NULL;
    for (i = 0; (size_t)i < g_moreTypeCount; i++)
        free(g_moreTypes[i]);
    free(g_moreTypes);
    g_moreTypes = NULL;
    g_moreTypeCount = 0;
}

static HWND AddChip(int id, const WCHAR *text, DWORD style, HWND after)
{
    HWND chip = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
                                0, 0, 0, 0, g_dialog, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL),
                                NULL);

    if (!chip)
        return NULL;
    SendMessageW(chip, WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
    Ui_SetVariant(chip, UI_CHIP);
    /* For the Tab key: right after the control before it */
    SetWindowPos(chip, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return chip;
}

/* Makes the chips again from the results: "All", then the commonest types. */
static void BuildChips(void)
{
    TypeCount *counts = NULL;
    size_t countCount = 0, i, j;
    WCHAR text[96];
    HWND after = GetDlgItem(g_dialog, IDC_MENU);
    BOOL filterFound = !g_filter[0];

    FreeChips();
    if (!g_search)
    {
        LayoutControls();
        return;
    }

    counts = calloc(g_itemCount + 1, sizeof(*counts));
    for (i = 0; counts && i < g_itemCount; i++)
    {
        const WCHAR *type = g_items[i].r->typeName;

        for (j = 0; j < countCount; j++)
        {
            if (wcscmp(counts[j].type, type) == 0)
                break;
        }
        if (j == countCount)
            counts[countCount++].type = type;
        counts[j].count++;
    }
    if (counts)
        qsort(counts, countCount, sizeof(*counts), CompareCounts);

    _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"All\t%zu", g_itemCount);
    g_chips[0] = AddChip(IDC_CHIP_FIRST, text, BS_AUTORADIOBUTTON | WS_GROUP, after);
    g_chipTypes[0][0] = 0;
    after = g_chips[0];
    g_chipCount = 1;

    for (i = 0; counts && i < countCount && g_chipCount < MAX_CHIPS + 1; i++)
    {
        BOOL last = g_chipCount == MAX_CHIPS && countCount > (size_t)MAX_CHIPS;

        if (last)
            break;
        _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%s\t%zu", counts[i].type, counts[i].count);
        g_chips[g_chipCount] = AddChip(IDC_CHIP_FIRST + g_chipCount, text, BS_AUTORADIOBUTTON, after);
        wcsncpy_s(g_chipTypes[g_chipCount], 64, counts[i].type, _TRUNCATE);
        if (_wcsicmp(counts[i].type, g_filter) == 0)
            filterFound = TRUE;
        after = g_chips[g_chipCount];
        g_chipCount++;
    }

    /* The rest are in a menu */
    if (counts && i < countCount)
    {
        size_t rest = countCount - i;

        g_moreTypes = calloc(rest, sizeof(*g_moreTypes));
        for (j = 0; g_moreTypes && j < rest; j++)
        {
            _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%s\t%zu", counts[i + j].type,
                         counts[i + j].count);
            g_moreTypes[j] = _wcsdup(text);
            if (!g_moreTypes[j])
                break;
            if (_wcsicmp(counts[i + j].type, g_filter) == 0)
                filterFound = TRUE;
            g_moreTypeCount++;
        }
        _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%zu more", rest);
        g_moreChip = AddChip(IDC_CHIP_MORE, text, BS_PUSHBUTTON, after);
    }
    free(counts);

    if (!filterFound)
        g_filter[0] = 0;
    for (i = 0; i < (size_t)g_chipCount; i++)
        Button_SetCheck(g_chips[i], _wcsicmp(g_chipTypes[i], g_filter) == 0 ? BST_CHECKED
                                                                           : BST_UNCHECKED);
    if (g_moreChip)
    {
        BOOL inMore = g_filter[0] != 0;

        for (i = 0; i < (size_t)g_chipCount; i++)
        {
            if (_wcsicmp(g_chipTypes[i], g_filter) == 0)
                inMore = FALSE;
        }
        Ui_SetChecked(g_moreChip, inMore);
        if (inMore)
            SetWindowTextW(g_moreChip, g_filter);
    }
    LayoutControls();
}

static void SetFilter(const WCHAR *type)
{
    wcsncpy_s(g_filter, ARRAYSIZE(g_filter), type, _TRUNCATE);
    BuildChips();
    Rebuild();
    UpdateDetails();
}

static void ShowMoreTypes(void)
{
    HMENU menu = Ui_MenuCreate();
    RECT rect;
    UINT command;
    size_t i;

    if (!menu)
        return;
    for (i = 0; i < g_moreTypeCount; i++)
    {
        WCHAR type[64];
        const WCHAR *tab = wcschr(g_moreTypes[i], L'\t');

        wcsncpy_s(type, ARRAYSIZE(type), g_moreTypes[i],
                  tab ? (size_t)(tab - g_moreTypes[i]) : _TRUNCATE);
        Ui_MenuAdd(menu, ID_MORE_TYPE_FIRST + (UINT)i, g_moreTypes[i],
                   _wcsicmp(type, g_filter) == 0 ? UI_MENU_CHECKED : 0);
    }
    GetWindowRect(g_moreChip, &rect);
    command = Ui_MenuShow(menu, g_dialog, rect.left, rect.bottom + 2);
    if (command >= ID_MORE_TYPE_FIRST && command < ID_MORE_TYPE_FIRST + g_moreTypeCount)
    {
        WCHAR type[64];
        const WCHAR *text = g_moreTypes[command - ID_MORE_TYPE_FIRST];
        const WCHAR *tab = wcschr(text, L'\t');

        wcsncpy_s(type, ARRAYSIZE(type), text, tab ? (size_t)(tab - text) : _TRUNCATE);
        SetFilter(type);
    }
}

/* ------------------------------------------------------------------------ */
/* Searching                                                                 */
/* ------------------------------------------------------------------------ */

static void SetStatus(const WCHAR *text)
{
    SetDlgItemTextW(g_dialog, IDC_STATUS, text);
    ShowWindow(GetDlgItem(g_dialog, IDC_STATUS), text[0] ? SW_SHOWNA : SW_HIDE);
    LayoutControls();
}

static void UpdateControls(void)
{
    BOOL waiting = g_exitProcess != NULL;

    EnableWindow(GetDlgItem(g_dialog, IDC_ELEVATE), !waiting);
    ShowWindow(GetDlgItem(g_dialog, IDC_ELEVATE), g_elevated ? SW_HIDE : SW_SHOWNA);
    ShowWindow(GetDlgItem(g_dialog, IDC_STOP), waiting ? SW_SHOWNA : SW_HIDE);
    UpdateDetails();
}

static void ClearResults(void)
{
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    g_rowCount = 0;
    g_groupCount = 0;
    g_itemCount = 0;
    g_fetched = 0;
    g_toggledCount = 0;
    g_hotRow = -1;
    ListView_SetItemCountEx(g_list, 0, 0);
    Find_Free(g_search);
    g_search = NULL;
}

static void RunSearch(void)
{
    FindOptions options = { 0 };

    options.text = g_exact ? NULL : g_text;
    options.path = g_exact ? g_text : NULL;
    options.folder = g_exact && g_folder;
    options.type = g_typeOption[0] ? g_typeOption : NULL;
    options.matchCase = g_matchCase;

    /* Drop the rows before the results they point to. */
    ClearResults();
    App_Begin();

    SetStatus(g_done);
    g_cancelled = FALSE;
    g_search = Find_Start(&options, g_dialog, WM_SEARCH_FINISHED);
    BuildChips();

    if (!g_search)
    {
        Ui_Show(g_dialog, APP_TITLE, L"Unable to start the search.");
        return;
    }

    g_searching = TRUE;
    g_searchStarted = GetTickCount64();
    InvalidateRect(g_list, NULL, FALSE);
    SetTimer(g_dialog, TIMER_RESULTS, 250, NULL);
    SetTimer(g_dialog, TIMER_ANIM, 30, NULL);
    InvalidateRect(g_dialog, NULL, FALSE);
    UpdateDetails();
}

static BOOL IsFullPath(const WCHAR *text)
{
    return (iswalpha(text[0]) && text[1] == L':' && (text[2] == L'\\' || text[2] == L'/')) ||
           (text[0] == L'\\' && text[1] == L'\\');
}

/* Starts a new search with what has been entered. quiet: as you type, so
 * nothing is said about text that isn't ready to search for yet. */
static void StartSearch(BOOL quiet)
{
    WCHAR *text = malloc(MAX_TEXT_LENGTH * sizeof(WCHAR));
    DWORD attributes;

    KillTimer(g_dialog, TIMER_TYPE);
    if (!text || g_exitProcess)
    {
        free(text);
        return;
    }

    GetDlgItemTextW(g_dialog, IDC_TEXT, text, MAX_TEXT_LENGTH);

    if (g_optionExact && !IsFullPath(text))
    {
        free(text);
        if (!quiet)
            Ui_Show(g_dialog, APP_TITLE, L"Enter the full path of the file or folder\n\n"
                                         L"For example, C:\\Docs\\test.doc. Or turn off Exact file "
                                         L"or folder under Options.");
        return;
    }
    /* As you type: only once there is enough to search for */
    if (quiet && (g_optionExact ? GetFileAttributesW(text) == INVALID_FILE_ATTRIBUTES
                                : wcslen(text) < 3))
    {
        free(text);
        return;
    }
    /* The same search again, as you type: nothing to do. */
    if (quiet && g_text && wcscmp(text, g_text) == 0 && g_exact == g_optionExact &&
        g_matchCase == g_optionCase)
    {
        free(text);
        return;
    }

    if (g_searching)
    {
        Find_Cancel(g_search);
        g_searching = FALSE;
    }

    free(g_text);
    g_text = text;
    g_exact = g_optionExact;
    attributes = g_exact ? GetFileAttributesW(text) : INVALID_FILE_ATTRIBUTES;
    g_folder = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
    g_matchCase = g_optionCase && !g_exact;
    g_done[0] = 0;
    if (!quiet && text[0])
    {
        Settings_AddRecent(text, g_exact);
        g_recentCount = Settings_GetRecent(g_recent, RECENT_MAX);
    }
    RunSearch();
}

/* Searches again after an action. Results must not be used after this. */
static void RepeatSearch(const WCHAR *done)
{
    if (!g_text)
        return;
    wcsncpy_s(g_done, ARRAYSIZE(g_done), done, _TRUNCATE);
    RunSearch();
}

static void FinishSearch(const FindSearch *which)
{
    WCHAR status[512];
    DWORD error;

    /* Only the current search: an earlier one may have been replaced. */
    if (!g_search || which != g_search || !Find_Wait(g_search, 500))
        return;

    KillTimer(g_dialog, TIMER_RESULTS);
    KillTimer(g_dialog, TIMER_ANIM);
    g_searching = FALSE;
    g_searchTime = GetTickCount64() - g_searchStarted;

    FetchResults();
    BuildChips();
    Rebuild();
    UpdateControls();
    InvalidateRect(g_dialog, NULL, FALSE);

    error = Find_Error(g_search);

    /* An unfinished search says nothing about whether the file is in use. */
    if (g_exact && !g_itemCount && !g_cancelled && error == ERROR_SUCCESS)
    {
        if (g_done[0])
            _snwprintf_s(status, ARRAYSIZE(status), _TRUNCATE,
                         L"%s Nothing was found using it now. Try again.", g_done);
        else
            wcscpy_s(status, ARRAYSIZE(status), g_elevated
                ? L"Nothing was found using it, but protected apps and handles that don't "
                  L"respond can't be checked."
                : L"Nothing was found using it, but some apps may be hidden. Run as admin to "
                  L"check services and other users' apps.");
        SetStatus(status);
    }

    if (error != ERROR_SUCCESS && error != ERROR_CANCELLED)
    {
        WCHAR message[128];
        swprintf_s(message, ARRAYSIZE(message),
                   L"The search could not be completed (error %lu).", error);
        Ui_Show(g_dialog, APP_TITLE, message);
    }
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                  */
/* ------------------------------------------------------------------------ */

static void GetErrorText(DWORD error, WCHAR *text, size_t length)
{
    const WCHAR *known = NULL;

    switch (error)
    {
    case FIND_ERROR_STALE:
        known = L"It has changed or was closed since the search. Search again.";
        break;
    case FIND_ERROR_BLOCKED:
        known = L"It is critical to Windows, it could not be checked, or it is this app.";
        break;
    case FIND_ERROR_SHELL:
        known = L"It runs the desktop and taskbar. Use Restart instead.";
        break;
    case FIND_ERROR_NO_WINDOW:
        known = L"It has no window that can be closed safely, so it can't be asked to exit. "
                L"Nothing was changed.\n\nIf it has its own way to stop, such as a stop "
                L"command, use that. Force close app is a separate option.";
        break;
    case FIND_ERROR_BUSY:
        known = L"It has a dialog open. Nothing was changed. Finish with the dialog, then "
                L"try again.";
        break;
    case WAIT_TIMEOUT:
        known = L"It has not ended yet. Search again in a moment.";
        break;
    case ERROR_FAIL_SHUTDOWN:
    case ERROR_FAIL_RESTART:
        known = L"Windows couldn't restart it. It may not support being restarted. Exit it "
                L"instead, then start it again.";
        break;
    }

    if (known)
        wcsncpy_s(text, length, known, _TRUNCATE);
    else if (!FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, error, 0, text, (DWORD)length, NULL))
        _snwprintf_s(text, length, _TRUNCATE, L"Error %lu.", error);
}

static void CloseSelectedHandles(void)
{
    const FindResult **selected;
    UINT count = ListView_GetSelectedCount(g_list), n = 0, closed = 0, i;
    int index = -1;
    BOOL critical = FALSE;
    WCHAR message[1024], reason[512], done[256];

    /* Rows must not move between asking and closing. */
    if (g_searching || g_exitProcess || !count)
        return;

    if ((selected = malloc(count * sizeof(*selected))) == NULL)
        return;

    while (n < count && (index = ListView_GetNextItem(g_list, index, LVNI_SELECTED)) >= 0)
    {
        const FindResult *r = RowResult(index);

        if (!r || IsHeader(index) || r->kind != FIND_HANDLE)
        {
            free((void *)selected);
            MessageBeep(MB_ICONWARNING);
            return;
        }
        selected[n++] = r;
    }

    for (i = 0; i < n && !critical; i++)
        critical = Find_IsCriticalProcess(selected[i]);

    if (n == 1)
        _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                     L"Close this handle in %.100s (%lu)?\n\n%.500s\n\n",
                     selected[0]->processName, selected[0]->pid, selected[0]->name);
    else
        swprintf_s(message, ARRAYSIZE(message), L"Close the %u selected handles?\n\n", n);
    wcscat_s(message, ARRAYSIZE(message), critical
        ? L"WARNING: this includes a process that Windows may depend on. Closing its handles "
          L"can shut down the computer immediately."
        : L"This can make the program crash or lose data.");

    if (n && Ui_Confirm(g_dialog, APP_TITLE, message, L"Yes", L"No", critical))
    {
        for (i = 0; i < n; i++)
        {
            DWORD error = Find_CloseHandle(selected[i]);

            if (error == ERROR_SUCCESS)
            {
                closed++;
                Log_Add(L"Closed handle 0x%llx in %s (%lu): %s", (ULONGLONG)selected[i]->handle,
                        selected[i]->processName, selected[i]->pid, selected[i]->name);
                continue;
            }

            if (selected[i]->attributes & FIND_ATTR_PROTECT_CLOSE)
                wcscpy_s(reason, ARRAYSIZE(reason), L"It is protected from being closed.");
            else
                GetErrorText(error, reason, ARRAYSIZE(reason));

            _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                         L"Unable to close handle 0x%llx in %.100s (%lu).\n\n%s",
                         (ULONGLONG)selected[i]->handle, selected[i]->processName,
                         selected[i]->pid, reason);

            if (i + 1 == n)
                Ui_Show(g_dialog, APP_TITLE, message);
            else if (!Ui_Confirm(g_dialog, APP_TITLE, message, L"Continue with the rest", L"Stop",
                                 FALSE))
                break;
        }

        if (closed)
        {
            if (n == 1)
                _snwprintf_s(done, ARRAYSIZE(done), _TRUNCATE,
                             L"The handle was closed. %.100s (%lu) was left running.",
                             selected[0]->processName, selected[0]->pid);
            else
                swprintf_s(done, ARRAYSIZE(done), L"%u of %u handles were closed.", closed, n);
            RepeatSearch(done);
        }
    }

    free((void *)selected);
}

/* Returns a selected row's result if the whole selection is in one process. */
static const FindResult *GetSelectedProcess(void)
{
    const FindResult *first = GetSelected();
    int index = -1;

    while (first && (index = ListView_GetNextItem(g_list, index, LVNI_SELECTED)) >= 0)
    {
        const FindResult *r = RowResult(index);

        if (!r || r->pid != first->pid || r->processCreateTime != first->processCreateTime)
            first = NULL;
    }
    return first;
}

static void StopWaiting(void)
{
    KillTimer(g_dialog, TIMER_EXIT);
    if (g_exitProcess)
        CloseHandle(g_exitProcess);
    g_exitProcess = NULL;
    UpdateControls();
}

static void ExitSelectedApp(BOOL force)
{
    const FindResult *r = GetSelectedProcess();
    AppInfo *app = r ? App_Get(r) : NULL;
    WCHAR name[200], message[1024], reason[512];
    DWORD error;

    if (!r || !app || g_searching || g_exitProcess)
        return;

    _snwprintf_s(name, ARRAYSIZE(name), _TRUNCATE, L"%.100s (%.60s, %lu)", app->name,
                 r->processName, r->pid);

    error = Find_CanEndProcess(r);
    if (error == ERROR_SUCCESS)
    {
        _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE, force
            ? L"Force close %s?\n\nIts unsaved work will be lost, and files it is writing may "
              L"be damaged. If it is a service, Windows may start it again."
            : L"Exit %s?\n\nIt will be asked to close all its windows normally. Save your work "
              L"if it prompts you.", name);

        if (!Ui_Confirm(g_dialog, APP_TITLE, message, force ? L"Yes, force close" : L"Yes",
                        L"No", force))
            return;

        /* Both check the process again: it may have changed meanwhile. */
        error = force ? Find_ForceExit(r) : Find_RequestExit(r, &g_exitProcess);
    }

    if (error != ERROR_SUCCESS)
    {
        GetErrorText(error, reason, ARRAYSIZE(reason));
        _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE, L"%s was not closed.\n\n%s", name, reason);
        Ui_Show(g_dialog, APP_TITLE, message);
    }
    else if (force)
    {
        Log_Add(L"Force closed %s", name);
        _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE, L"%s was force closed.", name);
        RepeatSearch(message);
    }
    else
    {
        /* Wait for as long as it takes: it may be asking about unsaved work. */
        Log_Add(L"Asked %s to exit", name);
        wcscpy_s(g_exitName, ARRAYSIZE(g_exitName), app->name);
        _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                     L"Waiting for %s to exit. Check it for a save prompt.", app->name);
        SetTimer(g_dialog, TIMER_EXIT, 250, NULL);
        UpdateControls();
        SetStatus(message);
    }
}

static void CheckExit(void)
{
    WCHAR message[256];

    if (g_exitProcess && WaitForSingleObject(g_exitProcess, 0) == WAIT_OBJECT_0)
    {
        StopWaiting();
        Log_Add(L"%s exited", g_exitName);
        _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE, L"%s exited.", g_exitName);
        RepeatSearch(message);
    }
}

typedef struct RestartJob
{
    DWORD pid;
    ULONGLONG createTime;
} RestartJob;

static DWORD WINAPI RestartThread(void *parameter)
{
    RestartJob *job = parameter;
    DWORD error = App_Restart(job->pid, job->createTime);

    if (g_dialog)
        PostMessageW(g_dialog, WM_RESTARTED, error, 0);
    free(job);
    return 0;
}

static BOOL CanRestart(AppInfo *app)
{
    if (!app || g_elevated)
        return FALSE;
    if (!app->restartLoaded)
        App_LoadRestart(&app, 1);
    return app->restartable && (app->endError == ERROR_SUCCESS || app->shell);
}

static void RestartSelectedApp(void)
{
    const FindResult *r = GetSelectedProcess();
    AppInfo *app = r ? App_Get(r) : NULL;
    WCHAR message[1024];
    RestartJob *job;
    HANDLE thread;

    if (!app || g_restarting || g_exitProcess)
        return;
    if (!CanRestart(app))
    {
        Ui_Show(g_dialog, APP_TITLE, g_elevated
            ? L"Restart is only available when this app runs normally, not as admin\n\nOtherwise "
              L"the app would start again with admin rights."
            : L"This app can't be restarted automatically\n\nIt hasn't told Windows how to start "
              L"again. Exit it instead, then start it yourself.");
        return;
    }

    _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                 L"Restart %s?\n\nWindows will ask it to close, then start it again. Apps that "
                 L"support this usually reopen what you had open.", app->name);
    if (!Ui_Confirm(g_dialog, APP_TITLE, message, L"Restart", L"Cancel", FALSE))
        return;

    if ((job = malloc(sizeof(*job))) == NULL)
        return;
    job->pid = app->pid;
    job->createTime = app->createTime;
    thread = CreateThread(NULL, 0, RestartThread, job, 0, NULL);
    if (!thread)
    {
        free(job);
        return;
    }
    CloseHandle(thread);

    g_restarting = TRUE;
    wcscpy_s(g_exitName, ARRAYSIZE(g_exitName), app->name);
    Log_Add(L"Restarting %s (%lu)", app->name, app->pid);
    _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE, L"Restarting %s...", app->name);
    SetStatus(message);
}

static void SetClipboardText(const WCHAR *text, size_t length)
{
    HGLOBAL memory;

    if (!OpenClipboard(g_dialog))
        return;
    EmptyClipboard();
    memory = GlobalAlloc(GMEM_MOVEABLE, (length + 1) * sizeof(WCHAR));
    if (memory)
    {
        WCHAR *target = GlobalLock(memory);

        if (target)
        {
            memcpy(target, text, length * sizeof(WCHAR));
            target[length] = 0;
            GlobalUnlock(memory);
        }
        if (!target || !SetClipboardData(CF_UNICODETEXT, memory))
            GlobalFree(memory);
    }
    CloseClipboard();
}

typedef struct TextBuffer
{
    WCHAR *text;
    size_t used, capacity;
} TextBuffer;

static void Append(TextBuffer *buffer, const WCHAR *text)
{
    size_t length = wcslen(text);

    if (!buffer->text && buffer->capacity)
        return; /* out of memory earlier */
    if (!Grow((void **)&buffer->text, &buffer->capacity, buffer->used + length + 1, sizeof(WCHAR)))
    {
        free(buffer->text);
        buffer->text = NULL;
        buffer->capacity = 1;
        return;
    }
    memcpy(buffer->text + buffer->used, text, length * sizeof(WCHAR));
    buffer->used += length;
    buffer->text[buffer->used] = 0;
}

static void AppendRow(TextBuffer *buffer, int row, WCHAR *cell)
{
    int column;

    for (column = 0; column < COL_COUNT; column++)
    {
        GetCellText(row, column, cell, MAX_TEXT_LENGTH);
        Append(buffer, cell);
        Append(buffer, column + 1 < COL_COUNT ? L"\t" : L"\r\n");
    }
}

static void CopySelected(void)
{
    TextBuffer buffer = { 0 };
    WCHAR *cell = malloc(MAX_TEXT_LENGTH * sizeof(WCHAR));
    int index = -1;

    if (!cell || !ListView_GetSelectedCount(g_list))
    {
        free(cell);
        return;
    }

    while ((index = ListView_GetNextItem(g_list, index, LVNI_SELECTED)) >= 0)
    {
        AppendRow(&buffer, index, cell);

        /* A closed group's row also copies what is inside it. */
        if (IsHeader(index) && g_groups[g_rows[index].group].collapsed)
        {
            const Group *g = &g_groups[g_rows[index].group];
            size_t i;

            for (i = 0; i < g_itemCount; i++)
            {
                if (g_items[i].app == g->app &&
                    (!g_filter[0] || _wcsicmp(g_items[i].r->typeName, g_filter) == 0))
                {
                    /* Format it as an ungrouped row would be */
                    WCHAR line[MAX_PATH * 4];

                    _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE, L"%s (%lu)\t%s\t%s\t0x%llx\r\n",
                                 g_items[i].r->processName, g_items[i].r->pid,
                                 g_items[i].r->typeName, g_items[i].r->name,
                                 (ULONGLONG)g_items[i].r->handle);
                    Append(&buffer, line);
                }
            }
        }
    }

    if (buffer.text)
        SetClipboardText(buffer.text, buffer.used);
    free(buffer.text);
    free(cell);
}

/* Only drive-letter and UNC paths: never hand device names to the shell. */
static BOOL HasFilePath(const FindResult *r)
{
    const WCHAR *name = r->name;

    if (r->kind == FIND_HANDLE && wcscmp(r->typeName, L"File") != 0 &&
        wcscmp(r->typeName, L"Section") != 0)
        return FALSE;

    return (iswalpha(name[0]) && name[1] == L':' && name[2] == L'\\') ||
           (name[0] == L'\\' && name[1] == L'\\' && iswalnum(name[2]));
}

static void ShowWindowsProperties(void)
{
    const FindResult *r = GetSelected();

    if (r && !IsHeader(ListView_GetNextItem(g_list, -1, LVNI_SELECTED)) && HasFilePath(r))
        SHObjectProperties(g_dialog, SHOP_FILEPATH, r->name, NULL);
}

static void OpenLocation(void)
{
    int row = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    const FindResult *r = RowResult(row);
    const WCHAR *path = NULL;
    PIDLIST_ABSOLUTE item;

    if (!r)
        return;
    if (IsHeader(row))
        path = RowApp(row)->path[0] ? RowApp(row)->path : NULL;
    else if (HasFilePath(r))
        path = r->name;
    if (!path)
        return;

    /* Not "explorer /select,": the path would need quoting. */
    if (SUCCEEDED(SHParseDisplayName(path, NULL, &item, 0, NULL)))
    {
        SHOpenFolderAndSelectItems(item, 0, NULL, 0);
        ILFree(item);
    }
    else
    {
        Ui_Show(g_dialog, APP_TITLE, L"The file no longer exists, or cannot be accessed.");
    }
}

static BOOL GetProgramPath(WCHAR *path, DWORD length)
{
    DWORD used = GetModuleFileNameW(NULL, path, length);

    return used && used < length;
}

/* Starts again as admin, with the same search. */
static void RunElevated(void)
{
    WCHAR path[MAX_PATH * 4];
    WCHAR *text = malloc(MAX_TEXT_LENGTH * sizeof(WCHAR));
    WCHAR *parameters = NULL;
    ShellArgs args = { SHELL_OPEN };

    if (text && GetProgramPath(path, ARRAYSIZE(path)))
    {
        GetDlgItemTextW(g_dialog, IDC_TEXT, text, MAX_TEXT_LENGTH);

        args.exact = text[0] && g_optionExact;
        args.folder = args.exact && g_folder;
        args.matchCase = g_optionCase;
        args.window = TRUE;
        if (text[0] || g_text)
            args.text = text;
        if (g_typeOption[0])
            args.type = g_typeOption;

        parameters = Shell_FormatArgs(&args);
        if (parameters &&
            (INT_PTR)ShellExecuteW(g_dialog, L"runas", path, parameters, NULL, SW_SHOWNORMAL) > 32)
            DestroyWindow(g_dialog); /* the new one takes over */
    }

    free(parameters);
    free(text);
}

/* Adds or removes our entries in File Explorer's right-click menu. */
static DWORD UpdateShellMenu(BOOL add)
{
    WCHAR path[MAX_PATH * 4];
    DWORD error;

    if (!add)
        error = Shell_RemoveMenu(HKEY_CURRENT_USER);
    else if (GetProgramPath(path, ARRAYSIZE(path)))
        error = Shell_AddMenu(HKEY_CURRENT_USER, path);
    else
        error = ERROR_BAD_PATHNAME;

    if (error == ERROR_SUCCESS)
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return error;
}

static void ShowMenuError(HWND owner, DWORD error)
{
    WCHAR reason[512], message[768];

    if (error == ERROR_BAD_PATHNAME)
        wcscpy_s(reason, ARRAYSIZE(reason),
                 L"The path to this app is too long or contains a % sign. Move it and try again.");
    else
        GetErrorText(error, reason, ARRAYSIZE(reason));

    _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                 L"The right-click menu could not be changed.\n\n%s", reason);
    Ui_Show(owner, APP_TITLE, message);
}

static void ToggleMenu(void)
{
    BOOL add = !Shell_HasMenu(HKEY_CURRENT_USER);
    DWORD error;

    if (g_elevated || g_exitProcess)
        return;

    if (!(add
            ? Ui_Confirm(g_dialog, APP_TITLE,
                         L"Add \"" SHELL_MENU_TEXT L"\" to the right-click menu?\n\n"
                         L"This adds it for files and folders, for your Windows account only. On "
                         L"Windows 11, it is under Show more options.", L"Add", L"Cancel", FALSE)
            : Ui_Confirm(g_dialog, APP_TITLE,
                         L"Remove \"" SHELL_MENU_TEXT L"\" from the right-click menu?\n\n"
                         L"This only removes the menu entries for your Windows account. It doesn't "
                         L"delete this app, and you can add them back under Options.",
                         L"Remove", L"Cancel", FALSE)))
        return;

    error = UpdateShellMenu(add);
    if (error != ERROR_SUCCESS)
        ShowMenuError(g_dialog, error);
    else
    {
        Log_Add(add ? L"Added the right-click menu entries" : L"Removed the right-click menu entries");
        if (!g_exitProcess)
            SetStatus(add ? L"The right-click menu entries were added."
                          : L"The right-click menu entries were removed.");
    }
}

/* ------------------------------------------------------------------------ */
/* Report and activity                                                       */
/* ------------------------------------------------------------------------ */

static void BuildReport(TextBuffer *buffer)
{
    WCHAR line[MAX_PATH * 4], when[64];
    SYSTEMTIME now;
    FILETIME time;
    size_t i;

    GetLocalTime(&now);
    GetSystemTimeAsFileTime(&time);
    Describe_Time(((ULONGLONG)time.dwHighDateTime << 32) | time.dwLowDateTime, when, ARRAYSIZE(when));

    Append(buffer, L"WhoHandlesIt report\r\n");
    _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE, L"Created %s, running %s\r\n\r\n", when,
                 g_elevated ? L"as admin" : L"as a normal user");
    Append(buffer, line);

    if (g_text)
    {
        _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE, L"Search: \"%s\"%s%s\r\n", g_text,
                     g_exact ? (g_folder ? L" (folder)" : L" (exact file)") : L"",
                     g_matchCase ? L" (match case)" : L"");
        Append(buffer, line);
        _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE,
                     L"%zu result%s in %zu app%s, %ld handle%s didn't answer\r\n\r\n", g_itemCount,
                     g_itemCount == 1 ? L"" : L"s", g_groupCount, g_groupCount == 1 ? L"" : L"s",
                     g_search ? Find_TimeoutCount(g_search) : 0,
                     g_search && Find_TimeoutCount(g_search) == 1 ? L"" : L"s");
        Append(buffer, line);

        if (g_grouped && g_groupCount)
        {
            Append(buffer, L"Apps\r\n");
            for (i = 0; i < g_groupCount; i++)
            {
                _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE, L"- %s (%s, PID %lu): %d result%s\r\n",
                             g_groups[i].app->name, g_groups[i].app->exeName, g_groups[i].app->pid,
                             g_groups[i].count, g_groups[i].count == 1 ? L"" : L"s");
                Append(buffer, line);
            }
            Append(buffer, L"\r\n");
        }
    }

    Append(buffer, L"Activity\r\n");
    if (!Log_Count())
        Append(buffer, L"Nothing was changed.\r\n");
    for (i = 0; i < Log_Count(); i++)
    {
        Append(buffer, Log_Get(i));
        Append(buffer, L"\r\n");
    }
}

static void ShowActivity(void)
{
    TextBuffer buffer = { 0 };
    size_t i;

    Append(&buffer, L"Activity\n\n");
    if (!Log_Count())
        Append(&buffer, L"Nothing has been changed yet. Closed handles, apps that were exited "
                        L"or restarted, and files that were changed are listed here.");
    for (i = 0; i < Log_Count(); i++)
    {
        Append(&buffer, Log_Get(i));
        Append(&buffer, L"\n");
    }
    if (!buffer.text)
        return;

    if (Ui_Confirm(g_dialog, APP_TITLE, buffer.text, L"Copy report", L"Close", FALSE))
    {
        TextBuffer report = { 0 };

        BuildReport(&report);
        if (report.text)
        {
            SetClipboardText(report.text, report.used);
            SetStatus(L"A report was copied. Paste it into a ticket, an email or a chat.");
        }
        free(report.text);
    }
    free(buffer.text);
}

static void ShowShortcuts(void)
{
    Ui_Show(g_dialog, APP_TITLE,
            L"Keyboard shortcuts\n\n"
            L"Ctrl+F\tGo to the search box\n"
            L"Enter\tSearch now, or show the selected row's details\n"
            L"Esc\tStop the search, or close the window\n"
            L"F5\tSearch again\n"
            L"Del\tClose the selected handles\n"
            L"Ctrl+C\tCopy the selected rows\n"
            L"Ctrl+A\tSelect all rows\n"
            L"Left, Right\tClose or open an app's group\n"
            L"Ctrl+L\tActivity and report\n"
            L"Win+Shift+U\tCheck what's selected in File Explorer");
}

/* ------------------------------------------------------------------------ */
/* Notification area and shortcut                                            */
/* ------------------------------------------------------------------------ */

static void SetTrayIcon(BOOL add)
{
    NOTIFYICONDATAW icon = { sizeof(icon) };

    icon.hWnd = g_dialog;
    icon.uID = TRAY_ID;
    if (!add)
    {
        Shell_NotifyIconW(NIM_DELETE, &icon);
        return;
    }
    icon.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    icon.uCallbackMessage = WM_TRAY;
    LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &icon.hIcon);
    wcscpy_s(icon.szTip, ARRAYSIZE(icon.szTip), L"What's using this? (Win+Shift+U)");
    Shell_NotifyIconW(NIM_ADD, &icon);
    icon.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &icon);
    if (icon.hIcon)
        DestroyIcon(icon.hIcon);
}

static void BringToFront(void)
{
    ShowWindow(g_dialog, IsIconic(g_dialog) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_dialog);
}

/* The shortcut: open the popup for what is selected in File Explorer. */
static void CheckExplorerSelection(HWND foreground)
{
    WCHAR path[MAX_PATH * 4];
    BOOL folder = FALSE;

    if (Explorer_GetSelection(foreground, path, ARRAYSIZE(path), &folder))
    {
        Popup_Open(path, folder);
        return;
    }
    MessageBeep(MB_ICONINFORMATION);
    if (IsWindowVisible(g_dialog))
        SetStatus(L"Select a file or folder in File Explorer first, then press Win+Shift+U.");
}

static void ShowTrayMenu(void)
{
    HMENU menu = Ui_MenuCreate();
    POINT point;
    UINT command;
    HWND foreground = GetForegroundWindow();

    if (!menu)
        return;
    Ui_MenuAdd(menu, ID_TRAY_OPEN, L"&Open", UI_MENU_DEFAULT);
    Ui_MenuAdd(menu, ID_TRAY_CHECK, L"&Check the file selected in File Explorer\tWin+Shift+U",
               g_hotkey ? 0 : UI_MENU_DISABLED);
    Ui_MenuAdd(menu, 0, NULL, 0);
    Ui_MenuAdd(menu, ID_TRAY_QUIT, L"&Quit", 0);

    GetCursorPos(&point);
    SetForegroundWindow(g_dialog); /* so that the menu closes when clicking elsewhere */
    command = Ui_MenuShow(menu, g_dialog, point.x, point.y);
    PostMessageW(g_dialog, WM_NULL, 0, 0);

    switch (command)
    {
    case ID_TRAY_OPEN:  BringToFront(); break;
    case ID_TRAY_CHECK: CheckExplorerSelection(foreground); break;
    case ID_TRAY_QUIT:  DestroyWindow(g_dialog); break;
    }
}

/* ------------------------------------------------------------------------ */
/* Menus                                                                     */
/* ------------------------------------------------------------------------ */

static void ShowContextMenu(int x, int y)
{
    int row = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    const FindResult *first = RowResult(row);
    const FindResult *process = GetSelectedProcess();
    AppInfo *app = process ? App_Get(process) : NULL;
    UINT count = ListView_GetSelectedCount(g_list), close = 0, end = 0, restart = 0;
    const WCHAR *closeText = L"C&lose handle\tDel", *blocked = L"";
    WCHAR text[160];
    DWORD error;
    HMENU menu;
    UINT command;
    int index = -1;
    BOOL header = IsHeader(row);

    if (!first)
        return;

    if (x == -1 && y == -1) /* opened from the keyboard */
    {
        RECT rect = { 0 };
        POINT point;

        ListView_GetItemRect(g_list, row, &rect, LVIR_LABEL);
        point.x = rect.left + S(24);
        point.y = rect.bottom;
        ClientToScreen(g_list, &point);
        x = point.x;
        y = point.y;
    }

    end = process ? 0 : UI_MENU_DISABLED;
    if (g_searching || g_exitProcess)
        close = end = UI_MENU_DISABLED;
    while (!close && (index = ListView_GetNextItem(g_list, index, LVNI_SELECTED)) >= 0)
    {
        const FindResult *r = RowResult(index);

        if (IsHeader(index))
        {
            close = UI_MENU_DISABLED;
            closeText = L"C&lose handle (select handles, not apps)";
        }
        else if (r && r->kind != FIND_HANDLE)
        {
            close = UI_MENU_DISABLED;
            closeText = L"C&lose handle (DLLs and mapped files have none)";
        }
    }

    if (!end && (error = Find_CanEndProcess(process)) != ERROR_SUCCESS)
    {
        end = UI_MENU_DISABLED;
        blocked = error == FIND_ERROR_STALE ? L" (changed since the search)" :
                  error == FIND_ERROR_BLOCKED && process->pid == GetCurrentProcessId()
                      ? L" (blocked: this is the current app)" :
                  error == FIND_ERROR_SHELL ? L" (use Restart)" :
                  error == FIND_ERROR_BLOCKED
                      ? (g_elevated ? L" (blocked: Windows needs this process)"
                                    : L" (needs admin rights)")
                      : L" (blocked: this process can't be checked)";
    }
    restart = app && !g_searching && !g_exitProcess && !g_restarting && CanRestart(app)
                  ? 0 : UI_MENU_DISABLED;

    if ((menu = Ui_MenuCreate()) == NULL)
        return;

    if (header)
    {
        Ui_MenuAdd(menu, ID_TOGGLE_GROUP, g_groups[g_rows[row].group].collapsed
                                              ? L"Sho&w its results\tRight" : L"Hi&de its results\tLeft",
                   count == 1 ? 0 : UI_MENU_DISABLED);
        Ui_MenuAdd(menu, 0, NULL, 0);
    }
    else
    {
        Ui_MenuAdd(menu, ID_CLOSE_HANDLE, closeText, close);
    }
    swprintf_s(text, ARRAYSIZE(text), L"E&xit app%s", blocked);
    Ui_MenuAdd(menu, ID_EXIT_APP, text, end);
    Ui_MenuAdd(menu, ID_RESTART_APP, L"&Restart app", restart);
    swprintf_s(text, ARRAYSIZE(text), L"F&orce close app%s", blocked);
    Ui_MenuAdd(menu, ID_FORCE_EXIT, text, end | (end ? 0 : UI_MENU_DANGER));
    Ui_MenuAdd(menu, 0, NULL, 0);
    Ui_MenuAdd(menu, ID_OPEN_LOCATION, L"Show in &folder",
               count == 1 && (header ? app && app->path[0] : HasFilePath(first)) ? 0 : UI_MENU_DISABLED);
    Ui_MenuAdd(menu, ID_DETAILS, L"De&tails\tEnter", (count == 1 ? 0 : UI_MENU_DISABLED) | UI_MENU_DEFAULT);
    if (!header)
        Ui_MenuAdd(menu, ID_PROPERTIES, L"File &properties",
                   count == 1 && HasFilePath(first) ? 0 : UI_MENU_DISABLED);
    Ui_MenuAdd(menu, 0, NULL, 0);
    Ui_MenuAdd(menu, ID_COPY, L"&Copy\tCtrl+C", 0);

    command = Ui_MenuShow(menu, g_dialog, x, y);
    if (command)
        SendMessageW(g_dialog, WM_COMMAND, command, 0);
}

static void ShowOptions(void)
{
    HMENU menu = Ui_MenuCreate();
    RECT rect;
    UINT command;
    BOOL hasMenu = Shell_HasMenu(HKEY_CURRENT_USER);

    if (!menu)
        return;
    Ui_MenuAdd(menu, ID_OPT_EXACT, L"&Exact file or folder", g_optionExact ? UI_MENU_CHECKED : 0);
    Ui_MenuAdd(menu, ID_OPT_CASE, L"&Match case",
               (g_optionCase ? UI_MENU_CHECKED : 0) | (g_optionExact ? UI_MENU_DISABLED : 0));
    Ui_MenuAdd(menu, 0, NULL, 0);
    Ui_MenuAdd(menu, ID_OPT_GROUP, L"&Group by app", g_grouped ? UI_MENU_CHECKED : 0);
    Ui_MenuAdd(menu, ID_OPT_DETAILS, L"Show &details", g_showDetails ? UI_MENU_CHECKED : 0);
    Ui_MenuAdd(menu, ID_OPT_TRAY, L"&Keep running in the notification area",
               g_tray ? UI_MENU_CHECKED : 0);
    Ui_MenuAdd(menu, 0, NULL, 0);
    if (!g_elevated)
        Ui_MenuAdd(menu, ID_OPT_ELEVATE, L"Run as &admin", g_exitProcess ? UI_MENU_DISABLED : 0);
    Ui_MenuAdd(menu, ID_OPT_MENU, g_elevated ? L"&Right-click menu (not as admin)" :
                                  hasMenu ? L"Remove from &right-click menu"
                                          : L"Add to &right-click menu",
               g_elevated || g_exitProcess ? UI_MENU_DISABLED : 0);
    Ui_MenuAdd(menu, 0, NULL, 0);
    Ui_MenuAdd(menu, ID_OPT_ACTIVITY, L"Activity and re&port\tCtrl+L", 0);
    Ui_MenuAdd(menu, ID_OPT_KEYS, L"Keyboard &shortcuts", 0);
    Ui_MenuAdd(menu, 0, NULL, 0);
    Ui_MenuAdd(menu, ID_OPT_ABOUT, L"&About WhoHandlesIt", 0);

    GetWindowRect(GetDlgItem(g_dialog, IDC_MENU), &rect);
    command = Ui_MenuShow(menu, g_dialog, rect.left, rect.bottom + 2);
    if (command)
        SendMessageW(g_dialog, WM_COMMAND, command, 0);
}

static void ShowColumnMenu(void)
{
    HMENU menu = Ui_MenuCreate();
    POINT point;
    UINT command;
    int i;

    if (!menu)
        return;
    for (i = 0; i < COL_COUNT; i++)
        Ui_MenuAdd(menu, ID_COLUMN_FIRST + i, g_columns[i].title,
                   (g_columnShown[i] ? UI_MENU_CHECKED : 0) |
                   (i == COL_NAME ? UI_MENU_DISABLED : 0));
    GetCursorPos(&point);
    command = Ui_MenuShow(menu, g_dialog, point.x, point.y);
    if (command >= ID_COLUMN_FIRST && command < ID_COLUMN_FIRST + COL_COUNT)
    {
        int column = (int)(command - ID_COLUMN_FIRST);

        g_columnShown[column] = !g_columnShown[column];
        ListView_SetColumnWidth(g_list, column,
                                g_columnShown[column] ? Ui_Scale(g_list, g_columns[column].width) : 0);
    }
}

/* ------------------------------------------------------------------------ */
/* Drawing the list                                                          */
/* ------------------------------------------------------------------------ */

static COLORREF GetTypeColor(const FindResult *r)
{
    const WCHAR *type = r->typeName;

    if (r->kind != FIND_HANDLE)
        return Ui.green;
    if (wcscmp(type, L"File") == 0 || wcscmp(type, L"Section") == 0)
        return Ui.blue;
    if (wcscmp(type, L"Key") == 0)
        return Ui.accent;
    if (wcscmp(type, L"Process") == 0 || wcscmp(type, L"Thread") == 0 ||
        wcscmp(type, L"Token") == 0 || wcscmp(type, L"Job") == 0)
        return Ui.sky;
    return Ui.textSecondary;
}

static void DrawPill(HDC dc, HWND window, const WCHAR *text, RECT cell, COLORREF color,
                     COLORREF under, BOOL mono)
{
    HFONT font = mono ? UiFont.caption : UiFont.captionBold;
    HGDIOBJ old = SelectObject(dc, font);
    RECT label = cell, size = { 0 };
    int height = Ui_Scale(window, 20);

    DrawTextW(dc, text, -1, &size, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);

    label.right = min(cell.right, cell.left + size.right + Ui_Scale(window, 12));
    label.top = (cell.top + cell.bottom - height) / 2;
    label.bottom = label.top + height;
    if (Ui.highContrast)
        Ui_RoundRect(dc, &label, Ui_Scale(window, UI_RADIUS_SMALL), CLR_NONE, Ui.text);
    else
        Ui_RoundRect(dc, &label, Ui_Scale(window, UI_RADIUS_SMALL), Ui_Blend(color, under, 15),
                     CLR_NONE);
    InflateRect(&label, -Ui_Scale(window, 6), 0);
    /* Darker in the light theme, so that it is easier to read */
    Ui_Text(dc, text, label, font,
            Ui.highContrast ? Ui.text : Ui_Blend(color, Ui.text, Ui.dark ? 85 : 65),
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

/* The buttons shown on the row under the mouse, from the right. */
static int HoverButtons(int row, RECT *rects, UINT *ids)
{
    RECT bounds, client;
    const FindResult *r = RowResult(row);
    int count = 0, size = Ui_Scale(g_list, 26), gap = Ui_Scale(g_list, 4), x, i;

    if (!r || IsHeader(row) || !ListView_GetItemRect(g_list, row, &bounds, LVIR_BOUNDS))
        return 0;
    GetClientRect(g_list, &client);

    ids[count++] = ID_COPY;
    if (HasFilePath(r))
        ids[count++] = ID_OPEN_LOCATION;
    if (r->kind == FIND_HANDLE && !g_searching && !g_exitProcess)
        ids[count++] = ID_CLOSE_HANDLE;

    x = client.right - Ui_Scale(g_list, 10);
    for (i = count - 1; i >= 0; i--)
    {
        rects[i].right = x;
        rects[i].left = x - size;
        rects[i].top = (bounds.top + bounds.bottom - size) / 2;
        rects[i].bottom = rects[i].top + size;
        x -= size + gap;
    }
    return count;
}

static void DrawHeaderRow(HDC dc, int row, RECT bounds, COLORREF under, BOOL selected)
{
    const Group *g = &g_groups[g_rows[row].group];
    const AppInfo *app = g->app;
    RECT rect = bounds, text;
    WCHAR detail[128];
    int icon = Ui_Scale(g_list, 20), x;
    HICON image;
    COLORREF color = selected && Ui.highContrast ? Ui.onAccent : Ui.text;

    rect.left = Ui_Scale(g_list, 8);
    rect.right = rect.left + Ui_Scale(g_list, 20);
    Ui_Glyph(dc, g->collapsed ? UI_GLYPH_RIGHT : UI_GLYPH_CHEVRON, rect, Ui.textSecondary);

    x = rect.right + Ui_Scale(g_list, 6);
    image = App_Icon(app, icon);
    if (image)
        DrawIconEx(dc, x, (bounds.top + bounds.bottom - icon) / 2, image, icon, icon, 0, NULL, DI_NORMAL);
    x += icon + Ui_Scale(g_list, 10);

    /* On the right: the PID and how many results */
    _snwprintf_s(detail, ARRAYSIZE(detail), _TRUNCATE, L"PID %lu  \x00B7  %d result%s", app->pid,
                 g->count, g->count == 1 ? L"" : L"s");
    text = bounds;
    text.right -= Ui_Scale(g_list, 14);
    text.left = text.right - Ui_Scale(g_list, 190);
    Ui_Text(dc, detail, text, UiFont.caption, selected && Ui.highContrast ? color : Ui.textTertiary,
            DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);

    text.right = text.left - Ui_Scale(g_list, 8);
    text.left = x;
    {
        RECT size = { 0 };
        HGDIOBJ old = SelectObject(dc, UiFont.semibold);

        DrawTextW(dc, app->name, -1, &size, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, old);
        size.right = min(size.right, text.right - text.left);

        Ui_Text(dc, app->name, text, UiFont.semibold, color,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        text.left += size.right + Ui_Scale(g_list, 10);

        if (app->critical && text.left < text.right)
        {
            RECT pill = text;
            DrawPill(dc, g_list, g_elevated ? L"System" : L"Protected", pill, Ui.accent, under, FALSE);
            text.left += Ui_Scale(g_list, 80);
        }
        if (text.left < text.right)
        {
            WCHAR sub[300];

            _snwprintf_s(sub, ARRAYSIZE(sub), _TRUNCATE, L"%s%s%s", app->exeName,
                         app->company[0] ? L"  \x00B7  " : L"", app->company);
            Ui_Text(dc, sub, text, UiFont.caption,
                    selected && Ui.highContrast ? color : Ui.textTertiary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
    }
}

static void DrawRow(HDC dc, int row)
{
    BOOL selected = (ListView_GetItemState(g_list, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
    BOOL focused = GetFocus() == g_list &&
                   (ListView_GetItemState(g_list, row, LVIS_FOCUSED) & LVIS_FOCUSED) != 0 &&
                   !(SendMessageW(g_list, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    BOOL hot = row == g_hotRow && !Ui.highContrast;
    BOOL highlighted = selected || hot;
    BOOL header = IsHeader(row);
    COLORREF under = selected ? Ui.active : highlighted ? Ui.hover : Ui.background;
    HWND headerControl = ListView_GetHeader(g_list);
    const FindResult *r;
    RECT client, bounds, cell, hover[3];
    UINT ids[3];
    WCHAR text[1024];
    int column, pad = Ui_Scale(g_list, 10), hoverCount = 0, i;

    GetClientRect(g_list, &client);
    if (row < 0 || (size_t)row >= g_rowCount ||
        !ListView_GetItemRect(g_list, row, &bounds, LVIR_BOUNDS))
        return;
    r = RowResult(row);

    bounds.left = 0;
    bounds.right = client.right;
    SetDCBrushColor(dc, Ui.background);
    FillRect(dc, &bounds, GetStockObject(DC_BRUSH));

    /* A group's row has a faint band, so that groups are easy to tell apart. */
    if (header && !highlighted)
    {
        RECT band = bounds;
        InflateRect(&band, 0, -1);
        if (!Ui.highContrast)
            Ui_RoundRect(dc, &band, Ui_Scale(g_list, UI_RADIUS_SMALL), Ui.secondary, CLR_NONE);
        under = Ui.secondary;
    }
    if (highlighted || focused)
    {
        RECT band = bounds;
        InflateRect(&band, 0, -1);
        Ui_RoundRect(dc, &band, Ui_Scale(g_list, UI_RADIUS_SMALL), under,
                     focused ? Ui.accent : CLR_NONE);
    }
    if (header && !Ui.highContrast && selected)
    {
        /* A bar on the left, in the accent color */
        RECT bar = { bounds.left + 1, bounds.top + Ui_Scale(g_list, 8), bounds.left + Ui_Scale(g_list, 4),
                     bounds.bottom - Ui_Scale(g_list, 8) };
        Ui_RoundRect(dc, &bar, Ui_Scale(g_list, 2), Ui.accent, CLR_NONE);
    }

    if (header)
    {
        DrawHeaderRow(dc, row, bounds, under, selected);
        return;
    }

    if (hot)
        hoverCount = HoverButtons(row, hover, ids);

    for (column = 0; column < COL_COUNT; column++)
    {
        COLORREF color = column == COL_PROCESS || column == COL_NAME ? Ui.text : Ui.textSecondary;
        HFONT font = column == COL_HANDLE || column == COL_OBJECT ? UiFont.mono : UiFont.normal;

        /* Taken from the header, so that they line up with it. */
        if (!Header_GetItemRect(headerControl, column, &cell) || cell.right - cell.left <= 0)
            continue;
        MapWindowPoints(headerControl, g_list, (POINT *)&cell, 2);
        cell.top = bounds.top;
        cell.bottom = bounds.bottom;
        if (cell.right <= 0 || cell.left >= client.right)
            continue;
        /* Room for the buttons on the right */
        if (hoverCount)
            cell.right = min(cell.right, hover[0].left - Ui_Scale(g_list, 6));

        cell.left += pad;
        cell.right -= Ui_Scale(g_list, 4);
        if (cell.right <= cell.left)
            continue;
        if (selected && Ui.highContrast)
            color = Ui.onAccent;

        if (column == COL_PROCESS)
        {
            const AppInfo *app = RowApp(row);
            int icon = Ui_Scale(g_list, 16);

            /* Inside a group, the app is already named above. */
            if (g_grouped)
                continue;
            if (app)
            {
                HICON image = App_Icon(app, icon);
                RECT size = { 0 };
                HGDIOBJ old;

                if (image && cell.right - cell.left > icon)
                    DrawIconEx(dc, cell.left, (cell.top + cell.bottom - icon) / 2, image, icon, icon,
                               0, NULL, DI_NORMAL);
                cell.left += icon + Ui_Scale(g_list, 8);
                old = SelectObject(dc, UiFont.normal);
                DrawTextW(dc, app->name, -1, &size, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(dc, old);
                Ui_Text(dc, app->name, cell, UiFont.normal, color,
                        DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
                cell.left += size.right + Ui_Scale(g_list, 8);
                if (cell.left < cell.right)
                {
                    _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%lu", r->pid);
                    Ui_Text(dc, text, cell, UiFont.mono, selected && Ui.highContrast ? color
                                                                                    : Ui.textTertiary,
                            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
                }
            }
            continue;
        }

        if (column == COL_HANDLE && r->kind != FIND_HANDLE)
        {
            /* A DLL has no handle: this is where it is loaded. */
            RECT label = cell;

            Ui_Text(dc, L"base", label, UiFont.caption,
                    selected && Ui.highContrast ? color : Ui.textTertiary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            cell.left += Ui_Scale(g_list, 34);
            if (cell.right <= cell.left)
                continue;
        }

        if (column == COL_ACCESS && r->kind == FIND_HANDLE)
        {
            Describe_Access(r, text, ARRAYSIZE(text));
        }
        else
        {
            GetCellText(row, column, text, ARRAYSIZE(text));
        }
        if (!text[0])
            continue;

        if (column == COL_TYPE)
        {
            DrawPill(dc, g_list, text, cell, GetTypeColor(r), under, FALSE);
            continue;
        }

        Ui_Text(dc, text, cell, font, color,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX |
                (column == COL_NAME || column == COL_ORIGINAL ? DT_PATH_ELLIPSIS : DT_END_ELLIPSIS));
    }

    for (i = 0; i < hoverCount; i++)
    {
        const WCHAR *glyph = ids[i] == ID_COPY ? UI_GLYPH_COPY :
                             ids[i] == ID_OPEN_LOCATION ? UI_GLYPH_FOLDER : UI_GLYPH_CLOSE;

        Ui_RoundRect(dc, &hover[i], Ui_Scale(g_list, UI_RADIUS_SMALL), Ui.card, Ui.borderStrong);
        Ui_Glyph(dc, glyph, hover[i], ids[i] == ID_CLOSE_HANDLE ? Ui.error : Ui.textSecondary);
    }
}

/* Covers the lines that Windows draws between columns below the last row,
 * and shows what to do when there are no rows. */
static void DrawBelowRows(HDC dc)
{
    RECT rect, row;
    int i;

    GetClientRect(g_list, &rect);
    rect.top = Ui_Scale(g_list, 34); /* the header */
    if (g_rowCount && ListView_GetItemRect(g_list, (int)g_rowCount - 1, &row, LVIR_BOUNDS))
        rect.top = max(rect.top, row.bottom);
    if (rect.top >= rect.bottom)
        return;

    SetDCBrushColor(dc, Ui.background);
    FillRect(dc, &rect, GetStockObject(DC_BRUSH));

    for (i = 0; i < RECENT_MAX; i++)
        SetRectEmpty(&g_recentRects[i]);
    if (g_rowCount)
        return;

    if (g_searching)
    {
        Ui_Text(dc, L"Searching every app...", rect, UiFont.normal, Ui.textSecondary,
                DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        return;
    }

    if (g_search)
    {
        RECT line = rect;

        line.bottom = (rect.top + rect.bottom) / 2;
        line.top = line.bottom - Ui_Scale(g_list, 24);
        Ui_Text(dc, g_itemCount ? L"Nothing of this type" : L"No results", line, UiFont.heading,
                Ui.text, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        line.top = line.bottom + Ui_Scale(g_list, 4);
        line.bottom = line.top + Ui_Scale(g_list, 22);
        Ui_Text(dc, g_elevated ? L"Try a shorter part of the name, or check the spelling."
                               : L"Some apps are hidden from normal users. Run as admin to see them.",
                line, UiFont.normal, Ui.textSecondary,
                DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        return;
    }

    /* Nothing searched for yet: where to start, and recent searches */
    {
        int width = min(Ui_Scale(g_list, 520), rect.right - rect.left - Ui_Scale(g_list, 40));
        int height = Ui_Scale(g_list, 110) + (g_recentCount ? Ui_Scale(g_list, 36) +
                                              g_recentCount * Ui_Scale(g_list, 30) : 0);
        RECT box, line;

        box.left = (rect.left + rect.right - width) / 2;
        box.right = box.left + width;
        box.top = rect.top + max(Ui_Scale(g_list, 24), (rect.bottom - rect.top - height) / 2);
        box.bottom = box.top + Ui_Scale(g_list, 96);
        if (width <= 0)
            return;

        Ui_RoundRect(dc, &box, Ui_Scale(g_list, UI_RADIUS_MEDIUM), Ui.background, Ui.borderStrong);
        line = box;
        line.bottom = (box.top + box.bottom) / 2;
        Ui_Text(dc, L"Search for a file, DLL or anything else that's open", line, UiFont.semibold,
                Ui.text, DT_SINGLELINE | DT_BOTTOM | DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        line.top = line.bottom + Ui_Scale(g_list, 4);
        line.bottom = box.bottom;
        Ui_Text(dc, L"Type above, or drop a file or folder here", line, UiFont.normal,
                Ui.textSecondary, DT_SINGLELINE | DT_TOP | DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

        if (g_recentCount)
        {
            line.left = box.left;
            line.right = box.right;
            line.top = box.bottom + Ui_Scale(g_list, 18);
            line.bottom = line.top + Ui_Scale(g_list, 18);
            Ui_Text(dc, L"RECENT", line, UiFont.captionBold, Ui.textTertiary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            line.top = line.bottom + Ui_Scale(g_list, 4);
            for (i = 0; i < g_recentCount; i++)
            {
                RECT item = line, glyph;

                item.bottom = item.top + Ui_Scale(g_list, 28);
                g_recentRects[i] = item;
                glyph = item;
                glyph.right = glyph.left + Ui_Scale(g_list, 22);
                Ui_Glyph(dc, g_recent[i].path ? UI_GLYPH_FOLDER : UI_GLYPH_SEARCH, glyph,
                         Ui.textTertiary);
                item.left = glyph.right + Ui_Scale(g_list, 6);
                Ui_Text(dc, g_recent[i].text, item, UiFont.normal, Ui.accent,
                        DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_PATH_ELLIPSIS);
                line.top = item.bottom + Ui_Scale(g_list, 2);
            }
        }
    }
}

static LRESULT DrawHeader(const NMCUSTOMDRAW *draw)
{
    HWND header = draw->hdr.hwndFrom;
    int count = Header_GetItemCount(header), i;
    RECT rect, item;

    GetClientRect(header, &rect);

    switch (draw->dwDrawStage)
    {
    case CDDS_PREPAINT:
        return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;

    case CDDS_ITEMPREPAINT:
        {
            WCHAR text[64] = L"";
            HDITEMW info = { HDI_TEXT | HDI_FORMAT };
            int middle, x, size = Ui_Scale(header, 4);

            info.pszText = text;
            info.cchTextMax = ARRAYSIZE(text);
            SendMessageW(header, HDM_GETITEMW, draw->dwItemSpec, (LPARAM)&info);

            item = draw->rc;
            SetDCBrushColor(draw->hdc, Ui.background);
            FillRect(draw->hdc, &item, GetStockObject(DC_BRUSH));
            if (item.right - item.left < Ui_Scale(header, 8))
                return CDRF_SKIPDEFAULT;

            /* Where to drag to change the width */
            middle = (item.top + item.bottom) / 2;
            Ui_Line(draw->hdc, item.right - 1, middle - size * 2, item.right - 1,
                    middle + size * 2, 1, Ui.border);

            /* "Handle" is also where a DLL is loaded. */
            if (draw->dwItemSpec == COL_HANDLE)
                wcscpy_s(text, ARRAYSIZE(text), L"Handle or base");
            if (draw->dwItemSpec == COL_PROCESS && g_grouped)
                wcscpy_s(text, ARRAYSIZE(text), L"App");

            item.left += Ui_Scale(header, 10);
            item.right -= Ui_Scale(header, 20);
            Ui_Text(draw->hdc, text, item, UiFont.caption,
                    draw->uItemState & (CDIS_HOT | CDIS_SELECTED) ? Ui.text : Ui.textSecondary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

            if (info.fmt & (HDF_SORTUP | HDF_SORTDOWN))
            {
                int tip = info.fmt & HDF_SORTUP ? middle - size / 2 : middle + size / 2;
                int base = info.fmt & HDF_SORTUP ? middle + size / 2 : middle - size / 2;

                x = item.right + Ui_Scale(header, 8);
                Ui_Line(draw->hdc, x - size, base, x, tip, 2, Ui.accent);
                Ui_Line(draw->hdc, x, tip, x + size, base, 2, Ui.accent);
            }
        }
        return CDRF_SKIPDEFAULT;

    case CDDS_POSTPAINT:
        /* The rest of the header, then a line under all of it */
        item = rect;
        for (i = 0; i < count; i++)
        {
            RECT one;
            if (Header_GetItemRect(header, i, &one))
                item.left = max(item.left, one.right);
        }
        if (item.left < item.right)
        {
            SetDCBrushColor(draw->hdc, Ui.background);
            FillRect(draw->hdc, &item, GetStockObject(DC_BRUSH));
        }
        rect.top = rect.bottom - 1;
        SetDCBrushColor(draw->hdc, Ui.border);
        FillRect(draw->hdc, &rect, GetStockObject(DC_BRUSH));
        return CDRF_DODEFAULT;
    }
    return CDRF_DODEFAULT;
}

static void SetHotRow(int row)
{
    int old = g_hotRow;

    if (row == old)
        return;
    g_hotRow = row;
    if (old >= 0 && (size_t)old < g_rowCount)
        ListView_RedrawItems(g_list, old, old);
    if (row >= 0)
        ListView_RedrawItems(g_list, row, row);
}

static LRESULT CALLBACK HeaderProc(HWND header, UINT message, WPARAM wParam, LPARAM lParam,
                                   UINT_PTR id, DWORD_PTR data)
{
    (void)id;
    (void)data;

    if (message == HDM_LAYOUT)
    {
        LRESULT result = DefSubclassProc(header, message, wParam, lParam);
        HDLAYOUT *layout = (HDLAYOUT *)lParam;

        layout->pwpos->cy = Ui_Scale(header, 34);
        layout->prc->top = layout->pwpos->cy;
        return result;
    }
    return DefSubclassProc(header, message, wParam, lParam);
}

static void ToggleGroup(int row)
{
    if (!IsHeader(row))
        return;
    Toggle(g_groups[g_rows[row].group].app);
    Rebuild();
}

static LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam,
                                 UINT_PTR id, DWORD_PTR data)
{
    LRESULT result;

    (void)id;
    (void)data;

    switch (message)
    {
    case WM_NOTIFY: /* the header's parent is the list, not the window */
        {
            const NMHDR *header = (const NMHDR *)lParam;

            if (header->hwndFrom != ListView_GetHeader(list))
                break;
            if (header->code == NM_CUSTOMDRAW)
                return DrawHeader((const NMCUSTOMDRAW *)lParam);
            if (header->code == NM_RCLICK)
            {
                ShowColumnMenu();
                return TRUE;
            }
            /* Name fills what another column gives up or takes. */
            if (header->code == HDN_ITEMCHANGEDW && ((const NMHEADERW *)lParam)->iItem != COL_NAME)
            {
                LRESULT changed = DefSubclassProc(list, message, wParam, lParam);
                FitNameColumn();
                return changed;
            }
            /* Hidden columns stay hidden: their width can't be dragged. */
            if ((header->code == HDN_BEGINTRACKW || header->code == HDN_DIVIDERDBLCLICKW) &&
                ((const NMHEADERW *)lParam)->iItem >= 0 && ((const NMHEADERW *)lParam)->iItem < COL_COUNT &&
                !g_columnShown[((const NMHEADERW *)lParam)->iItem])
                return TRUE;
        }
        break;

    case WM_MOUSEMOVE:
        {
            LVHITTESTINFO hit = { 0 };
            TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE, list, 0 };

            hit.pt.x = GET_X_LPARAM(lParam);
            hit.pt.y = GET_Y_LPARAM(lParam);
            SetHotRow(ListView_SubItemHitTest(list, &hit));
            TrackMouseEvent(&track);
        }
        break;

    case WM_SETCURSOR:
        {
            POINT point;
            int i;

            GetCursorPos(&point);
            ScreenToClient(list, &point);
            for (i = 0; !g_rowCount && i < g_recentCount; i++)
            {
                if (PtInRect(&g_recentRects[i], point))
                {
                    SetCursor(LoadCursorW(NULL, IDC_HAND));
                    return TRUE;
                }
            }
        }
        break;

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        {
            POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            LVHITTESTINFO hit = { 0 };
            RECT rects[3];
            UINT ids[3];
            int row, count, i;

            /* A recent search */
            for (i = 0; !g_rowCount && !g_search && i < g_recentCount; i++)
            {
                if (PtInRect(&g_recentRects[i], point))
                {
                    g_optionExact = g_recent[i].path;
                    SetDlgItemTextW(g_dialog, IDC_TEXT, g_recent[i].text);
                    StartSearch(FALSE);
                    return 0;
                }
            }

            hit.pt = point;
            row = ListView_SubItemHitTest(list, &hit);
            if (row < 0 || (size_t)row >= g_rowCount)
                break;

            /* The buttons on the row under the mouse */
            count = row == g_hotRow ? HoverButtons(row, rects, ids) : 0;
            for (i = 0; i < count; i++)
            {
                if (PtInRect(&rects[i], point))
                {
                    SetFocus(list);
                    SelectOnly(row);
                    SendMessageW(g_dialog, WM_COMMAND, ids[i], 0);
                    return 0;
                }
            }

            /* A group opens and closes from its arrow, or with a double-click */
            if (IsHeader(row) && (message == WM_LBUTTONDBLCLK || point.x < Ui_Scale(list, 32)))
            {
                SetFocus(list);
                SelectOnly(row);
                ToggleGroup(row);
                return 0;
            }
        }
        break;

    case WM_MOUSELEAVE:
        SetHotRow(-1);
        break;

    case WM_MOUSEWHEEL:
    case WM_VSCROLL:
        SetHotRow(-1); /* a different row is under the mouse now */
        break;

    case WM_PAINT:
        result = DefSubclassProc(list, message, wParam, lParam);
        if (!g_rowCount) /* an empty list may not ask for anything to be drawn */
        {
            HDC dc = GetDC(list);

            DrawBelowRows(dc);
            ReleaseDC(list, dc);
        }
        return result;

    case WM_NCPAINT:
        result = DefSubclassProc(list, message, wParam, lParam);
        {
            /* The square where the scroll bars meet */
            LONG style = GetWindowLongW(list, GWL_STYLE);
            UINT dpi = GetDpiForWindow(list);
            RECT window;
            HDC dc;

            if ((style & WS_VSCROLL) && (style & WS_HSCROLL) && (dc = GetWindowDC(list)) != NULL)
            {
                GetWindowRect(list, &window);
                OffsetRect(&window, -window.left, -window.top);
                window.left = window.right - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
                window.top = window.bottom - GetSystemMetricsForDpi(SM_CYHSCROLL, dpi);
                SetDCBrushColor(dc, Ui.background);
                FillRect(dc, &window, GetStockObject(DC_BRUSH));
                ReleaseDC(list, dc);
            }
        }
        return result;
    }
    return DefSubclassProc(list, message, wParam, lParam);
}

/* ------------------------------------------------------------------------ */
/* Details panel                                                             */
/* ------------------------------------------------------------------------ */

static const struct { UINT id; const WCHAR *text; } g_detailCommands[] =
{
    { ID_EXIT_APP, L"Exit app" }, { ID_RESTART_APP, L"Restart" },
    { ID_CLOSE_HANDLE, L"Close handle" }, { ID_OPEN_LOCATION, L"Show in folder" },
    { ID_COPY, L"Copy" },
};

static BOOL DetailsVisible(void)
{
    RECT client;

    GetClientRect(g_dialog, &client);
    return g_showDetails && client.right >= S(900) && FocusedRow() >= 0;
}

/* Draws one "label: value" line, and returns where the next one goes. */
static int DrawValue(HDC dc, const WCHAR *label, const WCHAR *value, int y, int width, BOOL mono,
                     BOOL measureOnly)
{
    RECT rect = { Ui_Scale(g_details, 16), y, Ui_Scale(g_details, 16) + width, 0 };
    RECT text;
    HDC measure = dc;
    HGDIOBJ old;
    int labelWidth = Ui_Scale(g_details, 92);

    if (!value || !value[0])
        return y;

    text = rect;
    text.left += labelWidth;
    old = SelectObject(measure, mono ? UiFont.mono : UiFont.normal);
    DrawTextW(measure, value, -1, &text, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
    SelectObject(measure, old);
    /* At most six lines */
    text.bottom = min(text.bottom, text.top + Ui_Scale(g_details, 6 * 19));
    text.right = rect.left + width;

    if (!measureOnly)
    {
        RECT name = rect;

        name.right = name.left + labelWidth - Ui_Scale(g_details, 8);
        name.bottom = y + Ui_Scale(g_details, 19);
        Ui_Text(dc, label, name, UiFont.caption, Ui.textTertiary, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        Ui_Text(dc, value, text, mono ? UiFont.mono : UiFont.normal, Ui.text,
                DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    return text.bottom + Ui_Scale(g_details, 8);
}

static int DrawSection(HDC dc, const WCHAR *title, int y, int width, BOOL measureOnly)
{
    RECT rect = { Ui_Scale(g_details, 16), y + Ui_Scale(g_details, 8), Ui_Scale(g_details, 16) + width,
                  y + Ui_Scale(g_details, 28) };

    if (!measureOnly)
        Ui_Text(dc, title, rect, UiFont.captionBold, Ui.textTertiary,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    return rect.bottom + Ui_Scale(g_details, 6);
}

static int PaintDetailsContent(HDC dc, int top, int width, BOOL measureOnly)
{
    int row = FocusedRow(), y = top;
    const FindResult *r = RowResult(row);
    AppInfo *app = RowApp(row);
    WCHAR value[1024], words[64];

    if (!r || !app)
        return y;

    y = DrawSection(dc, L"APP", y, width, measureOnly);
    switch (app->sign)
    {
    case SIGN_SIGNED:
        _snwprintf_s(value, ARRAYSIZE(value), _TRUNCATE, L"\x2713 Signed by %s",
                     app->signer[0] ? app->signer : L"a trusted publisher");
        break;
    case SIGN_UNSIGNED:
        _snwprintf_s(value, ARRAYSIZE(value), _TRUNCATE, L"Not signed%s%s",
                     app->company[0] ? L". Says it's from " : L"", app->company);
        break;
    case SIGN_FAILED:
        wcscpy_s(value, ARRAYSIZE(value), app->company[0] ? app->company : L"Unknown");
        break;
    default:
        wcscpy_s(value, ARRAYSIZE(value), L"Checking...");
        break;
    }
    y = DrawValue(dc, L"Publisher", value, y, width, FALSE, measureOnly);
    Describe_Time(app->createTime, value, ARRAYSIZE(value));
    y = DrawValue(dc, L"Started", value, y, width, FALSE, measureOnly);
    if (app->parentName[0])
    {
        _snwprintf_s(value, ARRAYSIZE(value), _TRUNCATE, L"%s (%lu)", app->parentName, app->parentPid);
        y = DrawValue(dc, L"Started by", value, y, width, FALSE, measureOnly);
    }
    y = DrawValue(dc, L"Path", app->path[0] ? app->path : app->exeName, y, width, FALSE, measureOnly);
    if (g_commandApp != app)
    {
        g_commandApp = app;
        if (!App_CommandLine(app, g_commandLine, ARRAYSIZE(g_commandLine)))
            g_commandLine[0] = 0;
    }
    y = DrawValue(dc, L"Command", g_commandLine, y, width, TRUE, measureOnly);

    if (IsHeader(row))
    {
        const Group *g = &g_groups[g_rows[row].group];

        _snwprintf_s(value, ARRAYSIZE(value), _TRUNCATE, L"%d result%s, %d of them handles", g->count,
                     g->count == 1 ? L"" : L"s", g->handles);
        y = DrawValue(dc, L"Found", value, y, width, FALSE, measureOnly);
        return y;
    }

    y = DrawSection(dc, r->kind == FIND_HANDLE ? L"THIS HANDLE" :
                        r->kind == FIND_MODULE ? L"THIS DLL" : L"THIS MAPPED FILE",
                    y, width, measureOnly);
    y = DrawValue(dc, L"Type", r->typeName, y, width, FALSE, measureOnly);
    y = DrawValue(dc, L"Name", r->name, y, width, FALSE, measureOnly);
    _snwprintf_s(value, ARRAYSIZE(value), _TRUNCATE, L"0x%llx", (ULONGLONG)r->handle);
    y = DrawValue(dc, r->kind == FIND_HANDLE ? L"Handle" : L"Loaded at", value, y, width, TRUE,
                  measureOnly);
    if (r->kind == FIND_HANDLE)
    {
        Describe_Access(r, words, ARRAYSIZE(words));
        _snwprintf_s(value, ARRAYSIZE(value), _TRUNCATE, L"%s (0x%lx)", words, r->access);
        y = DrawValue(dc, L"Access", value, y, width, FALSE, measureOnly);
        GetCellText(row, COL_ATTRIBUTES, value, ARRAYSIZE(value));
        y = DrawValue(dc, L"Attributes", value, y, width, FALSE, measureOnly);
    }
    if (r->originalName[0] && _wcsicmp(r->originalName, r->name) != 0)
        y = DrawValue(dc, L"Native name", r->originalName, y, width, TRUE, measureOnly);
    if (r->object)
    {
        _snwprintf_s(value, ARRAYSIZE(value), _TRUNCATE, L"0x%llx", (ULONGLONG)r->object);
        y = DrawValue(dc, L"Object", value, y, width, TRUE, measureOnly);
    }
    return y;
}

static int DetailsTop(void)
{
    RECT last;
    int i, bottom = Ui_Scale(g_details, 72);

    for (i = 0; i < ARRAYSIZE(g_detailButtons); i++)
    {
        if (g_detailButtons[i] && IsWindowVisible(g_detailButtons[i]))
        {
            GetWindowRect(g_detailButtons[i], &last);
            MapWindowPoints(NULL, g_details, (POINT *)&last, 2);
            bottom = max(bottom, last.bottom);
        }
    }
    return bottom + Ui_Scale(g_details, 4);
}

static void PaintDetails(void)
{
    PAINTSTRUCT paint;
    HDC screen = BeginPaint(g_details, &paint), dc;
    HBITMAP bitmap;
    HGDIOBJ old;
    RECT client, rect;
    int row = FocusedRow(), icon = Ui_Scale(g_details, 32), width, top;
    AppInfo *app = RowApp(row);
    WCHAR text[256];

    GetClientRect(g_details, &client);
    dc = CreateCompatibleDC(screen);
    bitmap = CreateCompatibleBitmap(screen, client.right, client.bottom);
    old = SelectObject(dc, bitmap);

    SetDCBrushColor(dc, Ui.secondary);
    FillRect(dc, &client, GetStockObject(DC_BRUSH));
    rect = client;
    rect.right = rect.left + 1;
    SetDCBrushColor(dc, Ui.border);
    FillRect(dc, &rect, GetStockObject(DC_BRUSH));

    width = client.right - Ui_Scale(g_details, 32);
    if (app)
    {
        HICON image = App_Icon(app, icon);

        if (image)
            DrawIconEx(dc, Ui_Scale(g_details, 16), Ui_Scale(g_details, 16), image, icon, icon, 0,
                       NULL, DI_NORMAL);
        rect.left = Ui_Scale(g_details, 16) + icon + Ui_Scale(g_details, 12);
        rect.right = client.right - Ui_Scale(g_details, 44);
        rect.top = Ui_Scale(g_details, 14);
        rect.bottom = rect.top + Ui_Scale(g_details, 20);
        Ui_Text(dc, app->name, rect, UiFont.semibold, Ui.text,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        rect.top = rect.bottom;
        rect.bottom = rect.top + Ui_Scale(g_details, 18);
        _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%s \x00B7 PID %lu", app->exeName, app->pid);
        Ui_Text(dc, text, rect, UiFont.caption, Ui.textTertiary,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

        /* Close */
        rect.left = client.right - Ui_Scale(g_details, 40);
        rect.right = rect.left + Ui_Scale(g_details, 28);
        rect.top = Ui_Scale(g_details, 12);
        rect.bottom = rect.top + Ui_Scale(g_details, 28);
        Ui_Glyph(dc, UI_GLYPH_CLOSE, rect, Ui.textSecondary);

        top = DetailsTop();
        {
            /* The values scroll; the buttons above them don't. */
            HRGN clip = CreateRectRgn(0, top, client.right, client.bottom);

            SelectClipRgn(dc, clip);
            g_detailsHeight = PaintDetailsContent(dc, top - g_detailsScroll, width, FALSE) +
                              g_detailsScroll - top;
            SelectClipRgn(dc, NULL);
            DeleteObject(clip);
        }
    }

    BitBlt(screen, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(g_details, &paint);
}

static void LayoutDetailButtons(void)
{
    RECT client;
    int row = FocusedRow(), i, x, y, height = Ui_Scale(g_details, 30);
    const FindResult *r = RowResult(row);
    AppInfo *app = RowApp(row);
    BOOL busy = g_searching || g_exitProcess || g_restarting;

    GetClientRect(g_details, &client);
    x = Ui_Scale(g_details, 16);
    y = Ui_Scale(g_details, 64);

    for (i = 0; i < ARRAYSIZE(g_detailButtons); i++)
    {
        HWND button = g_detailButtons[i];
        UINT id = g_detailCommands[i].id;
        BOOL show = r != NULL, enable = !busy;
        int width;

        if (!button)
            continue;
        switch (id)
        {
        case ID_EXIT_APP:
            enable = enable && app && (app->endError == ERROR_SUCCESS || app->endError == FIND_ERROR_BUSY) &&
                     Find_WindowState(app->pid) != FIND_ERROR_NO_WINDOW;
            break;
        case ID_RESTART_APP:
            show = show && app && !g_elevated && (app->shell || app->endError == ERROR_SUCCESS);
            enable = enable && show && CanRestart(app);
            break;
        case ID_CLOSE_HANDLE:
            show = show && !IsHeader(row) && r->kind == FIND_HANDLE;
            break;
        case ID_OPEN_LOCATION:
            show = show && (IsHeader(row) ? app && app->path[0] : HasFilePath(r));
            enable = TRUE;
            break;
        case ID_COPY:
            enable = TRUE;
            break;
        }

        ShowWindow(button, show ? SW_SHOWNA : SW_HIDE);
        EnableWindow(button, enable);
        if (!show)
            continue;
        width = Ui_ButtonWidth(button);
        if (x + width > client.right - Ui_Scale(g_details, 16) && x > Ui_Scale(g_details, 16))
        {
            x = Ui_Scale(g_details, 16);
            y += height + Ui_Scale(g_details, 8);
        }
        SetWindowPos(button, NULL, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        x += width + Ui_Scale(g_details, 8);
    }
}

static void UpdateDetails(void)
{
    AppInfo *app;
    BOOL visible;

    if (!g_details)
        return;
    visible = DetailsVisible();
    if (visible != (IsWindowVisible(g_details) != FALSE))
    {
        ShowWindow(g_details, visible ? SW_SHOWNA : SW_HIDE);
        LayoutControls();
    }
    if (!visible)
        return;

    app = RowApp(FocusedRow());
    if (app && app->sign == SIGN_UNKNOWN)
        App_CheckSignature(app, g_details, WM_SIGNED);
    g_detailsScroll = 0;
    LayoutDetailButtons();
    InvalidateRect(g_details, NULL, FALSE);
}

static LRESULT CALLBACK DetailsProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        PaintDetails();
        return 0;
    case WM_SIGNED:
        InvalidateRect(window, NULL, FALSE);
        return 0;
    case WM_CTLCOLORBTN:
        return (LRESULT)Ui_ControlColor((HDC)wParam, Ui.text, Ui.secondary);
    case WM_NOTIFY:
        if (((const NMHDR *)lParam)->code == NM_CUSTOMDRAW)
            return Ui_DrawButton((const NMCUSTOMDRAW *)lParam);
        break;
    case WM_COMMAND:
        SendMessageW(g_dialog, WM_COMMAND, wParam, lParam);
        return 0;
    case WM_LBUTTONDOWN:
        {
            RECT client;
            POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };

            GetClientRect(window, &client);
            if (point.x >= client.right - Ui_Scale(window, 44) && point.y < Ui_Scale(window, 44))
                SendMessageW(g_dialog, WM_COMMAND, ID_HIDE_DETAILS, 0);
        }
        return 0;
    case WM_MOUSEWHEEL:
        {
            RECT client;
            int visible, delta = GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA * Ui_Scale(window, 48);

            GetClientRect(window, &client);
            visible = client.bottom - DetailsTop();
            g_detailsScroll = max(0, min(g_detailsScroll - delta, g_detailsHeight - visible));
            InvalidateRect(window, NULL, FALSE);
        }
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

static void CreateDetails(void)
{
    static BOOL registered;
    int i;

    if (!registered)
    {
        WNDCLASSEXW type = { sizeof(type) };

        type.lpfnWndProc = DetailsProc;
        type.hInstance = GetModuleHandleW(NULL);
        type.hCursor = LoadCursorW(NULL, IDC_ARROW);
        type.lpszClassName = DETAILS_CLASS;
        registered = RegisterClassExW(&type) != 0;
    }

    g_details = CreateWindowExW(WS_EX_CONTROLPARENT, DETAILS_CLASS, L"Details",
                                WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, g_dialog,
                                (HMENU)(INT_PTR)IDC_DETAILS, GetModuleHandleW(NULL), NULL);
    if (!g_details)
        return;
    /* For the Tab key: after the list */
    SetWindowPos(g_details, GetDlgItem(g_dialog, IDC_RESULTS), 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    for (i = 0; i < ARRAYSIZE(g_detailButtons); i++)
    {
        g_detailButtons[i] = CreateWindowExW(0, L"BUTTON", g_detailCommands[i].text,
                                             WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0,
                                             g_details, (HMENU)(INT_PTR)g_detailCommands[i].id,
                                             GetModuleHandleW(NULL), NULL);
        SendMessageW(g_detailButtons[i], WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
    }
}

/* ------------------------------------------------------------------------ */
/* Window                                                                    */
/* ------------------------------------------------------------------------ */

/* The options that apply, shown at the right of the search box. */
static int ModeText(WCHAR *text, size_t length)
{
    WCHAR typed[MAX_PATH];
    DWORD attributes;

    text[0] = 0;
    if (g_optionExact)
    {
        GetDlgItemTextW(g_dialog, IDC_TEXT, typed, ARRAYSIZE(typed));
        attributes = GetFileAttributesW(typed);
        wcsncpy_s(text, length, attributes != INVALID_FILE_ATTRIBUTES &&
                                (attributes & FILE_ATTRIBUTE_DIRECTORY) ? L"Folder" : L"Exact file",
                  _TRUNCATE);
    }
    else if (g_optionCase)
    {
        wcsncpy_s(text, length, L"Match case", _TRUNCATE);
    }
    return (int)wcslen(text);
}

/* The text at the left of the bar at the bottom */
static void StatusText(WCHAR *text, size_t length)
{
    const WCHAR *who = g_elevated ? L"Admin" : L"Normal user";

    if (g_searching)
        _snwprintf_s(text, length, _TRUNCATE, L"Searching \x00B7 %zu found so far  \x00B7  %s",
                     g_itemCount, who);
    else if (g_search && g_grouped)
        _snwprintf_s(text, length, _TRUNCATE, L"%zu result%s in %zu app%s \x00B7 %.1f s  \x00B7  %s",
                     g_itemCount, g_itemCount == 1 ? L"" : L"s", g_groupCount,
                     g_groupCount == 1 ? L"" : L"s", g_searchTime / 1000.0, who);
    else if (g_search)
        _snwprintf_s(text, length, _TRUNCATE, L"%zu result%s \x00B7 %.1f s  \x00B7  %s", g_itemCount,
                     g_itemCount == 1 ? L"" : L"s", g_searchTime / 1000.0, who);
    else
        _snwprintf_s(text, length, _TRUNCATE, L"Ready  \x00B7  %s", who);
}

static void PaintWindow(void)
{
    PAINTSTRUCT paint;
    HDC screen = BeginPaint(g_dialog, &paint), dc;
    HBITMAP bitmap;
    HGDIOBJ old;
    RECT client, rect;
    WCHAR text[256], mode[32];
    int size, x, y;

    /* Drawn off screen first, to avoid flicker. */
    GetClientRect(g_dialog, &client);
    dc = CreateCompatibleDC(screen);
    bitmap = CreateCompatibleBitmap(screen, client.right, client.bottom);
    old = SelectObject(dc, bitmap);

    SetDCBrushColor(dc, Ui.background);
    FillRect(dc, &client, GetStockObject(DC_BRUSH));

    Ui_RoundRect(dc, &g_searchFrame, S(UI_RADIUS_MEDIUM), Ui.input,
                 GetFocus() == GetDlgItem(g_dialog, IDC_TEXT) ? Ui.accent : Ui.border);

    /* Magnifying glass */
    size = S(10);
    x = g_searchFrame.left + S(12);
    y = (g_searchFrame.top + g_searchFrame.bottom) / 2 - S(7);
    Ui_Circle(dc, x, y, size, 2, Ui.textSecondary);
    Ui_Line(dc, x + size - 1, y + size - 1, x + size + S(3), y + size + S(3), 2, Ui.textSecondary);

    /* The mode, as a label at the right of the box */
    if (ModeText(mode, ARRAYSIZE(mode)))
    {
        RECT pill = g_searchFrame;
        HGDIOBJ previous = SelectObject(dc, UiFont.captionBold);
        RECT measure = { 0 };

        DrawTextW(dc, mode, -1, &measure, DT_CALCRECT | DT_SINGLELINE);
        SelectObject(dc, previous);
        pill.right -= S(10);
        pill.left = pill.right - measure.right - S(14);
        pill.top += S(9);
        pill.bottom -= S(9);
        Ui_RoundRect(dc, &pill, S(UI_RADIUS_SMALL), Ui.highContrast ? Ui.background : Ui.accentLight,
                     Ui.highContrast ? Ui.text : CLR_NONE);
        Ui_Text(dc, mode, pill, UiFont.captionBold, Ui.highContrast ? Ui.text : Ui.accent,
                DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    }

    /* Progress, under the search box */
    if (g_searching)
    {
        RECT bar = { g_searchFrame.left + S(10), g_searchFrame.bottom + S(3),
                     g_searchFrame.right - S(10), g_searchFrame.bottom + S(5) };
        int span = (bar.right - bar.left) / 4, full = bar.right - bar.left;

        if (Ui_Animations())
        {
            int left = bar.left - span + ((full + span) * g_anim) / 100;

            bar.left = max(left, g_searchFrame.left + S(10));
            bar.right = min(left + span, g_searchFrame.right - S(10));
        }
        if (bar.right > bar.left)
            Ui_RoundRect(dc, &bar, S(1), Ui.accent, CLR_NONE);
    }

    /* A hint until there are chips */
    if (!g_chipCount && !IsRectEmpty(&g_chipRow))
        Ui_Text(dc, Shell_HasMenu(HKEY_CURRENT_USER)
                        ? L"Tip: right-click a file or folder in File Explorer and choose \""
                          SHELL_MENU_TEXT L"\""
                        : L"Tip: add \"" SHELL_MENU_TEXT L"\" to File Explorer's right-click menu "
                          L"under Options",
                g_chipRow, UiFont.caption, Ui.textTertiary,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    if (!IsRectEmpty(&g_statusFrame))
        Ui_RoundRect(dc, &g_statusFrame, S(UI_RADIUS_MEDIUM), Ui.accentLight, Ui.accent);
    Ui_RoundRect(dc, &g_listFrame, S(UI_RADIUS_MEDIUM), Ui.background, Ui.border);

    /* The bar at the bottom */
    rect = g_statusBar;
    rect.left += S(4);
    StatusText(text, ARRAYSIZE(text));
    Ui_Text(dc, text, rect, UiFont.caption, Ui.textSecondary,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    SetRectEmpty(&g_timeoutRect);
    if (g_search && !g_searching && Find_TimeoutCount(g_search))
    {
        LONG timeouts = Find_TimeoutCount(g_search);
        RECT measure = { 0 }, glyph;
        HGDIOBJ previous = SelectObject(dc, UiFont.caption);

        _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%ld handle%s didn't answer", timeouts,
                     timeouts == 1 ? L"" : L"s");
        DrawTextW(dc, text, -1, &measure, DT_CALCRECT | DT_SINGLELINE);
        SelectObject(dc, previous);

        rect = g_statusBar;
        rect.right -= S(4);
        rect.left = rect.right - measure.right;
        Ui_Text(dc, text, rect, UiFont.caption, Ui.textTertiary,
                DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
        glyph = rect;
        glyph.right = rect.left - S(4);
        glyph.left = glyph.right - S(18);
        Ui_Glyph(dc, UI_GLYPH_INFO, glyph, Ui.textTertiary);
        g_timeoutRect = rect;
        g_timeoutRect.left = glyph.left;
    }
    if (g_tooltip)
    {
        TOOLINFOW tool = { sizeof(tool) };

        tool.hwnd = g_dialog;
        tool.uId = 1;
        tool.rect = g_timeoutRect;
        SendMessageW(g_tooltip, TTM_NEWTOOLRECTW, 0, (LPARAM)&tool);
    }

    BitBlt(screen, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(g_dialog, &paint);
}

static BOOL IsElevated(void)
{
    TOKEN_ELEVATION elevation = { 0 };
    HANDLE token;
    DWORD size;

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    {
        if (!GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size))
            elevation.TokenIsElevated = 0;
        CloseHandle(token);
    }
    return elevation.TokenIsElevated != 0;
}

static void PlaceControl(HWND control, int x, int y, int width, int height)
{
    SetWindowPos(control, NULL, x, y, max(width, 0), max(height, 0), SWP_NOZORDER | SWP_NOACTIVATE);
}

static int MeasureStatus(int width, HFONT font)
{
    WCHAR text[512];
    RECT rect = { 0, 0, width, 0 };
    HDC dc = GetDC(g_dialog);
    HGDIOBJ old = SelectObject(dc, font);

    GetDlgItemTextW(g_dialog, IDC_STATUS, text, ARRAYSIZE(text));
    DrawTextW(dc, text[0] ? text : L"X", -1, &rect, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(g_dialog, dc);
    return rect.bottom;
}

/* Name takes up the width that the other columns leave, so that there is no
 * scroll bar at the bottom unless the window is narrow. */
static void FitNameColumn(void)
{
    RECT client;
    int others = 0, i, width;

    GetClientRect(g_list, &client);
    for (i = 0; i < COL_COUNT; i++)
    {
        if (i != COL_NAME)
            others += ListView_GetColumnWidth(g_list, i);
    }
    width = max(client.right - others - 1, Ui_Scale(g_list, 240));
    if (width != ListView_GetColumnWidth(g_list, COL_NAME))
        ListView_SetColumnWidth(g_list, COL_NAME, width);
}

/* "Run as admin", right after the text at the left of the bar at the bottom */
static void PlaceElevate(void)
{
    HWND elevate = GetDlgItem(g_dialog, IDC_ELEVATE);
    RECT measure = { 0 };
    WCHAR line[320];
    HDC dc;
    HGDIOBJ previous;

    if (g_elevated || IsRectEmpty(&g_statusBar))
        return;
    dc = GetDC(g_dialog);
    previous = SelectObject(dc, UiFont.caption);
    StatusText(line, ARRAYSIZE(line));
    DrawTextW(dc, line, -1, &measure, DT_CALCRECT | DT_SINGLELINE);
    SelectObject(dc, previous);
    ReleaseDC(g_dialog, dc);
    PlaceControl(elevate, g_statusBar.left + S(4) + measure.right + S(8),
                 g_statusBar.top + (g_statusBar.bottom - g_statusBar.top - S(26)) / 2,
                 Ui_ButtonWidth(elevate), S(26));
}

static void LayoutControls(void)
{
    RECT client, inner;
    HDC dc;
    HGDIOBJ old;
    TEXTMETRICW metrics;
    WCHAR mode[32];
    int right, x, y, row, width, text, modeWidth = 0, i;
    HWND options = GetDlgItem(g_dialog, IDC_MENU);

#define SHOWN(id) (GetWindowLongW(GetDlgItem(g_dialog, id), GWL_STYLE) & WS_VISIBLE)

    if (!g_dialog || !g_list)
        return;
    GetClientRect(g_dialog, &client);
    right = client.right - S(16);
    y = S(16);

    dc = GetDC(g_dialog);
    old = SelectObject(dc, UiFont.normal);
    GetTextMetricsW(dc, &metrics);
    if (ModeText(mode, ARRAYSIZE(mode)))
    {
        RECT measure = { 0 };

        SelectObject(dc, UiFont.captionBold);
        DrawTextW(dc, mode, -1, &measure, DT_CALCRECT | DT_SINGLELINE);
        modeWidth = measure.right + S(24);
    }
    SelectObject(dc, old);
    ReleaseDC(g_dialog, dc);

    /* What to search for, and Options */
    row = S(40);
    width = Ui_ButtonWidth(options);
    PlaceControl(options, right - width, y, width, row);
    SetRect(&g_searchFrame, S(16), y, right - width - S(8), y + row);
    PlaceControl(GetDlgItem(g_dialog, IDC_TEXT), g_searchFrame.left + S(36),
                 y + (row - metrics.tmHeight) / 2,
                 g_searchFrame.right - g_searchFrame.left - S(48) - modeWidth, metrics.tmHeight);
    y += row + S(12);

    /* Type chips, wrapping onto more lines if needed */
    row = S(30);
    SetRect(&g_chipRow, S(16), y, right, y + row);
    x = S(16);
    for (i = 0; i <= g_chipCount; i++)
    {
        HWND chip = i < g_chipCount ? g_chips[i] : g_moreChip;

        if (!chip)
            continue;
        width = Ui_ButtonWidth(chip);
        if (x + width > right && x > S(16))
        {
            x = S(16);
            y += row + S(8);
        }
        PlaceControl(chip, x, y, width, row);
        x += width + S(8);
    }
    g_chipRow.bottom = y + row;
    y += row + S(12);

    /* Status, which only takes up space when there is one */
    SetRectEmpty(&g_statusFrame);
    if (SHOWN(IDC_STATUS))
    {
        int stop = SHOWN(IDC_STOP) ? Ui_ButtonWidth(GetDlgItem(g_dialog, IDC_STOP)) : 0;

        width = right - S(16) - S(28) - (stop ? stop + S(4) : 0);
        text = MeasureStatus(width, UiFont.normal);
        row = max(text + S(20), stop ? S(48) : S(40));
        SetRect(&g_statusFrame, S(16), y, right, y + row);
        PlaceControl(GetDlgItem(g_dialog, IDC_STATUS), S(30), y + (row - text) / 2, width, text);
        if (stop)
            PlaceControl(GetDlgItem(g_dialog, IDC_STOP), right - S(8) - stop, y + (row - S(32)) / 2,
                         stop, S(32));
        y += row + S(12);
    }

    /* The bar at the bottom */
    SetRect(&g_statusBar, S(16), client.bottom - S(34), right, client.bottom - S(6));
    PlaceElevate();

    /* The list is inside its frame's rounded corners, with the details panel
     * on the right. */
    SetRect(&g_listFrame, S(16), y, right, max(g_statusBar.top - S(6), y));
    inner = g_listFrame;
    InflateRect(&inner, -S(5), -S(5));
    if (g_details && IsWindowVisible(g_details))
    {
        int panel = min(S(DETAILS_WIDTH), (inner.right - inner.left) / 2);

        PlaceControl(g_details, inner.right - panel + S(4), g_listFrame.top + 1, panel - S(4),
                     g_listFrame.bottom - g_listFrame.top - 2);
        inner.right -= panel;
        LayoutDetailButtons();
    }
    PlaceControl(g_list, inner.left, inner.top, inner.right - inner.left, inner.bottom - inner.top);
    FitNameColumn();
#undef SHOWN
    InvalidateRect(g_dialog, NULL, FALSE);
}

static void ApplyTheme(void)
{
    Ui_ThemeTitleBar(g_dialog, Ui.background);
    Ui_ThemeScrollBars(g_list);

    ListView_SetBkColor(g_list, Ui.background);
    ListView_SetTextBkColor(g_list, Ui.background);
    ListView_SetTextColor(g_list, Ui.text);

    RedrawWindow(g_dialog, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static void SetFonts(void)
{
    int i;

    SendDlgItemMessageW(g_dialog, IDC_TEXT, WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
    SendDlgItemMessageW(g_dialog, IDC_STATUS, WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
    SendDlgItemMessageW(g_dialog, IDC_RESULTS, WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
    SendDlgItemMessageW(g_dialog, IDOK, WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
    SendDlgItemMessageW(g_dialog, IDC_MENU, WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
    SendDlgItemMessageW(g_dialog, IDC_STOP, WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
    SendDlgItemMessageW(g_dialog, IDC_ELEVATE, WM_SETFONT, (WPARAM)UiFont.caption, FALSE);
    for (i = 0; i < g_chipCount; i++)
        SendMessageW(g_chips[i], WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
    if (g_moreChip)
        SendMessageW(g_moreChip, WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
    for (i = 0; i < ARRAYSIZE(g_detailButtons); i++)
        if (g_detailButtons[i])
            SendMessageW(g_detailButtons[i], WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
}

/* Loads the fonts, and sets the sizes that depend on the DPI. */
static void ApplyDpi(UINT dpi)
{
    HIMAGELIST images, oldImages;
    int i;

    Ui_LoadFonts(dpi);
    SetFonts();

    /* An empty image is the only way to set the height of the rows. */
    images = ImageList_Create(1, MulDiv(36, (int)dpi, 96), ILC_COLOR32, 1, 1);
    oldImages = ListView_SetImageList(g_list, images, LVSIL_SMALL);
    if (oldImages)
        ImageList_Destroy(oldImages);

    for (i = 0; g_dpi && i < COL_COUNT; i++)
        ListView_SetColumnWidth(g_list, i,
                                MulDiv(ListView_GetColumnWidth(g_list, i), (int)dpi, (int)g_dpi));
    g_dpi = dpi;
}

/* The size and place it had last time, or a comfortable size in the middle */
static void SetInitialPlacement(void)
{
    MONITORINFO monitor = { sizeof(monitor) };
    WINDOWPLACEMENT placement = { sizeof(placement) };
    int width = S(1120), height = S(720);

    if (Settings_GetBinary(L"Window", &placement, sizeof(placement)) &&
        placement.length == sizeof(placement) &&
        MonitorFromRect(&placement.rcNormalPosition, MONITOR_DEFAULTTONULL))
    {
        if (placement.showCmd != SW_SHOWMAXIMIZED)
            placement.showCmd = SW_SHOWNORMAL;
        placement.flags = 0;
        SetWindowPlacement(g_dialog, &placement);
        return;
    }

    GetMonitorInfoW(MonitorFromWindow(g_dialog, MONITOR_DEFAULTTONEAREST), &monitor);
    width = min(width, monitor.rcWork.right - monitor.rcWork.left);
    height = min(height, monitor.rcWork.bottom - monitor.rcWork.top);
    SetWindowPos(g_dialog, NULL, (monitor.rcWork.left + monitor.rcWork.right - width) / 2,
                 (monitor.rcWork.top + monitor.rcWork.bottom - height) / 2, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

typedef struct SavedColumns
{
    int width[COL_COUNT]; /* at 96 DPI; 0 when hidden */
    int order[COL_COUNT];
} SavedColumns;

static void SaveSettings(void)
{
    WINDOWPLACEMENT placement = { sizeof(placement) };
    SavedColumns columns = { 0 };
    int i;

    if (GetWindowPlacement(g_dialog, &placement))
        Settings_SetBinary(L"Window", &placement, sizeof(placement));
    for (i = 0; i < COL_COUNT; i++)
        columns.width[i] = g_columnShown[i]
            ? max(MulDiv(ListView_GetColumnWidth(g_list, i), 96, (int)g_dpi), 1) : 0;
    ListView_GetColumnOrderArray(g_list, COL_COUNT, columns.order);
    Settings_SetBinary(L"Columns", &columns, sizeof(columns));
    Settings_SetInt(L"SortColumn", (DWORD)(g_sortColumn + 1));
    Settings_SetInt(L"SortDescending", g_sortDescending);
    Settings_SetInt(L"GroupByApp", g_grouped);
    Settings_SetInt(L"ShowDetails", g_showDetails);
    Settings_SetInt(L"Tray", g_tray);
}

static void SetSortArrow(void)
{
    HWND header = ListView_GetHeader(g_list);
    HDITEMW item = { HDI_FORMAT };
    int i;

    for (i = 0; i < COL_COUNT; i++)
    {
        SendMessageW(header, HDM_GETITEMW, i, (LPARAM)&item);
        item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == g_sortColumn)
            item.fmt |= g_sortDescending ? HDF_SORTDOWN : HDF_SORTUP;
        SendMessageW(header, HDM_SETITEMW, i, (LPARAM)&item);
    }
}

static void InitDialog(const ShellArgs *args)
{
    LVCOLUMNW column = { 0 };
    SavedColumns saved;
    TOOLINFOW tool = { sizeof(tool) };
    HICON icon;
    BOOL haveColumns;
    int dpi = (int)GetDpiForWindow(g_dialog), i;

    /* Everything is sized here, rather than by the dialog template. */
    SetDialogDpiChangeBehavior(g_dialog, DDC_DISABLE_ALL, DDC_DISABLE_ALL);

    if (SUCCEEDED(LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), LIM_LARGE, &icon)))
        SendMessageW(g_dialog, WM_SETICON, ICON_BIG, (LPARAM)icon);
    if (SUCCEEDED(LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &icon)))
        SendMessageW(g_dialog, WM_SETICON, ICON_SMALL, (LPARAM)icon);

    /* Dropping files from File Explorer also works when this runs as admin. */
    ChangeWindowMessageFilterEx(g_dialog, WM_DROPFILES, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(g_dialog, WM_COPYDATA, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(g_dialog, 0x0049 /* WM_COPYGLOBALDATA */, MSGFLT_ALLOW, NULL);
    DragAcceptFiles(g_dialog, TRUE);

    SetWindowSubclass(g_list, ListProc, 0, 0);
    SetWindowSubclass(ListView_GetHeader(g_list), HeaderProc, 0, 0);
    Ui_SetVariant(GetDlgItem(g_dialog, IDC_MENU), UI_MENU);
    Ui_SetVariant(GetDlgItem(g_dialog, IDC_ELEVATE), UI_LINK);

    g_grouped = Settings_GetInt(L"GroupByApp", TRUE) != 0;
    g_showDetails = Settings_GetInt(L"ShowDetails", TRUE) != 0;
    g_tray = Settings_GetInt(L"Tray", FALSE) != 0;
    g_sortColumn = (int)Settings_GetInt(L"SortColumn", 0) - 1;
    if (g_sortColumn < -1 || g_sortColumn >= COL_COUNT)
        g_sortColumn = -1;
    g_sortDescending = Settings_GetInt(L"SortDescending", FALSE) != 0;
    haveColumns = Settings_GetBinary(L"Columns", &saved, sizeof(saved));

    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER |
                                              LVS_EX_HEADERDRAGDROP | LVS_EX_LABELTIP);
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    for (i = 0; i < COL_COUNT; i++)
    {
        int width = haveColumns ? saved.width[i] : (g_columns[i].shown ? g_columns[i].width : 0);

        if (i == COL_NAME && width <= 0)
            width = g_columns[i].width;
        width = min(width, 2000);
        g_columnShown[i] = width > 0;
        column.pszText = (WCHAR *)g_columns[i].title;
        column.cx = MulDiv(max(width, 0), dpi, 96);
        SendMessageW(g_list, LVM_INSERTCOLUMNW, i, (LPARAM)&column);
    }
    if (haveColumns)
    {
        BOOL valid = TRUE, seen[COL_COUNT] = { 0 };

        for (i = 0; i < COL_COUNT && valid; i++)
        {
            valid = saved.order[i] >= 0 && saved.order[i] < COL_COUNT && !seen[saved.order[i]];
            if (valid)
                seen[saved.order[i]] = TRUE;
        }
        if (valid)
            ListView_SetColumnOrderArray(g_list, COL_COUNT, saved.order);
    }
    SetSortArrow();

    SendDlgItemMessageW(g_dialog, IDC_TEXT, EM_SETLIMITTEXT, MAX_TEXT_LENGTH - 1, 0);
    SendDlgItemMessageW(g_dialog, IDC_TEXT, EM_SETCUEBANNER, TRUE,
                        (LPARAM)L"Search by name, path, handle value or address");

    g_elevated = IsElevated();
    if (g_elevated)
        ShowWindow(GetDlgItem(g_dialog, IDC_ELEVATE), SW_HIDE);

    /* The tooltip for handles that didn't answer */
    g_tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_ALWAYSTIP,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, g_dialog,
                                NULL, GetModuleHandleW(NULL), NULL);
    if (g_tooltip)
    {
        tool.uFlags = TTF_SUBCLASS;
        tool.hwnd = g_dialog;
        tool.uId = 1;
        tool.lpszText = L"Some handles, usually pipes, don't answer when asked for their name. "
                        L"Each one gets a second, then the search moves on. This is normal, and the "
                        L"exact number can change from one search to the next.";
        SendMessageW(g_tooltip, TTM_ADDTOOLW, 0, (LPARAM)&tool);
        SendMessageW(g_tooltip, TTM_SETMAXTIPWIDTH, 0, 360);
    }

    g_optionCase = args->matchCase;
    g_optionExact = args->exact;
    if (args->type)
        wcsncpy_s(g_typeOption, ARRAYSIZE(g_typeOption), args->type, _TRUNCATE);
    g_recentCount = Settings_GetRecent(g_recent, RECENT_MAX);

    CreateDetails();
    ApplyDpi((UINT)dpi);
    ApplyTheme();
    UpdateControls();
    SetInitialPlacement();
    LayoutControls();
    SetFocus(GetDlgItem(g_dialog, IDC_TEXT));

    g_hotkey = RegisterHotKey(g_dialog, HOTKEY_CHECK, MOD_WIN | MOD_SHIFT | MOD_NOREPEAT, 'U');
    if (g_tray)
        SetTrayIcon(TRUE);

    if (args->text)
    {
        WCHAR *full = args->exact ? malloc(MAX_TEXT_LENGTH * sizeof(WCHAR)) : NULL;
        DWORD length = full ? GetFullPathNameW(args->text, MAX_TEXT_LENGTH, full, NULL) : 0;

        SetDlgItemTextW(g_dialog, IDC_TEXT, length && length < MAX_TEXT_LENGTH ? full : args->text);
        free(full);
        StartSearch(FALSE);
    }
}

static void SortByColumn(int column)
{
    g_sortDescending = column == g_sortColumn && !g_sortDescending;
    g_sortColumn = column;
    SetSortArrow();
    Rebuild();
}

static void OnListNotify(const NMHDR *header)
{
    switch (header->code)
    {
    case LVN_GETDISPINFOW:
        {
            LVITEMW *item = &((NMLVDISPINFOW *)header)->item;

            if ((item->mask & LVIF_TEXT) && item->iItem >= 0 && (size_t)item->iItem < g_rowCount)
                GetCellText(item->iItem, item->iSubItem, item->pszText, (size_t)item->cchTextMax);
        }
        break;
    case LVN_COLUMNCLICK:
        SortByColumn(((const NMLISTVIEW *)header)->iSubItem);
        break;
    case LVN_ITEMCHANGED:
    case LVN_ODSTATECHANGED:
        PostMessageW(g_dialog, WM_DETAILS_UPDATE, 0, 0);
        break;
    case LVN_KEYDOWN:
        {
            BOOL control = GetKeyState(VK_CONTROL) < 0;
            int row = ListView_GetNextItem(g_list, -1, LVNI_FOCUSED);

            switch (((const NMLVKEYDOWN *)header)->wVKey)
            {
            case VK_DELETE: CloseSelectedHandles(); break;
            case 'C': if (control) CopySelected(); break;
            case 'A':
                if (control)
                    ListView_SetItemState(g_list, -1, LVIS_SELECTED, LVIS_SELECTED);
                break;
            case VK_RIGHT:
                if (IsHeader(row) && g_groups[g_rows[row].group].collapsed)
                    ToggleGroup(row);
                break;
            case VK_LEFT:
                if (IsHeader(row) && !g_groups[g_rows[row].group].collapsed)
                {
                    ToggleGroup(row);
                }
                else if (row >= 0 && (size_t)row < g_rowCount && g_rows[row].group >= 0)
                {
                    /* To the group's own row */
                    int up = row;
                    while (up > 0 && !IsHeader(up))
                        up--;
                    if (IsHeader(up))
                        SelectOnly(up);
                }
                break;
            case VK_SPACE:
                if (IsHeader(row))
                    ToggleGroup(row);
                break;
            }
        }
        break;
    case NM_DBLCLK:
        {
            int row = ListView_GetNextItem(g_list, -1, LVNI_FOCUSED);

            if (!IsHeader(row) && row >= 0)
                SendMessageW(g_dialog, WM_COMMAND, ID_DETAILS, 0);
        }
        break;
    }
}

static void ShowMain(const ShellArgs *args)
{
    if (g_dialog)
    {
        if (args->text)
        {
            g_optionExact = args->exact;
            SetDlgItemTextW(g_dialog, IDC_TEXT, args->text);
            StartSearch(FALSE);
        }
        BringToFront();
    }
}

static void MaybeQuit(void)
{
    if (!g_dialog && Popup_Count() == 0)
        PostQuitMessage(0);
}

static INT_PTR CALLBACK DialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    LRESULT menuResult;

    if (g_dialog && Ui_MenuMessage(dialog, message, wParam, lParam, &menuResult))
    {
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, menuResult);
        return TRUE;
    }

    switch (message)
    {
    case WM_INITDIALOG:
        g_dialog = dialog;
        g_list = GetDlgItem(dialog, IDC_RESULTS);
        InitDialog((const ShellArgs *)lParam);
        return FALSE; /* the focus has been set */

    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED)
        {
            BOOL visible = g_details && IsWindowVisible(g_details);

            if (visible != DetailsVisible())
                UpdateDetails();
            LayoutControls();
        }
        return TRUE;

    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lParam)->ptMinTrackSize.x = Ui_Scale(dialog, 640);
        ((MINMAXINFO *)lParam)->ptMinTrackSize.y = Ui_Scale(dialog, 440);
        return TRUE;

    case WM_DPICHANGED:
        {
            const RECT *place = (const RECT *)lParam;

            ApplyDpi(HIWORD(wParam));
            SetWindowPos(dialog, NULL, place->left, place->top, place->right - place->left,
                         place->bottom - place->top, SWP_NOZORDER | SWP_NOACTIVATE);
            LayoutControls();
            RedrawWindow(dialog, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }
        return TRUE;

    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        if (g_dialog)
        {
            UiPalette old = Ui;

            Ui_LoadPalette();
            if (memcmp(&old, &Ui, sizeof(Ui)) != 0)
                ApplyTheme();
        }
        break;

    case WM_ERASEBKGND:
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, 1); /* PaintWindow does this */
        return TRUE;

    case WM_PAINT:
        if (!g_dialog)
            break;
        PaintWindow();
        return TRUE;

    case WM_CTLCOLORDLG:
        return Ui_ControlColor((HDC)wParam, Ui.text, Ui.background);
    case WM_CTLCOLOREDIT:
        return Ui_ControlColor((HDC)wParam, Ui.text, Ui.input);
    case WM_CTLCOLORLISTBOX:
        return Ui_ControlColor((HDC)wParam, Ui.text, Ui.card);
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        {
            int id = GetDlgCtrlID((HWND)lParam);

            return Ui_ControlColor((HDC)wParam, Ui.text,
                                   id == IDC_STATUS || id == IDC_STOP ? Ui.accentLight
                                                                      : Ui.background);
        }

    case WM_LBUTTONDOWN:
        {
            /* The whole search box can be clicked, not only its text. */
            POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };

            if (PtInRect(&g_searchFrame, point))
                SetFocus(GetDlgItem(dialog, IDC_TEXT));
        }
        break;

    case WM_TIMER:
        switch (wParam)
        {
        case TIMER_RESULTS:
            if (g_searching)
            {
                FetchResults();
                PlaceElevate();
                InvalidateRect(dialog, &g_statusBar, FALSE);
            }
            break;
        case TIMER_EXIT:
            CheckExit();
            break;
        case TIMER_TYPE:
            StartSearch(TRUE);
            break;
        case TIMER_ANIM:
            {
                RECT bar = g_searchFrame;

                g_anim = (g_anim + 2) % 100;
                bar.top = bar.bottom;
                bar.bottom += S(8);
                InvalidateRect(dialog, &bar, FALSE);
            }
            break;
        }
        return TRUE;

    case WM_SEARCH_FINISHED:
        FinishSearch((const FindSearch *)lParam);
        return TRUE;

    case WM_RESTARTED:
        {
            WCHAR text[512], reason[256];

            g_restarting = FALSE;
            if (wParam == ERROR_SUCCESS)
            {
                Log_Add(L"Restarted %s", g_exitName);
                _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%s was restarted.", g_exitName);
                RepeatSearch(text);
            }
            else
            {
                Log_Add(L"Restarting %s failed (error %lu)", g_exitName, (DWORD)wParam);
                GetErrorText((DWORD)wParam, reason, ARRAYSIZE(reason));
                _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%s was not restarted. %s",
                             g_exitName, reason);
                SetStatus(text);
            }
            UpdateDetails();
        }
        return TRUE;

    case WM_DETAILS_UPDATE:
        UpdateDetails();
        return TRUE;

    case WM_DROPFILES:
        {
            HDROP drop = (HDROP)wParam;
            WCHAR path[MAX_PATH * 4];

            if (DragQueryFileW(drop, 0, path, ARRAYSIZE(path)))
            {
                g_optionExact = TRUE;
                SetDlgItemTextW(dialog, IDC_TEXT, path);
                StartSearch(FALSE);
            }
            DragFinish(drop);
        }
        return TRUE;

    case WM_HOTKEY:
        if (wParam == HOTKEY_CHECK)
            CheckExplorerSelection(GetForegroundWindow());
        return TRUE;

    case WM_TRAY:
        switch (LOWORD(lParam))
        {
        case WM_LBUTTONUP:
        case NIN_SELECT:
        case NIN_KEYSELECT:
            BringToFront();
            break;
        case WM_CONTEXTMENU:
        case WM_RBUTTONUP:
            ShowTrayMenu();
            break;
        }
        return TRUE;

    case WM_CONTEXTMENU:
        if ((HWND)wParam == g_list)
        {
            POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            RECT header;

            /* The column headers have their own menu. */
            GetWindowRect(ListView_GetHeader(g_list), &header);
            if (point.x != -1 && PtInRect(&header, point))
                return TRUE;
            ShowContextMenu(point.x, point.y);
            return TRUE;
        }
        break;

    case WM_NOTIFY:
        if (((const NMHDR *)lParam)->code == NM_CUSTOMDRAW)
        {
            const NMCUSTOMDRAW *draw = (const NMCUSTOMDRAW *)lParam;
            LRESULT result = CDRF_DODEFAULT;

            if (draw->hdr.hwndFrom != g_list)
            {
                result = Ui_DrawButton(draw);
            }
            else if (draw->dwDrawStage == CDDS_PREPAINT)
            {
                result = CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
            }
            else if (draw->dwDrawStage == CDDS_POSTPAINT)
            {
                DrawBelowRows(draw->hdc);
            }
            else if (draw->dwDrawStage == CDDS_ITEMPREPAINT)
            {
                DrawRow(draw->hdc, (int)draw->dwItemSpec);
                result = CDRF_SKIPDEFAULT;
            }
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, result);
            return TRUE;
        }
        if (((const NMHDR *)lParam)->hwndFrom == g_list)
        {
            OnListNotify((const NMHDR *)lParam);
            return TRUE;
        }
        break;

    case WM_CLOSE:
        if (g_tray)
        {
            ShowWindow(dialog, SW_HIDE);
            return TRUE;
        }
        DestroyWindow(dialog);
        return TRUE;

    case WM_DESTROY:
        SaveSettings();
        SetTrayIcon(FALSE);
        if (g_hotkey)
            UnregisterHotKey(dialog, HOTKEY_CHECK);
        KillTimer(dialog, TIMER_RESULTS);
        KillTimer(dialog, TIMER_EXIT);
        KillTimer(dialog, TIMER_TYPE);
        KillTimer(dialog, TIMER_ANIM);
        FreeChips();
        ClearResults();
        if (g_exitProcess)
            CloseHandle(g_exitProcess);
        g_exitProcess = NULL;
        g_dialog = NULL;
        g_list = NULL;
        g_details = NULL;
        MaybeQuit();
        return TRUE;

    case WM_COMMAND:
        {
            int id = LOWORD(wParam);

            if (id >= IDC_CHIP_FIRST && id < IDC_CHIP_FIRST + g_chipCount)
            {
                if (HIWORD(wParam) == BN_CLICKED)
                    SetFilter(g_chipTypes[id - IDC_CHIP_FIRST]);
                return TRUE;
            }

            switch (id)
            {
            case IDOK:
                /* Enter: in the list it shows details, elsewhere it searches. */
                if (GetFocus() == g_list)
                {
                    int row = FocusedRow();

                    if (IsHeader(row) && !DetailsVisible())
                        ToggleGroup(row);
                    else
                        SendMessageW(dialog, WM_COMMAND, ID_DETAILS, 0);
                }
                else if (g_exitProcess)
                {
                    MessageBeep(MB_ICONWARNING);
                }
                else
                {
                    StartSearch(FALSE);
                }
                return TRUE;
            case IDCANCEL:
                if (g_searching)
                {
                    g_cancelled = TRUE;
                    Find_Cancel(g_search);
                }
                else
                {
                    SendMessageW(dialog, WM_CLOSE, 0, 0);
                }
                return TRUE;
            case IDC_TEXT:
                if (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS)
                {
                    InvalidateRect(dialog, &g_searchFrame, FALSE);
                }
                else if (HIWORD(wParam) == EN_CHANGE)
                {
                    SetTimer(dialog, TIMER_TYPE, TYPE_DELAY, NULL);
                    if (g_optionExact)
                        LayoutControls(); /* "Exact file" or "Folder" */
                }
                return TRUE;
            case IDC_CHIP_MORE:
                ShowMoreTypes();
                return TRUE;
            case IDC_ELEVATE:
            case ID_OPT_ELEVATE:
                RunElevated();
                return TRUE;
            case IDC_MENU:
                ShowOptions();
                return TRUE;
            case IDC_STOP:
                if (g_exitProcess)
                {
                    WCHAR status[256];

                    StopWaiting();
                    _snwprintf_s(status, ARRAYSIZE(status), _TRUNCATE,
                                 L"Stopped waiting. %s was left open.", g_exitName);
                    SetStatus(status);
                }
                return TRUE;
            case ID_OPT_CASE:
                g_optionCase = !g_optionCase;
                LayoutControls();
                if (g_text && !g_exact)
                    StartSearch(FALSE);
                return TRUE;
            case ID_OPT_EXACT:
                g_optionExact = !g_optionExact;
                LayoutControls();
                return TRUE;
            case ID_OPT_GROUP:
                g_grouped = !g_grouped;
                ListView_RedrawItems(g_list, 0, 0);
                InvalidateRect(ListView_GetHeader(g_list), NULL, FALSE);
                Rebuild();
                UpdateDetails();
                return TRUE;
            case ID_OPT_DETAILS:
                g_showDetails = !g_showDetails;
                UpdateDetails();
                return TRUE;
            case ID_OPT_TRAY:
                g_tray = !g_tray;
                SetTrayIcon(g_tray);
                if (g_tray)
                    SetStatus(g_hotkey
                        ? L"It now keeps running in the notification area when you close it. Press "
                          L"Win+Shift+U in File Explorer to check the selected file."
                        : L"It now keeps running in the notification area when you close it. "
                          L"Win+Shift+U is used by another app, so it isn't available.");
                return TRUE;
            case ID_OPT_MENU:
                ToggleMenu();
                return TRUE;
            case ID_OPT_ACTIVITY:
                ShowActivity();
                return TRUE;
            case ID_OPT_KEYS:
                ShowShortcuts();
                return TRUE;
            case ID_OPT_ABOUT:
                Ui_About(g_dialog, L"About WhoHandlesIt", IDI_APP,
                         L"WhoHandlesIt v" VER_WIDE(VER_TEXT) L"\n\n"
                         L"Copyright \x00A9 2026 " VER_WIDE(VER_PUBLISHER) L"\n"
                         L"Based on System Informer. MIT License.",
                         L"mahatab.github.io/WhoHandlesIt",
                         L"https://mahatab.github.io/WhoHandlesIt/");
                return TRUE;
            case ID_EXIT_APP:      ExitSelectedApp(FALSE); return TRUE;
            case ID_FORCE_EXIT:    ExitSelectedApp(TRUE);  return TRUE;
            case ID_RESTART_APP:   RestartSelectedApp();   return TRUE;
            case ID_CLOSE_HANDLE:  CloseSelectedHandles(); return TRUE;
            case ID_OPEN_LOCATION: OpenLocation();         return TRUE;
            case ID_PROPERTIES:    ShowWindowsProperties(); return TRUE;
            case ID_COPY:          CopySelected();         return TRUE;
            case ID_TOGGLE_GROUP:  ToggleGroup(FocusedRow()); return TRUE;
            case ID_DETAILS:
                if (!g_showDetails)
                    g_showDetails = TRUE;
                UpdateDetails();
                if (!DetailsVisible() && FocusedRow() >= 0)
                    Ui_Show(dialog, APP_TITLE, L"Make the window wider to see details\n\nThe "
                                               L"details are shown on the right, when there's room.");
                return TRUE;
            case ID_HIDE_DETAILS:
                g_showDetails = FALSE;
                UpdateDetails();
                SetFocus(g_list);
                return TRUE;
            }
        }
        break;
    }
    return FALSE;
}

/* Shortcuts that work anywhere in the window. */
static BOOL HandleShortcut(const MSG *message)
{
    BOOL control = GetKeyState(VK_CONTROL) < 0;

    if (!g_dialog || message->message != WM_KEYDOWN ||
        GetAncestor(message->hwnd, GA_ROOT) != g_dialog)
        return FALSE;

    if (control && message->wParam == 'F')
    {
        HWND text = GetDlgItem(g_dialog, IDC_TEXT);

        SetFocus(text);
        SendMessageW(text, EM_SETSEL, 0, -1);
        return TRUE;
    }
    if (control && message->wParam == 'L')
    {
        ShowActivity();
        return TRUE;
    }
    if (message->wParam == VK_F5)
    {
        if (g_text && !g_exitProcess)
            RepeatSearch(L"");
        return TRUE;
    }
    /* Down from the search box goes to the results. */
    if (message->wParam == VK_DOWN && message->hwnd == GetDlgItem(g_dialog, IDC_TEXT) && g_rowCount)
    {
        SetFocus(g_list);
        if (ListView_GetNextItem(g_list, -1, LVNI_FOCUSED) < 0)
            SelectOnly(0);
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------------ */
/* Entry point                                                               */
/* ------------------------------------------------------------------------ */

static int RunMenuCommand(BOOL add)
{
    DWORD error;

    /* As admin, this could be a different account's menu. */
    if (IsElevated())
    {
        Ui_Show(NULL, APP_TITLE, L"Run this command normally, not as admin\n\nOtherwise it could "
                                 L"change a different Windows account's menu.");
        return 1;
    }

    error = UpdateShellMenu(add);
    if (error != ERROR_SUCCESS)
    {
        ShowMenuError(NULL, error);
        return 1;
    }

    Ui_Show(NULL, APP_TITLE, add ? L"The right-click menu entries were added\n\nRight-click a file "
                                   L"or folder and choose \"" SHELL_MENU_TEXT L"\". On Windows 11, "
                                   L"it is under Show more options."
                                 : L"The right-click menu entries were removed.");
    return 0;
}

static ShellArgs g_openArgs;

static void ShowAllFromPopup(const WCHAR *path, BOOL folder)
{
    ShellArgs args = { SHELL_OPEN };

    args.text = path;
    args.exact = TRUE;
    args.folder = folder;
    args.window = TRUE;
    g_openArgs = args;
    if (g_dialog)
    {
        ShowMain(&g_openArgs);
        return;
    }
    g_dialog = CreateDialogParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_FIND), NULL,
                                  DialogProc, (LPARAM)&g_openArgs);
    if (g_dialog)
        ShowWindow(g_dialog, SW_SHOW);
}

static void PopupClosed(void)
{
    MaybeQuit();
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR commandLine, int show)
{
    INITCOMMONCONTROLSEX controls = { sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES };
    ShellArgs args = Shell_ParseArgs(__argc, __wargv);
    static const PopupHost host = { ShowAllFromPopup, PopupClosed };
    MSG message;

    (void)previous;
    (void)commandLine;
    (void)show;

    InitCommonControlsEx(&controls);
    if (!Ui_Start())
        return 1;

    switch (args.action)
    {
    case SHELL_REGISTER:
        return RunMenuCommand(TRUE);
    case SHELL_UNREGISTER:
        return RunMenuCommand(FALSE);
    case SHELL_INVALID:
        Ui_Show(NULL, APP_TITLE,
                L"How to run this app\n\n"
                L"WhoHandlesIt.exe [text]\n\n"
                L"WhoHandlesIt.exe --text <text> [--type <type>] [--match-case]\n\n"
                L"WhoHandlesIt.exe --file <path> [--window]\n\n"
                L"WhoHandlesIt.exe --folder <path> [--window]\n\n"
                L"WhoHandlesIt.exe --register\n\n"
                L"WhoHandlesIt.exe --unregister");
        return 2;
    default:
        break;
    }

    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        return 1;
    Find_EnableDebugPrivilege();
    Popup_SetHost(&host);

    /* An entry added by an earlier version has no folder entry yet. */
    if (!IsElevated() && Shell_HasMenu(HKEY_CURRENT_USER) && !Shell_HasFolderMenu(HKEY_CURRENT_USER))
        UpdateShellMenu(TRUE);

    /* From the right-click menu: the popup. Otherwise, the full window. */
    if (args.text && args.exact && !args.window)
    {
        if (!Popup_Open(args.text, args.folder))
            ShowAllFromPopup(args.text, args.folder);
    }
    else
    {
        g_dialog = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_FIND), NULL, DialogProc,
                                      (LPARAM)&args);
        if (!g_dialog)
            return 1;
        ShowWindow(g_dialog, SW_SHOW);
    }

    while (GetMessageW(&message, NULL, 0, 0) > 0)
    {
        if (HandleShortcut(&message))
            continue;
        if (Popup_IsDialogMessage(&message))
            continue;
        if (g_dialog && IsDialogMessageW(g_dialog, &message))
            continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    Find_Free(g_search);
    free(g_items);
    free(g_rows);
    free(g_groups);
    free(g_toggled);
    free(g_text);
    App_Stop();
    Log_Free();
    Ui_Stop();
    CoUninitialize();
    return 0;
}

#undef S
