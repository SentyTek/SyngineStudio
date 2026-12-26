// ╒════════════════ ProjectSelector.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-12-08                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "ProjectSelector.hpp"

#include <Syngine/Syngine.h>
#include <src/Syngine/Utils/FsUtils.h>

#include "Background.h"
#include "Process.hpp"
#include "Syngine/Core/Logger.h"
#include "Syngine/Utils/Serializer.h"

#include <SDL3/SDL.h>
#include <imgui/imgui.h>

#include <chrono>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>

#define SYNSTUDIO_PROJECT_VERSION "1.0"

namespace SynEditor {

namespace {

// Helper function you can place in a utility header
inline bool _formatTimeToLocal(std::string_view iso, std::string& out) {
    // Validates basic "YYYY-MM-DDTHH:MM:SSZ" structure
    if (iso.size() != 20 || iso[4] != '-' || iso[7] != '-' || iso[10] != 'T' ||
        iso[13] != ':' || iso[16] != ':' || iso[19] != 'Z') {
        return false;
    }

    auto d2 = [](const char* p) { return (p[0] - '0') * 10 + (p[1] - '0'); };
    auto d4 = [](const char* p) {
        return (p[0] - '0') * 1000 + (p[1] - '0') * 100 + (p[2] - '0') * 10 +
               (p[3] - '0');
    };

    const char* p = iso.data();
    using namespace std::chrono;

    year_month_day ymd{ year{ d4(p) },
                        month{ static_cast<unsigned>(d2(p + 5)) },
                        day{ static_cast<unsigned>(d2(p + 8)) } };
    if (!ymd.ok()) return false;

    int h = d2(p + 11), m = d2(p + 14), s = d2(p + 17);
    if (h > 23 || m > 59 || s > 59) return false;

    sys_seconds timestamp =
        sys_days{ ymd } + hours{ h } + minutes{ m } + seconds{ s };
    std::time_t tt = system_clock::to_time_t(timestamp);

    std::tm local_tm{};
#if defined(_WIN32)
    if (localtime_s(&local_tm, &tt) != 0) return false;
#else
    if (localtime_r(&tt, &local_tm) == nullptr) return false;
#endif

    char buf[32];
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d %I:%M:%S %p", &local_tm) ==
        0) {
        return false;
    }

    out.assign(buf);
    return true;
}

std::string PathText(const std::filesystem::path& path) {
    const auto text = path.string();
    return std::string(text.begin(), text.end());
}

// Names are limited to ASCII letters, digits, '-' and '_' (plus spaces where
// allowed), so they stay safe as folder names and command-line arguments.
bool IsAllowedNameChar(unsigned int c, bool allowSpaces) {
    return (c < 128 && std::isalnum(static_cast<int>(c))) || c == '-' ||
           c == '_' || (allowSpaces && c == ' ');
}

std::string SanitizeName(std::string name, bool allowSpaces) {
    for (auto& c : name)
        if (!IsAllowedNameChar(static_cast<unsigned char>(c), allowSpaces))
            c = '_';
    return name;
}

// InputText on a std::string. The string's size must follow the edited text,
// otherwise empty() and the contents stay stale.
bool InputName(const char* label, std::string& value, bool allowSpaces) {
    struct State {
        std::string* text;
        bool         allowSpaces;
    } state{ &value, allowSpaces };

    return ImGui::InputText(
        label,
        value.data(),
        value.capacity() + 1,
        ImGuiInputTextFlags_CallbackResize |
            ImGuiInputTextFlags_CallbackCharFilter,
        [](ImGuiInputTextCallbackData* data) {
            auto* state = static_cast<State*>(data->UserData);
            if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter)
                return IsAllowedNameChar(data->EventChar, state->allowSpaces)
                           ? 0
                           : 1;
            if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
                state->text->resize(static_cast<size_t>(data->BufTextLen));
                data->Buf = state->text->data();
            }
            return 0;
        },
        &state);
}
} // namespace

struct ProjectSelector::DialogState {
    std::mutex  mutex;
    std::string path;
    std::string error;
    bool        completed = false;
    bool        pending   = false;
};

