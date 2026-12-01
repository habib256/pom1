// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// MasterAudioMenu_ImGui — the two menu rows of the master stage (AudioMix.h):
// Mute Sound and Volume. A portable widget: it knows the audio service and
// ImGui, nothing of the main window. Returns true when the settings should be
// saved — on a mute toggle, and when the volume slider is RELEASED (a drag
// reports a change every frame; saving on each rewrote the file sixty times a
// second).

#ifndef POM1_MASTER_AUDIO_MENU_IMGUI_H
#define POM1_MASTER_AUDIO_MENU_IMGUI_H

#include "AudioService.h"
#include "imgui.h"

namespace pom1 {

inline bool drawMasterAudioMenu(IAudioService& audio)
{
    bool save = false;
    bool muted = audio.masterMuted();
    if (ImGui::MenuItem("Mute Sound", nullptr, &muted)) {
        audio.setMasterMuted(muted);
        save = true;
    }
    float volume = audio.masterVolume() * 100.0f;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
    if (ImGui::SliderFloat("Volume", &volume, 0.0f, 200.0f, "%.0f %%"))
        audio.setMasterVolume(volume / 100.0f);
    return ImGui::IsItemDeactivatedAfterEdit() || save;
}

} // namespace pom1

#endif // POM1_MASTER_AUDIO_MENU_IMGUI_H
