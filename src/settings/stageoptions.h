// Translates SettingsModel values into the option structs of the stages.
#pragma once

#include "stages/chromastage.h"
#include "stages/dropoutcorrector.h"

class SettingsModel;

namespace stageoptions {
VideoParams previewParams(const SettingsModel &settings, const VideoParams &vp);
// Limits active_area_shift to what this capture (and the "pad" setting) allows;
// the full range when `vp` is not valid (no capture).
void updateShiftRange(SettingsModel &settings, const VideoParams &vp);
// forPreview: apply the "Preview quality" knobs (never used for export).
ChromaOptions chroma(const SettingsModel &s, const VideoParams &vp, bool forPreview);
DropoutCorrectorOptions dropout(const SettingsModel &s);
QString correctorName(const SettingsModel &s); // "none" when detection is off
} // namespace stageoptions