ProjectSelector::ProjectSelector()
    : m_dialog(std::make_shared<DialogState>()),
      m_configPath(
          PathText(Syngine::_GetAppDataPath("Syngine Studio") / "config.xml")) {
    scl::stream fontData = Syngine::Serializer::_ReadFromBundle(
        "fonts/fonts.spk", "LiberationSans-Regular.ttf");
    m_font = nullptr;

    if (fontData.size() > 0) {
        void* fontCopy = IM_ALLOC(fontData.size());

        if (fontCopy) {
            std::memcpy(fontCopy, fontData.data(), fontData.size());
            m_font = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
                fontCopy,
                static_cast<int>(fontData.size()),
                SYNSTUDIO_FONT_SIZE);
        }
    }
}

ProjectSelector::~ProjectSelector() {
    if (m_font) {
        ImGui::GetIO().Fonts->Clear();
        m_font = nullptr;
    }
}

void ProjectSelector::ShowError(const std::string& message) {
    m_error = message;
    Syngine::Logger::Error(message);
}

ProjectEntry* ProjectSelector::Find(const std::string& id) {
    auto it = std::find_if(
        m_entries.begin(), m_entries.end(), [&id](const ProjectEntry& entry) {
            return entry.id == id;
        });

    return it == m_entries.end() ? nullptr : &*it;
}

const ProjectEntry* ProjectSelector::Selected() const {
    auto it = std::find_if(
        m_entries.begin(), m_entries.end(), [this](const ProjectEntry& entry) {
            return entry.id == m_selected && !entry.folder;
        });

    return it == m_entries.end() ? nullptr : &*it;
}

bool ProjectSelector::Load() {
    std::error_code error;
    const bool      exists =
        std::filesystem::exists(std::filesystem::path(m_configPath), error);

    if (error) {
        ShowError("Could not check project configuration: " + error.message());
        return false;
    }

    if (!exists) return true;

    scl::xml::XmlDocument doc;
    const auto            result = doc.load_file(m_configPath.c_str());
    if (!result || doc.tag() != "Projects" ||
        doc.find_attr("Version")->data() != SYNSTUDIO_PROJECT_VERSION) {
        ShowError("Could not read project configuration: " + m_configPath);
        return false;
    }

    const auto*       editor     = doc.find_attribute("textEditor");
    const std::string textEditor = editor ? editor->data().cstr() : "";
    const auto*       buildInReleaseModeAttr =
        doc.find_attribute("buildInReleaseMode");
    m_buildInReleaseMode =
        buildInReleaseModeAttr && buildInReleaseModeAttr->data() == "1";

    // build project tree
    std::vector<ProjectEntry> entries;
    for (const auto* element : doc.children()) {
        const bool folder = element->tag() == "Folder";

        if (!folder && element->tag() != "Project") {
            ShowError("Unknown entry in project configuration.");
            return false;
        }

        const auto attribute = [element](const char* name) -> std::string {
            const auto* value = element->find_attribute(name);
            return value ? value->data().cstr() : "";
        };

        ProjectEntry entry{ attribute("id"),        attribute("parent"),
                            attribute("name"),      attribute("path"),
                            attribute("lastScene"), folder };
        entry.lastClosed = attribute("lastClosed");
        if (!folder) {
            for (const auto* child : element->children()) {
                const auto* path = child->find_attribute("path");
                if (child->tag() != "Favorite" || !path ||
                    std::string(path->data().cstr()).empty()) {
                    ShowError("Invalid favorite in project configuration.");
                    return false;
                }

                const auto* name = child->find_attribute("name");
                const auto* dir  = child->find_attribute("directory");
                entry.favorites.push_back({ path->data().cstr(),
                                            name ? name->data().cstr() : "",
                                            dir && dir->data() == "1" });
            }
        }
        if (entry.id.empty() || entry.name.empty() ||
            (!folder && entry.path.empty()) ||
            std::any_of(entries.begin(), entries.end(), [&](const auto& other) {
                return other.id == entry.id;
            })) {

            ShowError("Invalid entry in project configuration.");
            return false;
        }

        entries.push_back(std::move(entry));
    }

    // build parents
    for (const auto& entry : entries) {
        std::string parent = entry.parent;
        size_t      depth  = 0;

        while (!parent.empty()) {
            auto it = std::find_if(
                entries.begin(), entries.end(), [&](const auto& candidate) {
                    return candidate.id == parent;
                });

            if (it == entries.end() || !it->folder ||
                ++depth > entries.size()) {
                ShowError("Invalid folder hierarchy in project configuration.");
                return false;
            }

            parent = it->parent;
        }
    }

    m_entries    = std::move(entries);
    m_textEditor = textEditor;
    return true;
}

