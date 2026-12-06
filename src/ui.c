/*
 * The look of the app, which matches Synode. See ui.h.
 */
#include "ui.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <stdlib.h>
#include <wchar.h>

UiPalette Ui;
UiFonts   UiFont;

#define PROP_VARIANT L"WhoHandlesIt.Variant"
#define PROP_CHECKED L"WhoHandlesIt.Checked"
#define PROP_FOCUS   L"WhoHandlesIt.ShowFocus" /* set on a window, for its buttons */

/* ------------------------------------------------------------------------ */
/* GDI+, for smooth corners. Its header is only for C++.                     */
/* ------------------------------------------------------------------------ */

typedef struct GdiplusInput
{
    UINT32 version;
    void  *debugCallback;
    BOOL   suppressThread;
    BOOL   suppressCodecs;
} GdiplusInput;

int WINAPI GdiplusStartup(ULONG_PTR *token, const GdiplusInput *input, void *output);
void WINAPI GdiplusShutdown(ULONG_PTR token);
int WINAPI GdipCreateFromHDC(HDC dc, void **graphics);
int WINAPI GdipDeleteGraphics(void *graphics);
int WINAPI GdipSetSmoothingMode(void *graphics, int mode);
int WINAPI GdipCreatePath(int fillMode, void **path);
int WINAPI GdipDeletePath(void *path);
int WINAPI GdipAddPathArc(void *path, float x, float y, float width, float height,
                          float start, float sweep);
int WINAPI GdipClosePathFigure(void *path);
int WINAPI GdipCreateSolidFill(DWORD color, void **brush);
int WINAPI GdipDeleteBrush(void *brush);
int WINAPI GdipCreatePen1(DWORD color, float width, int unit, void **pen);
int WINAPI GdipSetPenLineCap197819(void *pen, int start, int end, int dash);
int WINAPI GdipDeletePen(void *pen);
int WINAPI GdipFillPath(void *graphics, void *brush, void *path);
int WINAPI GdipDrawPath(void *graphics, void *pen, void *path);
int WINAPI GdipDrawLine(void *graphics, void *pen, float x1, float y1, float x2, float y2);
int WINAPI GdipDrawEllipse(void *graphics, void *pen, float x, float y, float width, float height);

#define SMOOTHING_ANTIALIAS 4
#define UNIT_PIXEL          2
#define CAP_ROUND           2

static ULONG_PTR g_gdiplus;

static DWORD ToArgb(COLORREF color)
{
    return 0xFF000000 | ((DWORD)GetRValue(color) << 16) | ((DWORD)GetGValue(color) << 8) |
           GetBValue(color);
}

static void *CreateGraphics(HDC dc)
{
    void *graphics = NULL;

    if (GdipCreateFromHDC(dc, &graphics) != 0)
        return NULL;
    GdipSetSmoothingMode(graphics, SMOOTHING_ANTIALIAS);
    return graphics;
}

void Ui_RoundRect(HDC dc, const RECT *rect, int radius, COLORREF fill, COLORREF border)
{
    /* Half a pixel in, so that a one pixel border is sharp. */
    float x = (float)rect->left + 0.5f, y = (float)rect->top + 0.5f;
    float width = (float)(rect->right - rect->left) - 1.0f;
    float height = (float)(rect->bottom - rect->top) - 1.0f;
    float size = (float)radius * 2.0f;
    void *graphics, *path = NULL, *brush = NULL, *pen = NULL;

    if (width <= 0 || height <= 0)
        return;
    size = max(min(size, min(width, height)), 1.0f);

    if ((graphics = CreateGraphics(dc)) == NULL)
        return;

    if (GdipCreatePath(0, &path) == 0)
    {
        GdipAddPathArc(path, x, y, size, size, 180, 90);
        GdipAddPathArc(path, x + width - size, y, size, size, 270, 90);
        GdipAddPathArc(path, x + width - size, y + height - size, size, size, 0, 90);
        GdipAddPathArc(path, x, y + height - size, size, size, 90, 90);
        GdipClosePathFigure(path);

        if (fill != CLR_NONE && GdipCreateSolidFill(ToArgb(fill), &brush) == 0)
        {
            GdipFillPath(graphics, brush, path);
            GdipDeleteBrush(brush);
        }
        /* The fill alone would stop half a pixel short. */
        if (border == CLR_NONE)
            border = fill;
        if (border != CLR_NONE && GdipCreatePen1(ToArgb(border), 1.0f, UNIT_PIXEL, &pen) == 0)
        {
            GdipDrawPath(graphics, pen, path);
            GdipDeletePen(pen);
        }
        GdipDeletePath(path);
    }
    GdipDeleteGraphics(graphics);
}

void Ui_Line(HDC dc, int x1, int y1, int x2, int y2, int width, COLORREF color)
{
    void *graphics = CreateGraphics(dc), *pen = NULL;

    if (!graphics)
        return;
    if (GdipCreatePen1(ToArgb(color), (float)width, UNIT_PIXEL, &pen) == 0)
    {
        GdipSetPenLineCap197819(pen, CAP_ROUND, CAP_ROUND, 0);
        GdipDrawLine(graphics, pen, (float)x1, (float)y1, (float)x2, (float)y2);
        GdipDeletePen(pen);
    }
    GdipDeleteGraphics(graphics);
}

void Ui_Circle(HDC dc, int x, int y, int size, int width, COLORREF color)
{
    void *graphics = CreateGraphics(dc), *pen = NULL;

    if (!graphics)
        return;
    if (GdipCreatePen1(ToArgb(color), (float)width, UNIT_PIXEL, &pen) == 0)
    {
        GdipDrawEllipse(graphics, pen, (float)x, (float)y, (float)size, (float)size);
        GdipDeletePen(pen);
    }
    GdipDeleteGraphics(graphics);
}

/* ------------------------------------------------------------------------ */
/* Colors and fonts                                                          */
/* ------------------------------------------------------------------------ */

int Ui_Scale(HWND window, int pixels)
{
    return MulDiv(pixels, (int)GetDpiForWindow(window), 96);
}

COLORREF Ui_Blend(COLORREF color, COLORREF under, int percent)
{
#define MIX(get) ((get(color) * percent + get(under) * (100 - percent)) / 100)
    return RGB(MIX(GetRValue), MIX(GetGValue), MIX(GetBValue));
#undef MIX
}

