#pragma once
#include <windows.h>
#include <string>

namespace tv {

struct DropTargetResult {
    std::string kind = "downloads"; // "folder" | "desktop" | "app" | "downloads"
    std::string label = "Downloads";
    std::string path;               // non-empty only when kind == "folder"
};

// Probes the interactive desktop window under normalized (normX, normY) in [0, 1] on displayBounds.
// Falls back to kind="downloads" on probe failure.
DropTargetResult probeDropTarget(double normX, double normY, const RECT& displayBounds);

// Focuses the target window at normalized (normX, normY) on displayBounds and dispatches Ctrl+V.
bool pasteAtDropPoint(double normX, double normY, const RECT& displayBounds);

} // namespace tv
