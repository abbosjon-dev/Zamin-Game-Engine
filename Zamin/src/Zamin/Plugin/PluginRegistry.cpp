#include "Zamin/Plugin/PluginAPI.h"
#include "Zamin/Core/Log.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Scripting/ScriptEngine.h"

#include <algorithm>
#include <cctype>

namespace Zamin {
    namespace {
        struct RegistryData
        {
            std::vector<PluginComponentType> Components;
            std::vector<PluginSystem> Systems;
            std::vector<PluginAssetImporter> Importers;
            std::vector<PluginPanel> Panels;
            std::vector<PluginMenuItem> MenuItems;
            uint64_t Generation = 1;
            Scene* ActiveScene = nullptr;
        };
        RegistryData& Data()
        {
            static RegistryData data;
            return data;
        }
        std::string Lower(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            return text;
        }
        // A registration's name: printable, no control characters, 1-128 bytes.
        bool ValidName(const std::string& name)
        {
            return !name.empty() && name.size() <= 128 &&
                   std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
        }
    }

    // ------------------------------------------------------------------ context
    PluginContext::PluginContext(std::string name, std::string version, std::filesystem::path directory, bool editor)
        : m_Name(std::move(name)), m_Version(std::move(version)), m_Directory(std::move(directory)), m_Editor(editor),
          m_Pending(std::make_unique<Pending>())
    {
    }

    PluginContext::~PluginContext() = default;

    bool PluginContext::RegisterComponent(PluginComponentType type)
    {
        if (!ValidName(type.Name))
        {
            ZM_CORE_ERROR("Plugin {}: a component needs a name (1-128 printable characters)", m_Name);
            return false;
        }
        auto taken = [&](const std::string& name) {
            return PluginRegistry::FindComponentType(name) ||
                   std::any_of(m_Pending->Components.begin(), m_Pending->Components.end(), [&](const auto& c) { return c.Name == name; });
        };
        if (taken(type.Name))
        {
            ZM_CORE_ERROR("Plugin {}: the component {} is registered already", m_Name, type.Name);
            return false;
        }
        for (size_t i = 0; i < type.Fields.size(); ++i)
        {
            const auto& field = type.Fields[i];
            if (!ValidName(field.Info.Name) || field.Info.Type == ScriptFieldType::None || field.Info.Type == ScriptFieldType::Curve ||
                field.Default.Type != field.Info.Type)
            {
                ZM_CORE_ERROR("Plugin {}: the component {}'s field '{}' needs a name, a type (not a curve) and a default of that type", m_Name,
                              type.Name, field.Info.Name);
                return false;
            }
            for (size_t k = 0; k < i; ++k)
                if (type.Fields[k].Info.Name == field.Info.Name)
                {
                    ZM_CORE_ERROR("Plugin {}: the component {} has the field '{}' twice", m_Name, type.Name, field.Info.Name);
                    return false;
                }
        }
        type.Plugin = m_Name;
        m_Pending->Components.push_back(std::move(type));
        return true;
    }

    bool PluginContext::RegisterSystem(PluginSystem system)
    {
        if (!ValidName(system.Name) || !system.Update)
        {
            ZM_CORE_ERROR("Plugin {}: a system needs a name and an update function", m_Name);
            return false;
        }
        auto same = [&](const PluginSystem& s) { return s.Name == system.Name; };
        if (std::any_of(PluginRegistry::GetSystems().begin(), PluginRegistry::GetSystems().end(), same) ||
            std::any_of(m_Pending->Systems.begin(), m_Pending->Systems.end(), same))
        {
            ZM_CORE_ERROR("Plugin {}: the system {} is registered already", m_Name, system.Name);
            return false;
        }
        system.Plugin = m_Name;
        m_Pending->Systems.push_back(std::move(system));
        return true;
    }