void Ui_LoadPalette(void)
{
    HIGHCONTRASTW contrast = { sizeof(contrast) };
    DWORD light = 1, size = sizeof(light);

    ZeroMemory(&Ui, sizeof(Ui));

    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON))
    {
        Ui.highContrast = TRUE;
        Ui.background = Ui.card = Ui.input = Ui.accentLight = GetSysColor(COLOR_WINDOW);
        Ui.secondary = GetSysColor(COLOR_WINDOW);
        Ui.hover = Ui.active = Ui.accent = Ui.accentHover = Ui.error = GetSysColor(COLOR_HIGHLIGHT);
        Ui.onAccent = GetSysColor(COLOR_HIGHLIGHTTEXT);
        Ui.text = Ui.textSecondary = Ui.border = Ui.borderStrong = GetSysColor(COLOR_WINDOWTEXT);
        Ui.green = Ui.blue = Ui.sky = GetSysColor(COLOR_WINDOWTEXT);
        Ui.textTertiary = GetSysColor(COLOR_GRAYTEXT);
        Ui.dark = GetRValue(Ui.background) + GetGValue(Ui.background) +
                  GetBValue(Ui.background) < 384;
        return;
    }

    RegGetValueW(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);

    Ui.dark = !light;
    Ui.accent = RGB(0xD9, 0x77, 0x57);
    Ui.accentHover = RGB(0xC2, 0x61, 0x3E);
    Ui.onAccent = RGB(0xFF, 0xFF, 0xFF);
    Ui.error = RGB(0xDC, 0x26, 0x26);
    Ui.green = RGB(0x10, 0xA3, 0x7F);
    Ui.blue = RGB(0x42, 0x85, 0xF4);
    Ui.sky = RGB(0x1D, 0xA1, 0xF2);

    if (Ui.dark)
    {
        Ui.background = RGB(0x1C, 0x19, 0x17);
        Ui.secondary = Ui.hover = Ui.card = Ui.input = RGB(0x29, 0x25, 0x24);
        Ui.active = Ui.border = RGB(0x44, 0x40, 0x3C);
        Ui.text = RGB(0xFA, 0xFA, 0xF9);
        Ui.textSecondary = RGB(0xA8, 0xA2, 0x9E);
        Ui.textTertiary = RGB(0x78, 0x71, 0x6C);
        Ui.borderStrong = RGB(0x57, 0x53, 0x4E);
        Ui.accentLight = RGB(0x43, 0x14, 0x07);
    }
    else
    {
        Ui.background = RGB(0xFA, 0xFA, 0xF9);
        Ui.secondary = RGB(0xF5, 0xF5, 0xF4);
        Ui.hover = Ui.border = RGB(0xE7, 0xE5, 0xE4);
        Ui.active = Ui.borderStrong = RGB(0xD6, 0xD3, 0xD1);
        Ui.card = Ui.input = RGB(0xFF, 0xFF, 0xFF);
        Ui.text = RGB(0x1C, 0x19, 0x17);
        Ui.textSecondary = RGB(0x57, 0x53, 0x4E);
        Ui.textTertiary = RGB(0xA8, 0xA2, 0x9E);
        Ui.accentLight = RGB(0xFF, 0xF7, 0xED);
    }
}

static int CALLBACK FontFound(const LOGFONTW *font, const TEXTMETRICW *metrics,
                              DWORD type, LPARAM found)
{
    (void)font;
    (void)metrics;
    (void)type;
    *(BOOL *)found = TRUE;
    return 0;
}

