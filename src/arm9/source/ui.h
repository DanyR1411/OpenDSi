// OpenDSi home screen (ui.c).
#pragma once
#include <stdbool.h>

enum { UI_NDS = 0, UI_GBA = 1, UI_SD = 2, UI_SETTINGS = 3, UI_TOOLS = 4 };
// Shows the home screen (intro: the boot animation and jingle first). Returns the choice.
// The caller restores its own video mode afterwards.
int ui_home(bool intro);
