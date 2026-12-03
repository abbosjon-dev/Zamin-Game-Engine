// The render graph (docs/Rendering.md#the-render-graph) and temporal AA's CPU side: compiling a graph without a GPU -
// the order passes run in, culling, lifetimes and aliasing of transient targets, rejected cycles and bad reads - and
// the jitter sequence, the jittered projection and the history rules of temporal anti-aliasing.
#include "TestAssertions.h"
#include <Zamin/Renderer/RenderGraph.h>
#include <Zamin/Renderer/SurfaceMotion.h>
#include <Zamin/Renderer/Quality.h>
#include <Zamin/Renderer/TemporalAA.h>
#include <Zamin/Scene/Scene.h>
#include <Zamin/Scene/SceneSerializer.h>

#include <glm/gtc/matrix_transform.hpp>

#include <string>
#include <vector>

using namespace Zamin;

namespace {
    RenderGraphTargetDesc HDR(uint32_t w = 64, uint32_t h = 32) { return RenderGraphTargetDesc::Color(w, h, FramebufferTextureFormat::RGBA16F); }

    // Pass names in execution order.
    std::vector<std::string> Order(const RenderGraph& graph)
    {
        std::vector<std::string> names;
        for (uint32_t p : graph.GetOrder())
            names.push_back(graph.GetPassName({ p }));
        return names;
    }

    // Nothing runs on the GPU in these tests: Compile only.
    auto None = [](RenderGraphContext&) {};
}

// ------------------------------------------------------------------ render graph: compiling
TEST(RenderGraphOrdersPassesByWhatTheyReadAndWrite)
{
    // Declared out of order: the composite (declared first) reads the bloom, which reads the scene.
    RenderGraph graph("Test");
    Ref<Framebuffer> none;
    RenderGraphResource output = graph.Import("Output", none);
    RenderGraphResource scene = graph.CreateTarget("Scene", HDR());
    RenderGraphResource bloom = graph.CreateTarget("Bloom", HDR(32, 16));
    graph.AddPass("Composite", [&](RenderGraphBuilder& b) { b.Read(scene); b.Read(bloom); b.Write(output); }, None);
    graph.AddPass("Bloom", [&](RenderGraphBuilder& b) { b.Read(scene); b.Write(bloom); }, None);
    graph.AddPass("Opaque", [&](RenderGraphBuilder& b) { b.Write(scene); }, None);
    graph.AddPass("Sky", [&](RenderGraphBuilder& b) { b.ReadWrite(scene); }, None);
    CHECK(graph.Compile());
    CHECK(graph.GetError().empty());
    // A read binds to the last earlier writer, else the first later one: the composite and the bloom read the scene
    // as the opaque pass leaves it (and the sky must not overwrite it before they ran).
    CHECK((Order(graph) == std::vector<std::string>{ "Opaque", "Bloom", "Composite" }));
    // The sky writes a transient target nobody reads afterwards and no result: culled.
    CHECK(graph.IsCulled(graph.FindPass("Sky")));
    CHECK(!graph.IsCulled(graph.FindPass("Opaque")));
}

TEST(RenderGraphKeepsDeclarationOrderAmongIndependentPasses)
{
    RenderGraph graph("Test");
    RenderGraphResource output = graph.Import("Output", nullptr);
    RenderGraphResource a = graph.CreateTarget("A", HDR()), b = graph.CreateTarget("B", HDR()), c = graph.CreateTarget("C", HDR());
    graph.AddPass("Write A", [&](RenderGraphBuilder& x) { x.Write(a); }, None);
    graph.AddPass("Write B", [&](RenderGraphBuilder& x) { x.Write(b); }, None);
    graph.AddPass("Write C", [&](RenderGraphBuilder& x) { x.Write(c); }, None);
    graph.AddPass("Shadows", [&](RenderGraphBuilder& x) { x.ReadWrite(output); }, None);
    graph.AddPass("Opaque", [&](RenderGraphBuilder& x) { x.ReadWrite(output); }, None);
    graph.AddPass("Combine", [&](RenderGraphBuilder& x) { x.Read(a); x.Read(b); x.Read(c); x.ReadWrite(output); }, None);
    CHECK(graph.Compile());
    CHECK((Order(graph) == std::vector<std::string>{ "Write A", "Write B", "Write C", "Shadows", "Opaque", "Combine" }));
    // Explicit order: a pass declared first runs after the one declared after it.
    RenderGraph second("Test");
    RenderGraphResource out = second.Import("Output", nullptr);
    second.AddPass("Readback", [&](RenderGraphBuilder& x) { x.SideEffect(); x.After({ 1 }); }, None);
    second.AddPass("Draw", [&](RenderGraphBuilder& x) { x.Write(out); }, None);
    CHECK(second.Compile());
    CHECK((Order(second) == std::vector<std::string>{ "Draw", "Readback" }));
    RenderGraph third("Test");
    RenderGraphResource out3 = third.Import("Output", nullptr);
    RenderGraphPass first = third.AddPass("Readback", [&](RenderGraphBuilder& x) { x.SideEffect(); }, None);
    third.AddPass("Draw", [&](RenderGraphBuilder& x) { x.Write(out3); }, None);
    third.AddPass("Readback 2", [&](RenderGraphBuilder& x) { x.SideEffect(); x.After(third.FindPass("Draw")); }, None);
    (void)first;
    CHECK(third.Compile());
    CHECK((Order(third) == std::vector<std::string>{ "Readback", "Draw", "Readback 2" }));
}

TEST(RenderGraphWriteWaitsForEarlierReaders)
{
    // Write after read: the pass overwriting a target waits for every pass reading the old contents.
    RenderGraph graph("Test");
    RenderGraphResource output = graph.Import("Output", nullptr);
    RenderGraphResource history = graph.Import("History", nullptr);
    graph.AddPass("Resolve", [&](RenderGraphBuilder& b) { b.Read(history); b.Write(output); }, None);
    graph.AddPass("Store", [&](RenderGraphBuilder& b) { b.Read(output); b.Write(history); }, None);
    graph.AddPass("Sharpen", [&](RenderGraphBuilder& b) { b.ReadWrite(output); }, None);
    CHECK(graph.Compile());
    // Sharpen (declared last) waits for Store's read of the resolved picture.
    CHECK((Order(graph) == std::vector<std::string>{ "Resolve", "Store", "Sharpen" }));
}

