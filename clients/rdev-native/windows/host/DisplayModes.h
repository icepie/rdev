#pragma once
#include "media/Desktop.h"
#include "Json.h"

namespace tv::modes {
void writeRow(MutJsonVal out, const Display& display);
bool writeChoices(MutJsonVal outArr, const Display& display, std::string* err = nullptr);
bool change(const Display& display, int width, int height, std::string* err = nullptr);
bool restore(const Display& display);
}