bool ProjectSelector::Save() {
    scl::xml::XmlDocument doc;
    doc.set_tag("Projects");

    doc.add_attr(doc.new_attr("Version", SYNSTUDIO_PROJECT_VERSION));
    if (!m_textEditor.empty())
        doc.add_attr(doc.new_attr("textEditor", m_textEditor));
    doc.add_attr(
        doc.new_attr("buildInReleaseMode", m_buildInReleaseMode ? "1" : "0"));

    for (const auto& entry : m_entries) {
        auto* node = doc.new_elem(entry.folder ? "Folder" : "Project");
        node->add_attr(doc.new_attr("id", entry.id));
        if (!entry.parent.empty())
            node->add_attr(doc.new_attr("parent", entry.parent));
        node->add_attr(doc.new_attr("name", entry.name));

        if (!entry.folder) {
            node->add_attr(doc.new_attr("path", entry.path));
            if (!entry.lastScene.empty())
                node->add_attr(doc.new_attr("lastScene", entry.lastScene));
            if (!entry.lastClosed.empty())
                node->add_attr(doc.new_attr("lastClosed", entry.lastClosed));

            for (const auto& favorite : entry.favorites) {
                auto* child = doc.new_elem("Favorite");
                child->add_attr(doc.new_attr("path", favorite.path));
                child->add_attr(doc.new_attr("name", favorite.name));
                child->add_attr(
                    doc.new_attr("directory", favorite.directory ? "1" : "0"));
                node->add_child(child);
            }
        }

        doc.add_child(node);
    }

    scl::stream output;
    output.open(scl::path(m_configPath), scl::OpenMode::RWTRUNC);
    auto result = doc.print(output);
    if (result.code != scl::xml::OK) {
        ShowError("Could not serialize project configuration.");
        return false;
    }

    output.flush();
    output.close();
    return true;
}

bool ProjectSelector::SetTextEditor(const std::string& path) {
    auto old     = m_textEditor;
    m_textEditor = path;
    if (Save()) return true;
    m_textEditor = std::move(old);
    return false;
}

bool ProjectSelector::SetBuildInReleaseMode(bool buildInReleaseMode) {
    m_buildInReleaseMode = buildInReleaseMode;
    if (Save()) return true;
    return false;
}

bool ProjectSelector::SetLastScene(const std::string& path) {
    auto* entry = Find(m_selected);
    if (!entry || entry->folder) return false;

    auto old         = entry->lastScene;
    entry->lastScene = path;
    if (Save()) return true;
    entry->lastScene = std::move(old);

    return false;
}

bool ProjectSelector::SetFavorites(std::vector<ProjectFavorite> favorites) {
    auto* entry = Find(m_selected);
    if (!entry || entry->folder) return false;

    // Not the biggest fan of this but it's the simplest way to update the
    // favorites list
    std::swap(entry->favorites, favorites);
    if (Save()) return true;
    std::swap(entry->favorites, favorites);
    return false;
}

