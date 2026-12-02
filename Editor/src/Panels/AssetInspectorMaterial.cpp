// The material part of the asset inspector: a turning preview of the material and its editor.
#include "AssetInspectorPanel.h"
#include "../UI.h"
#include "VisualGraphLayout.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace Zamin {

    namespace fs = std::filesystem;

    static const ImVec4 s_MaterialErrorColor(0.95f, 0.45f, 0.4f, 1.0f);
    static const ImVec4 s_MaterialWarnColor(0.95f, 0.75f, 0.35f, 1.0f);
    static const ImVec4 s_MaterialOkColor(0.5f, 0.85f, 0.6f, 1.0f);

    static constexpr const char* s_ImageExtensions = ".png;.jpg;.jpeg;.bmp;.tga";

    void AssetInspectorPanel::DrawMaterial()
    {
        if (!m_MaterialLoaded)
        {
            m_MaterialLoaded = true;
            // The library's object - the one the scene draws with - so edits show everywhere at once.
            m_Material = MaterialLibrary::Load(m_Path);
            if (m_Material)
            {
                // What the file holds is "saved"; the object may still hold edits that were not saved.
                MaterialData onDisk;
                m_MaterialSaved = MaterialSerializer::Deserialize(m_Path, onDisk) ? onDisk : m_Material->GetData();
                m_MaterialEdit = m_Material->GetData();
                m_MaterialRevision = m_Material->GetRevision();
            }
        }
        if (!m_Material)
        {
            ImGui::Spacing();
            ImGui::TextColored(s_MaterialErrorColor, "%s", Tr(ICON_FA_TRIANGLE_EXCLAMATION "  Material yuklanmadi - konsolni tekshiring"));
            return;
        }
        SyncMaterial();

        ImGui::Spacing();
        DrawMaterialPreview();
        ImGui::Spacing();
        if (DrawMaterialFields())
            ApplyMaterialEdit();
        DrawMaterialSaveBar();
    }

    void AssetInspectorPanel::DrawPhysicsMaterial()
    {
        Ref<PhysicsMaterialAsset> asset = PhysicsMaterialLibrary::Load(m_Path);
        ImGui::Spacing();
        if (!asset)
        {
            ImGui::TextColored(s_MaterialErrorColor, "%s", Tr(ICON_FA_TRIANGLE_EXCLAMATION "  Fizik material yuklanmadi - konsolni tekshiring"));
            return;
        }
        ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.9f, 1.0f), "%s", Tr(ICON_FA_GEM "  Fizik material (2D kolliderlar sirti)"));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%s", Tr("Box / Circle / Polygon / Edge Collider 2D va Tilemap shu faylni tanlasa, o'z qiymatlari o'rniga shular "
                            "ishlatiladi. O'zgarishlar darhol (o'yin davomida ham) qo'llanadi va faylga saqlanadi."));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        PhysicsMaterialData d = asset->GetData();
        bool changed = false;
        if (UI::BeginPropertyGrid("##physicsMaterial"))
        {
            UI::PropertyHeader("Sirt");
            changed |= UI::PropertyFloat("Ishqalanish", d.Friction, 0.01f, 0.0f, 10.0f, "%.2f");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                UI::Tooltip("0 - muzdek sirpanchiq, 1 va undan katta - yopishqoq");
            changed |= UI::PropertySlider("Sakrash", d.Restitution, 0.0f, 1.0f);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                UI::Tooltip("0 - sakramaydi, 1 - qanday tezlikda kelsa, shunday qaytadi");
            changed |= UI::PropertyFloat("Sakrash chegarasi", d.RestitutionThreshold, 0.01f, 0.0f, 100.0f, "%.2f");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                UI::Tooltip("Bundan sekinroq urilishlar (birlik/soniya) sakramaydi");
            changed |= UI::PropertyFloat("Zichlik", d.Density, 0.01f, 0.0f, 1000.0f, "%.2f");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                UI::Tooltip("Massa = zichlik x yuza (dinamik jismlar). Edge collider'larda ishlatilmaydi");
            UI::PropertyHeader("Qo'shilish", "Ikki kollider tekkanda ularning qiymatlari qanday birlashadi. Ikkisi har xil usul "
                                             "so'rasa, ro'yxatda pastrog'i yutadi (Eng kattasi > Ko'paytma > Eng kichigi > O'rtacha > Standart)");
            const char* modes[5];
            for (int i = 0; i < 5; i++)
                modes[i] = PhysicsMaterial::GetCombineName((PhysicsCombine)i);
            int friction = (int)d.FrictionCombine, restitution = (int)d.RestitutionCombine;
            if (UI::PropertyCombo("Ishqalanish", friction, modes, 5)) { d.FrictionCombine = (PhysicsCombine)friction; changed = true; }
            if (UI::PropertyCombo("Sakrash", restitution, modes, 5)) { d.RestitutionCombine = (PhysicsCombine)restitution; changed = true; }
            UI::EndPropertyGrid();
        }
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%s", Tr(ICON_FA_CIRCLE_INFO "  Standart: ishqalanish sqrt(a*b), sakrash max(a, b) (Box2D)"));
        ImGui::PopTextWrapPos();
        if (changed)
        {
            asset->SetData(d); // every collider using it, also in the running game
            m_PhysicsMaterialUnsaved = true;
        }
        if (m_PhysicsMaterialUnsaved && !ImGui::IsAnyItemActive())
        {
            m_PhysicsMaterialUnsaved = false;
            if (!PhysicsMaterial::Save(m_Path, asset->GetData()))
                ZM_ERROR("Physics material not saved: {}", m_Path.string());
        }
    }

    void AssetInspectorPanel::SyncMaterial()
    {
        if (!m_Material || m_Material->GetRevision() == m_MaterialRevision)
            return;
        // Changed elsewhere - its file was read again (edited outside the editor, version control):
        // that is what is saved now. Edits made here stay on top of it.
        bool edited = !(m_MaterialEdit == m_MaterialSaved);
        m_MaterialSaved = m_Material->GetData();
        if (!edited)
            m_MaterialEdit = m_MaterialSaved;
        else
            m_Material->SetData(m_MaterialEdit);
        m_MaterialRevision = m_Material->GetRevision();
    }

    void AssetInspectorPanel::ApplyMaterialEdit()
    {
        if (!m_Material)
            return;
        m_Material->SetData(m_MaterialEdit);
        m_MaterialRevision = m_Material->GetRevision();
    }

    bool AssetInspectorPanel::SaveMaterial()
    {
        if (!m_Material)
            return false;
        PendingEdits edits = CaptureEdits();
        edits.Type = AssetType::Material;
        bool saved = ApplyEdits(edits, true);
        if (saved)
            m_MaterialSaved = m_MaterialEdit;
        m_MaterialRevision = m_Material->GetRevision();
        return saved;
    }

    void AssetInspectorPanel::RevertMaterial()
    {
        if (!m_Material)
            return;
        m_MaterialEdit = m_MaterialSaved;
        ApplyMaterialEdit();
    }

    // ------------------------------------------------------------------ preview
    void AssetInspectorPanel::DrawMaterialPreview()
    {
        float dt = ImGui::GetIO().DeltaTime;
        if (m_MaterialAutoRotate && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            m_MaterialView.Yaw += dt * 0.5f;

        MaterialPreview::Settings settings = m_MaterialView;
        settings.Environment = nullptr;
        bool sceneLight = false;
        if (m_MaterialSceneLight && GetSceneLighting)
            sceneLight = GetSceneLighting(settings);

        float availX = ImGui::GetContentRegionAvail().x;
        uint32_t width = (uint32_t)std::clamp(availX, 64.0f, 1024.0f);
        uint32_t height = (uint32_t)std::clamp(availX * 0.62f, 96.0f, 300.0f);
        uint32_t texture = m_MaterialPreview.Render(m_Material->GetMaterial(), width, height, settings);
        if (!texture)
            return;

        ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::Image((ImTextureID)(uintptr_t)texture, ImVec2((float)width, (float)height), ImVec2(0, 1), ImVec2(1, 0));
        // Drag: turn the object, wheel: zoom, double click: back to the start view.
        ImGui::SetCursorScreenPos(pos);
        ImGui::InvisibleButton("##materialView", ImVec2((float)width, (float)height));
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))
        {
            ImVec2 delta = ImGui::GetIO().MouseDelta;
            m_MaterialView.Yaw += delta.x * 0.01f;
            m_MaterialView.Pitch = std::clamp(m_MaterialView.Pitch + delta.y * 0.01f, -1.5f, 1.5f);
        }
        if (ImGui::IsItemHovered())
        {
            float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f)
                m_MaterialView.Zoom = std::clamp(m_MaterialView.Zoom * std::pow(0.88f, wheel), 0.4f, 3.0f);
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                m_MaterialView.Yaw = 0.5f;
                m_MaterialView.Pitch = 0.2f;
                m_MaterialView.Zoom = 1.0f;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
                UI::Tooltip("Sudrang: aylantirish, g'ildirak: yaqinlashtirish, ikki marta bosing: boshlang'ich ko'rinish");
        }

        // Controls under the view: auto rotate, background, shape, lighting.
        auto toggle = [](const char* icon, bool& value, const char* tooltip) {
            bool on = value;
            if (on)
                ImGui::PushStyleColor(ImGuiCol_Button, UI::AccentU32(0.6f));
            if (ImGui::Button(icon, ImVec2(ImGui::GetFrameHeight(), 0)))
                value = !value;
            if (on)
                ImGui::PopStyleColor();
            if (ImGui::IsItemHovered())
                UI::Tooltip(tooltip);
        };
        toggle(ICON_FA_ROTATE "##materialRotate", m_MaterialAutoRotate, Tr("Avtomatik aylantirish"));
        ImGui::SameLine();
        toggle(ICON_FA_IMAGE "##materialBackground", m_MaterialView.Background, Tr("Orqa fon (osmon)"));
        if (m_Material->GetMaterial().BlendMode != MaterialBlendMode::Opaque)
        {
            ImGui::SameLine();
            toggle(ICON_FA_CHESS_BOARD "##materialChecker", m_MaterialView.Checker,
                   Tr("Shaxmat devor: obyekt orqasida - shaffof va kesilgan joylar yaxshi ko'rinadi"));
        }

        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::clamp(ImGui::GetContentRegionAvail().x * 0.4f, 70.0f, 110.0f));
        const char* shape = Tr(MaterialPreview::GetShapeName(m_MaterialView.PreviewShape));
        if (ImGui::BeginCombo("##materialShape", shape))
        {
            for (int i = 0; i <= (int)MaterialPreview::Shape::Cylinder; i++)
            {
                auto s = (MaterialPreview::Shape)i;
                if (ImGui::Selectable(Tr(MaterialPreview::GetShapeName(s)), s == m_MaterialView.PreviewShape))
                    m_MaterialView.PreviewShape = s;
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            UI::Tooltip("Ko'rinish shakli");

        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        const char* lighting[] = { Tr(ICON_FA_SUN "  Osmon"), Tr(ICON_FA_EARTH_ASIA "  Sahna HDRI") };
        int light = m_MaterialSceneLight ? 1 : 0;
        if (UI::TrCombo("##materialLight", &light, lighting, 2))
            m_MaterialSceneLight = light == 1;
        if (ImGui::IsItemHovered())
            UI::Tooltip(m_MaterialSceneLight && !sceneLight ? "Ochiq sahnada HDRI muhit xaritasi yo'q - osmon gradienti ishlatilmoqda"
                                                            : "Yoritish: osmon gradienti yoki ochiq sahnaning HDRI xaritasi (IBL)");
    }

    // ------------------------------------------------------------------ fields
    bool AssetInspectorPanel::DrawMaterialFields()
    {
        bool changed = false;
        MaterialData& d = m_MaterialEdit;
        const Material& live = m_Material->GetMaterial();
        auto texture = [&](const char* label, std::string& path, const Ref<Texture2D>& loaded, const char* tooltip) {
            UI::AssetPathOptions options;
            options.PreviewTexture = loaded ? loaded->GetRendererID() : 0;
            options.Missing = !path.empty() && !loaded;
            options.Tooltip = tooltip;
            changed |= UI::PropertyAssetPath(label, path, s_ImageExtensions, ICON_FA_FILE_IMAGE, options);
        };

        if (!UI::BeginPropertyGrid("##materialFields"))
            return false;

        UI::PropertyHeader("Sirt turi");
        changed |= UI::PropertyMaterialSurface(d);

        UI::PropertyHeader("Asosiy rang");
        changed |= UI::PropertyColor4("Rang (albedo)", d.Albedo);
        texture(Tr("Tekstura"), d.AlbedoMap, live.AlbedoMap, Tr("Asosiy rang teksturasi (rang bilan ko'paytiriladi)"));

        if (d.Shader == MaterialShader::Lit)
        {
            UI::PropertyHeader("Sirt");
            changed |= UI::PropertySlider("Metallik", d.Metallic, 0.0f, 1.0f);
            GraphLayout::RecordKey("material/metallic");
            changed |= UI::PropertySlider("G'adir-budurlik", d.Roughness, 0.0f, 1.0f);
            GraphLayout::RecordKey("material/roughness");
            texture("Metal/Roughness", d.MetalRoughMap, live.MetalRoughMap,
                    Tr("glTF tartibi: G kanal - g'adir-budurlik, B kanal - metallik (qiymatlar shu bilan ko'paytiriladi)"));
            texture("Normal map", d.NormalMap, live.NormalMap, Tr("Sirt notekisligi (tangent-space normal map)"));
            if (!d.NormalMap.empty())
                changed |= UI::PropertySlider("Normal kuchi", d.NormalStrength, 0.0f, 3.0f);
        }

        UI::PropertyHeader("Nurlanish");
        changed |= UI::PropertyEmission("Nurlanish", d.Emission, d.EmissionStrength);
        bool hadEmissiveMap = !d.EmissiveMap.empty();
        texture(Tr("Nurlanish map"), d.EmissiveMap, live.EmissiveMap, Tr("Nurlanish rangi x kuch shu tekstura bilan ko'paytiriladi "
                                                                  "(nurlanish o'chiq bo'lsa, tekstura berilganda oq x 1 bo'ladi)"));
        if (!hadEmissiveMap && !d.EmissiveMap.empty())
            EnableEmissionForMap(d); // else the new map would show nothing

        UI::PropertyHeader("UV");
        changed |= UI::PropertyFloat2("Takrorlash (tekstura)", d.Tiling, 0.05f);
        changed |= UI::PropertyFloat2("Siljish", d.Offset, 0.01f);
        UI::EndPropertyGrid();
        return changed;
    }

    void AssetInspectorPanel::DrawMaterialSaveBar()
    {
        bool dirty = HasUnsavedMaterial();
        ImGui::Spacing();
        ImGui::BeginDisabled(!dirty);
        if (dirty)
            ImGui::PushStyleColor(ImGuiCol_Button, UI::AccentU32(0.75f));
        if (ImGui::Button(Tr(ICON_FA_FLOPPY_DISK "  Saqlash")))
            SaveMaterial();
        GraphLayout::RecordKey("material/save");
        if (dirty)
            ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button(Tr(ICON_FA_ROTATE_LEFT "  Bekor qilish")))
            RevertMaterial();
        GraphLayout::RecordKey("material/revert");
        if (GraphLayout::Recording())
        {
            GraphLayout::RecordValue("material/roughness", double(m_MaterialEdit.Roughness));
            GraphLayout::RecordValue("material/metallic", double(m_MaterialEdit.Metallic));
            GraphLayout::RecordValue("material/unsaved", dirty ? 1.0 : 0.0);
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            UI::Tooltip("Faylda saqlangan qiymatlarga qaytarish");
        if (dirty)
        {
            ImGui::SameLine();
            ImGui::TextColored(s_MaterialWarnColor, "%s", Tr(ICON_FA_CIRCLE "  saqlanmagan o'zgarishlar"));
        }
        if (!m_Status.empty() && ImGui::GetTime() - m_StatusTime < 5.0)
            ImGui::TextColored(m_StatusError ? s_MaterialErrorColor : s_MaterialOkColor, "%s  %s",
                               m_StatusError ? ICON_FA_TRIANGLE_EXCLAMATION : ICON_FA_CIRCLE_CHECK, m_Status.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", Tr(ICON_FA_CIRCLE_INFO "  O'zgarishlar sahnada darhol ko'rinadi (shu materialni ishlatadigan hamma obyektlarda); "
                           "faylga 'Saqlash' bilan yoziladi."));
        ImGui::PopStyleColor();
    }

}
