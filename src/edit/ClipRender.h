#pragma once
// Writes an edited clip to a new MP4 file. The original file is never modified.
//  * Video: only the kept parts, decoded on the GPU, scaled for the chosen quality and re-encoded
//    with the hardware H.264 encoder (the software encoder when no hardware encoder works).
//  * Audio: the tracks mixed with the editor's volumes into the playable track. Tracks that are
//    not muted are also kept as separate tracks (with their volume applied), so the new clip can
//    be edited again. A muted track is left out of the new file entirely.
//  * Encoded data is staged in a temporary file, then muxed into "<name>.liteclip-partial",
//    validated and renamed to the final name. Cancel or failure leaves nothing behind.

#include "core/Util.h"
#include "edit/ClipInfo.h"
#include "edit/EditModel.h"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace lc::edit {

enum class ExportQuality { Original, P1080, P720, Small };

struct RenderRequest {
    ClipInfo info;
    std::vector<TimeRange> kept;
    std::vector<TrackMix> mix;      // one per info.tracks
    ExportQuality quality = ExportQuality::Original;
    std::wstring outputPath;        // full path of the new file
    bool replaceExisting = false;   // the user confirmed overwriting outputPath (never the source)
};

struct RenderResult {
    bool ok = false;
    bool cancelled = false;
    std::wstring path;
    std::wstring message;
    double seconds = 0;
    uint64_t bytes = 0;
    uint32_t width = 0, height = 0;
    uint32_t videoKbps = 0;
    size_t audioTracks = 0;
    std::wstring encoder;
};

// Output picture size and video bitrate for a quality setting (exposed for tests and the UI).
struct RenderPlan {
    uint32_t width = 0, height = 0, fps = 60, videoKbps = 0, mixKbps = 192;
    bool sourceTracks = true;  // keep per-source tracks
};
RenderPlan PlanRender(const ClipInfo& info, int64_t outputDuration, ExportQuality quality);

// progress: 0..1, called from the calling thread.
RenderResult RenderClip(const RenderRequest& req, const std::atomic<bool>* cancel,
                        const std::function<void(double)>& progress);

// "<folder>\<name>_edited.mp4", or "<name>_edited (2).mp4" ... if taken.
std::wstring SuggestEditedPath(const std::wstring& sourcePath);

}  // namespace lc::edit