TEST(RenderGraphCullsPassesWhoseResultsNobodyReads)
{
    RenderGraph graph("Test");
    RenderGraphResource output = graph.Import("Output", nullptr);
    RenderGraphResource scene = graph.CreateTarget("Scene", HDR());
    RenderGraphResource velocity = graph.CreateTarget("Velocity", HDR());
    RenderGraphResource unused = graph.CreateTarget("Unused", HDR());
    RenderGraphResource ao = graph.CreateTarget("AO", HDR(32, 16));
    graph.AddPass("Scene", [&](RenderGraphBuilder& b) { b.Write(scene); }, None);
    graph.AddPass("Velocity", [&](RenderGraphBuilder& b) { b.Read(scene); b.Write(velocity); }, None);  // TAA off: unread
    graph.AddPass("Debug", [&](RenderGraphBuilder& b) { b.Read(velocity); b.Write(unused); }, None);    // a chain of unread
    graph.AddPass("SSAO", [&](RenderGraphBuilder& b) { b.Read(scene); b.Write(ao); }, None);
    graph.AddPass("Composite", [&](RenderGraphBuilder& b) { b.Read(scene); b.Read(ao); b.Write(output); }, None);
    graph.AddPass("Readback", [&](RenderGraphBuilder& b) { b.SideEffect(); }, None);
    CHECK(graph.Compile());
    CHECK((Order(graph) == std::vector<std::string>{ "Scene", "SSAO", "Composite", "Readback" }));
    CHECK(graph.IsCulled(graph.FindPass("Velocity")));
    CHECK(graph.IsCulled(graph.FindPass("Debug")));
    // A culled pass's targets are never made.
    CHECK(graph.GetPhysicalIndex(velocity) == -1 && graph.GetPhysicalIndex(unused) == -1);
    CHECK(graph.GetLifetime(velocity) == std::make_pair(-1, -1));
    CHECK(graph.GetPhysicalIndex(scene) >= 0 && graph.GetPhysicalIndex(ao) >= 0);

    // A pass whose later overwrite hides it: only the last writer before the read is needed.
    RenderGraph overwrite("Test");
    RenderGraphResource out = overwrite.Import("Output", nullptr);
    RenderGraphResource t = overwrite.CreateTarget("T", HDR());
    overwrite.AddPass("First", [&](RenderGraphBuilder& b) { b.Write(t); }, None);
    overwrite.AddPass("Second", [&](RenderGraphBuilder& b) { b.Write(t); }, None);
    overwrite.AddPass("Use", [&](RenderGraphBuilder& b) { b.Read(t); b.Write(out); }, None);
    CHECK(overwrite.Compile());
    CHECK((Order(overwrite) == std::vector<std::string>{ "Second", "Use" }));

    // The debug viewer's target: its writers run although nothing reads it.
    RenderGraph viewed("Test");
    RenderGraphResource out2 = viewed.Import("Output", nullptr);
    RenderGraphResource s2 = viewed.CreateTarget("Scene", HDR());
    RenderGraphResource v2 = viewed.CreateTarget("Velocity", HDR());
    viewed.AddPass("Scene", [&](RenderGraphBuilder& b) { b.Write(s2); }, None);
    viewed.AddPass("Velocity", [&](RenderGraphBuilder& b) { b.Read(s2); b.Write(v2); }, None);
    viewed.AddPass("Composite", [&](RenderGraphBuilder& b) { b.Read(s2); b.Write(out2); }, None);
    viewed.SetDebugCapture("Velocity", 0);
    CHECK(viewed.Compile());
    CHECK(!viewed.IsCulled(viewed.FindPass("Velocity")));
}

TEST(RenderGraphAliasesTargetsWhoseLifetimesDoNotOverlap)
{
    RenderGraph graph("Test");
    RenderGraphResource output = graph.Import("Output", nullptr);
    RenderGraphResource scene = graph.Import("Scene", nullptr);
    // A -> B -> C -> output, each a full-size HDR target: A is free once B ran, so C can take A's framebuffer.
    RenderGraphResource a = graph.CreateTarget("A", HDR()), b = graph.CreateTarget("B", HDR()), c = graph.CreateTarget("C", HDR());
    RenderGraphResource small = graph.CreateTarget("Small", HDR(16, 16)); // another size: never shares with them
    graph.AddPass("Make A", [&](RenderGraphBuilder& x) { x.Read(scene); x.Write(a); }, None);
    graph.AddPass("A to B", [&](RenderGraphBuilder& x) { x.Read(a); x.Write(b); }, None);
    graph.AddPass("B to C", [&](RenderGraphBuilder& x) { x.Read(b); x.Write(c); x.Write(small); }, None);
    graph.AddPass("Out", [&](RenderGraphBuilder& x) { x.Read(c); x.Read(small); x.Write(output); }, None);
    CHECK(graph.Compile());
    CHECK(graph.GetLifetime(a) == std::make_pair(0, 1));
    CHECK(graph.GetLifetime(b) == std::make_pair(1, 2));
    CHECK(graph.GetLifetime(c) == std::make_pair(2, 3));
    CHECK(graph.GetPhysicalIndex(a) == graph.GetPhysicalIndex(c)); // A's last use (1) < C's first (2)
    CHECK(graph.GetPhysicalIndex(a) != graph.GetPhysicalIndex(b)); // overlap at pass 1
    CHECK(graph.GetPhysicalIndex(b) != graph.GetPhysicalIndex(c)); // overlap at pass 2
    CHECK(graph.GetPhysicalIndex(small) != graph.GetPhysicalIndex(a) && graph.GetPhysicalIndex(small) != graph.GetPhysicalIndex(b));
    CHECK(graph.GetPhysicalCount() == 3);
    CHECK(graph.GetPhysicalIndex(scene) == -1 && graph.IsImported(scene));
    RenderGraphSnapshot snapshot;
    graph.FillSnapshot(snapshot);
    CHECK(snapshot.PhysicalTargets == 3);
    CHECK(snapshot.UnaliasedBytes == 3 * HDR().GetBytes() + HDR(16, 16).GetBytes());
    CHECK(snapshot.TransientBytes == 2 * HDR().GetBytes() + HDR(16, 16).GetBytes());
    CHECK(snapshot.Passes.size() == 4 && snapshot.Passes[1].Order == 1 && snapshot.Passes[1].Reads.size() == 1);

    // Every target alive at one pass gets a framebuffer of its own, whatever the descriptions.
    RenderGraph wide("Test");
    RenderGraphResource out = wide.Import("Output", nullptr);
    std::vector<RenderGraphResource> targets;
    for (int i = 0; i < 6; i++)
        targets.push_back(wide.CreateTarget("T" + std::to_string(i), HDR()));
    for (int i = 0; i < 6; i++)
        wide.AddPass("Write " + std::to_string(i), [&, i](RenderGraphBuilder& x) { x.Write(targets[size_t(i)]); }, None);
    wide.AddPass("Read all", [&](RenderGraphBuilder& x) { for (auto t : targets) x.Read(t); x.Write(out); }, None);
    CHECK(wide.Compile());
    CHECK(wide.GetPhysicalCount() == 6);
    // Lifetimes taken from the execution order: alias candidates never overlap.
    for (int i = 0; i < 6; i++)
        for (int j = i + 1; j < 6; j++)
            CHECK(wide.GetPhysicalIndex(targets[size_t(i)]) != wide.GetPhysicalIndex(targets[size_t(j)]));
}