    bool PluginContext::RegisterFunctions(const std::string& library, std::vector<ScriptMethodInfo> functions)
    {
        if (!ValidName(library) || library.find('.') != std::string::npos || functions.empty())
        {
            ZM_CORE_ERROR("Plugin {}: a function library needs a name without '.' and at least one function", m_Name);
            return false;
        }
        if (ScriptRegistry::FindLibrary(library) || ScriptRegistry::Find(library))
        {
            ZM_CORE_ERROR("Plugin {}: the name {} is taken by a library or script class already", m_Name, library);
            return false;
        }
        // Written to the plugin's registry stage (PluginManager captures every registration of a loading plugin).
        ScriptRegistry::RegisterLibrary({ library, std::move(functions) });
        return true;
    }

    bool PluginContext::RegisterImporter(PluginAssetImporter importer)
    {
        if (!ValidName(importer.Name) || !importer.Import || importer.Extensions.empty())
        {
            ZM_CORE_ERROR("Plugin {}: an importer needs a name, extensions and an import function", m_Name);
            return false;
        }
        for (auto& extension : importer.Extensions)
        {
            extension = Lower(extension);
            if (extension.size() < 2 || extension[0] != '.')
            {
                ZM_CORE_ERROR("Plugin {}: the importer {}'s extension '{}' must start with a dot", m_Name, importer.Name, extension);
                return false;
            }
            auto claims = [&](const PluginAssetImporter& other) {
                return std::find(other.Extensions.begin(), other.Extensions.end(), extension) != other.Extensions.end();
            };
            if (std::any_of(PluginRegistry::GetImporters().begin(), PluginRegistry::GetImporters().end(), claims) ||
                std::any_of(m_Pending->Importers.begin(), m_Pending->Importers.end(), claims))
            {
                ZM_CORE_ERROR("Plugin {}: another importer imports {} already", m_Name, extension);
                return false;
            }
        }
        importer.Plugin = m_Name;
        m_Pending->Importers.push_back(std::move(importer));
        return true;
    }

    bool PluginContext::RegisterPanel(PluginPanel panel)
    {
        if (!ValidName(panel.Title) || !panel.Draw)
        {
            ZM_CORE_ERROR("Plugin {}: a panel needs a title and a draw function", m_Name);
            return false;
        }
        auto same = [&](const PluginPanel& p) { return p.Title == panel.Title; };
        if (std::any_of(PluginRegistry::GetPanels().begin(), PluginRegistry::GetPanels().end(), same) ||
            std::any_of(m_Pending->Panels.begin(), m_Pending->Panels.end(), same))
        {
            ZM_CORE_ERROR("Plugin {}: a panel titled {} exists already", m_Name, panel.Title);
            return false;
        }
        panel.Plugin = m_Name;
        m_Pending->Panels.push_back(std::move(panel));
        return true;
    }

    bool PluginContext::RegisterMenuItem(PluginMenuItem item)
    {
        if (!ValidName(item.Path) || !item.Action || item.Path.front() == '/' || item.Path.back() == '/')
        {
            ZM_CORE_ERROR("Plugin {}: a menu item needs a path (\"Group/Item\") and an action", m_Name);
            return false;
        }
        auto same = [&](const PluginMenuItem& m) { return m.Path == item.Path; };
        if (std::any_of(PluginRegistry::GetMenuItems().begin(), PluginRegistry::GetMenuItems().end(), same) ||
            std::any_of(m_Pending->MenuItems.begin(), m_Pending->MenuItems.end(), same))
        {
            ZM_CORE_ERROR("Plugin {}: the menu item {} exists already", m_Name, item.Path);
            return false;
        }
        item.Plugin = m_Name;
        m_Pending->MenuItems.push_back(std::move(item));
        return true;
    }

