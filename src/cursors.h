// Chrono's own mouse pointers (tools/gen-cursors.py draws them), in place of Windows'.
#pragma once

#include "common.h"

// In the order of tools/gen-cursors.py.
enum class Pointer { Normal, Press, Hand, Grab, Text, Wait, Tall, Wide, Corner1, Corner2, Move };

// The pointer at the size Windows uses on that window's screen; Windows' own if it cannot be made.
HCURSOR pointerFor(Pointer pointer, HWND hwnd);
// For a window's edges (WM_SETCURSOR's hit test): the pointer that stretches it, or null.
HCURSOR pointerForEdge(int hit, HWND hwnd);
// Chrono.exe --cursors <png>: every pointer as Windows draws it, with its hot spot in red, and the
// wait's turn.
int checkPointers(const std::wstring& png);