TEST(RenderGraphAliasingFollowsExecutionOrderNotDeclaration)
{
    // Two chains declared interleaved; the order puts chain 1 entirely before chain 2's first pass only when the
    // dependencies allow it - lifetimes are measured in that order.
    RenderGraph graph("Test");
    RenderGraphResource out = graph.Import("Output", nullptr);
    RenderGraphResource x1 = graph.CreateTarget("X1", HDR()), y1 = graph.CreateTarget("Y1", HDR());
    RenderGraphResource x2 = graph.CreateTarget("X2", HDR()), y2 = graph.CreateTarget("Y2", HDR());
    graph.AddPass("X1", [&](RenderGraphBuilder& b) { b.Write(x1); }, None);
    graph.AddPass("Y1", [&](RenderGraphBuilder& b) { b.Read(x1); b.Write(y1); }, None);
    graph.AddPass("Out1", [&](RenderGraphBuilder& b) { b.Read(y1); b.ReadWrite(out); }, None);
    graph.AddPass("X2", [&](RenderGraphBuilder& b) { b.Write(x2); }, None);
    graph.AddPass("Y2", [&](RenderGraphBuilder& b) { b.Read(x2); b.Write(y2); }, None);
    graph.AddPass("Out2", [&](RenderGraphBuilder& b) { b.Read(y2); b.ReadWrite(out); }, None);
    CHECK(graph.Compile());
    CHECK((Order(graph) == std::vector<std::string>{ "X1", "Y1", "Out1", "X2", "Y2", "Out2" }));
    // Chain 2 reuses chain 1's two framebuffers.
    CHECK(graph.GetPhysicalCount() == 2);
    CHECK(graph.GetPhysicalIndex(x2) == graph.GetPhysicalIndex(x1) || graph.GetPhysicalIndex(x2) == graph.GetPhysicalIndex(y1));
    for (auto [first, second] : { std::pair{ x1, y1 }, std::pair{ x2, y2 } })
        CHECK(graph.GetPhysicalIndex(first) != graph.GetPhysicalIndex(second));
}

TEST(RenderGraphRejectsCyclesAndBadReads)
{
    // A reads what B writes (B declared later), B reads what A writes: neither can run first.
    RenderGraph graph("Test");
    RenderGraphResource out = graph.Import("Output", nullptr);
    RenderGraphResource a = graph.CreateTarget("A", HDR()), b = graph.CreateTarget("B", HDR());
    graph.AddPass("Pass A", [&](RenderGraphBuilder& x) { x.Read(b); x.Write(a); }, None);
    graph.AddPass("Pass B", [&](RenderGraphBuilder& x) { x.Read(a); x.Write(b); x.Write(out); }, None);
    CHECK(!graph.Compile());
    CHECK(graph.GetError().find("cycle") != std::string::npos);
    CHECK(graph.GetError().find("Pass A") != std::string::npos && graph.GetError().find("Pass B") != std::string::npos);
    CHECK(graph.GetOrder().empty());

    // An explicit edge closing a loop.
    RenderGraph loop("Test");
    RenderGraphResource o = loop.Import("Output", nullptr);
    RenderGraphPass first = loop.AddPass("First", [&](RenderGraphBuilder& x) { x.Write(o); }, None);
    RenderGraphPass second = loop.AddPass("Second", [&](RenderGraphBuilder& x) { x.ReadWrite(o); }, None);
    loop.AddPass("Third", [&](RenderGraphBuilder& x) { x.ReadWrite(o); x.After(second); }, None);
    CHECK(loop.Compile());
    RenderGraph closed("Test");
    RenderGraphResource c = closed.Import("Output", nullptr);
    closed.AddPass("First", [&](RenderGraphBuilder& x) { x.Write(c); x.After({ 1 }); }, None);
    closed.AddPass("Second", [&](RenderGraphBuilder& x) { x.ReadWrite(c); }, None);
    CHECK(!closed.Compile());
    CHECK(closed.GetError().find("cycle") != std::string::npos);
    (void)first;

    // A transient target nobody writes.
    RenderGraph unread("Test");
    RenderGraphResource o2 = unread.Import("Output", nullptr);
    RenderGraphResource ghost = unread.CreateTarget("Ghost", HDR());
    unread.AddPass("Use", [&](RenderGraphBuilder& x) { x.Read(ghost); x.Write(o2); }, None);
    CHECK(!unread.Compile());
    CHECK(unread.GetError().find("Ghost") != std::string::npos);
    // Writing an imported texture (read only), an invalid handle.
    RenderGraph readOnly("Test");
    RenderGraphResource texture = readOnly.ImportTexture("Shadow map", 7, 16, 16, true);
    readOnly.AddPass("Bad", [&](RenderGraphBuilder& x) { x.Write(texture); }, None);
    CHECK(!readOnly.Compile());
    RenderGraph invalid("Test");
    invalid.AddPass("Bad", [&](RenderGraphBuilder& x) { x.Read(RenderGraphResource{ 42 }); }, None);
    CHECK(!invalid.Compile());
    // A target without a size is refused when it is used.
    RenderGraph empty("Test");
    RenderGraphResource o3 = empty.Import("Output", nullptr);
    RenderGraphResource zero = empty.CreateTarget("Zero", RenderGraphTargetDesc{});
    empty.AddPass("Make", [&](RenderGraphBuilder& x) { x.Write(zero); }, None);
    empty.AddPass("Use", [&](RenderGraphBuilder& x) { x.Read(zero); x.Write(o3); }, None);
    CHECK(!empty.Compile());
}