    // ------------------------------------------------------------------ registry
    const std::vector<PluginComponentType>& PluginRegistry::GetComponentTypes() { return Data().Components; }
    const PluginComponentType* PluginRegistry::FindComponentType(const std::string& name)
    {
        for (const auto& type : Data().Components)
            if (type.Name == name) return &type;
        return nullptr;
    }
    const std::vector<PluginSystem>& PluginRegistry::GetSystems() { return Data().Systems; }
    const std::vector<PluginAssetImporter>& PluginRegistry::GetImporters() { return Data().Importers; }
    const PluginAssetImporter* PluginRegistry::FindImporter(const std::filesystem::path& file)
    {
        const std::string extension = Lower(file.extension().string());
        if (extension.empty())
            return nullptr;
        for (const auto& importer : Data().Importers)
            if (std::find(importer.Extensions.begin(), importer.Extensions.end(), extension) != importer.Extensions.end())
                return &importer;
        return nullptr;
    }
    std::vector<PluginPanel>& PluginRegistry::GetPanels() { return Data().Panels; }
    const std::vector<PluginMenuItem>& PluginRegistry::GetMenuItems() { return Data().MenuItems; }
    uint64_t PluginRegistry::Generation() { return Data().Generation; }
    Scene* PluginRegistry::GetActiveScene() { return Data().ActiveScene; }
    void PluginRegistry::SetActiveScene(Scene* scene) { Data().ActiveScene = scene; }

    PluginComponentData PluginRegistry::MakeComponent(const std::string& type)
    {
        PluginComponentData data;
        if (const PluginComponentType* info = FindComponentType(type))
        {
            data.Type = type;
            for (const auto& field : info->Fields)
                data.Fields[field.Info.Name] = field.Default;
        }
        return data;
    }

    void PluginRegistry::TickSystems(Scene& scene, float deltaTime, bool editor)
    {
        auto& systems = Data().Systems;
        // By index and checked again each time: a system cannot unload a plugin, but it may register nothing either.
        for (size_t i = 0; i < systems.size(); ++i)
            if (!editor || systems[i].Editor)
                systems[i].Update(scene, deltaTime, systems[i].User);
    }

    bool PluginRegistry::RunImporter(const PluginAssetImporter& importer, const PluginImportRequest& request, PluginImportResult& result)
    {
        try
        {
            if (importer.Import(request, result, importer.User))
                return true;
            if (result.Error.empty())
                result.Error = "the importer failed";
        }
        catch (const std::exception& e)
        {
            result.Error = std::string("the importer threw: ") + e.what();
        }
        catch (...)
        {
            result.Error = "the importer threw an exception";
        }
        return false;
    }

    std::vector<std::string> PluginRegistry::GetConflicts(const PluginContext::Pending& pending)
    {
        std::vector<std::string> conflicts;
        for (const auto& c : pending.Components)
            if (FindComponentType(c.Name)) conflicts.push_back("component " + c.Name);
        for (const auto& s : pending.Systems)
            for (const auto& live : Data().Systems)
                if (live.Name == s.Name) conflicts.push_back("system " + s.Name);
        for (const auto& p : pending.Panels)
            for (const auto& live : Data().Panels)
                if (live.Title == p.Title) conflicts.push_back("panel " + p.Title);
        for (const auto& m : pending.MenuItems)
            for (const auto& live : Data().MenuItems)
                if (live.Path == m.Path) conflicts.push_back("menu item " + m.Path);
        for (const auto& i : pending.Importers)
            for (const auto& extension : i.Extensions)
                for (const auto& live : Data().Importers)
                    if (std::find(live.Extensions.begin(), live.Extensions.end(), extension) != live.Extensions.end())
                        conflicts.push_back("importer of " + extension);
        return conflicts;
    }

    void PluginRegistry::Commit(PluginContext::Pending& pending)
    {
        auto& d = Data();
        auto move = [](auto& from, auto& to) {
            for (auto& item : from) to.push_back(std::move(item));
            from.clear();
        };
        move(pending.Components, d.Components);
        move(pending.Systems, d.Systems);
        move(pending.Importers, d.Importers);
        move(pending.Panels, d.Panels);
        move(pending.MenuItems, d.MenuItems);
        ++d.Generation;
    }

    size_t PluginRegistry::RemovePlugin(const std::string& plugin)
    {
        auto& d = Data();
        auto mine = [&](const auto& item) { return item.Plugin == plugin; };
        size_t removed = std::erase_if(d.Components, mine) + std::erase_if(d.Systems, mine) + std::erase_if(d.Importers, mine) +
                         std::erase_if(d.Panels, mine) + std::erase_if(d.MenuItems, mine);
        ++d.Generation;
        return removed;
    }
}
