// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// UserLayoutsMenu — the ImGui half of Settings ▸ Layouts: the menu, the
// capture of what is on screen, and the load between two frames. What a
// layout IS — its name, its file, the store, the flip — is UserLayouts.h,
// pure and tested (`user_layouts`); the whole gesture is driven in the real
// window by `ui_layouts`.
//
// Deliberately not a MainWindow_* file, and header-only: MainWindow_ImGui is
// the class every feature wants to grow. It hands this menu the three things
// only it knows (Host) and keeps none of the logic.

#ifndef POM1_USER_LAYOUTS_MENU_IMGUI_H
#define POM1_USER_LAYOUTS_MENU_IMGUI_H

#include "LayoutDecisions.h"
#include "UiProbe.h"
#include "UserLayouts.h"

#include "imgui.h"
#include "imgui_internal.h"   // ClearIniSettings

#include <functional>
#include <string>
#include <vector>

namespace pom1 {

class UserLayoutsMenu {
public:
    struct Host {
        std::function<void()> beforeCapture;                 // register what makes the settings text complete
        std::function<void(const std::string&)> status;      // the status bar
        std::function<void(int&, int&)> windowSize;          // the main window, windowed; leaves 0 x 0 otherwise
        std::function<void(int, int)> resize;                // back to a layout's size, when the session allows
    };

    /// What is on screen becomes "Previous layout" (before a reset, before a
    /// saved layout is applied).
    void keepPrevious(const Host& host) { name_[0] = '\0'; keep(host); }

    /// From beforeFrame — NEVER inside a frame: ImGui's settings store is
    /// emptied and refilled, as a preset switch does.
    void loadDeferred(const Host& host)
    {
        if (deferred_.empty()) return;
        std::vector<uint8_t> bytes;
        userlayouts::Snapshot s;
        std::string error;
        const bool read = readFileBounded(deferred_, userlayouts::kMaxBytes, "window layout", bytes, error) &&
                          userlayouts::decode(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), s, error);
        std::error_code ec;
        std::filesystem::remove(fsPath(deferred_), ec);
        deferred_.clear();
        if (!read) return;
        ImGui::ClearIniSettings();
        if (host.beforeCapture) host.beforeCapture();
        const std::string ini = layout::dropDanglingDockIds(s.ini);
        ImGui::LoadIniSettingsFromMemory(ini.data(), ini.size());
        if (host.resize && s.w > 0 && s.h > 0) host.resize(s.w, s.h);
    }

    void draw(const Host& host)
    {
        const bool open = ImGui::BeginMenu("Layouts");
        mark("layouts.menu");
        if (uiprobe::enabled()) uiprobe::setf("layouts.menuDrawn", "%d", ImGui::GetFrameCount());   // Settings is open NOW
        if (!open) return;
        if (ImGui::MenuItem("Previous layout", nullptr, false, userlayouts::hasPrevious(dir())))
            apply(host, std::string(userlayouts::kPrevious));
        mark("layouts.Previous");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("The arrangement you had before the last layout you applied\n"
                              "or the last Reset. Choosing it again flips back.");
        ImGui::Separator();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
        const bool entered = ImGui::InputTextWithHint("##layoutname", "name", name_, sizeof name_,
                                                      ImGuiInputTextFlags_EnterReturnsTrue);
        mark("layouts.name");
        ImGui::SameLine();
        if ((ImGui::Button("Save current") || entered) && name_[0]) keep(host);       // under name_
        mark("layouts.Save");
        const std::vector<userlayouts::Entry> all = userlayouts::list(dir());
        uiprobe::setf("layouts.count", "%zu", all.size());
        if (!all.empty()) ImGui::Separator();
        for (const userlayouts::Entry& e : all) {
            ImGui::PushID(e.slug.c_str());
            // The button FIRST: a menu entry spans the rest of its row, and one
            // drawn before the button lay over it and took its click.
            if (ImGui::SmallButton("forget")) userlayouts::remove(dir(), e.slug);
            mark("layouts.forget." + e.slug);
            ImGui::SameLine();
            if (ImGui::MenuItem(e.name.c_str())) apply(host, e.slug);
            mark("layouts.apply." + e.slug);
            ImGui::PopID();
        }
        ImGui::EndMenu();
    }

private:
    static const std::string& dir()
    {
        static const std::string d = "ini/layouts";
        return d;
    }
    /// Where the item just drawn is, for a test that drives the menu (UiProbe.h).
    static void mark(const std::string& key)
    {
        if (!uiprobe::enabled()) return;
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        uiprobe::setf(key, "%.1f,%.1f,%.1f,%.1f", a.x, a.y, b.x, b.y);
    }

    /// Capture what is on screen: under name_ when there is one ("Save
    /// current"), else as the previous arrangement.
    void keep(const Host& host)
    {
        userlayouts::Snapshot now;
        if (host.beforeCapture) host.beforeCapture();
        std::size_t size = 0;
        const char* text = ImGui::SaveIniSettingsToMemory(&size);
        now.ini.assign(text, size);
        if (host.windowSize) host.windowSize(now.w, now.h);      // never a fullscreen size
        std::string error, slug;
        const bool named = name_[0] != '\0';
        if (named) now.name = name_;
        const bool kept = named ? userlayouts::save(dir(), now, slug, error) : userlayouts::keepPrevious(dir(), now, error);
        if (host.status) {
            if (!kept) host.status("Layout: " + error);
            else if (named) host.status("Layout saved: " + userlayouts::cleanName(name_));
        }
        name_[0] = '\0';
    }

    /// Read it NOW (a file that does not decode changes nothing), keep what is
    /// on screen as the previous arrangement, and load between two frames.
    void apply(const Host& host, const std::string& slug)
    {
        userlayouts::Snapshot incoming;
        std::string error;
        const auto say = [&](const std::string& text) { if (host.status) host.status(text); };
        if (!userlayouts::load(dir(), slug, incoming, error)) return say("Layout: " + error);
        // Staged in a file of its own: keeping the previous arrangement below
        // may overwrite the very file `slug` named.
        const std::string staged = dir() + "/_incoming.tmp";
        const std::string text = userlayouts::encode(incoming);
        if (!writeFileAtomic(staged, text.data(), text.size(), error)) return say("Layout: " + error);
        keepPrevious(host);
        deferred_ = staged;
        say("Layout: " + incoming.name);
    }

    std::string deferred_;       // a layout file to load between two frames ("" = none)
    char name_[48] = "";
};

} // namespace pom1

#endif // POM1_USER_LAYOUTS_MENU_IMGUI_H
