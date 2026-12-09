// The folder of clips is the database: one subfolder per game, one file per clip. Nothing else is stored.
#pragma once
#include "common.h"

struct ClipFile {
    std::wstring path, game, title;
    SYSTEMTIME when{};       // local time it was recorded
    uint64_t stamp = 0;      // the same, as a number to sort by
    uint64_t bytes = 0;
    uint64_t written = 0;    // changes when the file does
};

std::vector<ClipFile> scanClips(const std::wstring& root);  // newest first
// "Juego 2026-12-08 22.05.11 (recorte).mp4" -> "Clip de las 22:05 (recorte)"; anything else is shown as it is.
std::wstring clipTitle(const std::wstring& game, const std::wstring& stem, SYSTEMTIME* when);
std::wstring dayName(const SYSTEMTIME& t);        // Hoy, Ayer, "Martes 8 de diciembre"
std::wstring sizeText(uint64_t bytes);
std::wstring lengthText(double seconds);          // 0:30
std::wstring decimal(double v, int digits);       // with a comma

std::wstring freePath(const std::wstring& wanted);          // adds (2), (3)... if the name is taken
std::wstring safeFileName(std::wstring s);
bool moveToBin(const std::wstring& path);
// Gone from the disk, not to the bin. If something still holds the file, it waits a moment; failing that, the bin.
bool deleteForGood(const std::wstring& path);
bool copyFileToClipboard(HWND owner, const std::wstring& path);
bool copyFilesToClipboard(HWND owner, const std::vector<std::wstring>& paths);  // pasted in Discord or Explorer as files
void copyFileTime(const std::wstring& from, const std::wstring& to);
void showInFolder(const std::wstring& path);
void dragOut(HWND owner, const std::wstring& path);