TEST(RenderGraphResetKeepsWorkingFrameAfterFrame)
{
    // One graph object per view, rebuilt every frame: the same declarations give the same result each time, and a
    // pass's captures (up to the inline capacity) need no allocation of their own.
    RenderGraph graph("View");
    int runs = 0;
    for (int frame = 0; frame < 3; frame++)
    {
        graph.Reset();
        CHECK(graph.GetPassCount() == 0 && graph.GetResourceCount() == 0);
        RenderGraphResource out = graph.Import("Output", nullptr);
        RenderGraphResource t = graph.CreateTarget("T", HDR());
        std::array<int, 8> big{};
        graph.AddPass("Make", [&](RenderGraphBuilder& b) { b.Write(t); }, [&runs, big](RenderGraphContext&) { runs += big[0] + 1; });
        graph.AddPass("Use", [&](RenderGraphBuilder& b) { b.Read(t); b.Write(out); }, None);
        CHECK(graph.Compile());
        CHECK(graph.GetOrder().size() == 2 && graph.GetPhysicalCount() == 1);
    }
    CHECK(runs == 0); // compiled only, never executed
    RenderGraphExecuteFunction f = [&runs](RenderGraphContext&) { runs++; };
    RenderGraphExecuteFunction moved = std::move(f);
    CHECK(!f && moved);
}

TEST(RenderGraphBufferResourcesOrderCullAndAlias)
{
    // The light clusters as a buffer: one pass writes it, the opaque and transparent passes read it. A write waits for
    // the earlier readers (a second scene's clusters may not overwrite the first scene's before its transparent pass).
    RenderGraph graph("Test");
    RenderGraphResource scene = graph.Import("Scene", nullptr);
    const RenderGraphBufferDesc lights{ 64 * 1024, RenderGraphBufferFormat::RGBA32UI };
    RenderGraphResource clusters = graph.CreateBuffer("Light clusters", lights);
    RenderGraphResource clusters2 = graph.CreateBuffer("Light clusters (more scenes)", lights);
    RenderGraphResource heatmap = graph.CreateBuffer("Heatmap", { 4096, RenderGraphBufferFormat::None });
    RenderGraphResource target = graph.CreateTarget("T", HDR());
    graph.AddPass("Opaque", [&](RenderGraphBuilder& b) { b.Read(clusters); b.ReadWrite(scene); }, None);
    graph.AddPass("Light clusters", [&](RenderGraphBuilder& b) { b.Write(clusters); }, None);
    graph.AddPass("Transparent", [&](RenderGraphBuilder& b) { b.Read(clusters); b.ReadWrite(scene); }, None);
    graph.AddPass("Light clusters (more scenes)", [&](RenderGraphBuilder& b) { b.Write(clusters2); }, None);
    graph.AddPass("Opaque (more scenes)", [&](RenderGraphBuilder& b) { b.Read(clusters2); b.ReadWrite(scene); }, None);
    graph.AddPass("Heatmap", [&](RenderGraphBuilder& b) { b.Read(clusters); b.Write(heatmap); b.Write(target); }, None);
    CHECK(graph.Compile());
    CHECK(graph.IsBuffer(clusters) && !graph.IsBuffer(scene) && !graph.IsBuffer(target) && !graph.IsImported(clusters));
    CHECK(graph.GetBufferDesc(clusters) == lights);
    // The forward read of "Opaque" binds to the clusters' first writer, declared after it.
    CHECK((Order(graph) == std::vector<std::string>{ "Light clusters", "Opaque", "Transparent", "Light clusters (more scenes)",
                                                     "Opaque (more scenes)" }));
    // Nothing reads the heatmap buffer or its target: culled, and neither gets a buffer or a framebuffer.
    CHECK(graph.IsCulled(graph.FindPass("Heatmap")));
    CHECK(graph.GetPhysicalIndex(heatmap) == -1 && graph.GetPhysicalCount() == 0);
    // The two scenes' cluster buffers never live at once: one GL buffer (numbered apart from the framebuffers).
    CHECK(graph.GetLifetime(clusters) == std::make_pair(0, 2));
    CHECK(graph.GetLifetime(clusters2) == std::make_pair(3, 4));
    CHECK(graph.GetPhysicalIndex(clusters) == 0 && graph.GetPhysicalIndex(clusters2) == 0);
    CHECK(graph.GetPhysicalBufferCount() == 1);
    RenderGraphSnapshot snapshot;
    graph.FillSnapshot(snapshot);
    CHECK(snapshot.PhysicalBuffers == 1 && snapshot.PhysicalTargets == 0);
    CHECK(snapshot.Resources[clusters.Index].Buffer && snapshot.Resources[clusters.Index].Bytes == lights.Bytes);
    CHECK(snapshot.TransientBytes == lights.Bytes && snapshot.UnaliasedBytes == 2 * lights.Bytes);

    // Another description (size or format) never shares; buffers alive at once never share.
    RenderGraph other("Test");
    RenderGraphResource out = other.Import("Output", nullptr);
    RenderGraphResource a = other.CreateBuffer("A", lights);
    RenderGraphResource b = other.CreateBuffer("B", { lights.Bytes, RenderGraphBufferFormat::RGBA32F });
    RenderGraphResource c = other.CreateBuffer("C", lights);
    other.AddPass("Make A", [&](RenderGraphBuilder& x) { x.Write(a); }, None);
    other.AddPass("A to B", [&](RenderGraphBuilder& x) { x.Read(a); x.Write(b); }, None);
    other.AddPass("B to C", [&](RenderGraphBuilder& x) { x.Read(b); x.Write(c); }, None);
    other.AddPass("Out", [&](RenderGraphBuilder& x) { x.Read(c); x.Write(out); }, None);
    CHECK(other.Compile());
    CHECK(other.GetPhysicalIndex(a) == other.GetPhysicalIndex(c));
    CHECK(other.GetPhysicalIndex(a) != other.GetPhysicalIndex(b));
    CHECK(other.GetPhysicalBufferCount() == 2);

    // An imported buffer written by a pass is a result: the pass runs although nothing in the graph reads it.
    RenderGraph imported("Test");
    RenderGraphResource readback = imported.ImportBuffer("Readback", 3, 0, { 256, RenderGraphBufferFormat::None });
    imported.AddPass("Copy", [&](RenderGraphBuilder& x) { x.Write(readback); }, None);
    CHECK(imported.Compile());
    CHECK(!imported.IsCulled(imported.FindPass("Copy")) && imported.IsImported(readback) && imported.GetPhysicalIndex(readback) == -1);

    // A buffer nobody writes, a buffer without a size.
    RenderGraph ghost("Test");
    RenderGraphResource o = ghost.Import("Output", nullptr);
    RenderGraphResource unwritten = ghost.CreateBuffer("Ghost buffer", lights);
    ghost.AddPass("Use", [&](RenderGraphBuilder& x) { x.Read(unwritten); x.Write(o); }, None);
    CHECK(!ghost.Compile());
    CHECK(ghost.GetError().find("Ghost buffer") != std::string::npos);
    RenderGraph empty("Test");
    RenderGraphResource o2 = empty.Import("Output", nullptr);
    RenderGraphResource zero = empty.CreateBuffer("Zero", {});
    empty.AddPass("Make", [&](RenderGraphBuilder& x) { x.Write(zero); }, None);
    empty.AddPass("Use", [&](RenderGraphBuilder& x) { x.Read(zero); x.Write(o2); }, None);
    CHECK(!empty.Compile());
    CHECK(empty.GetError().find("Zero") != std::string::npos);

    // Sizes that change every frame keep one description.
    CHECK(RenderGraphBufferDesc::RoundUp(1) == 4096 && RenderGraphBufferDesc::RoundUp(4096) == 4096);
    CHECK(RenderGraphBufferDesc::RoundUp(4097) == 8192 && RenderGraphBufferDesc::RoundUp(100000) == 131072);
    CHECK(std::string(GetBufferFormatName(RenderGraphBufferFormat::RGBA32UI)) == "RGBA32UI");
}