bool ProjectSelector::RecordProjectClose() {
    auto* entry = Find(m_selected);
    if (!entry || entry->folder) {
        ShowError("Could not record project close time: no project selected.");
        return false;
    }

    SDL_Time     now;
    SDL_DateTime dateTime;
    if (!SDL_GetCurrentTime(&now) ||
        !SDL_TimeToDateTime(now, &dateTime, false)) {
        ShowError("Could not determine project close time: " +
                  std::string(SDL_GetError()));
        return false;
    }

    const std::string timestamp =
        std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z",
                    dateTime.year,
                    dateTime.month,
                    dateTime.day,
                    dateTime.hour,
                    dateTime.minute,
                    dateTime.second);

    auto old          = entry->lastClosed;
    entry->lastClosed = timestamp;
    if (Save()) return true;
    entry->lastClosed = std::move(old);
    return false;
}

bool ProjectSelector::CanOpenProject(const ProjectEntry& entry) {
    std::error_code ec;
    if (!std::filesystem::is_directory(
            std::filesystem::path(entry.path) / "engine" / "default", ec) ||
        !std::filesystem::is_directory(
            std::filesystem::path(entry.path) / "assets", ec)) {
        ShowError("The project must contain engine/default and assets "
                  "directories before it can be opened.");
        return false;
    }
    return true;
}

void ProjectSelector::RequestProjectCreation() {
    m_creatingProject = true;
    m_ready           = true;
}

bool ProjectSelector::FinishProjectCreation() {
    if (!m_creatingProject || m_pendingPath.empty()) {
        m_ready           = false;
        m_creatingProject = false;
        ShowError("No project folder was selected for creation.");
        return false;
    }
    m_creatingProject = false;
    m_ready           = false;

    auto getLastLine = [](std::string_view str) {
        while (!str.empty() && (str.back() == '\n' || str.back() == '\r')) {
            str.remove_suffix(1);
        }
        auto pos = str.rfind('\n');
        return (pos == std::string_view::npos) ? str : str.substr(pos + 1);
    };

    constexpr std::string_view gitpath =
        "https://github.com/SentyTek/Syngine.git";
    BackgroundActivities::g_loadingText = "Downloading Syngine";
    BackgroundActivities::RenderStartupScreen();
    Process gitClone;
    gitClone.Start("git clone -b feature/scenes " + std::string(gitpath) + " " +
                   m_pendingPath + "/engine");
    while (gitClone.IsRunning()) {
        SDL_Delay(16); // Add a small delay to avoid busy-waiting
        // Set loading text to last line of git output
        BackgroundActivities::g_subtitleText = getLastLine(gitClone.Output());
        BackgroundActivities::RenderStartupScreen();
    }
    if (gitClone.GetExitCode() != 0) {
        ShowError("Failed to setup project: " + gitClone.Output());
        return false;
    }

    BackgroundActivities::g_loadingText = "Downloading third-party submodules";
    BackgroundActivities::RenderStartupScreen();
    Process gitInit;
    gitInit.Start("git submodule update --init --recursive",
                  m_pendingPath + "/engine");
    while (gitInit.IsRunning()) {
        SDL_Delay(16);
        BackgroundActivities::g_subtitleText = getLastLine(gitInit.Output());
        BackgroundActivities::RenderStartupScreen();
    }
    if (gitInit.GetExitCode() != 0) {
        ShowError("Failed to initialize git repository: " + gitInit.Output());
        return false;
    }

    BackgroundActivities::g_loadingText = "Creating Syngine project";
    BackgroundActivities::RenderStartupScreen();
    Process makeSynProject;
#if WIN32
    makeSynProject.Start("cmd.exe /c install_win.bat " +
                             std::string(m_newName) + " " +
                             (m_newInitGit ? "y" : "n"),
                         m_pendingPath + "/engine/docs/");
#else
    Syngine::Logger::Info("Running install_unix.sh " + std::string(m_newName) +
                          " " + (m_newInitGit ? "y" : "n"));
    makeSynProject.Start("./install_unix.sh " + m_newName + " " +
                             (m_newInitGit ? "y" : "n"),
                         m_pendingPath + "/engine/docs/");
#endif
    while (makeSynProject.IsRunning()) {
        SDL_Delay(16);
        BackgroundActivities::g_subtitleText =
            getLastLine(makeSynProject.Output());
        BackgroundActivities::RenderStartupScreen();
    }
    if (makeSynProject.GetExitCode() != 0) {
        ShowError("Failed to create Syngine project: " +
                  makeSynProject.Output());
        return false;
    }
#if defined(__APPLE__)
    // On macOS, run the assets_xcassets.sh script as well
    Process assetsXCAssets;
    assetsXCAssets.Start("./assets_xcassets.sh",
                         m_pendingPath + "/engine/docs/");
    while (assetsXCAssets.IsRunning()) {
        SDL_Delay(16);
        BackgroundActivities::g_subtitleText =
            getLastLine(assetsXCAssets.Output());
        BackgroundActivities::RenderStartupScreen();
    }
    if (assetsXCAssets.GetExitCode() != 0) {
        ShowError("Failed to run assets_xcassets.sh: " +
                  assetsXCAssets.Output());
        return false;
    }
#endif

    BackgroundActivities::g_loadingText = "Building asset tools";
    BackgroundActivities::RenderStartupScreen();
    BackgroundActivities::BuildProject(m_pendingPath, false, false, true);
    while (BackgroundActivities::UpdateProjectBuild()) {
        SDL_Delay(16);
        BackgroundActivities::g_subtitleText =
            getLastLine(BackgroundActivities::g_projectProcess.Output());
        BackgroundActivities::RenderStartupScreen();
    }
    if (BackgroundActivities::g_projectProcess.GetExitCode() != 0) {
        ShowError("Failed to build: " +
                  BackgroundActivities::g_projectProcess.Output());
        return false;
    }

    BackgroundActivities::g_loadingText = "Finalizing project setup";
    BackgroundActivities::RenderStartupScreen();

    m_entries.push_back({ Syngine::GenerateUUID().ToString(),
                          m_folder,
                          m_newName,
                          m_pendingPath,
                          "",
                          false });

    if (!Save()) {
        m_entries.pop_back();
        return false;
    }

    m_selected = m_entries.back().id;
    m_pendingPath.clear();
    m_ready = CanOpenProject(m_entries.back());
    return m_ready;
}

