// ╒════════════════ ProjectSelector.hpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-12-08                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#pragma once

#include <imgui/imgui.h>

#include <memory>
#include <string>
#include <vector>

namespace SynEditor {

struct ProjectFavorite {
    std::string path;
    std::string name;
    bool        directory = false;
};

struct ProjectEntry {
    std::string                  id;
    std::string                  parent;
    std::string                  name;
    std::string                  path;
    std::string                  lastScene;
    bool                         folder = false;
    std::string                  lastClosed;
    std::vector<ProjectFavorite> favorites;
    std::string                  lastClosedFormatted;
};

class ProjectSelector {
    struct DialogState;
    std::shared_ptr<DialogState> m_dialog;
    std::vector<ProjectEntry>    m_entries;
    std::string                  m_configPath;
    std::string                  m_textEditor;
    bool                         m_buildInReleaseMode = false;
    std::string                  m_folder;
    std::string                  m_selected;
    std::string                  m_pendingPath;
    std::string                  m_error;
    std::string                  m_name;
    std::string                  m_newName;
    bool                         m_ready           = false;
    bool                         m_newInitGit      = true;
    bool                         m_openNewProject  = false;
    bool                         m_openName        = false;
    bool                         m_openDelete      = false;
    bool                         m_createFolder    = false;
    bool                         m_creatingProject = false;
    ImFont*                      m_font;
    constexpr static float       SYNSTUDIO_FONT_SIZE = 16.0f;

    ProjectEntry* Find(const std::string& id);
    bool          Save();
    bool          CanOpenProject(const ProjectEntry& entry);
    void          RequestProjectCreation();
    void          ShowError(const std::string& message);

  public:
    ProjectSelector();
    ~ProjectSelector();
    bool                Load();
    void                Draw();
    bool                Ready() const { return m_ready; }
    bool                CreatingProject() const { return m_creatingProject; }
    bool                FinishProjectCreation();
    const ProjectEntry* Selected() const;
    bool                SetLastScene(const std::string& path);
    bool                SetFavorites(std::vector<ProjectFavorite> favorites);
    const std::string&  GetTextEditor() const { return m_textEditor; }
    bool                SetTextEditor(const std::string& path);
    bool GetBuildInReleaseMode() const { return m_buildInReleaseMode; }
    bool SetBuildInReleaseMode(bool buildInReleaseMode);
    bool RecordProjectClose();
};

} // namespace SynEditor