TEST(RenderGraphComputePassesGetMemoryBarriersForTheirReaders)
{
    // The light cluster build: an upload, a compute pass storing the records and indices (incoherent), then the mesh
    // passes fetching them through a buffer texture. One barrier right after the compute pass, with the bits of every
    // later use; the upload (coherent) gets none.
    RenderGraph graph("Test");
    RenderGraphResource scene = graph.Import("Scene", nullptr);
    RenderGraphResource clusters = graph.CreateBuffer("Light clusters", { 64 * 1024, RenderGraphBufferFormat::RGBA32UI });
    RenderGraphResource input = graph.CreateBuffer("Light cluster input", { 4096, RenderGraphBufferFormat::None });
    bool sawCompute = false, sawGraphics = true;
    graph.AddPass("Light clusters", [&](RenderGraphBuilder& b) { sawGraphics = !b.IsCompute(); b.Write(clusters); }, None);
    const RenderGraphPass build = graph.AddComputePass("Light cluster build", [&](RenderGraphBuilder& b) {
        sawCompute = b.IsCompute();
        b.Write(input, RenderGraphUsage::Transfer | RenderGraphUsage::Storage);
        b.ReadWrite(clusters, RenderGraphUsage::Storage);
    }, None);
    graph.AddPass("Opaque", [&](RenderGraphBuilder& b) { b.Read(clusters, RenderGraphUsage::Texture); b.ReadWrite(scene); }, None);
    graph.AddPass("Transparent", [&](RenderGraphBuilder& b) { b.Read(clusters, RenderGraphUsage::Texture | RenderGraphUsage::Uniform); b.ReadWrite(scene); }, None);
    CHECK(graph.Compile());
    CHECK(sawCompute && sawGraphics);
    CHECK((Order(graph) == std::vector<std::string>{ "Light clusters", "Light cluster build", "Opaque", "Transparent" }));
    CHECK(graph.GetPassKind(build) == RenderGraphPassKind::Compute && graph.GetPassKind(graph.FindPass("Opaque")) == RenderGraphPassKind::Graphics);
    CHECK(graph.GetBarriers(graph.FindPass("Light clusters")) == 0);
    CHECK(graph.GetBarriers(graph.FindPass("Opaque")) == 0 && graph.GetBarriers(graph.FindPass("Transparent")) == 0);
    // Both readers' bits; the buffers still hold stored data at the end: the next frame's upload into the pooled buffer.
    CHECK(graph.GetBarriers(build) == (RenderGraphBarrier_TextureFetch | RenderGraphBarrier_Uniform | RenderGraphBarrier_BufferUpdate));
    CHECK(GetRenderGraphBarrierNames(graph.GetBarriers(build)) == "texture fetch, uniform, buffer update");
    CHECK(GetRenderGraphBarrierNames(0) == "-");
    RenderGraphSnapshot snapshot;
    graph.FillSnapshot(snapshot);
    CHECK(snapshot.ComputePasses == 1 && snapshot.BarrierPasses == 1);
    CHECK(snapshot.Passes[build.Index].Compute && snapshot.Passes[build.Index].Barriers == graph.GetBarriers(build));
    CHECK(!snapshot.Passes[graph.FindPass("Opaque").Index].Compute);

    // Foliage culling: a compute pass storing the instances and indirect commands into an imported buffer the shadow and
    // opaque passes draw from (vertex attributes, indirect commands). A later coherent write (an upload) ends what the
    // barrier covers: a read after it (the texture fetch of the overlay) adds nothing.
    RenderGraph foliage("Test");
    RenderGraphResource target = foliage.Import("Scene", nullptr);
    RenderGraphResource instances = foliage.ImportBuffer("Foliage instances", 0, 0, {});
    const RenderGraphPass cull = foliage.AddComputePass("Foliage culling", [&](RenderGraphBuilder& b) { b.Write(instances, RenderGraphUsage::Storage); }, None);
    foliage.AddPass("Shadows", [&](RenderGraphBuilder& b) { b.Read(instances, RenderGraphUsage::Vertex | RenderGraphUsage::Indirect); b.ReadWrite(target); }, None);
    foliage.AddPass("Opaque", [&](RenderGraphBuilder& b) { b.Read(instances, RenderGraphUsage::Vertex); b.ReadWrite(target); }, None);
    foliage.AddPass("Refill", [&](RenderGraphBuilder& b) { b.Write(instances, RenderGraphUsage::Transfer); }, None);
    foliage.AddPass("Overlay", [&](RenderGraphBuilder& b) { b.Read(instances, RenderGraphUsage::Texture); b.ReadWrite(target); }, None);
    CHECK(foliage.Compile());
    // (The refill's upload is a use too: it may not overwrite the stored data before the store is done - transfer bits.)
    CHECK(foliage.GetBarriers(cull) == (RenderGraphBarrier_VertexAttrib | RenderGraphBarrier_Command | RenderGraphBarrier_BufferUpdate |
                                        RenderGraphBarrier_PixelBuffer | RenderGraphBarrier_TextureUpdate));
    for (const char* name : { "Shadows", "Opaque", "Refill", "Overlay" })
        CHECK(foliage.GetBarriers(foliage.FindPass(name)) == 0);

    // The defaults: a compute pass stores (storage, image) and reads every way a shader can; graphics passes never
    // store. Compute after compute: the reader's bits on the writer; an imported result left stored: an upload's and a
    // shader's next read.
    RenderGraph chain("Test");
    RenderGraphResource out = chain.ImportBuffer("Result", 0, 0, {});
    RenderGraphResource middle = chain.CreateBuffer("Middle", { 4096, RenderGraphBufferFormat::None });
    const RenderGraphPass a = chain.AddComputePass("A", [&](RenderGraphBuilder& b) { b.Write(middle); }, None);
    const RenderGraphPass c = chain.AddComputePass("B", [&](RenderGraphBuilder& b) { b.Read(middle); b.Write(out); }, None);
    CHECK(chain.Compile());
    CHECK(chain.GetBarriers(a) == (RenderGraphBarrier_Storage | RenderGraphBarrier_Image | RenderGraphBarrier_TextureFetch | RenderGraphBarrier_Uniform |
                                   RenderGraphBarrier_BufferUpdate));
    CHECK(chain.GetBarriers(c) == (RenderGraphBarrier_BufferUpdate | RenderGraphBarrier_Storage));
    CHECK(GetRenderGraphBarrierBits(RenderGraphUsage::Indirect | RenderGraphUsage::Index) == (RenderGraphBarrier_Command | RenderGraphBarrier_ElementArray));
    CHECK(GetRenderGraphBarrierBits(RenderGraphUsage::Attachment) == RenderGraphBarrier_Framebuffer);

    // Only graphics passes: no barrier anywhere (the graph never calls glMemoryBarrier for them).
    RenderGraph plain("Test");
    RenderGraphResource o = plain.Import("Output", nullptr);
    RenderGraphResource t = plain.CreateTarget("T", HDR());
    RenderGraphResource buf = plain.CreateBuffer("Buf", { 4096, RenderGraphBufferFormat::RGBA32UI });
    plain.AddPass("Make", [&](RenderGraphBuilder& b) { b.Write(t); b.Write(buf); }, None);
    plain.AddPass("Use", [&](RenderGraphBuilder& b) { b.Read(t); b.Read(buf); b.Write(o); }, None);
    CHECK(plain.Compile());
    RenderGraphSnapshot none;
    plain.FillSnapshot(none);
    CHECK(none.ComputePasses == 0 && none.BarrierPasses == 0);
}

