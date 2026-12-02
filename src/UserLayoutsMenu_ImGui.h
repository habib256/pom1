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
        /// The machines, in preset order, and the arrangement each one keeps.
        struct Machine { std::string name; bool active = false; };
        std::function<std::vector<Machine>()> machines;
        std::function<bool(int, userlayouts::Snapshot&)> machineLayout;
        /// Factory arrangements: 0 this machine, 1 every machine, 2 re-dock only.
        std::function<void(int)> factory;
    };

    /// A personal layout is pinned: it is applied instead of the machine's own.
    static bool pinned() { return !userlayouts::pinned(dir()).empty(); }

    /// At start and at every machine change, between two frames: when a layout
    /// is pinned, apply it and say so (the caller then leaves the machine's own
    /// arrangement alone).
    bool applyPinned(const Host& host)
    {
        userlayouts::Snapshot s;
        std::string error;
        const std::string slug = userlayouts::pinned(dir());
        if (slug.empty() || !userlayouts::load(dir(), slug, s, error)) return false;
        loadNow(host, s);
        return true;
    }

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
        if (read) loadNow(host, s);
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
            ImGui::SetTooltip("The arrangement you had before the last layout you applied, the last\n"
                              "machine change or the last return to a factory layout.\n"
                              "Choosing it again flips back.");
        ImGui::Separator();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
        const bool entered = ImGui::InputTextWithHint("##layoutname", "name", name_, sizeof name_,
                                                      ImGuiInputTextFlags_EnterReturnsTrue);
        mark("layouts.name");
        ImGui::SameLine();
        if ((ImGui::Button("Save current") || entered) && name_[0]) keep(host);       // under name_
        mark("layouts.Save");

        // ── Yours ───────────────────────────────────────────────────────
        const std::vector<userlayouts::Entry> all = userlayouts::list(dir());
        const std::string pin = userlayouts::pinned(dir());
        uiprobe::setf("layouts.count", "%zu", all.size());
        uiprobe::set("layouts.pinned", pin.empty() ? "none" : pin);
        if (!all.empty()) ImGui::SeparatorText("Yours");
        for (const userlayouts::Entry& e : all) {
            ImGui::PushID(e.slug.c_str());
            // The buttons FIRST: a menu entry spans the rest of its row, and one
            // drawn before a button lay over it and took its click.
            if (ImGui::SmallButton("forget")) userlayouts::remove(dir(), e.slug);
            mark("layouts.forget." + e.slug);
            ImGui::SameLine();
            const bool isPinned = pin == e.slug;
            if (ImGui::SmallButton(isPinned ? "unpin" : "pin")) {
                std::string error;
                userlayouts::setPinned(dir(), isPinned ? std::string() : e.slug, error);
            }
            mark("layouts.pin." + e.slug);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Pinned: this layout is applied at start and at every machine\n"
                                  "change, instead of each machine's own - which is then left as it is.");
            ImGui::SameLine();
            if (ImGui::MenuItem(e.name.c_str(), isPinned ? "pinned" : nullptr)) apply(host, e.slug);
            mark("layouts.apply." + e.slug);
            ImGui::PopID();
        }

        // ── The machines' own ───────────────────────────────────────────
        // Each machine keeps its arrangement (changing machine brings it, unless
        // a layout is pinned). Any of them can be applied on THIS machine: a
        // window whose card is not plugged simply stays away.
        if (host.machines && host.machineLayout) {
            const std::vector<Host::Machine> machines = host.machines();
            uiprobe::setf("layouts.machines", "%zu", machines.size());
            ImGui::SeparatorText("Machines");
            for (std::size_t i = 0; i < machines.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::MenuItem(machines[i].name.c_str(), machines[i].active ? "this machine" : nullptr, false,
                                    !machines[i].active)) {
                    userlayouts::Snapshot s;
                    if (host.machineLayout(static_cast<int>(i), s)) {
                        s.name = machines[i].name;
                        applySnapshot(host, s);
                    } else if (host.status) {
                        host.status("Layout: " + machines[i].name + " has no saved arrangement yet");
                    }
                }
                mark("layouts.machine." + std::to_string(i));
                ImGui::PopID();
            }
        }

        // ── Factory ─────────────────────────────────────────────────────
        if (host.factory) {
            ImGui::SeparatorText("Factory");
            if (ImGui::MenuItem("This machine's factory layout")) host.factory(0);
            mark("layouts.Factory");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Every window back where this machine shipped it, the main window\n"
                                  "included. Previous layout takes it back.");
            if (ImGui::MenuItem("Every machine's factory layout")) host.factory(1);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Forget the arrangement of every machine; each one comes back as\n"
                                  "shipped the next time it is chosen. Your own layouts are kept.");
            if (ImGui::MenuItem("Re-dock the windows")) host.factory(2);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Rebuild only the docked workspace from the built-in arrangement.\n"
                                  "Floating windows, which windows are open and the main window's\n"
                                  "size are left as they are.");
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

    /// Empty ImGui's settings store and fill it from `s` — as a machine change
    /// does. NEVER inside a frame.
    static void loadNow(const Host& host, const userlayouts::Snapshot& s)
    {
        ImGui::ClearIniSettings();
        if (host.beforeCapture) host.beforeCapture();
        const std::string ini = layout::dropDanglingDockIds(s.ini);
        ImGui::LoadIniSettingsFromMemory(ini.data(), ini.size());
        if (host.resize && s.w > 0 && s.h > 0) host.resize(s.w, s.h);
    }

    /// Read it NOW (a file that does not decode changes nothing), then apply.
    void apply(const Host& host, const std::string& slug)
    {
        userlayouts::Snapshot incoming;
        std::string error;
        if (!userlayouts::load(dir(), slug, incoming, error)) {
            if (host.status) host.status("Layout: " + error);
            return;
        }
        applySnapshot(host, incoming);
    }

    /// Keep what is on screen as the previous arrangement, and load `incoming`
    /// between two frames. One path for a personal layout, the previous one and
    /// a machine's own.
    void applySnapshot(const Host& host, const userlayouts::Snapshot& incoming)
    {
        std::string error;
        const auto say = [&](const std::string& text) { if (host.status) host.status(text); };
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
