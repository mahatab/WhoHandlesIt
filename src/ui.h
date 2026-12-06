/*
 * The look of the app, which matches Synode (src/styles/globals.css and
 * src/components/common): colors, fonts, buttons, switches and prompts.
 *
 * Standard Windows controls are used underneath, so that the keyboard and
 * screen readers work as usual. Only their appearance is replaced.
 */
#ifndef UI_H
#define UI_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>

#define UI_RADIUS_SMALL  6
#define UI_RADIUS_MEDIUM 10

/* Named after Synode's CSS variables. */
typedef struct UiPalette
{
    COLORREF background, secondary, hover, active, card, input;
    COLORREF text, textSecondary, textTertiary;
    COLORREF border, borderStrong;
    COLORREF accent, accentHover, accentLight, onAccent, error;
    COLORREF green, blue, sky;
    BOOL     dark;
    BOOL     highContrast; /* every color comes from Windows instead */
} UiPalette;

typedef struct UiFonts
{
    HFONT normal, semibold, caption, heading, mono;
    HFONT title;       /* 20px, for the popup */
    HFONT captionBold; /* 12px semibold, for labels */
    HFONT icon;        /* Segoe Fluent Icons or Segoe MDL2 Assets, 14px */
    BOOL  hasIcons;    /* FALSE if neither icon font is installed */
} UiFonts;

typedef enum UiVariant
{
    UI_SECONDARY, /* the default */
    UI_PRIMARY,
    UI_DANGER,
    UI_SHIELD,    /* secondary, with the administrator shield */
    UI_CHIP,      /* a pill that can be checked. "Label\t12" shows a count */
    UI_LINK,      /* accent text only */
    UI_GHOST,     /* text only, until the mouse is over it */
    UI_MENU       /* secondary, with a chevron, for a button that opens a menu */
} UiVariant;

/* Glyphs in UiFont.icon */
#define UI_GLYPH_COPY     L"\xE8C8"
#define UI_GLYPH_FOLDER   L"\xED25"
#define UI_GLYPH_CLOSE    L"\xE711"
#define UI_GLYPH_INFO     L"\xE946"
#define UI_GLYPH_CHECK    L"\xE73E"
#define UI_GLYPH_CHEVRON  L"\xE70D"
#define UI_GLYPH_RIGHT    L"\xE76C"
#define UI_GLYPH_SEARCH   L"\xE721"
#define UI_GLYPH_LOCK     L"\xE72E"
#define UI_GLYPH_UPLOAD   L"\xE898"

extern UiPalette Ui;
extern UiFonts   UiFont;

BOOL Ui_Start(void);
void Ui_Stop(void);
void Ui_LoadPalette(void);   /* call again when the Windows theme changes */
void Ui_LoadFonts(UINT dpi); /* call again when the DPI changes */

int      Ui_Scale(HWND window, int pixels);
COLORREF Ui_Blend(COLORREF color, COLORREF under, int percent);

void Ui_ThemeTitleBar(HWND window, COLORREF color);
void Ui_ThemeScrollBars(HWND control);

/* Pass CLR_NONE to leave out the fill or the border. */
void Ui_RoundRect(HDC dc, const RECT *rect, int radius, COLORREF fill, COLORREF border);
void Ui_Line(HDC dc, int x1, int y1, int x2, int y2, int width, COLORREF color);
void Ui_Circle(HDC dc, int x, int y, int size, int width, COLORREF color);
void Ui_Text(HDC dc, const WCHAR *text, RECT rect, HFONT font, COLORREF color, UINT format);
/* Like Ui_Text for one left-aligned line, with the "It" of WhoHandlesIt in the
 * accent color, as the brand is shown everywhere else. */
void Ui_BrandText(HDC dc, const WCHAR *text, RECT rect, HFONT font, COLORREF color, UINT format);

/* For the WM_CTLCOLOR messages. */
INT_PTR Ui_ControlColor(HDC dc, COLORREF text, COLORREF background);

/* Buttons and switches. Their parent must pass on NM_CUSTOMDRAW, and answer
 * WM_CTLCOLORBTN with Ui_ControlColor. */
void    Ui_SetVariant(HWND button, UiVariant variant);
void    Ui_SetChecked(HWND button, BOOL checked); /* for UI_CHIP push buttons */
int     Ui_ButtonWidth(HWND button);
LRESULT Ui_DrawButton(const NMCUSTOMDRAW *draw);

/* TRUE when Windows is set to show animations. */
BOOL Ui_Animations(void);

/* Draws a glyph from UiFont.icon, centered in rect. */
void Ui_Glyph(HDC dc, const WCHAR *glyph, RECT rect, COLORREF color);

/* Menus, drawn to match. Only one menu can be open at a time. The window
 * that shows one must pass WM_MEASUREITEM, WM_DRAWITEM and WM_MENUCHAR for
 * menus to Ui_MenuMessage. A tab in the text separates a shortcut. */
#define UI_MENU_DISABLED 0x1
#define UI_MENU_DANGER   0x2
#define UI_MENU_CHECKED  0x4
#define UI_MENU_DEFAULT  0x8

HMENU Ui_MenuCreate(void);
void  Ui_MenuAdd(HMENU menu, UINT id, const WCHAR *text, UINT flags); /* NULL text: a line */
/* Returns the chosen command, or 0. x and y are in screen coordinates. */
UINT  Ui_MenuShow(HMENU menu, HWND owner, int x, int y);
/* TRUE if it was a menu message; *result is what to return. */
BOOL  Ui_MenuMessage(HWND owner, UINT message, WPARAM wParam, LPARAM lParam, LRESULT *result);

/* Prompts. The first paragraph is the heading, and the rest is the details. */
void Ui_Show(HWND owner, const WCHAR *title, const WCHAR *text);

/* The safe choice, "no", is always the default, and is what Esc does. */
BOOL Ui_Confirm(HWND owner, const WCHAR *title, const WCHAR *text,
                const WCHAR *yes, const WCHAR *no, BOOL danger);

/* An About box: the icon resource, the text as for Ui_Show, and a link that
 * opens url. */
void Ui_About(HWND owner, const WCHAR *title, int icon, const WCHAR *text,
              const WCHAR *link, const WCHAR *url);

/* Asks for a line of text, which starts as value. FALSE if cancelled. */
BOOL Ui_Ask(HWND owner, const WCHAR *title, const WCHAR *text, const WCHAR *yes,
            WCHAR *value, size_t length);

#endif
