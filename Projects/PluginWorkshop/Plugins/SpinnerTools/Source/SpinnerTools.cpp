// SpinnerTools - the sample editor plugin (docs/Plugins.md); it depends on Spinner (SpinnerTools.zplugin) and is never
// part of an exported game ("Runtime": false). It adds:
//   - the panel "Spinners": the entities of the scene the editor shows that have a Spinner.Spin, with their speed;
//   - the menu item "Spinner/Double all speeds" (Plugins menu);
//   - an asset importer for GIMP palettes (.gpl): one material (.zmat) per colour, in a folder named after the palette.
#include <Zamin/Plugin/PluginAPI.h>
#include <Zamin/Renderer/MaterialAsset.h>
#include <Zamin/Scene/Components.h>
#include <Zamin/Scene/Entity.h>
#include <Zamin/Scene/Scene.h>
#include <Zamin/Core/Log.h>
#include <Zamin/Utils/FileSystem.h>

#include <imgui.h>

#include <cctype>
#include <sstream>
#include <string>

namespace {
    using namespace Zamin;

    void DrawSpinners(void*)
    {
        Scene* scene = PluginRegistry::GetActiveScene();
        if (!scene)
        {
            ImGui::TextDisabled("No scene");
            return;
        }
        if (!PluginRegistry::FindComponentType("Spinner.Spin"))
            ImGui::TextColored({ 1.0f, 0.6f, 0.3f, 1.0f }, "The Spinner plugin is not loaded");
        int count = 0;
        if (ImGui::BeginTable("spinners", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
        {
            ImGui::TableSetupColumn("Entity");
            ImGui::TableSetupColumn("Speed (deg/s)");
            ImGui::TableHeadersRow();
            auto view = scene->GetAllEntitiesWith<PluginComponentsComponent, TagComponent>();
            for (auto e : view)
                if (const PluginComponentData* spin = view.get<PluginComponentsComponent>(e).Find("Spinner.Spin"))
                {
                    ++count;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(view.get<TagComponent>(e).Tag.c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%.1f", spin->Get<float>("Speed", 0.0f));
                }
            ImGui::EndTable();
        }
        ImGui::Text("%d spinning entities", count);
    }

    void DoubleSpeeds(void*)
    {
        Scene* scene = PluginRegistry::GetActiveScene();
        if (!scene)
            return;
        int changed = 0;
        for (auto e : scene->GetAllEntitiesWith<PluginComponentsComponent>())
            if (PluginComponentData* spin = scene->GetRegistry().get<PluginComponentsComponent>(e).Find("Spinner.Spin"))
            {
                spin->Set("Speed", spin->Get<float>("Speed", 0.0f) * 2.0f);
                ++changed;
            }
        ZM_INFO("SpinnerTools: doubled the speed of {} spinners", changed);
    }

    std::string Slug(std::string text)
    {
        std::string out;
        for (char c : text)
            out += std::isalnum((unsigned char)c) ? c : (c == ' ' || c == '-' || c == '_') ? '_' : '\0';
        std::erase(out, '\0');
        return out.empty() ? std::string("Colour") : out;
    }

    // GIMP palette: "GIMP Palette", optional "Name:" / "Columns:" lines, '#' comments, then "R G B [name]" rows.
    bool ImportPalette(const PluginImportRequest& request, PluginImportResult& result, void*)
    {
        std::istringstream in(FileSystem::ReadTextFile(request.Source));
        std::string line;
        if (!std::getline(in, line) || line.rfind("GIMP Palette", 0) != 0)
        {
            result.Error = "not a GIMP palette (the first line is not \"GIMP Palette\")";
            return false;
        }
        std::string paletteName = request.Source.stem().string();
        const std::filesystem::path folder = request.Destination / Slug(paletteName);
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        int index = 0;
        while (std::getline(in, line))
        {
            if (line.empty() || line[0] == '#' || line.rfind("Name:", 0) == 0 || line.rfind("Columns:", 0) == 0)
                continue;
            std::istringstream row(line);
            int r = 0, g = 0, b = 0;
            if (!(row >> r >> g >> b) || r < 0 || g < 0 || b < 0 || r > 255 || g > 255 || b > 255)
            {
                result.Error = "a colour row is not \"R G B [name]\" with values 0-255: " + line;
                return false;
            }
            std::string name;
            std::getline(row >> std::ws, name);
            ++index;
            MaterialData material;
            material.Albedo = glm::vec4(float(r) / 255.0f, float(g) / 255.0f, float(b) / 255.0f, 1.0f);
            const std::filesystem::path file = folder / (Slug(name.empty() ? "Colour" + std::to_string(index) : name) + ".zmat");
            if (!MaterialSerializer::Serialize(material, file))
            {
                result.Error = "could not write " + file.string();
                return false;
            }
            result.Written.push_back(file);
        }
        if (result.Written.empty())
        {
            result.Error = "the palette has no colours";
            return false;
        }
        return true;
    }

    bool Startup(PluginContext& plugin)
    {
        if (!plugin.RegisterPanel({ "Spinners", &DrawSpinners }))
            return false;
        if (!plugin.RegisterMenuItem({ "Spinner/Double all speeds", &DoubleSpeeds }))
            return false;
        if (!plugin.RegisterImporter({ "GIMP palette", { ".gpl" }, "One material (.zmat) per colour of a GIMP palette", &ImportPalette }))
            return false;
        ZM_INFO("SpinnerTools {} started", plugin.GetVersion());
        return true;
    }

    void Shutdown(PluginContext&) { ZM_INFO("SpinnerTools stopped"); }
}

ZM_PLUGIN(Startup, Shutdown)
