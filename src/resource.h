#ifndef RESOURCE_H
#define RESOURCE_H

#define IDI_APP             1 /* the lowest, so that Windows uses it for the file */
#define IDD_FIND            100
#define IDR_PAYLOAD         200 /* setup only: the app it installs */
#define IDR_LICENSE         201 /* LICENSE.txt, with System Informer's notice */

#define IDC_TEXT            1002
#define IDC_ELEVATE         1004
#define IDC_RESULTS         1005
#define IDC_STATUS          1007
#define IDC_STOP            1008
#define IDC_MENU            1009 /* Options */
#define IDC_DETAILS         1010

/* Results */
#define ID_CLOSE_HANDLE     2001
#define ID_OPEN_LOCATION    2002
#define ID_PROPERTIES       2003 /* Windows' own properties of a file */
#define ID_COPY             2004
#define ID_EXIT_APP         2005
#define ID_FORCE_EXIT       2006
#define ID_RESTART_APP      2007
#define ID_TOGGLE_GROUP     2008
#define ID_DETAILS          2009
#define ID_HIDE_DETAILS     2010

/* Options */
#define ID_OPT_CASE         2101
#define ID_OPT_EXACT        2102
#define ID_OPT_GROUP        2103
#define ID_OPT_DETAILS      2104
#define ID_OPT_TRAY         2105
#define ID_OPT_ELEVATE      2106
#define ID_OPT_MENU         2107
#define ID_OPT_ACTIVITY     2108
#define ID_OPT_KEYS         2109
#define ID_OPT_ABOUT        2110

/* Notification area */
#define ID_TRAY_OPEN        2201
#define ID_TRAY_CHECK       2202
#define ID_TRAY_QUIT        2203

#define ID_COLUMN_FIRST     2300 /* + column */
#define IDC_CHIP_FIRST      3000 /* + chip */
#define IDC_CHIP_MORE       3099
#define ID_MORE_TYPE_FIRST  3100 /* + type */

#endif
