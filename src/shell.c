/*
 * Command line handling, and the entry in File Explorer's right-click menu.
 */
#include "shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

/* ------------------------------------------------------------------------ */
/* Command line                                                              */
/* ------------------------------------------------------------------------ */

ShellArgs Shell_ParseArgs(int argc, WCHAR **argv)
{
    ShellArgs args = { SHELL_OPEN };
    int i;

    if (argc == 2 && wcscmp(argv[1], L"--register") == 0)
    {
        args.action = SHELL_REGISTER;
        return args;
    }
    if (argc == 2 && wcscmp(argv[1], L"--unregister") == 0)
    {
        args.action = SHELL_UNREGISTER;
        return args;
    }

    for (i = 1; i < argc; i++)
    {
        BOOL hasValue = i + 1 < argc;

        if (wcscmp(argv[i], L"--match-case") == 0)
        {
            args.matchCase = TRUE;
        }
        else if (wcscmp(argv[i], L"--type") == 0 && hasValue && !args.type)
        {
            args.type = argv[++i];
        }
        else if (wcscmp(argv[i], L"--window") == 0)
        {
            args.window = TRUE;
        }
        else if ((wcscmp(argv[i], L"--file") == 0 || wcscmp(argv[i], L"--folder") == 0) &&
                 hasValue && !args.text)
        {
            args.folder = argv[i][2] == L'f' && argv[i][3] == L'o';
            args.text = argv[++i];
            args.exact = TRUE;
        }
        else if (wcscmp(argv[i], L"--text") == 0 && hasValue && !args.text)
        {
            args.text = argv[++i];
        }
        else if (wcsncmp(argv[i], L"--", 2) != 0 && !args.text)
        {
            args.text = argv[i]; /* plain text to search for */
        }
        else
        {
            args.action = SHELL_INVALID;
            return args;
        }
    }

    if (args.exact && !args.text[0])
        args.action = SHELL_INVALID;
    return args;
}

/* Appends " argument", quoted so that Windows parses it back unchanged: a
 * backslash is only special in a run of them that ends at a quote. */
static WCHAR *AppendArgument(WCHAR *out, const WCHAR *argument)
{
    size_t slashes;

    *out++ = L' ';
    *out++ = L'"';

    for (;;)
    {
        for (slashes = 0; *argument == L'\\'; argument++)
            slashes++;

        /* Double them before a quote, including the closing one. */
        if (*argument == 0 || *argument == L'"')
            slashes *= 2;
        while (slashes--)
            *out++ = L'\\';

        if (*argument == 0)
            break;
        if (*argument == L'"')
            *out++ = L'\\';
        *out++ = *argument++;
    }

    *out++ = L'"';
    *out = 0;
    return out;
}

WCHAR *Shell_FormatArgs(const ShellArgs *args)
{
    /* At worst every character is escaped. The rest is for the options. */
    size_t size = 128 + 2 * ((args->text ? wcslen(args->text) : 0) +
                             (args->type ? wcslen(args->type) : 0));
    WCHAR *result = calloc(size, sizeof(WCHAR));
    WCHAR *out = result;

    if (!result)
        return NULL;

    if (args->text)
    {
        out = AppendArgument(out, !args->exact ? L"--text" : args->folder ? L"--folder" : L"--file");
        out = AppendArgument(out, args->text);
    }
    if (args->window)
        out = AppendArgument(out, L"--window");
    if (args->type)
    {
        out = AppendArgument(out, L"--type");
        out = AppendArgument(out, args->type);
    }
    if (args->matchCase)
        AppendArgument(out, L"--match-case");

    return result;
}

/* ------------------------------------------------------------------------ */
/* Right-click menu                                                          */
/* ------------------------------------------------------------------------ */

static DWORD SetText(HKEY key, const WCHAR *name, const WCHAR *text)
{
    return (DWORD)RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)text,
                                 (DWORD)((wcslen(text) + 1) * sizeof(WCHAR)));
}

static DWORD AddOneMenu(HKEY root, const WCHAR *keyName, const WCHAR *programPath,
                        const WCHAR *option)
{
    size_t size = wcslen(programPath) + 32;
    WCHAR *value;
    HKEY key = NULL, command = NULL;
    DWORD error;

    if ((value = malloc(size * sizeof(WCHAR))) == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    error = (DWORD)RegCreateKeyExW(root, keyName, 0, NULL, 0, KEY_WRITE, NULL, &key, NULL);
    if (error == ERROR_SUCCESS)
        error = SetText(key, NULL, SHELL_MENU_TEXT);
    /* Otherwise Explorer would open one window for each selected file. */
    if (error == ERROR_SUCCESS)
        error = SetText(key, L"MultiSelectModel", L"Single");
    if (error == ERROR_SUCCESS)
    {
        swprintf_s(value, size, L"\"%s\",0", programPath);
        error = SetText(key, L"Icon", value);
    }
    if (error == ERROR_SUCCESS)
        error = (DWORD)RegCreateKeyExW(key, L"command", 0, NULL, 0, KEY_WRITE, NULL, &command, NULL);
    if (error == ERROR_SUCCESS)
    {
        swprintf_s(value, size, L"\"%s\" %s \"%%1\"", programPath, option);
        error = SetText(command, NULL, value);
    }

    if (command)
        RegCloseKey(command);
    if (key)
        RegCloseKey(key);
    free(value);
    return error;
}

DWORD Shell_AddMenu(HKEY root, const WCHAR *programPath)
{
    DWORD error;

    /* Explorer would expand "%1" and similar inside the program's own path. */
    if (wcspbrk(programPath, L"%\""))
        return ERROR_BAD_PATHNAME;

    error = AddOneMenu(root, SHELL_MENU_KEY, programPath, L"--file");
    if (error == ERROR_SUCCESS)
        error = AddOneMenu(root, SHELL_FOLDER_MENU_KEY, programPath, L"--folder");

    if (error != ERROR_SUCCESS)
        Shell_RemoveMenu(root); /* do not leave half an entry behind */
    return error;
}

static DWORD RemoveKey(HKEY root, const WCHAR *name)
{
    DWORD error = (DWORD)RegDeleteTreeW(root, name);

    if (error == ERROR_SUCCESS || error == ERROR_FILE_NOT_FOUND)
    {
        /* RegDeleteTree leaves the key itself when it has no subkeys left. */
        error = (DWORD)RegDeleteKeyW(root, name);
        if (error == ERROR_FILE_NOT_FOUND)
            error = ERROR_SUCCESS;
    }
    return error;
}

DWORD Shell_RemoveMenu(HKEY root)
{
    DWORD error = RemoveKey(root, SHELL_MENU_KEY);
    DWORD folder = RemoveKey(root, SHELL_FOLDER_MENU_KEY);

    return error != ERROR_SUCCESS ? error : folder;
}

static BOOL HasKey(HKEY root, const WCHAR *name)
{
    HKEY key;

    if (RegOpenKeyExW(root, name, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;
    RegCloseKey(key);
    return TRUE;
}

BOOL Shell_HasMenu(HKEY root)
{
    return HasKey(root, SHELL_MENU_KEY);
}

BOOL Shell_HasFolderMenu(HKEY root)
{
    return HasKey(root, SHELL_FOLDER_MENU_KEY);
}