// ------------------------------------------------------------------ temporal anti-aliasing: CPU side
TEST(TemporalAAJitterIsALowDiscrepancySequenceInsideThePixel)
{
    // Halton (2, 3): every offset within half a pixel, the mean of a full cycle near the pixel centre, and the
    // sequence repeats after its length.
    const uint32_t count = TemporalAA::GetJitterPhaseCount(1.0f);
    CHECK(count == 8);
    CHECK(TemporalAA::GetJitterPhaseCount(0.5f) == 32); // 8 x (1 / 0.5)^2 at half resolution
    CHECK(TemporalAA::GetJitterPhaseCount(0.75f) >= 14 && TemporalAA::GetJitterPhaseCount(0.75f) <= 15);
    glm::vec2 mean(0.0f);
    for (uint32_t i = 0; i < count; i++)
    {
        const glm::vec2 j = TemporalAA::GetJitter(i, count);
        CHECK(std::abs(j.x) <= 0.5f && std::abs(j.y) <= 0.5f);
        mean += j;
        CHECK(TemporalAA::GetJitter(i + count, count) == j);
        for (uint32_t k = 0; k < i; k++)
            CHECK(TemporalAA::GetJitter(k, count) != j); // all distinct
    }
    mean /= float(count);
    CHECK(std::abs(mean.x) < 0.07f && std::abs(mean.y) < 0.07f);
    CHECK_NEAR(TemporalAA::GetJitter(0, count).x, 0.0f, 1e-6f); // Halton index 1: 1/2, 1/3 -> 0, -1/6
    CHECK_NEAR(TemporalAA::GetJitter(0, count).y, 1.0f / 3.0f - 0.5f, 1e-6f);
}