void ProjectSelector::Draw() {
    ImGui::PushFont(m_font);
    {
        std::lock_guard lock(m_dialog->mutex);
        if (m_dialog->completed) {
            m_dialog->completed = false;
            m_dialog->pending   = false;

            if (!m_dialog->error.empty()) {
                ShowError(m_dialog->error);
                m_dialog->error.clear();
            } else if (!m_dialog->path.empty()) {
                m_pendingPath = std::move(m_dialog->path);
                m_dialog->path.clear();

                if (std::any_of(m_entries.begin(),
                                m_entries.end(),
                                [this](const auto& entry) {
                                    return !entry.folder &&
                                           entry.path == m_pendingPath;
                                })) {
                    ShowError("This project folder is already listed.");
                } else {
                    Syngine::Logger::Info("Creating new project " +
                                          m_pendingPath);
                    if (m_pendingPath.back() == '/' ||
                        m_pendingPath.back() == '\\') {
                        m_pendingPath.pop_back();
                    }
                    auto name = PathText(
                        std::filesystem::path(m_pendingPath).filename());
                    Syngine::Logger::Info("Creating new project " + name);
                    if (name.empty()) name = m_pendingPath;
                    Syngine::Logger::Info("Creating new project " + name);
                    m_newName = SanitizeName(name, false);
                    Syngine::Logger::Info("Creating new project " + m_newName);
                    m_newInitGit     = true;
                    m_openNewProject = true;
                }
            }
        }
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("Projects",
                 nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);

    const auto newProject = [&](const std::string& parent) {
        m_folder = parent;
        {
            std::lock_guard lock(m_dialog->mutex);
            m_dialog->pending = true;
        }

        auto* state = new std::shared_ptr<DialogState>(m_dialog);
        SDL_ShowOpenFolderDialog(
            [](void* userdata, const char* const* files, int) {
                std::unique_ptr<std::shared_ptr<DialogState>> holder(
                    static_cast<std::shared_ptr<DialogState>*>(userdata));
                auto            state = *holder;
                std::lock_guard lock(state->mutex);

                if (!files) {
                    state->error = SDL_GetError();
                    if (state->error.empty())
                        state->error = "The project folder dialog failed.";
                } else if (files[0])
                    state->path = files[0];
                state->completed = true;
            },
            state,
            Syngine::Window::_GetSDLWindow(),
            nullptr,
            false);
    };

    const auto newFolder = [&](const std::string& parent) {
        m_folder       = parent;
        m_createFolder = true;
        m_name.clear();
        m_openName = true;
    };

    ImGui::TextUnformatted("Projects");
    bool dialogPending;
    {
        std::lock_guard lock(m_dialog->mutex);
        dialogPending = m_dialog->pending;
    }

    ImGui::BeginDisabled(dialogPending);
    if (ImGui::Button("New project...")) newProject("");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("New folder")) newFolder("");

    ImGui::Separator();
    std::string moveId;
    std::string moveParent;
    int         reorderDirection = 0;
    ImGui::BeginChild("ProjectList");
    const auto drawEntries = [&](const auto&        self,
                                 const std::string& parent) -> void {
        for (size_t i = 0; i < m_entries.size(); ++i) {
            auto& entry = m_entries[i];
            if (entry.parent != parent) continue;
            ImGui::PushID(entry.id.c_str());

            if (!entry.folder && entry.lastClosedFormatted.empty()) {
                if (entry.lastClosed.empty()) {
                    entry.lastClosedFormatted = "Never";
                } else {
                    if (!_formatTimeToLocal(entry.lastClosed,
                                            entry.lastClosedFormatted)) {
                        entry.lastClosedFormatted = "Invalid timestamp";
                    }
                }
            }

            const std::string label =
                entry.name + "\t\t\t\t\t" + entry.lastClosedFormatted;
            bool expanded = false;
            if (entry.folder) {
                expanded =
                    ImGui::TreeNodeEx(label.c_str(),
                                      ImGuiTreeNodeFlags_SpanAvailWidth |
                                          ImGuiTreeNodeFlags_NoTreePushOnOpen);
            } else if (ImGui::Selectable(label.c_str())) {
                m_selected = entry.id;
                if (CanOpenProject(entry)) m_ready = true;
            }

            if (!entry.folder && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", entry.path.c_str());

            if (ImGui::BeginPopupContextItem("Actions")) {
                if (entry.folder) {
                    ImGui::BeginDisabled(dialogPending);
                    if (ImGui::MenuItem("New project in folder..."))
                        newProject(entry.id);
                    ImGui::EndDisabled();
                    if (ImGui::MenuItem("New folder in folder"))
                        newFolder(entry.id);
                    ImGui::Separator();
                }

                if (ImGui::MenuItem("Rename")) {
                    m_selected     = entry.id;
                    m_createFolder = false;
                    m_name         = SanitizeName(entry.name, false);
                    m_openName     = true;
                }

                if (ImGui::MenuItem("Delete")) {
                    m_selected   = entry.id;
                    m_openDelete = true;
                }

                if (ImGui::MenuItem("Move earlier")) {
                    moveId           = entry.id;
                    reorderDirection = -1;
                }

                if (ImGui::MenuItem("Move later")) {
                    moveId           = entry.id;
                    reorderDirection = 1;
                }

                if (ImGui::BeginMenu("Move to folder")) {
                    if (!entry.parent.empty() && ImGui::MenuItem("Root")) {
                        moveId = entry.id;
                        moveParent.clear();
                    }

                    for (const auto& target : m_entries) {
                        if (!target.folder || target.id == entry.id) continue;
                        std::string ancestor = target.id;
                        bool        cycle    = false;
                        while (!ancestor.empty()) {
                            if (ancestor == entry.id) {
                                cycle = true;
                                break;
                            }
                            auto* parent = Find(ancestor);
                            ancestor     = parent ? parent->parent : "";
                        }

                        if (!cycle && target.id != entry.parent &&
                            ImGui::MenuItem(
                                (target.name + "##" + target.id).c_str())) {
                            moveId     = entry.id;
                            moveParent = target.id;
                        }
                    }
                    ImGui::EndMenu();
                }
                ImGui::EndPopup();
            }

            if (expanded) {
                ImGui::TreePush(entry.id.c_str());
                self(self, entry.id);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    };
    drawEntries(drawEntries, "");
    ImGui::EndChild();

    if (!moveId.empty()) {
        auto* entry = Find(moveId);
        if (entry && reorderDirection != 0) {
            const size_t index = static_cast<size_t>(entry - m_entries.data());
            size_t       sibling = index;
            if (reorderDirection < 0) {
                while (sibling > 0) {
                    --sibling;
                    if (m_entries[sibling].parent == entry->parent) break;
                }
            } else {
                while (++sibling < m_entries.size())
                    if (m_entries[sibling].parent == entry->parent) break;
            }

            if (sibling < m_entries.size() && sibling != index &&
                m_entries[sibling].parent == entry->parent) {
                std::swap(m_entries[index], m_entries[sibling]);
                if (!Save()) std::swap(m_entries[index], m_entries[sibling]);
            }
        } else if (entry) {
            auto old      = entry->parent;
            entry->parent = moveParent;
            if (!Save()) entry->parent = std::move(old);
        }
    }

    if (m_openNewProject) {
        ImGui::OpenPopup("New project");
        m_openNewProject = false;
    }

    if (ImGui::BeginPopupModal(
            "New project", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {

        // Only letters, digits, '-' and '_' are allowed in the project name
        InputName("Name", m_newName, false);
        ImGui::Checkbox("Initialize git repository", &m_newInitGit);

        ImGui::TextUnformatted("Recommended storage space: 10 GB");
        ImGui::TextUnformatted("Project setup may take several minutes");
        ImGui::BeginDisabled(m_newName.empty());
        if (ImGui::Button("Create")) {
            RequestProjectCreation();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        if (ImGui::Button("Nevermind")) {
            m_pendingPath.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (m_openName) {
        ImGui::OpenPopup("Name");
        m_openName = false;
    }

    if (ImGui::BeginPopupModal(
            "Name", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        InputName("Name", m_name, true);
        if (ImGui::Button("OK") && !m_name.empty()) {
            if (m_createFolder) {
                m_entries.push_back({ Syngine::GenerateUUID().ToString(),
                                      m_folder,
                                      m_name,
                                      "",
                                      "",
                                      true });
                if (!Save()) m_entries.pop_back();

            } else if (auto* entry = Find(m_selected)) {
                auto old    = entry->name;
                entry->name = m_name;
                if (!Save()) entry->name = old;
            }
            ImGui::CloseCurrentPopup();
        }

        ImGui::SameLine();
        if (ImGui::Button("Nevermind")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (m_openDelete) {
        ImGui::OpenPopup("Delete listing");
        m_openDelete = false;
    }

    if (ImGui::BeginPopupModal(
            "Delete listing", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(
            "Only the listing is removed. Project files will not be deleted.");
        ImGui::TextUnformatted("Items in a deleted folder move to its parent.");

        if (ImGui::Button("Delete")) {
            auto old = m_entries;
            if (auto* entry = Find(m_selected)) {
                const auto parent = entry->parent;

                for (auto& child : m_entries)
                    if (child.parent == m_selected) child.parent = parent;
                std::erase_if(m_entries, [this](const auto& item) {
                    return item.id == m_selected;
                });

                if (!Save()) m_entries = std::move(old);
            }
            ImGui::CloseCurrentPopup();
        }

        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (!m_error.empty()) ImGui::OpenPopup("Project error");
    if (ImGui::BeginPopupModal(
            "Project error", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Dummy(ImVec2(300, 0));
        ImGui::TextWrapped("%s", m_error.c_str());

        if (ImGui::Button("OK DANG")) {
            m_error.clear();
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }

    ImGui::End();
    ImGui::PopFont();
}

} // namespace SynEditor
