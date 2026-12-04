/*
 * File Explorer's selection. See explorer.h.
 */
#define COBJMACROS
#include "explorer.h"

#include <ole2.h>
#include <exdisp.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlguid.h>
#include <servprov.h>
#include <wchar.h>

static BOOL FromBrowser(IShellBrowser *browser, WCHAR *path, size_t length, BOOL *folder)
{
    IShellView *view = NULL;
    IFolderView2 *folderView = NULL;
    IShellItemArray *items = NULL;
    IShellItem *item = NULL;
    WCHAR *name = NULL;
    SFGAOF attributes = 0;
    BOOL ok = FALSE;

    if (SUCCEEDED(IShellBrowser_QueryActiveShellView(browser, &view)) &&
        SUCCEEDED(IShellView_QueryInterface(view, &IID_IFolderView2, (void **)&folderView)) &&
        SUCCEEDED(IFolderView2_GetSelection(folderView, FALSE, &items)) &&
        SUCCEEDED(IShellItemArray_GetItemAt(items, 0, &item)) &&
        SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &name)))
    {
        ok = wcslen(name) < length;
        if (ok)
        {
            wcscpy_s(path, length, name);
            *folder = SUCCEEDED(IShellItem_GetAttributes(item, SFGAO_FOLDER, &attributes)) &&
                      (attributes & SFGAO_FOLDER);
        }
        CoTaskMemFree(name);
    }

    if (item)
        IShellItem_Release(item);
    if (items)
        IShellItemArray_Release(items);
    if (folderView)
        IFolderView2_Release(folderView);
    if (view)
        IShellView_Release(view);
    return ok;
}

/* Each tab is its own shell window. The one showing is the one whose view
 * is visible inside the window in front. */
static BOOL IsShowing(IShellBrowser *browser, HWND foreground)
{
    IShellView *view = NULL;
    HWND window = NULL;
    BOOL showing = FALSE;

    if (SUCCEEDED(IShellBrowser_QueryActiveShellView(browser, &view)))
    {
        if (SUCCEEDED(IShellView_GetWindow(view, &window)) && window)
            showing = IsWindowVisible(window) &&
                      GetAncestor(window, GA_ROOT) == GetAncestor(foreground, GA_ROOT);
        IShellView_Release(view);
    }
    return showing;
}

BOOL Explorer_GetSelection(HWND foreground, WCHAR *path, size_t length, BOOL *folder)
{
    IShellWindows *windows = NULL;
    WCHAR className[64] = L"";
    BOOL desktop, ok = FALSE;
    long count = 0, i;

    if (!foreground)
        return FALSE;
    GetClassNameW(foreground, className, ARRAYSIZE(className));
    desktop = wcscmp(className, L"Progman") == 0 || wcscmp(className, L"WorkerW") == 0;

    if (FAILED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_ALL, &IID_IShellWindows,
                                (void **)&windows)))
        return FALSE;

    if (desktop)
    {
        VARIANT empty;
        IDispatch *dispatch = NULL;
        long handle = 0;

        VariantInit(&empty);
        if (SUCCEEDED(IShellWindows_FindWindowSW(windows, &empty, &empty, SWC_DESKTOP, &handle,
                                                 SWFO_NEEDDISPATCH, &dispatch)) && dispatch)
        {
            IServiceProvider *provider = NULL;
            IShellBrowser *browser = NULL;

            if (SUCCEEDED(IDispatch_QueryInterface(dispatch, &IID_IServiceProvider, (void **)&provider)) &&
                SUCCEEDED(IServiceProvider_QueryService(provider, &SID_STopLevelBrowser,
                                                        &IID_IShellBrowser, (void **)&browser)))
            {
                ok = FromBrowser(browser, path, length, folder);
                IShellBrowser_Release(browser);
            }
            if (provider)
                IServiceProvider_Release(provider);
            IDispatch_Release(dispatch);
        }
        IShellWindows_Release(windows);
        return ok;
    }

    IShellWindows_get_Count(windows, &count);
    for (i = 0; i < count && !ok; i++)
    {
        VARIANT index;
        IDispatch *dispatch = NULL;
        IServiceProvider *provider = NULL;
        IShellBrowser *browser = NULL;

        VariantInit(&index);
        index.vt = VT_I4;
        index.lVal = i;
        if (FAILED(IShellWindows_Item(windows, index, &dispatch)) || !dispatch)
            continue;

        if (SUCCEEDED(IDispatch_QueryInterface(dispatch, &IID_IServiceProvider, (void **)&provider)) &&
            SUCCEEDED(IServiceProvider_QueryService(provider, &SID_STopLevelBrowser,
                                                    &IID_IShellBrowser, (void **)&browser)))
        {
            if (IsShowing(browser, foreground))
                ok = FromBrowser(browser, path, length, folder);
            IShellBrowser_Release(browser);
        }
        if (provider)
            IServiceProvider_Release(provider);
        IDispatch_Release(dispatch);
    }

    IShellWindows_Release(windows);
    return ok;
}
