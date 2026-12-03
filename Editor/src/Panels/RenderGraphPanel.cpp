#include "RenderGraphPanel.h"
#include "VisualGraphLayout.h"
#include <Zamin/Editor/EditorLanguage.h>
#include <Zamin/ImGui/Icons.h>
#include <Zamin/Renderer/RenderGraph.h>
#include <Zamin/Renderer/Renderer.h>
#include <Zamin/Renderer/Renderer3D.h>
#include <imgui.h>
#include <algorithm>
#include <cstdlib>
#include <format>
#include <string>
#include <vector>

namespace Zamin {
    namespace {
        struct State
        {
            bool Open = std::getenv("ZAMIN_EDITOR_RENDER_GRAPH") != nullptr;
            std::string Graph = "Viewport";
            std::string Resource;
            uint32_t Attachment = 0;
            int Mode = 0;
            float Exposure = 1.0f;
            bool ShowCulled = true;
            bool ViewFromEnvironment = std::getenv("ZAMIN_EDITOR_RENDER_GRAPH_VIEW") != nullptr;
        };
        State& S()
        {
            static State s;
            return s;
        }

        std::string MiB(uint64_t bytes) { return std::format("{:.2f} MiB", double(bytes) / 1048576.0); }

        bool IsDepth(FramebufferTextureFormat f) { return f == FramebufferTextureFormat::DEPTH24STENCIL8 || f == FramebufferTextureFormat::DEPTH32F; }

        std::string Formats(const RenderGraphTargetDesc& d)
        {
            std::string text;
            for (uint32_t i = 0; i < d.AttachmentCount; i++)
                text += (i ? " + " : "") + std::string(GetFramebufferFormatName(d.Attachments[i]));
            return text;
        }

        // The attachments a viewer can show: colour 0.., then the depth (RenderGraphDebug::DepthAttachment).
        std::vector<std::pair<uint32_t, std::string>> Attachments(const RenderGraphTargetDesc& d)
        {
            std::vector<std::pair<uint32_t, std::string>> out;
            uint32_t color = 0;
            for (uint32_t i = 0; i < d.AttachmentCount; i++)
                if (IsDepth(d.Attachments[i]))
                    out.push_back({ RenderGraphDebug::DepthAttachment, std::format("{} ({})", Tr("Chuqurlik"), GetFramebufferFormatName(d.Attachments[i])) });
                else
                {
                    out.push_back({ color, std::format("{} {} ({})", Tr("Rang"), color, GetFramebufferFormatName(d.Attachments[i])) });
                    color++;
                }
            return out;
        }

        void ApplyView(State& s)
        {
            if (s.Resource.empty())
                RenderGraphDebug::ClearView();
            else
                RenderGraphDebug::SetView(s.Graph, s.Resource, s.Attachment, (RenderGraphDebug::ViewMode)s.Mode, s.Exposure);
        }

        // ZAMIN_EDITOR_RENDER_GRAPH_VIEW=<graph>/<target>[/<attachment: 0.. or depth>][/motion|alpha]: the viewer's choice.
        void ViewFromEnvironment(State& s)
        {
            if (!s.ViewFromEnvironment)
                return;
            s.ViewFromEnvironment = false;
            std::string text = std::getenv("ZAMIN_EDITOR_RENDER_GRAPH_VIEW");
            std::vector<std::string> parts;
            for (size_t start = 0;;)
            {
                const size_t slash = text.find('/', start);
                parts.push_back(text.substr(start, slash == std::string::npos ? std::string::npos : slash - start));
                if (slash == std::string::npos) break;
                start = slash + 1;
            }
            if (parts.size() < 2)
                return;
            s.Graph = parts[0];
            s.Resource = parts[1];
            s.Attachment = parts.size() > 2 ? (parts[2] == "depth" ? RenderGraphDebug::DepthAttachment : (uint32_t)std::atoi(parts[2].c_str())) : 0;
            if (parts.size() > 3)
                s.Mode = parts[3] == "motion" ? (int)RenderGraphDebug::ViewMode::Motion : parts[3] == "alpha" ? (int)RenderGraphDebug::ViewMode::Alpha
                                                                                                              : 0;
            ApplyView(s);
        }