TEST(TemporalAAJitteredProjectionMovesThePictureBySubpixels)
{
    // A point projected with the jittered matrix lands `jitter` pixels away from where the plain one puts it - for a
    // perspective and an orthographic camera alike.
    const glm::vec2 size(640.0f, 360.0f);
    const glm::vec2 jitter(0.25f, -0.375f);
    for (const glm::mat4& projection : { glm::perspective(glm::radians(60.0f), size.x / size.y, 0.1f, 100.0f),
                                         glm::ortho(-8.0f, 8.0f, -4.5f, 4.5f, -10.0f, 10.0f) })
    {
        const glm::mat4 jittered = TemporalAA::JitterProjection(projection, jitter, size);
        for (const glm::vec3& p : { glm::vec3(0.0f, 0.0f, -5.0f), glm::vec3(1.5f, -0.7f, -9.0f) })
        {
            glm::vec4 a = projection * glm::vec4(p, 1.0f), b = jittered * glm::vec4(p, 1.0f);
            const glm::vec2 pa = (glm::vec2(a) / a.w * 0.5f + 0.5f) * size, pb = (glm::vec2(b) / b.w * 0.5f + 0.5f) * size;
            CHECK_NEAR(pb.x - pa.x, jitter.x, 1e-3f);
            CHECK_NEAR(pb.y - pa.y, jitter.y, 1e-3f);
            CHECK_NEAR(b.z / b.w, a.z / a.w, 1e-6f); // depth unchanged
        }
    }
    // No jitter: the same matrix.
    const glm::mat4 p = glm::perspective(1.0f, 1.5f, 0.1f, 50.0f);
    CHECK(TemporalAA::JitterProjection(p, glm::vec2(0.0f), size) == p);
}

TEST(TemporalAAHistoryResetsWhenTheViewChangesTooMuch)
{
    TemporalAAState state;
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 2, 6), glm::vec3(0), glm::vec3(0, 1, 0));
    const glm::mat4 projection = glm::perspective(glm::radians(50.0f), 16.0f / 9.0f, 0.1f, 100.0f);
    // The first frame has no history; the next ones (same size, small camera moves) do.
    CHECK(state.BeginFrame(view, projection, { 320, 180 }, { 640, 360 }) == false);
    state.EndFrame();
    CHECK(state.BeginFrame(glm::translate(view, glm::vec3(0.05f, 0, 0)), projection, { 320, 180 }, { 640, 360 }) == true);
    CHECK(state.GetPreviousViewProjection() == projection * view);
    state.EndFrame();
    // Another output size or render size, a camera cut (a teleport), a changed projection: start again.
    CHECK(state.BeginFrame(view, projection, { 320, 180 }, { 800, 450 }) == false);
    state.EndFrame();
    CHECK(state.BeginFrame(view, projection, { 400, 225 }, { 800, 450 }) == false);
    state.EndFrame();
    CHECK(state.BeginFrame(view, projection, { 400, 225 }, { 800, 450 }) == true);
    state.EndFrame();
    CHECK(state.BeginFrame(glm::translate(view, glm::vec3(0, 0, -60.0f)), projection, { 400, 225 }, { 800, 450 }) == false);
    state.EndFrame();
    CHECK(state.BeginFrame(view, glm::perspective(glm::radians(20.0f), 16.0f / 9.0f, 0.1f, 100.0f), { 400, 225 }, { 800, 450 }) == false);
    state.EndFrame();
    // Reset: the next frame starts over too; the jitter index moves every frame.
    const uint32_t phase = state.GetFrameIndex();
    state.Reset();
    CHECK(state.BeginFrame(view, projection, { 400, 225 }, { 800, 450 }) == false);
    CHECK(state.GetFrameIndex() != phase || phase == 0);
}

TEST(TemporalAAMotionHistoryFindsMovedObjects)
{
    // Object transforms of the last frame by (entity, mesh, n-th draw): what moved gets a velocity draw, what stands
    // still does not; skinned meshes compare their joints.
    MotionHistory motion;
    int meshA = 0, meshB = 0;
    const glm::mat4 still(1.0f), moved = glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, 0, 0));
    std::vector<glm::mat4> pose(3, glm::mat4(1.0f));
    motion.Record(7, &meshA, still, nullptr);
    motion.Record(8, &meshB, still, &pose);
    motion.Record(9, &meshA, still, nullptr);
    motion.Record(9, &meshA, moved, nullptr); // a second draw of entity 9 with the same mesh
    motion.EndFrame();
    std::vector<glm::mat4> bent = pose;
    bent[1] = glm::rotate(glm::mat4(1.0f), 0.3f, glm::vec3(0, 0, 1));
    motion.Record(7, &meshA, moved, nullptr);
    motion.Record(8, &meshB, still, &bent);
    motion.Record(9, &meshA, still, nullptr);
    motion.Record(9, &meshA, moved, nullptr);
    motion.Record(10, &meshA, moved, nullptr); // new this frame: no velocity of its own
    const MotionHistory::Entry* e7 = motion.FindPrevious(7, &meshA, 0);
    CHECK(e7 && e7->Model == still);
    CHECK(motion.HasMoved(7, &meshA, 0, moved, nullptr));
    CHECK(!motion.HasMoved(9, &meshA, 0, still, nullptr));
    CHECK(!motion.HasMoved(9, &meshA, 1, moved, nullptr));
    CHECK(motion.HasMoved(8, &meshB, 0, still, &bent));
    CHECK(!motion.HasMoved(8, &meshB, 0, still, &pose));
    CHECK(motion.FindPrevious(10, &meshA, 0) == nullptr && !motion.HasMoved(10, &meshA, 0, moved, nullptr));
    CHECK(motion.GetPreviousJoints(*motion.FindPrevious(8, &meshB, 0)).size() == 3);
    motion.EndFrame();
    CHECK(motion.FindPrevious(10, &meshA, 0) != nullptr);
    CHECK(motion.FindPrevious(7, &meshA, 0)->Model == moved);
}