static BOOL HasFont(const WCHAR *name)
{
    LOGFONTW font = { 0 };
    HDC dc = GetDC(NULL);
    BOOL found = FALSE;

    font.lfCharSet = DEFAULT_CHARSET;
    wcscpy_s(font.lfFaceName, LF_FACESIZE, name);
    EnumFontFamiliesExW(dc, &font, FontFound, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    return found;
}

static HFONT MakeFont(const WCHAR *name, int pixels, int weight, UINT dpi)
{
    return CreateFontW(-MulDiv(pixels, (int)dpi, 96), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, name);
}

static void FreeFonts(UiFonts *fonts)
{
    DeleteObject(fonts->normal);
    DeleteObject(fonts->semibold);
    DeleteObject(fonts->caption);
    DeleteObject(fonts->heading);
    DeleteObject(fonts->mono);
    DeleteObject(fonts->title);
    DeleteObject(fonts->captionBold);
    DeleteObject(fonts->icon);
}

void Ui_LoadFonts(UINT dpi)
{
    /* The fonts that Synode asks for, then what it falls back to. */
    const WCHAR *sans = HasFont(L"Inter") ? L"Inter" : L"Segoe UI";
    const WCHAR *mono = HasFont(L"JetBrains Mono") ? L"JetBrains Mono" :
                        HasFont(L"Cascadia Mono") ? L"Cascadia Mono" : L"Consolas";
    const WCHAR *icons = HasFont(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" :
                         HasFont(L"Segoe MDL2 Assets") ? L"Segoe MDL2 Assets" : NULL;

    /* Controls must be given the new fonts before the old ones are used again. */
    FreeFonts(&UiFont);
    UiFont.normal = MakeFont(sans, 14, FW_NORMAL, dpi);
    UiFont.semibold = MakeFont(sans, 14, FW_SEMIBOLD, dpi);
    UiFont.caption = MakeFont(sans, 12, FW_NORMAL, dpi);
    UiFont.heading = MakeFont(sans, 18, FW_SEMIBOLD, dpi);
    UiFont.mono = MakeFont(mono, 13, FW_NORMAL, dpi);
    UiFont.title = MakeFont(sans, 20, FW_SEMIBOLD, dpi);
    UiFont.captionBold = MakeFont(sans, 12, FW_SEMIBOLD, dpi);
    UiFont.icon = MakeFont(icons ? icons : sans, 14, FW_NORMAL, dpi);
    UiFont.hasIcons = icons != NULL;
}

BOOL Ui_Animations(void)
{
    BOOL on = TRUE;

    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on;
}

void Ui_Glyph(HDC dc, const WCHAR *glyph, RECT rect, COLORREF color)
{
    /* Without the icon font, a few glyphs have plain stand-ins. */
    const WCHAR *text = glyph;

    if (!UiFont.hasIcons)
    {
        text = wcscmp(glyph, UI_GLYPH_CLOSE) == 0 ? L"\x00D7" :
               wcscmp(glyph, UI_GLYPH_CHECK) == 0 ? L"\x2713" :
               wcscmp(glyph, UI_GLYPH_CHEVRON) == 0 ? L"\x02C5" :
               wcscmp(glyph, UI_GLYPH_RIGHT) == 0 ? L"\x203A" :
               wcscmp(glyph, UI_GLYPH_COPY) == 0 ? L"\x29C9" :
               wcscmp(glyph, UI_GLYPH_FOLDER) == 0 ? L"\x2197" :
               wcscmp(glyph, UI_GLYPH_INFO) == 0 ? L"i" : L"\x2022";
    }
    Ui_Text(dc, text, rect, UiFont.icon, color,
            DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
}

BOOL Ui_Start(void)
{
    GdiplusInput input = { 1, NULL, FALSE, FALSE };

    Ui_LoadPalette();
    Ui_LoadFonts(GetDpiForSystem());
    return GdiplusStartup(&g_gdiplus, &input, NULL) == 0;
}

void Ui_Stop(void)
{
    if (g_gdiplus)
        GdiplusShutdown(g_gdiplus);
    FreeFonts(&UiFont);
    ZeroMemory(&UiFont, sizeof(UiFont));
}

void Ui_ThemeTitleBar(HWND window, COLORREF color)
{
    BOOL dark = Ui.dark;
    COLORREF caption = color, text = Ui.text, border = Ui.border;

    if (Ui.highContrast)
    {
        dark = FALSE;
        caption = text = border = 0xFFFFFFFF; /* DWMWA_COLOR_DEFAULT */
    }

    /* These do nothing on versions of Windows that do not support them. */
    DwmSetWindowAttribute(window, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    DwmSetWindowAttribute(window, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
    DwmSetWindowAttribute(window, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    DwmSetWindowAttribute(window, 36 /* DWMWA_TEXT_COLOR */, &text, sizeof(text));
}

void Ui_ThemeScrollBars(HWND control)
{
    SetWindowTheme(control, Ui.dark && !Ui.highContrast ? L"DarkMode_Explorer" : L"Explorer", NULL);
}

void Ui_Text(HDC dc, const WCHAR *text, RECT rect, HFONT font, COLORREF color, UINT format)
{
    HGDIOBJ old = SelectObject(dc, font);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &rect, format);
    SelectObject(dc, old);
}

void Ui_BrandText(HDC dc, const WCHAR *text, RECT rect, HFONT font, COLORREF color, UINT format)
{
    static const WCHAR brand[] = L"WhoHandlesIt";
    const WCHAR *found = wcsstr(text, brand);
    int start, it, length = (int)wcslen(text);
    HGDIOBJ old;
    SIZE size;

    /* High contrast keeps the user's colors, and this only lays out one
     * left-aligned line. */
    if (!found || Ui.highContrast || (format & (DT_CENTER | DT_RIGHT | DT_WORDBREAK)))
    {
        Ui_Text(dc, text, rect, font, color, format);
        return;
    }
    start = (int)(found - text);
    it = start + (int)ARRAYSIZE(brand) - 3; /* where "It" begins */
    format = (format & ~DT_END_ELLIPSIS) | DT_SINGLELINE;

    old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, it, &rect, format);
    GetTextExtentPoint32W(dc, text, it, &size);
    rect.left += size.cx;
    SetTextColor(dc, Ui.accent);
    DrawTextW(dc, text + it, 2, &rect, format);
    GetTextExtentPoint32W(dc, text + it, 2, &size);
    rect.left += size.cx;
    SetTextColor(dc, color);
    if (it + 2 < length)
        DrawTextW(dc, text + it + 2, -1, &rect, format | DT_END_ELLIPSIS);
    SelectObject(dc, old);
}

INT_PTR Ui_ControlColor(HDC dc, COLORREF text, COLORREF background)
{
    SetTextColor(dc, text);
    SetBkColor(dc, background);
    SetDCBrushColor(dc, background);
    return (INT_PTR)GetStockObject(DC_BRUSH);
}

/* ------------------------------------------------------------------------ */
/* Buttons and switches                                                      */
/* ------------------------------------------------------------------------ */

#define SWITCH_WIDTH  36
#define SWITCH_HEIGHT 20
#define BUTTON_PAD    16
#define ICON_SIZE     16
#define ICON_GAP      8

void Ui_SetVariant(HWND button, UiVariant variant)
{
    if (variant == UI_SECONDARY)
        RemovePropW(button, PROP_VARIANT);
    else
        SetPropW(button, PROP_VARIANT, (HANDLE)(INT_PTR)variant);
    InvalidateRect(button, NULL, TRUE);
}

static UiVariant GetVariant(HWND button)
{
    return (UiVariant)(INT_PTR)GetPropW(button, PROP_VARIANT);
}

static BOOL IsSwitch(HWND button)
{
    return (GetWindowLongW(button, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX &&
           GetVariant(button) != UI_CHIP;
}

void Ui_SetChecked(HWND button, BOOL checked)
{
    if (checked)
        SetPropW(button, PROP_CHECKED, (HANDLE)1);
    else
        RemovePropW(button, PROP_CHECKED);
    InvalidateRect(button, NULL, FALSE);
}

static BOOL IsChecked(HWND button)
{
    return SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED ||
           GetPropW(button, PROP_CHECKED) != NULL;
}

static int Measure(HWND button, const WCHAR *text, HFONT font)
{
    RECT rect = { 0 };
    HDC dc = GetDC(button);
    HGDIOBJ old = SelectObject(dc, font);

    DrawTextW(dc, text, -1, &rect, DT_CALCRECT | DT_SINGLELINE);
    SelectObject(dc, old);
    ReleaseDC(button, dc);
    return rect.right;
}

/* A chip's "Label\t12" is the label, then its count. */
static WCHAR *SplitCount(WCHAR *text)
{
    WCHAR *tab = wcschr(text, L'\t');

    if (!tab)
        return NULL;
    *tab = 0;
    return tab + 1;
}

int Ui_ButtonWidth(HWND button)
{
    UiVariant variant = GetVariant(button);
    WCHAR text[128], *count;
    int width;

    GetWindowTextW(button, text, ARRAYSIZE(text));

    if (variant == UI_CHIP)
    {
        count = SplitCount(text);
        width = Measure(button, text, UiFont.normal) + Ui_Scale(button, 24);
        if (count)
            width += Measure(button, count, UiFont.mono) + Ui_Scale(button, 6);
        return width;
    }

    if (IsSwitch(button))
        return Measure(button, text, UiFont.normal) + Ui_Scale(button, SWITCH_WIDTH + ICON_GAP + 6);

    width = Measure(button, text, UiFont.semibold);
    width += Ui_Scale(button, variant == UI_LINK ? 8 : 2 * BUTTON_PAD);
    if (variant == UI_SHIELD)
        width += Ui_Scale(button, ICON_SIZE + ICON_GAP);
    if (variant == UI_MENU)
        width += Ui_Scale(button, 16);
    return width;
}

static void DrawChip(HDC dc, HWND button, RECT rect, COLORREF under, UINT state, BOOL focused,
                     WCHAR *text, UINT prefix)
{
    BOOL checked = IsChecked(button);
    BOOL hot = (state & (CDIS_HOT | CDIS_SELECTED)) != 0;
    BOOL disabled = (state & CDIS_DISABLED) != 0 || !IsWindowEnabled(button);
    COLORREF fill = Ui.card, border = Ui.borderStrong, color = Ui.textSecondary;
    COLORREF countColor = Ui.textTertiary;
    WCHAR *count = SplitCount(text);
    int radius = (rect.bottom - rect.top) / 2;

    if (checked)
    {
        fill = border = Ui.text;
        color = Ui.background;
        countColor = Ui_Blend(Ui.background, Ui.text, 70);
        if (Ui.highContrast)
        {
            fill = border = Ui.accent;
            color = countColor = Ui.onAccent;
        }
    }
    else if (hot)
    {
        fill = Ui.hover;
        color = Ui.text;
    }
    if (disabled)
    {
        color = countColor = Ui.textTertiary;
        fill = Ui_Blend(fill, under, 50);
    }

    Ui_RoundRect(dc, &rect, radius, fill, border);
    if (focused)
    {
        RECT ring = rect;
        InflateRect(&ring, -Ui_Scale(button, 2), -Ui_Scale(button, 2));
        Ui_RoundRect(dc, &ring, radius, CLR_NONE, checked ? Ui.background : Ui.accent);
    }

    if (count)
    {
        int labelWidth = Measure(button, text, UiFont.normal);
        int countWidth = Measure(button, count, UiFont.mono);
        RECT part = rect;

        part.left = (rect.left + rect.right - labelWidth - countWidth - Ui_Scale(button, 6)) / 2;
        part.right = part.left + labelWidth + 1;
        Ui_Text(dc, text, part, UiFont.normal, color, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        part.left = part.right + Ui_Scale(button, 6);
        part.right = rect.right;
        Ui_Text(dc, count, part, UiFont.mono, countColor, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    else
    {
        Ui_Text(dc, text, rect, UiFont.normal, color,
                DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS | prefix);
    }
}

static void DrawSwitch(HDC dc, HWND button, RECT rect, COLORREF under, BOOL disabled,
                       BOOL focused, const WCHAR *text, UINT prefix)
{
    BOOL checked = SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED;
    COLORREF track = checked ? Ui.accent : Ui.active;
    COLORREF thumb = Ui.highContrast ? (checked ? Ui.onAccent : Ui.background) : Ui.onAccent;
    COLORREF color = Ui.text;
    RECT part;
    int gap = Ui_Scale(button, 2);

    if (disabled)
    {
        color = Ui.highContrast ? Ui.textTertiary : Ui_Blend(color, under, 50);
        track = Ui.highContrast ? Ui.textTertiary : Ui_Blend(track, under, 50);
        thumb = Ui.highContrast ? Ui.background : Ui_Blend(thumb, under, 50);
    }

    part.left = rect.left + gap;
    part.right = part.left + Ui_Scale(button, SWITCH_WIDTH);
    part.top = (rect.top + rect.bottom - Ui_Scale(button, SWITCH_HEIGHT)) / 2;
    part.bottom = part.top + Ui_Scale(button, SWITCH_HEIGHT);

    if (focused)
    {
        RECT ring = part;
        InflateRect(&ring, gap, gap);
        Ui_RoundRect(dc, &ring, (ring.bottom - ring.top) / 2, CLR_NONE, Ui.accent);
    }
    Ui_RoundRect(dc, &part, (part.bottom - part.top) / 2, track, CLR_NONE);

    rect.left = part.right + Ui_Scale(button, ICON_GAP);

    InflateRect(&part, -gap, -gap);
    if (checked)
        part.left = part.right - (part.bottom - part.top);
    else
        part.right = part.left + (part.bottom - part.top);
    Ui_RoundRect(dc, &part, (part.bottom - part.top) / 2, thumb, CLR_NONE);

    Ui_Text(dc, text, rect, UiFont.normal, color, DT_SINGLELINE | DT_VCENTER | prefix);
}

static void DrawPushButton(HDC dc, HWND button, RECT rect, COLORREF under, UINT state,
                           BOOL focused, const WCHAR *text, UINT prefix)
{
    UiVariant variant = GetVariant(button);
    BOOL hot = (state & (CDIS_HOT | CDIS_SELECTED)) != 0;
    BOOL disabled = (state & CDIS_DISABLED) != 0;
    COLORREF fill = Ui.secondary, border = Ui.border, color = Ui.text;
    int radius = Ui_Scale(button, UI_RADIUS_MEDIUM);

    if (variant == UI_LINK || variant == UI_GHOST)
    {
        /* Text only, on whatever is behind it */
        fill = border = under;
        color = variant == UI_LINK ? (hot ? Ui.accentHover : Ui.accent)
                                   : (hot ? Ui.text : Ui.textSecondary);
        if (variant == UI_GHOST && hot)
            fill = border = Ui.hover;
        if (Ui.highContrast)
            color = Ui.text;
        if (disabled)
            color = Ui.textTertiary;
        Ui_RoundRect(dc, &rect, radius, fill, border);
        if (focused)
            Ui_RoundRect(dc, &rect, radius, CLR_NONE, Ui.accent);
        Ui_Text(dc, text, rect, UiFont.semibold, color,
                DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS | prefix);
        return;
    }

    if (variant == UI_PRIMARY)
    {
        fill = border = hot ? Ui.accentHover : Ui.accent;
        color = Ui.onAccent;
    }
    else if (variant == UI_DANGER)
    {
        fill = border = hot ? Ui_Blend(Ui.error, under, 88) : Ui.error;
        color = Ui.onAccent;
    }
    else if (hot)
    {
        fill = Ui.hover;
        border = Ui.borderStrong;
        if (Ui.highContrast)
            color = Ui.onAccent;
    }

    if (disabled)
    {
        fill = Ui.highContrast ? Ui.background : Ui_Blend(fill, under, 50);
        border = Ui.highContrast ? Ui.textTertiary : Ui_Blend(border, under, 50);
        color = Ui.highContrast ? Ui.textTertiary : Ui_Blend(color, under, 50);
    }

    Ui_RoundRect(dc, &rect, radius, fill, border);
    if (focused)
    {
        RECT ring = rect;

        /* A second ring inside keeps it visible on an accent-colored button. */
        Ui_RoundRect(dc, &ring, radius, CLR_NONE, Ui.accent);
        InflateRect(&ring, -Ui_Scale(button, 2), -Ui_Scale(button, 2));
        Ui_RoundRect(dc, &ring, radius - Ui_Scale(button, 2), CLR_NONE,
                     variant == UI_PRIMARY || variant == UI_DANGER ? Ui.onAccent : Ui.accent);
    }

    if (state & CDIS_SELECTED)
        OffsetRect(&rect, 0, 1);

    if (variant == UI_SHIELD)
    {
        SHSTOCKICONINFO icon = { sizeof(icon) };
        int size = Ui_Scale(button, ICON_SIZE);
        int x = rect.left + Ui_Scale(button, BUTTON_PAD);

        if (SUCCEEDED(SHGetStockIconInfo(SIID_SHIELD, SHGSI_ICON | SHGSI_SMALLICON, &icon)))
        {
            DrawIconEx(dc, x, (rect.top + rect.bottom - size) / 2, icon.hIcon,
                       size, size, 0, NULL, DI_NORMAL);
            DestroyIcon(icon.hIcon);
        }
        rect.left = x + size + Ui_Scale(button, ICON_GAP);
        Ui_Text(dc, text, rect, UiFont.semibold, color, DT_SINGLELINE | DT_VCENTER | prefix);
    }
    else if (variant == UI_MENU)
    {
        int middle = (rect.top + rect.bottom) / 2, x = rect.right - Ui_Scale(button, 16);
        int size = Ui_Scale(button, 3);

        Ui_Line(dc, x - size, middle - size / 2, x, middle + size / 2 + 1, 2, color);
        Ui_Line(dc, x, middle + size / 2 + 1, x + size, middle - size / 2, 2, color);
        rect.right -= Ui_Scale(button, 16);
        Ui_Text(dc, text, rect, UiFont.semibold, color,
                DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS | prefix);
    }
    else
    {
        Ui_Text(dc, text, rect, UiFont.semibold, color,
                DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS | prefix);
    }
}

LRESULT Ui_DrawButton(const NMCUSTOMDRAW *draw)
{
    HWND button = draw->hdr.hwndFrom;
    LRESULT keys;
    WCHAR text[128];
    COLORREF under;
    HBRUSH brush;
    RECT rect;
    UINT prefix;
    BOOL focused;

    if (draw->dwDrawStage != CDDS_PREPAINT)
        return CDRF_DODEFAULT;

    GetClientRect(button, &rect);
    GetWindowTextW(button, text, ARRAYSIZE(text));

    /* The parent knows what is behind the rounded corners. */
    brush = (HBRUSH)SendMessageW(GetParent(button), WM_CTLCOLORBTN, (WPARAM)draw->hdc, (LPARAM)button);
    under = GetBkColor(draw->hdc);
    FillRect(draw->hdc, &rect, brush);

    /* As usual, these only appear once the keyboard is being used, except in
     * prompts, where it must always be clear that the safe choice is the
     * default. */
    keys = SendMessageW(button, WM_QUERYUISTATE, 0, 0);
    prefix = keys & UISF_HIDEACCEL ? DT_HIDEPREFIX : 0;
    focused = GetFocus() == button &&
              (!(keys & UISF_HIDEFOCUS) || GetPropW(GetParent(button), PROP_FOCUS));

    if (GetVariant(button) == UI_CHIP)
        DrawChip(draw->hdc, button, rect, under, draw->uItemState, focused, text, prefix);
    else if (IsSwitch(button))
        DrawSwitch(draw->hdc, button, rect, under, !IsWindowEnabled(button), focused, text, prefix);
    else
        DrawPushButton(draw->hdc, button, rect, under, draw->uItemState, focused, text, prefix);
    return CDRF_SKIPDEFAULT;
}

/* ------------------------------------------------------------------------ */
/* Menus                                                                     */
/* ------------------------------------------------------------------------ */

typedef struct MenuItem
{
    WCHAR text[160];
    UINT  flags;
} MenuItem;

static MenuItem g_menuItems[40]; /* what the open menu's items point to */
static int g_menuCount;
static HBRUSH g_menuBrush;

HMENU Ui_MenuCreate(void)
{
    MENUINFO info = { sizeof(info) };
    HMENU menu = CreatePopupMenu();

    if (!menu)
        return NULL;
    if (g_menuBrush)
        DeleteObject(g_menuBrush);
    g_menuBrush = CreateSolidBrush(Ui.card);
    info.fMask = MIM_BACKGROUND;
    info.hbrBack = g_menuBrush;
    SetMenuInfo(menu, &info);
    g_menuCount = 0;
    return menu;
}

void Ui_MenuAdd(HMENU menu, UINT id, const WCHAR *text, UINT flags)
{
    MENUITEMINFOW info = { sizeof(info) };

    info.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STATE | MIIM_DATA;
    info.fType = MFT_OWNERDRAW | (text ? 0 : MFT_SEPARATOR);
    /* The state is also given to Windows, for screen readers. */
    info.fState = (flags & UI_MENU_DISABLED ? MFS_GRAYED : MFS_ENABLED) |
                  (flags & UI_MENU_CHECKED ? MFS_CHECKED : 0) |
                  (flags & UI_MENU_DEFAULT ? MFS_DEFAULT : 0);
    info.wID = id;

    if (text && g_menuCount < ARRAYSIZE(g_menuItems))
    {
        MenuItem *item = &g_menuItems[g_menuCount++];

        wcsncpy_s(item->text, ARRAYSIZE(item->text), text, _TRUNCATE);
        item->flags = flags;
        info.fMask |= MIIM_STRING;
        info.dwTypeData = item->text;
        info.dwItemData = (ULONG_PTR)item;
    }
    InsertMenuItemW(menu, (UINT)GetMenuItemCount(menu), TRUE, &info);
}

UINT Ui_MenuShow(HMENU menu, HWND owner, int x, int y)
{
    UINT command = (UINT)TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, x, y, 0, owner, NULL);

    DestroyMenu(menu);
    return command;
}

static void MeasureMenuItem(HWND owner, MEASUREITEMSTRUCT *measure)
{
    const MenuItem *item = (const MenuItem *)measure->itemData;
    RECT rect = { 0 };
    HGDIOBJ old;
    HDC dc;

    if (!item)
    {
        measure->itemHeight = (UINT)Ui_Scale(owner, 9);
        measure->itemWidth = 1;
        return;
    }

    dc = GetDC(owner);
    old = SelectObject(dc, UiFont.semibold);
    DrawTextW(dc, item->text, -1, &rect, DT_CALCRECT | DT_SINGLELINE | DT_EXPANDTABS);
    SelectObject(dc, old);
    ReleaseDC(owner, dc);

    measure->itemHeight = (UINT)Ui_Scale(owner, 34);
    measure->itemWidth = (UINT)(rect.right + Ui_Scale(owner, 60));
}

static void DrawMenuItem(HWND owner, const DRAWITEMSTRUCT *draw)
{
    const MenuItem *item = (const MenuItem *)draw->itemData;
    BOOL selected = (draw->itemState & ODS_SELECTED) != 0;
    BOOL disabled = (draw->itemState & (ODS_GRAYED | ODS_DISABLED)) != 0;
    UINT prefix = draw->itemState & ODS_NOACCEL ? DT_HIDEPREFIX : 0;
    RECT rect = draw->rcItem, mark;
    COLORREF color = Ui.text, keyColor = Ui.textSecondary;
    WCHAR text[160], *key;

    SetDCBrushColor(draw->hDC, Ui.card);
    FillRect(draw->hDC, &rect, GetStockObject(DC_BRUSH));

    if (!item)
    {
        rect.top = (rect.top + rect.bottom) / 2;
        rect.bottom = rect.top + 1;
        SetDCBrushColor(draw->hDC, Ui.border);
        FillRect(draw->hDC, &rect, GetStockObject(DC_BRUSH));
        return;
    }

    if ((item->flags & UI_MENU_DANGER) && !Ui.highContrast)
        color = Ui.dark ? Ui_Blend(Ui.error, Ui.text, 70) : Ui.error;
    if (disabled)
        color = keyColor = Ui.textTertiary;

    if (selected)
    {
        InflateRect(&rect, -Ui_Scale(owner, 4), -Ui_Scale(owner, 1));
        /* Disabled items stay visible to people who use the keyboard. */
        Ui_RoundRect(draw->hDC, &rect, Ui_Scale(owner, UI_RADIUS_SMALL),
                     disabled ? CLR_NONE : Ui.active, disabled ? Ui.border : CLR_NONE);
        if (Ui.highContrast && !disabled)
            color = keyColor = Ui.onAccent;
        rect = draw->rcItem;
    }

    wcscpy_s(text, ARRAYSIZE(text), item->text);
    if ((key = wcschr(text, L'\t')) != NULL)
        *key++ = 0;

    /* A column for check marks */
    mark = rect;
    mark.left += Ui_Scale(owner, 8);
    mark.right = mark.left + Ui_Scale(owner, 20);
    if (draw->itemState & ODS_CHECKED)
        Ui_Glyph(draw->hDC, UI_GLYPH_CHECK, mark, Ui.highContrast ? color : Ui.accent);

    rect.left += Ui_Scale(owner, 32);
    rect.right -= Ui_Scale(owner, 14);
    Ui_Text(draw->hDC, text, rect, draw->itemState & ODS_DEFAULT ? UiFont.semibold : UiFont.normal,
            color, DT_SINGLELINE | DT_VCENTER | prefix);
    if (key)
        Ui_Text(draw->hDC, key, rect, UiFont.caption, keyColor,
                DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
}

/* Windows does not handle the underlined letters of items it does not draw. */
static LRESULT FindMenuKey(HMENU menu, WCHAR key)
{
    int i, count = GetMenuItemCount(menu);

    for (i = 0; i < count; i++)
    {
        MENUITEMINFOW info = { sizeof(info) };
        const WCHAR *mark;

        info.fMask = MIIM_DATA | MIIM_STATE;
        if (GetMenuItemInfoW(menu, (UINT)i, TRUE, &info) && info.dwItemData &&
            !(info.fState & MFS_GRAYED) &&
            (mark = wcschr(((const MenuItem *)info.dwItemData)->text, L'&')) != NULL &&
            towupper(mark[1]) == towupper(key))
            return MAKELRESULT(i, MNC_EXECUTE);
    }
    return MAKELRESULT(0, MNC_IGNORE);
}

BOOL Ui_MenuMessage(HWND owner, UINT message, WPARAM wParam, LPARAM lParam, LRESULT *result)
{
    switch (message)
    {
    case WM_MEASUREITEM:
        if (((MEASUREITEMSTRUCT *)lParam)->CtlType != ODT_MENU)
            return FALSE;
        MeasureMenuItem(owner, (MEASUREITEMSTRUCT *)lParam);
        *result = TRUE;
        return TRUE;
    case WM_DRAWITEM:
        if (((const DRAWITEMSTRUCT *)lParam)->CtlType != ODT_MENU)
            return FALSE;
        DrawMenuItem(owner, (const DRAWITEMSTRUCT *)lParam);
        *result = TRUE;
        return TRUE;
    case WM_MENUCHAR:
        *result = FindMenuKey((HMENU)lParam, LOWORD(wParam));
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------------ */
/* Prompts                                                                   */
/* ------------------------------------------------------------------------ */

#define PROMPT_WIDTH  480
#define PROMPT_PAD    24
#define PROMPT_BUTTON 36
#define IDC_HEADING   101
#define IDC_DETAILS   102
#define IDC_INPUT     103

typedef struct Prompt
{
    HWND owner;
    const WCHAR *title;
    WCHAR *heading, *details;
    const WCHAR *yes; /* NULL: only "no", as the OK button */
    const WCHAR *no;
    BOOL danger;
    int  footer;      /* where the line above the buttons is; -1 for none */
    WCHAR *input;     /* Ui_Ask: the value, in and out */
    size_t inputLength;
    RECT inputFrame;
    /* Ui_About */
    int icon;         /* resource ID; 0 for an ordinary prompt */
    HICON iconHandle;
    RECT iconRect;
    const WCHAR *link, *url;
    HFONT linkFont;
} Prompt;

#define IDC_LINK      104

static int MeasureHeight(HWND window, const WCHAR *text, HFONT font, int width)
{
    RECT rect = { 0, 0, width, 0 };
    HDC dc = GetDC(window);
    HGDIOBJ old = SelectObject(dc, font);

    DrawTextW(dc, text, -1, &rect, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    ReleaseDC(window, dc);
    return rect.bottom;
}

static HWND AddControl(HWND dialog, const WCHAR *className, const WCHAR *text, DWORD style,
                       int id, HFONT font, int x, int y, int width, int height)
{
    HWND control = CreateWindowExW(0, className, text, WS_CHILD | WS_VISIBLE | style,
                                   x, y, width, height, dialog, (HMENU)(INT_PTR)id,
                                   GetModuleHandleW(NULL), NULL);

    SendMessageW(control, WM_SETFONT, (WPARAM)font, FALSE);
    return control;
}

/* Sizes the dialog for a client area of width x height, centred over its
 * owner but kept on the screen. */
static void PlacePrompt(HWND dialog, const Prompt *prompt, int width, int height)
{
    MONITORINFO monitor = { sizeof(monitor) };
    RECT frame = { 0 }, around;
    int x, y;

    GetMonitorInfoW(MonitorFromWindow(prompt->owner ? prompt->owner : dialog,
                                      MONITOR_DEFAULTTONEAREST), &monitor);
    frame.right = width;
    frame.bottom = height;
    AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongW(dialog, GWL_STYLE), FALSE,
                             (DWORD)GetWindowLongW(dialog, GWL_EXSTYLE), GetDpiForWindow(dialog));
    OffsetRect(&frame, -frame.left, -frame.top);

    around = monitor.rcWork;
    if (prompt->owner && IsWindowVisible(prompt->owner) && !IsIconic(prompt->owner))
        GetWindowRect(prompt->owner, &around);
    x = (around.left + around.right - frame.right) / 2;
    y = (around.top + around.bottom - frame.bottom) / 2;
    x = max(monitor.rcWork.left, min(x, monitor.rcWork.right - frame.right));
    y = max(monitor.rcWork.top, min(y, monitor.rcWork.bottom - frame.bottom));
    SetWindowPos(dialog, NULL, x, y, frame.right, frame.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
}

/* The icon on the left, the text beside it, and OK at the top right. */
static void InitAbout(HWND dialog, Prompt *prompt)
{
    int pad = Ui_Scale(dialog, PROMPT_PAD), width = Ui_Scale(dialog, 500);
    int icon = Ui_Scale(dialog, 48), gap = Ui_Scale(dialog, 16);
    int button = Ui_Scale(dialog, PROMPT_BUTTON), okWidth, x, y = pad, size, inner;
    RECT measure = { 0 };
    LOGFONTW font;
    HWND ok;
    HDC dc;

    SetWindowTextW(dialog, prompt->title);
    Ui_ThemeTitleBar(dialog, Ui.card);
    prompt->footer = -1;

    ok = AddControl(dialog, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK,
                    UiFont.semibold, 0, 0, 0, 0);
    Ui_SetVariant(ok, UI_PRIMARY);
    okWidth = max(Ui_ButtonWidth(ok), Ui_Scale(dialog, 84));
    MoveWindow(ok, width - pad - okWidth, pad, okWidth, button, FALSE);

    if (SUCCEEDED(LoadIconWithScaleDown(GetModuleHandleW(NULL), MAKEINTRESOURCEW(prompt->icon),
                                        icon, icon, &prompt->iconHandle)))
        SetRect(&prompt->iconRect, pad, pad, pad + icon, pad + icon);

    x = pad + icon + gap;
    inner = width - x - gap - okWidth - pad;

    /* Drawn by the dialog (WM_DRAWITEM), for the brand's colors; the text
     * stays on the control for screen readers. */
    size = MeasureHeight(dialog, prompt->heading, UiFont.heading, inner);
    AddControl(dialog, L"STATIC", prompt->heading, SS_OWNERDRAW, IDC_HEADING,
               UiFont.heading, x, y, inner, size);
    y += size + Ui_Scale(dialog, 6);

    if (prompt->details[0])
    {
        size = MeasureHeight(dialog, prompt->details, UiFont.normal, inner);
        AddControl(dialog, L"STATIC", prompt->details, SS_NOPREFIX | SS_EDITCONTROL, IDC_DETAILS,
                   UiFont.normal, x, y, inner, size);
        y += size + Ui_Scale(dialog, 6);
    }

    if (prompt->link)
    {
        GetObjectW(UiFont.normal, sizeof(font), &font);
        font.lfUnderline = TRUE;
        prompt->linkFont = CreateFontIndirectW(&font);

        dc = GetDC(dialog);
        SelectObject(dc, prompt->linkFont ? prompt->linkFont : UiFont.normal);
        DrawTextW(dc, prompt->link, -1, &measure, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        ReleaseDC(dialog, dc);

        /* Only as wide as its text, so that the hand shows only over it. */
        AddControl(dialog, L"STATIC", prompt->link, SS_NOPREFIX | SS_NOTIFY, IDC_LINK,
                   prompt->linkFont ? prompt->linkFont : UiFont.normal, x, y,
                   min(measure.right, inner), measure.bottom);
        y += measure.bottom;
    }

    y = max(y, max(pad + icon, pad + button)) + pad;
    PlacePrompt(dialog, prompt, width, y);

    SetPropW(dialog, PROP_FOCUS, (HANDLE)1);
    SendMessageW(dialog, DM_SETDEFID, IDOK, 0);
    SetFocus(ok);
}

static void InitPrompt(HWND dialog, Prompt *prompt)
{
    MONITORINFO monitor = { sizeof(monitor) };
    int pad = Ui_Scale(dialog, PROMPT_PAD), width = Ui_Scale(dialog, PROMPT_WIDTH);
    int inner = width - 2 * pad, height = Ui_Scale(dialog, PROMPT_BUTTON);
    int y = pad, size, limit, x;
    HWND no, yes = NULL;

    SetWindowTextW(dialog, prompt->title);
    Ui_ThemeTitleBar(dialog, Ui.card);

    GetMonitorInfoW(MonitorFromWindow(prompt->owner ? prompt->owner : dialog,
                                      MONITOR_DEFAULTTONEAREST), &monitor);

    size = MeasureHeight(dialog, prompt->heading, UiFont.heading, inner);
    AddControl(dialog, L"STATIC", prompt->heading, SS_NOPREFIX | SS_EDITCONTROL, IDC_HEADING,
               UiFont.heading, pad, y, inner, size);
    y += size + Ui_Scale(dialog, 12);

    if (prompt->details[0])
    {
        size = MeasureHeight(dialog, prompt->details, UiFont.normal, inner);
        limit = (monitor.rcWork.bottom - monitor.rcWork.top) / 2;

        if (size <= limit)
        {
            AddControl(dialog, L"STATIC", prompt->details, SS_NOPREFIX | SS_EDITCONTROL,
                       IDC_DETAILS, UiFont.normal, pad, y, inner, size);
        }
        else
        {
            size = limit;
            Ui_ThemeScrollBars(AddControl(dialog, L"EDIT", prompt->details,
                                          ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP,
                                          IDC_DETAILS, UiFont.normal, pad, y, inner, size));
        }
        y += size + Ui_Scale(dialog, 12);
    }

    if (prompt->input)
    {
        HWND edit;
        TEXTMETRICW metrics;
        HDC dc = GetDC(dialog);
        HGDIOBJ old = SelectObject(dc, UiFont.normal);
        int box = Ui_Scale(dialog, 38);

        GetTextMetricsW(dc, &metrics);
        SelectObject(dc, old);
        ReleaseDC(dialog, dc);

        SetRect(&prompt->inputFrame, pad, y, pad + inner, y + box);
        edit = AddControl(dialog, L"EDIT", prompt->input, ES_AUTOHSCROLL | WS_TABSTOP, IDC_INPUT,
                          UiFont.normal, pad + Ui_Scale(dialog, 12), y + (box - metrics.tmHeight) / 2,
                          inner - Ui_Scale(dialog, 24), metrics.tmHeight);
        SendMessageW(edit, EM_SETLIMITTEXT, (WPARAM)(prompt->inputLength - 1), 0);
        y += box + Ui_Scale(dialog, 12);
    }

    y += Ui_Scale(dialog, 8);
    prompt->footer = y;
    y += Ui_Scale(dialog, 16);

    /* Created in reading order. Placed from the right: "no", then "yes". */
    if (prompt->yes)
        yes = AddControl(dialog, L"BUTTON", prompt->yes, BS_PUSHBUTTON | WS_TABSTOP, IDYES,
                         UiFont.semibold, 0, 0, 0, 0);
    no = AddControl(dialog, L"BUTTON", prompt->no, BS_DEFPUSHBUTTON | WS_TABSTOP,
                    prompt->yes ? IDNO : IDOK, UiFont.semibold, 0, 0, 0, 0);

    if (yes)
        Ui_SetVariant(yes, prompt->danger ? UI_DANGER : UI_PRIMARY);
    else
        Ui_SetVariant(no, UI_PRIMARY);

    size = max(Ui_ButtonWidth(no), Ui_Scale(dialog, 84));
    x = width - pad - size;
    MoveWindow(no, x, y, size, height, FALSE);
    if (yes)
    {
        size = max(Ui_ButtonWidth(yes), Ui_Scale(dialog, 84));
        MoveWindow(yes, x - Ui_Scale(dialog, 8) - size, y, size, height, FALSE);
    }
    y += height + Ui_Scale(dialog, 16);
    PlacePrompt(dialog, prompt, width, y);

    /* Windows hides this after WM_INITDIALOG, so WM_CHANGEUISTATE is no use. */
    SetPropW(dialog, PROP_FOCUS, (HANDLE)1);
    if (prompt->input && yes)
    {
        /* Typing a name and pressing Enter changes nothing yet: it is safe. */
        HWND edit = GetDlgItem(dialog, IDC_INPUT);
        const WCHAR *dot = wcsrchr(prompt->input, L'.');

        SendMessageW(dialog, DM_SETDEFID, IDYES, 0);
        SetFocus(edit);
        /* Select the name, but not the extension, as File Explorer does. */
        SendMessageW(edit, EM_SETSEL, 0, dot && dot != prompt->input ? dot - prompt->input : -1);
        return;
    }
    SendMessageW(dialog, DM_SETDEFID, (WPARAM)GetDlgCtrlID(no), 0);
    SetFocus(no);
}

static INT_PTR CALLBACK PromptProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    Prompt *prompt = (Prompt *)GetWindowLongPtrW(dialog, DWLP_USER);

    switch (message)
    {
    case WM_INITDIALOG:
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetDialogDpiChangeBehavior(dialog, DDC_DISABLE_ALL, DDC_DISABLE_ALL);
        if (((Prompt *)lParam)->icon)
            InitAbout(dialog, (Prompt *)lParam);
        else
            InitPrompt(dialog, (Prompt *)lParam);
        return FALSE; /* the focus has been set */

    case WM_SETCURSOR:
        if (GetDlgCtrlID((HWND)wParam) == IDC_LINK)
        {
            SetCursor(LoadCursorW(NULL, IDC_HAND));
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, TRUE);
            return TRUE;
        }
        break;

    case WM_CTLCOLORDLG:
    case WM_CTLCOLORBTN:
        return Ui_ControlColor((HDC)wParam, Ui.text, Ui.card);

    case WM_CTLCOLOREDIT:
        return Ui_ControlColor((HDC)wParam, Ui.text,
                               GetDlgCtrlID((HWND)lParam) == IDC_INPUT ? Ui.input : Ui.card);

    case WM_CTLCOLORSTATIC:
        {
            int id = GetDlgCtrlID((HWND)lParam);

            return Ui_ControlColor((HDC)wParam,
                                   id == IDC_HEADING ? Ui.text :
                                   id == IDC_LINK && !Ui.highContrast ? Ui.accent : Ui.textSecondary,
                                   Ui.card);
        }

    case WM_DRAWITEM:
        {
            const DRAWITEMSTRUCT *item = (const DRAWITEMSTRUCT *)lParam;

            if (item->CtlType == ODT_STATIC && item->CtlID == IDC_HEADING && prompt)
            {
                SetDCBrushColor(item->hDC, Ui.card);
                FillRect(item->hDC, &item->rcItem, GetStockObject(DC_BRUSH));
                Ui_BrandText(item->hDC, prompt->heading, item->rcItem, UiFont.heading, Ui.text,
                             DT_SINGLELINE | DT_TOP | DT_NOPREFIX | DT_END_ELLIPSIS);
                SetWindowLongPtrW(dialog, DWLP_MSGRESULT, TRUE);
                return TRUE;
            }
        }
        break;

    case WM_PAINT:
        {
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(dialog, &paint);
            RECT rect;

            GetClientRect(dialog, &rect);
            rect.top = prompt ? prompt->footer : 0;
            rect.bottom = rect.top + 1;
            SetDCBrushColor(dc, Ui.border);
            if (rect.top >= 0)
                FillRect(dc, &rect, GetStockObject(DC_BRUSH));
            if (prompt && prompt->iconHandle)
                DrawIconEx(dc, prompt->iconRect.left, prompt->iconRect.top, prompt->iconHandle,
                           prompt->iconRect.right - prompt->iconRect.left,
                           prompt->iconRect.bottom - prompt->iconRect.top, 0, NULL, DI_NORMAL);
            if (prompt && prompt->input)
                Ui_RoundRect(dc, &prompt->inputFrame, Ui_Scale(dialog, UI_RADIUS_MEDIUM), Ui.input,
                             GetFocus() == GetDlgItem(dialog, IDC_INPUT) ? Ui.accent : Ui.border);
            EndPaint(dialog, &paint);
        }
        return TRUE;

    case WM_NOTIFY:
        if (((const NMHDR *)lParam)->code == NM_CUSTOMDRAW)
        {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT,
                              Ui_DrawButton((const NMCUSTOMDRAW *)lParam));
            return TRUE;
        }
        break;

    case WM_DESTROY:
        RemovePropW(dialog, PROP_FOCUS);
        if (prompt && prompt->iconHandle)
            DestroyIcon(prompt->iconHandle);
        if (prompt && prompt->linkFont)
            DeleteObject(prompt->linkFont);
        break;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case IDYES:
            if (!prompt->yes)
                break;
            if (prompt->input)
                GetDlgItemTextW(dialog, IDC_INPUT, prompt->input, (int)prompt->inputLength);
            EndDialog(dialog, IDYES);
            return TRUE;
        case IDC_LINK:
            if (HIWORD(wParam) == STN_CLICKED && prompt->url)
                ShellExecuteW(dialog, L"open", prompt->url, NULL, NULL, SW_SHOWNORMAL);
            return TRUE;
        case IDC_INPUT:
            if (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS)
                InvalidateRect(dialog, &prompt->inputFrame, FALSE);
            return TRUE;
        case IDNO:
        case IDOK:
        case IDCANCEL:
            EndDialog(dialog, IDNO);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* Copies text with Windows line endings, which edit controls need. */
static WCHAR *CopyText(const WCHAR *text, size_t length)
{
    WCHAR *copy = malloc((length * 2 + 1) * sizeof(WCHAR)), *out = copy;
    size_t i;

    if (!copy)
        return NULL;
    for (i = 0; i < length; i++)
    {
        if (text[i] == L'\n' && (i == 0 || text[i - 1] != L'\r'))
            *out++ = L'\r';
        *out++ = text[i];
    }
    while (out > copy && iswspace(out[-1]))
        out--;
    *out = 0;
    return copy;
}

static INT_PTR RunPrompt(Prompt *prompt, const WCHAR *text)
{
    /* A template with no menu, class, title or controls */
    struct
    {
        DLGTEMPLATE dialog;
        WORD menu, className, title;
    } template = { 0 };
    const WCHAR *end = wcsstr(text, L"\n\n");
    size_t length = end ? (size_t)(end - text) : wcslen(text);
    INT_PTR result = -1;

    template.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | DS_MODALFRAME;
    if (!prompt->owner)
        template.dialog.dwExtendedStyle = WS_EX_APPWINDOW;

    prompt->heading = CopyText(text, length);
    prompt->details = end ? CopyText(end + 2, wcslen(end + 2)) : CopyText(L"", 0);

    if (prompt->heading && prompt->details)
    {
        if (prompt->danger)
            MessageBeep(MB_ICONWARNING);
        result = DialogBoxIndirectParamW(GetModuleHandleW(NULL), &template.dialog, prompt->owner,
                                         PromptProc, (LPARAM)prompt);
    }
    free(prompt->heading);
    free(prompt->details);
    return result;
}

void Ui_Show(HWND owner, const WCHAR *title, const WCHAR *text)
{
    Prompt prompt = { 0 };

    prompt.owner = owner;
    prompt.title = title;
    prompt.no = L"OK";
    if (RunPrompt(&prompt, text) == -1)
        MessageBoxW(owner, text, title, MB_OK);
}

BOOL Ui_Confirm(HWND owner, const WCHAR *title, const WCHAR *text,
                const WCHAR *yes, const WCHAR *no, BOOL danger)
{
    Prompt prompt = { 0 };

    prompt.owner = owner;
    prompt.title = title;
    prompt.yes = yes;
    prompt.no = no;
    prompt.danger = danger;

    /* If it cannot be shown, nothing was agreed to. */
    return RunPrompt(&prompt, text) == IDYES;
}

void Ui_About(HWND owner, const WCHAR *title, int icon, const WCHAR *text,
              const WCHAR *link, const WCHAR *url)
{
    Prompt prompt = { 0 };

    prompt.owner = owner;
    prompt.title = title;
    prompt.no = L"OK";
    prompt.icon = icon;
    prompt.link = link;
    prompt.url = url;
    if (RunPrompt(&prompt, text) == -1)
        MessageBoxW(owner, text, title, MB_OK);
}

BOOL Ui_Ask(HWND owner, const WCHAR *title, const WCHAR *text, const WCHAR *yes,
            WCHAR *value, size_t length)
{
    Prompt prompt = { 0 };
    WCHAR *copy;
    BOOL ok;

    if (length < 2 || (copy = malloc(length * sizeof(WCHAR))) == NULL)
        return FALSE;
    wcscpy_s(copy, length, value);

    prompt.owner = owner;
    prompt.title = title;
    prompt.yes = yes;
    prompt.no = L"Cancel";
    prompt.input = copy;
    prompt.inputLength = length;

    ok = RunPrompt(&prompt, text) == IDYES && copy[0];
    if (ok)
        wcscpy_s(value, length, copy);
    free(copy);
    return ok;
}
