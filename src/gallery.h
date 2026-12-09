// The window: studio, clips and settings. It runs as a separate process, so closing it leaves nothing behind while you play.
#pragma once
#include "common.h"

constexpr wchar_t kGalleryClass[] = L"KillcamVentana";
constexpr wchar_t kRecorderClass[] = L"Killcam";

// Commands for the recorder (WM_COMMAND), shared by its menu and the window.
enum Cmd { C_OPEN = 100, C_CLIP, C_FOLDER, C_QUIT, C_PAUSE, C_ADD, C_REMOVE };
// Messages to the recorder.
constexpr UINT RM_RELOAD = WM_APP + 10;   // settings changed; answers 1 if the hotkey works, 2 if another program has it
constexpr UINT RM_KEYOFF = WM_APP + 11;   // let go of the hotkey while a new one is being chosen
constexpr UINT RM_TEST = WM_APP + 12;     // record a few seconds of the screen
constexpr UINT RM_LOOK = WM_APP + 13;     // look for something to record now, not in a second
// Messages to the window.
constexpr UINT GM_GAME = WM_APP + 20;     // a game started
constexpr UINT GM_SAVED = WM_APP + 21;    // there is a new clip
constexpr ULONG_PTR kNoticeData = 0x4B43;  // WM_COPYDATA from the recorder: "title\ntext" to show as a message

int runGallery(HINSTANCE inst, bool intro);
std::wstring keyName(UINT key, UINT mods);
bool startsWithWindows();
void startWithWindows(bool on);