TEST(TemporalAAMotionHistoryKeepsStamps)
{
    // A recorder's own number per entry (a particle system: its simulation step) comes back with last frame's entry;
    // a particle system's motion is used only when exactly one step came since (stamp + 1 == steps now).
    MotionHistory motion;
    int tag = 0;
    const glm::mat4 space = glm::translate(glm::mat4(1.0f), glm::vec3(1, 2, 3));
    motion.Record(4, &tag, space, nullptr, 41);
    motion.Record(5, &tag, space, nullptr); // (no stamp: 0)
    motion.EndFrame();
    const MotionHistory::Entry* e4 = motion.FindPrevious(4, &tag, 0);
    const MotionHistory::Entry* e5 = motion.FindPrevious(5, &tag, 0);
    CHECK(e4 && e4->Stamp == 41 && e4->Model == space);
    CHECK(e5 && e5->Stamp == 0);
    motion.Record(4, &tag, space, nullptr, 43);
    motion.EndFrame();
    CHECK(motion.FindPrevious(4, &tag, 0)->Stamp == 43);
    CHECK(motion.FindPrevious(5, &tag, 0) == nullptr); // not drawn last frame
}

TEST(TemporalAASurfaceMotionRecordsMovedQuads)
{
    // Surface motion vectors (docs/Rendering.md#motion-vectors-of-transparent-surfaces-particles-and-sprites): on by
    // default; quads are recorded only while recording, with a delta set, and when their own alpha reaches the rule's
    // threshold; the previous corners are the delta times the current ones.
    CHECK(TemporalAA::AreSurfaceMotionVectorsEnabled());
    TemporalAA::SetSurfaceMotionVectors(false);
    CHECK(!TemporalAA::AreSurfaceMotionVectorsEnabled());
    TemporalAA::SetSurfaceMotionVectors(true);
    CHECK(TemporalAA::SurfaceMotionAlpha == 0.5f);

    const glm::vec3 corners[4] = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } };
    const glm::vec2 uvs[4] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    const glm::mat4 delta = glm::translate(glm::mat4(1.0f), glm::vec3(-0.25f, 0, 0)); // it moved 0.25 to the right
    SurfaceMotion::SetDelta(&delta); // not recording: ignored
    CHECK(SurfaceMotion::GetDelta() == nullptr);
    SurfaceMotion::Begin();
    CHECK(SurfaceMotion::IsRecording());
    SurfaceMotion::AddWithDelta(corners, uvs, 1.0f, nullptr); // no delta: stood still
    CHECK(SurfaceMotion::GetQuads().empty());
    SurfaceMotion::SetDelta(&delta);
    SurfaceMotion::AddWithDelta(corners, uvs, 0.4f, nullptr); // below the threshold: keeps what is behind it
    CHECK(SurfaceMotion::GetQuads().empty());
    SurfaceMotion::AddWithDelta(corners, uvs, 0.8f, nullptr, SurfaceMotion::Shape::Circle, 0.3f, 0.01f);
    CHECK(SurfaceMotion::GetQuads().size() == 1);
    const SurfaceMotion::Quad& q = SurfaceMotion::GetQuads()[0];
    CHECK(q.Previous[1] == glm::vec3(0.75f, 0, 0) && q.Current[1] == corners[1]);
    CHECK(q.Kind == SurfaceMotion::Shape::Circle && q.Thickness == 0.3f && q.Alpha == 0.8f);
    SurfaceMotion::End();
    CHECK(!SurfaceMotion::IsRecording() && SurfaceMotion::GetDelta() == nullptr);
    SurfaceMotion::Add(q); // not recording: ignored
    CHECK(SurfaceMotion::GetQuads().size() == 1);
    SurfaceMotion::Begin(); // a new view: the last quads are dropped
    CHECK(SurfaceMotion::GetQuads().empty());
    SurfaceMotion::End();
    SurfaceMotion::Clear();
}

TEST(TemporalAASceneSettingAndQualityLevels)
{
    // Off by default and not written into scene files that do not use it (old files stay byte for byte the same).
    auto scene = CreateRef<Scene>();
    CHECK(!scene->GetSettings().Post.TemporalAA);
    std::string text = SceneSerializer(scene).SerializeToString();
    CHECK(text.find("TemporalAA") == std::string::npos);
    // Saved with the scene, the feedback clamped into its range when read.
    scene->GetSettings().Post.TemporalAA = true;
    scene->GetSettings().Post.TemporalAAFeedback = 0.95f;
    text = SceneSerializer(scene).SerializeToString();
    CHECK(text.find("\"TemporalAA\": true") != std::string::npos);
    auto loaded = CreateRef<Scene>();
    CHECK(SceneSerializer(loaded).DeserializeFromString(text));
    CHECK(loaded->GetSettings().Post.TemporalAA);
    CHECK_NEAR(loaded->GetSettings().Post.TemporalAAFeedback, 0.95f, 1e-6f);
    const std::string key = "\"TemporalAAFeedback\": ";
    const size_t at = text.find(key);
    CHECK(at != std::string::npos);
    std::string wild = text;
    const size_t end = wild.find_first_of(",}\n", at + key.size());
    wild.replace(at, end - at, key + "7");
    auto clamped = CreateRef<Scene>();
    CHECK(SceneSerializer(clamped).DeserializeFromString(wild));
    CHECK(clamped->GetSettings().Post.TemporalAAFeedback == TemporalAA::MaxFeedback);
    // Debug views that show values never blend frames.
    CHECK(!PostProcessSettings::Neutral().TemporalAA);

    // Quality levels: Low does not allow it, the others do; a level that forbids it turns the scene's off and says so.
    const auto levels = QualitySettings::DefaultLevels();
    CHECK(!levels[0].TemporalAA && levels[1].TemporalAA && levels[3].TemporalAA);
    PostProcessSettings post;
    post.TemporalAA = true;
    CHECK(!levels[0].ApplyTo(post).TemporalAA && levels[3].ApplyTo(post).TemporalAA);
    const auto limits = levels[0].DescribeLimits(ShadowSettings{}, post, 1.0f, 40.0f);
    CHECK(std::find(limits.begin(), limits.end(), std::string("Temporal AA off")) != limits.end());
    // Written only where it differs from the built-in level of that name; read back.
    QualitySettings settings;
    CHECK(settings.ToJson().find("TemporalAA") == std::string::npos);
    settings.Levels[2].TemporalAA = false; // High
    settings.Levels[0].TemporalAA = true;  // Low
    QualitySettings back;
    CHECK(QualitySettings::FromJson(settings.ToJson(), back));
    CHECK(!back.Levels[2].TemporalAA && back.Levels[0].TemporalAA && back.Levels[3].TemporalAA);
}