        void DrawPasses(const RenderGraphSnapshot& g, State& s)
        {
            std::vector<const RenderGraphSnapshot::Pass*> rows;
            for (const auto& p : g.Passes)
                if (s.ShowCulled || !p.Culled)
                    rows.push_back(&p);
            std::stable_sort(rows.begin(), rows.end(), [](const auto* a, const auto* b) {
                return (a->Order < 0 ? 1 << 30 : a->Order) < (b->Order < 0 ? 1 << 30 : b->Order);
            });
            auto names = [&](const std::vector<uint32_t>& list) {
                std::string text;
                for (uint32_t r : list)
                    if (r < g.Resources.size())
                        text += (text.empty() ? "" : ", ") + g.Resources[r].Name;
                return text.empty() ? std::string("-") : text;
            };
            const float height = std::max(140.0f, ImGui::GetContentRegionAvail().y * 0.42f);
            if (ImGui::BeginTable("###passes", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable,
                                  ImVec2(0, height)))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 28);
                ImGui::TableSetupColumn(Tr("Render o'tishi"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
                ImGui::TableSetupColumn(Tr("O'qiydi"), ImGuiTableColumnFlags_WidthStretch, 1.6f);
                ImGui::TableSetupColumn(Tr("Yozadi"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
                ImGui::TableSetupColumn(Tr("Keyingi to'siq"), ImGuiTableColumnFlags_WidthStretch, 0.9f);
                ImGui::TableSetupColumn("GPU ms", ImGuiTableColumnFlags_WidthFixed, 62);
                ImGui::TableSetupColumn("CPU ms", ImGuiTableColumnFlags_WidthFixed, 62);
                ImGui::TableHeadersRow();
                for (const auto* p : rows)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    if (p->Culled)
                        ImGui::TextDisabled("-");
                    else
                        ImGui::Text("%d", p->Order + 1);
                    ImGui::TableSetColumnIndex(1);
                    if (p->Compute)
                    {
                        // A compute pass: a gear before its name.
                        ImGui::TextColored(ImVec4(0.45f, 0.75f, 1.0f, 1.0f), ICON_FA_GEARS);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s", Tr("Compute o'tishi: buferlar va tasvirlarni shader'da yozadi; uning natijasini o'qiydigan o'tishlar "
                                                       "uchun graf undan keyin glMemoryBarrier qo'yadi"));
                        GraphLayout::RecordValue("rendergraph/pass-compute/" + p->Name, 1.0);
                        ImGui::SameLine(0.0f, 4.0f);
                    }
                    if (p->Culled)
                        ImGui::TextDisabled("%s", std::format("{}  ({})", p->Name, Tr("olib tashlangan")).c_str());
                    else
                        ImGui::TextUnformatted(p->Name.c_str());
                    if (p->SideEffect && ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s", Tr("Hech kim o'qimasa ham ishlaydi (o'qib olish, debug)"));
                    GraphLayout::RecordKey("pass/" + p->Name);
                    if (!p->Culled)
                    {
                        GraphLayout::RecordValue("rendergraph/pass-gpu-timed/" + p->Name, p->Timing.GPUSamples > 0 ? 1.0 : 0.0);
                        GraphLayout::RecordValue("rendergraph/pass-barrier/" + p->Name, p->Barriers ? GetRenderGraphBarrierNames(p->Barriers) : std::string());
                    }
                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextDisabled("%s", names(p->Reads).c_str());
                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextUnformatted(names(p->Writes).c_str());
                    ImGui::TableSetColumnIndex(4);
                    if (!p->Culled && p->Barriers)
                    {
                        ImGui::TextUnformatted(GetRenderGraphBarrierNames(p->Barriers).c_str());
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s", Tr("Bu o'tishdan keyingi glMemoryBarrier bitlari: u yozgan buferlar va tasvirlarni keyingi o'tishlar "
                                                       "qanday o'qishiga qarab"));
                    }
                    else
                        ImGui::TextDisabled("-");
                    ImGui::TableSetColumnIndex(5);
                    if (!p->Culled && p->Timing.GPUSamples)
                        ImGui::Text("%.3f", p->Timing.GPUMilliseconds);
                    else
                        ImGui::TextDisabled("-");
                    ImGui::TableSetColumnIndex(6);
                    if (!p->Culled)
                        ImGui::Text("%.3f", p->Timing.CPUMilliseconds);
                    else
                        ImGui::TextDisabled("-");
                }
                ImGui::EndTable();
            }
        }

        void DrawResources(const RenderGraphSnapshot& g, State& s)
        {
            const float height = std::max(120.0f, ImGui::GetContentRegionAvail().y * 0.4f);
            if (ImGui::BeginTable("###targets", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable,
                                  ImVec2(0, height)))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn(Tr("Nishon"), ImGuiTableColumnFlags_WidthStretch, 1.3f);
                ImGui::TableSetupColumn(Tr("O'lcham"), ImGuiTableColumnFlags_WidthFixed, 78);
                ImGui::TableSetupColumn(Tr("Format"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
                ImGui::TableSetupColumn(Tr("Framebuffer"), ImGuiTableColumnFlags_WidthFixed, 86);
                ImGui::TableSetupColumn(Tr("Yashash"), ImGuiTableColumnFlags_WidthFixed, 60);
                ImGui::TableSetupColumn("MiB", ImGuiTableColumnFlags_WidthFixed, 52);
                ImGui::TableHeadersRow();
                for (const auto& r : g.Resources)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::PushID(r.Name.c_str());
                    const bool selected = s.Resource == r.Name;
                    if (ImGui::Selectable(r.Name.c_str(), selected, ImGuiSelectableFlags_SpanAllColumns))
                    {
                        s.Resource = r.Name;
                        if (r.Buffer)
                            RenderGraphDebug::ClearView(); // a buffer is no picture: the viewer says so
                        else
                        {
                            const auto list = Attachments(r.Desc);
                            s.Attachment = list.empty() ? 0 : list.front().first;
                            if (s.Attachment == RenderGraphDebug::DepthAttachment || r.Name.find("Velocity") == std::string::npos)
                                s.Mode = 0;
                            else
                                s.Mode = (int)RenderGraphDebug::ViewMode::Motion;
                            ApplyView(s);
                        }
                    }
                    GraphLayout::RecordKey("target/" + r.Name);
                    ImGui::PopID();
                    ImGui::TableSetColumnIndex(1);
                    if (r.Buffer)
                        ImGui::Text("%.1f KiB", double(r.BufferDesc.Bytes) / 1024.0);
                    else
                        ImGui::Text("%ux%u", r.Desc.Width, r.Desc.Height);
                    ImGui::TableSetColumnIndex(2);
                    if (r.Buffer)
                        ImGui::TextUnformatted(std::format("{} ({})", Tr("bufer"), GetBufferFormatName(r.BufferDesc.Format)).c_str());
                    else
                        ImGui::TextUnformatted(Formats(r.Desc).c_str());
                    ImGui::TableSetColumnIndex(3);
                    if (r.Imported)
                        ImGui::TextDisabled("%s", Tr("tashqi"));
                    else if (r.Physical < 0)
                        ImGui::TextDisabled("%s", Tr("yaratilmagan"));
                    else
                        ImGui::Text(r.Buffer ? "B#%d" : "#%d", r.Physical + 1);
                    ImGui::TableSetColumnIndex(4);
                    if (r.FirstPass >= 0)
                        ImGui::Text("%d-%d", r.FirstPass + 1, r.LastPass + 1);
                    else
                        ImGui::TextDisabled("-");
                    ImGui::TableSetColumnIndex(5);
                    ImGui::Text("%.2f", double(r.Bytes) / 1048576.0);
                }
                ImGui::EndTable();
                GraphLayout::RecordKey("targets");
            }
        }

        void DrawViewer(const RenderGraphSnapshot& g, State& s)
        {
            ImGui::SeparatorText(Tr(ICON_FA_EYE "  Oraliq nishonni ko'rish"));
            const RenderGraphSnapshot::Resource* resource = nullptr;
            for (const auto& r : g.Resources)
                if (r.Name == s.Resource)
                    resource = &r;
            if (!resource)
            {
                ImGui::TextDisabled("%s", Tr("Ro'yxatdan nishonni tanlang: uni oxirgi yozgan o'tishdan keyingi holati shu yerda ko'rinadi"));
                return;
            }
            if (resource->Buffer)
            {
                ImGui::TextDisabled("%s", Tr("Bu bufer (rasm emas): uni o'qigan o'tishlar ro'yxatda; yorug'lik klasterlarini \"Light cluster heatmap\" nishoni ko'rsatadi"));
                return;
            }
            const auto list = Attachments(resource->Desc);
            std::string current;
            for (const auto& [index, label] : list)
                if (index == s.Attachment)
                    current = label;
            ImGui::SetNextItemWidth(180);
            if (ImGui::BeginCombo("###attachment", current.c_str()))
            {
                for (const auto& [index, label] : list)
                    if (ImGui::Selectable(label.c_str(), index == s.Attachment))
                    {
                        s.Attachment = index;
                        ApplyView(s);
                    }
                ImGui::EndCombo();
            }
            GraphLayout::RecordKey("attachment");
            ImGui::SameLine();
            const char* modes[] = { Tr("Avtomatik"), Tr("Rang"), Tr("Alfa"), Tr("Harakat vektorlari") };
            ImGui::SetNextItemWidth(150);
            if (ImGui::Combo("###mode", &s.Mode, modes, IM_ARRAYSIZE(modes)))
                ApplyView(s);
            GraphLayout::RecordKey("mode");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(120);
            if (ImGui::SliderFloat("###exposure", &s.Exposure, 0.05f, 8.0f, Tr("Ekspozitsiya %.2f"), ImGuiSliderFlags_Logarithmic))
                ApplyView(s);
            GraphLayout::RecordKey("exposure");
            const uint32_t texture = RenderGraphDebug::GetViewTexture();
            const bool fresh = texture && RenderGraphDebug::GetViewGraph() == s.Graph && RenderGraphDebug::GetViewResource() == s.Resource;
            GraphLayout::RecordValue("rendergraph/view-texture", fresh ? 1.0 : 0.0);
            GraphLayout::RecordValue("rendergraph/view-target", s.Resource);
            if (!fresh)
            {
                ImGui::TextDisabled("%s", Tr("Hali yozilmagan (keyingi kadrda ko'rinadi)"));
                return;
            }
            ImGui::TextDisabled("%s", TrFormat("{}x{}, yozgan o'tish: {}", RenderGraphDebug::GetViewWidth(), RenderGraphDebug::GetViewHeight(),
                                               RenderGraphDebug::GetViewPass())
                                          .c_str());
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float w = float(RenderGraphDebug::GetViewWidth()), h = float(RenderGraphDebug::GetViewHeight());
            const float scale = std::max(0.05f, std::min(avail.x / std::max(1.0f, w), std::max(160.0f, avail.y - 4.0f) / std::max(1.0f, h)));
            ImGui::Image((ImTextureID)(uintptr_t)texture, ImVec2(w * scale, h * scale), ImVec2(0, 1), ImVec2(1, 0));
            GraphLayout::RecordKey("viewer");
            // The local shadow atlas: each shadowed light's tiles outlined (yellow: drawn this frame, cyan: kept).
            if (s.Resource.starts_with("Local shadow atlas") && Renderer3D::GetLocalShadowAtlasSize() == uint32_t(w))
            {
                const ImVec2 min = ImGui::GetItemRectMin();
                ImDrawList* draw = ImGui::GetWindowDrawList();
                uint32_t blocks = 0;
                for (const auto& l : Renderer3D::GetLastLocalShadows())
                {
                    if (!l.Shadowed)
                        continue;
                    const ImVec2 a(min.x + float(l.Block.X) * scale, min.y + (h - float(l.Block.Y + l.Block.Height)) * scale);
                    const ImVec2 b(a.x + float(l.Block.Width) * scale, a.y + float(l.Block.Height) * scale);
                    draw->AddRect(a, b, l.Cached ? IM_COL32(80, 220, 255, 255) : IM_COL32(255, 220, 60, 255));
                    blocks++;
                }
                GraphLayout::RecordValue("rendergraph/local-atlas-blocks", double(blocks));
            }
        }
    }

    namespace {
        // Clustered lights and occlusion culling: the switches, the debug overlays and the last frame's numbers.
        void DrawLargeScene()
        {
            const bool open = ImGui::CollapsingHeader(Tr("Yorug'lik klasterlari va okklyuziya###largescene"));
            GraphLayout::RecordKey("largescene");
            if (!open)
                return;
            bool occlusion = Renderer3D::IsOcclusionCullingEnabled();
            if (ImGui::Checkbox(Tr("Okklyuziya bo'yicha kesish###occlusion"), &occlusion))
                Renderer3D::SetOcclusionCulling(occlusion);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Tr("Avval o'tgan kadrda ko'ringan obyektlar chiziladi, ularning chuqurlik piramidasi qolganlarini tekshiradi: "
                                           "hech bir piksel ko'rsata olmaydigan obyekt chizilmaydi"));
            GraphLayout::RecordKey("occlusion");
            ImGui::SameLine();
            bool gpu = Renderer3D::IsGPUOcclusionEnabled();
            ImGui::BeginDisabled(!Renderer3D::IsGPUOcclusionSupported()); // (off: it can be ticked again)
            if (ImGui::Checkbox(Tr("GPU'da tekshirish###occlusion-gpu"), &gpu))
                Renderer3D::SetGPUOcclusion(gpu);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", Renderer3D::IsGPUOcclusionSupported()
                                            ? Tr("Piramida va test compute o'tishlarida: ikkinchi bosqich indirect chizishlar bilan, CPU natijani kutmaydi. "
                                                 "O'chirilsa piramida CPU'ga o'qiladi (kadr o'rtasida GPU kutiladi)")
                                            : Tr("Bu kontekstda compute shader'lar yo'q: piramida CPU'ga o'qiladi"));
            GraphLayout::RecordKey("occlusion-gpu");
            ImGui::SameLine();
            bool heatmap = Renderer3D::IsLightClusterOverlay();
            if (ImGui::Checkbox(Tr("Klasterlar issiqlik xaritasi###heatmap"), &heatmap))
                Renderer3D::SetLightClusterOverlay(heatmap);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Tr("Har piksel klasteridagi yorug'liklar soni: to'q ko'k - bitta, qizil - 32 va undan ko'p; qora - hech biri"));
            GraphLayout::RecordKey("heatmap");
            ImGui::SameLine();
            bool overlay = Renderer3D::IsOcclusionOverlay();
            if (ImGui::Checkbox(Tr("Okklyuziya qutilari###occlusion-overlay"), &overlay))
                Renderer3D::SetOcclusionOverlay(overlay);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Tr("Tekshirilgan obyektlarning qutilari: qizil - yashirilgan (chizilmadi), yashil - ko'rindi"));
            GraphLayout::RecordKey("occlusion-overlay");
            bool clusterGPU = Renderer3D::IsGPULightClustersEnabled();
            const bool clusterGPUSupported = Renderer3D::IsGPULightClustersSupported();
            ImGui::BeginDisabled(!clusterGPUSupported);
            if (ImGui::Checkbox(Tr("Klasterlarni GPU'da qurish###cluster-gpu"), &clusterGPU))
                Renderer3D::SetGPULightClusters(clusterGPU);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", clusterGPUSupported
                                            ? Tr("Har klaster yorug'liklar ro'yxati \"Light cluster build\" compute o'tishida tuziladi (CPU bilan bir xil ro'yxatlar). "
                                                 "O'chirilsa CPU quradi")
                                            : Tr("Bu kontekstda compute shader'lar yo'q: klasterlarni CPU quradi"));
            GraphLayout::RecordKey("cluster-gpu");
            const RenderStatistics& stats = Renderer::GetStats();
            ImGui::TextDisabled("%s", TrFormat("Yorug'liklar: {} ta, {} tasi ko'rinishda; klasterda eng ko'pi {}, havolalar {}, tashlab ketilgan {}  |  {:.2f} ms",
                                               stats.LocalLights, stats.ClusteredLights, stats.LightClusterMax, stats.LightClusterReferences,
                                               stats.LightClusterOverflow, stats.LightClusterMilliseconds)
                                          .c_str());
            ImGui::TextDisabled("%s", TrFormat("Okklyuziya: {} nomzod, {} to'suvchi, {} tekshirildi, {} yashirildi, {} proksi yashirildi  |  {:.2f} ms",
                                               stats.OcclusionCandidates, stats.OcclusionOccluders, stats.OcclusionTested, stats.OcclusionCulled,
                                               stats.OcclusionCulledProxies, stats.OcclusionMilliseconds)
                                          .c_str());
            if (stats.LightClusterGPUBuilds)
                ImGui::TextDisabled("%s", Tr("Klasterlar GPU'da qurildi; ularning soni 1-2 kadr kechikadi (asinxron o'qish)"));
            if (stats.OcclusionGPUScenes)
                ImGui::TextDisabled("%s", TrFormat("GPU testi: {} indirect chizish; yashirilganlar soni {} kadr kechikadi (asinxron o'qish)",
                                                   stats.OcclusionIndirectDraws, stats.OcclusionLatency)
                                              .c_str());
            else if (stats.OcclusionCandidates)
                ImGui::TextDisabled("%s", Tr("Piramida CPU'ga o'qildi (kadr o'rtasida GPU kutildi)"));
            if (stats.LocalShadowCandidates)
                ImGui::TextDisabled("%s", TrFormat("Lokal soyalar: {} / {} yorug'lik ({} tasi qoldi, {} tasi saqlangan), {} ko'rinish, {} chizish  |  {:.2f} ms",
                                                   stats.LocalShadowLights, stats.LocalShadowCandidates, stats.LocalShadowSkipped, stats.LocalShadowCached,
                                                   stats.LocalShadowViews, stats.LocalShadowCasters, stats.LocalShadowMilliseconds)
                                              .c_str());
            GraphLayout::RecordValue("rendergraph/local-shadow-lights", double(stats.LocalShadowLights));
            GraphLayout::RecordValue("rendergraph/local-shadow-views", double(stats.LocalShadowViews));
            GraphLayout::RecordValue("rendergraph/local-shadow-cached", double(stats.LocalShadowCached));
            GraphLayout::RecordValue("rendergraph/occlusion-gpu", double(stats.OcclusionGPUScenes));
            GraphLayout::RecordValue("rendergraph/clustered-lights", double(stats.ClusteredLights));
            GraphLayout::RecordValue("rendergraph/occlusion-culled", double(stats.OcclusionCulled));
            GraphLayout::RecordValue("rendergraph/occlusion-tested", double(stats.OcclusionTested));
            GraphLayout::RecordValue("rendergraph/heatmap-overlay", heatmap ? 1.0 : 0.0);
            GraphLayout::RecordValue("rendergraph/cluster-gpu", clusterGPU ? 1.0 : 0.0);
            GraphLayout::RecordValue("rendergraph/cluster-gpu-builds", double(stats.LightClusterGPUBuilds));
            GraphLayout::RecordValue("rendergraph/occlusion-overlay", overlay ? 1.0 : 0.0);
        }
    }

    bool* RenderGraphPanelOpen() { return &S().Open; }

    void DrawRenderGraphPanel()
    {
        State& s = S();
        RenderGraphDebug::SetCapturing(s.Open);
        if (!s.Open)
        {
            if (RenderGraphDebug::HasView())
                RenderGraphDebug::ClearView();
            return;
        }
        ViewFromEnvironment(s);
        // (No taller than the editor's window: the viewer at its bottom stays on screen.)
        ImGui::SetNextWindowSize(ImVec2(760, std::min(900.0f, ImGui::GetMainViewport()->WorkSize.y - 100.0f)), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(Tr(ICON_FA_DIAGRAM_PROJECT "  Render grafi###RenderGraph"), &s.Open))
        {
            ImGui::End();
            return;
        }
        GraphLayout::PushScope("rendergraph");
        const auto& snapshots = RenderGraphDebug::GetSnapshots();
        if (snapshots.empty())
        {
            ImGui::TextDisabled("%s", Tr("Hali hech qanday graf ishlamadi"));
            GraphLayout::PopScope();
            ImGui::End();
            return;
        }
        const RenderGraphSnapshot* graph = RenderGraphDebug::FindSnapshot(s.Graph);
        if (!graph)
        {
            graph = &snapshots.front();
            s.Graph = graph->Name;
        }
        ImGui::SetNextItemWidth(220);
        if (ImGui::BeginCombo("###graph", s.Graph.c_str()))
        {
            for (const auto& g : snapshots)
                if (ImGui::Selectable(g.Name.c_str(), g.Name == s.Graph))
                {
                    s.Graph = g.Name;
                    s.Resource.clear();
                    ApplyView(s);
                }
            ImGui::EndCombo();
        }
        GraphLayout::RecordKey("graph");
        ImGui::SameLine();
        ImGui::Checkbox(Tr("Olib tashlanganlarni ko'rsatish###culled"), &s.ShowCulled);
        GraphLayout::RecordKey("show-culled");

        int running = 0, culled = 0, transient = 0;
        for (const auto& p : graph->Passes)
            (p.Culled ? culled : running)++;
        for (const auto& r : graph->Resources)
            transient += !r.Imported && r.Physical >= 0;
        const RenderTargetPool::Stats pool = RenderTargetPool::GetStats();
        ImGui::TextUnformatted(TrFormat("{} o'tish ishladi, {} olib tashlandi  |  GPU {:.2f} ms, CPU {:.2f} ms", running, culled, graph->GPUMilliseconds,
                                        graph->CPUMilliseconds)
                                   .c_str());
        ImGui::TextDisabled("%s", TrFormat("{} vaqtinchalik nishon -> {} framebuffer ({}; aliasingsiz {})  |  pul: {} framebuffer, {}", transient,
                                           graph->PhysicalTargets, MiB(graph->TransientBytes), MiB(graph->UnaliasedBytes), pool.Framebuffers, MiB(pool.Bytes))
                                      .c_str());
        GraphLayout::RecordValue("rendergraph/graph-name", graph->Name);
        GraphLayout::RecordValue("rendergraph/passes", double(running));
        GraphLayout::RecordValue("rendergraph/culled", double(culled));
        GraphLayout::RecordValue("rendergraph/transient", double(transient));
        GraphLayout::RecordValue("rendergraph/physical", double(graph->PhysicalTargets));
        GraphLayout::RecordValue("rendergraph/graphs", double(snapshots.size()));
        double gpuTimed = 0;
        for (const auto& p : graph->Passes)
            gpuTimed += p.Timing.GPUSamples > 0 ? 1 : 0;
        GraphLayout::RecordValue("rendergraph/gpu-timed-passes", gpuTimed);
        GraphLayout::RecordValue("rendergraph/compute-passes", double(graph->ComputePasses));
        GraphLayout::RecordValue("rendergraph/barrier-passes", double(graph->BarrierPasses));
        if (graph->ComputePasses)
            ImGui::TextDisabled("%s", TrFormat("{} compute o'tish, {} o'tishdan keyin xotira to'sig'i (glMemoryBarrier)", graph->ComputePasses, graph->BarrierPasses)
                                          .c_str());

        DrawLargeScene();
        ImGui::SeparatorText(Tr("O'tishlar (bajarilish tartibida)"));
        DrawPasses(*graph, s);
        ImGui::SeparatorText(Tr("Nishonlar"));
        DrawResources(*graph, s);
        DrawViewer(*graph, s);
        GraphLayout::PopScope();
        ImGui::End();
    }
}
