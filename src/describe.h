/*
 * Plain-language descriptions of results, for people rather than tools.
 * No UI dependencies, so that they can be tested.
 */
#ifndef DESCRIBE_H
#define DESCRIBE_H

#include "engine.h"

/* How an app is using a file or folder, from the most to the least binding. */
typedef enum DescribeUse
{
    USE_NONE,
    USE_ATTRIBUTES, /* open, without reading or writing it */
    USE_FOLDER,     /* inside a folder that was searched */
    USE_READ,
    USE_MAPPED,     /* mapped into memory */
    USE_EDIT,       /* open for writing or deleting */
    USE_PROGRAM     /* loaded as a program or DLL */
} DescribeUse;

/* "Read and write", "Full control", ... Empty for DLLs and mapped files. */
void Describe_Access(const FindResult *r, WCHAR *text, size_t length);

/* folder: the search was for a folder, and r is something inside it. */
DescribeUse Describe_Use(const FindResult *r, BOOL folder);

/* "Has it open for editing.", for an app that uses a file or folder in this way. */
const WCHAR *Describe_UseText(DescribeUse use, BOOL folder);

/* "Today 08:51", "Yesterday 17:02" or "2 Dec 2026 09:14", in local time. */
void Describe_Time(ULONGLONG fileTime, WCHAR *text, size_t length);

/* "Notion" from "Notion.exe" */
void Describe_ShortName(const WCHAR *processName, WCHAR *text, size_t length);

#endif
