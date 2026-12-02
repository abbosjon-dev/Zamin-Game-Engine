#include "Zamin/Renderer/TextureStreaming.h"

#include "Zamin/Asset/AsyncLoader.h"
#include "Zamin/Core/Profiler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <cmath>
#include <mutex>
#include <queue>
#include <tuple>

namespace Zamin {

    // ------------------------------------------------------------------ sizes
    bool TextureBytes::IsBlockCompressed(ImageFormat format)
    {
        return format == ImageFormat::BC1 || format == ImageFormat::BC3 || format == ImageFormat::BC4 || format == ImageFormat::BC5;
    }

    uint32_t TextureBytes::UnitBytes(ImageFormat format)
    {
        switch (format)
        {
            case ImageFormat::R8: return 1;
            case ImageFormat::RGB8: return 3;
            case ImageFormat::RGBA8: return 4;
            case ImageFormat::RGBA32F: return 16;
            case ImageFormat::BC1: case ImageFormat::BC4: return 8;
            case ImageFormat::BC3: case ImageFormat::BC5: return 16;
            case ImageFormat::None: break;
        }
        return 4;
    }

    uint32_t TextureBytes::Channels(ImageFormat format)
    {
        switch (format)
        {
            case ImageFormat::R8: case ImageFormat::BC4: return 1;
            case ImageFormat::BC5: return 2;
            case ImageFormat::RGB8: case ImageFormat::BC1: return 3;
            default: return 4;
        }
    }

    uint32_t TextureBytes::LevelCount(uint32_t width, uint32_t height)
    {
        uint32_t levels = 1;
        for (uint32_t size = std::max(width, height); size > 1; size >>= 1)
            levels++;
        return levels;
    }

    uint32_t TextureBytes::LevelSize(uint32_t size, uint32_t level) { return level >= 32 ? 1u : std::max(1u, size >> level); }

    uint64_t TextureBytes::Level(ImageFormat format, uint32_t width, uint32_t height, uint32_t level)
    {
        const uint64_t w = LevelSize(width, level), h = LevelSize(height, level);
        if (IsBlockCompressed(format))
            return ((w + 3) / 4) * ((h + 3) / 4) * UnitBytes(format);
        return w * h * UnitBytes(format);
    }

    uint64_t TextureBytes::Chain(ImageFormat format, uint32_t width, uint32_t height, uint32_t first)
    {
        uint64_t bytes = 0;
        const uint32_t levels = LevelCount(width, height);
        for (uint32_t level = first; level < levels; level++)
            bytes += Level(format, width, height, level);
        return bytes;
    }

    const char* TextureBytes::FormatName(ImageFormat format)
    {
        switch (format)
        {
            case ImageFormat::R8: return "R8";
            case ImageFormat::RGB8: return "RGB8";
            case ImageFormat::RGBA8: return "RGBA8";
            case ImageFormat::RGBA32F: return "RGBA32F";
            case ImageFormat::BC1: return "BC1";
            case ImageFormat::BC3: return "BC3";
            case ImageFormat::BC4: return "BC4";
            case ImageFormat::BC5: return "BC5";
            case ImageFormat::None: break;
        }
        return "?";
    }

    // ------------------------------------------------------------------ the policy
    std::vector<uint8_t> TextureStreaming::FitBudget(std::span<const PolicyEntry> entries, uint64_t budget, uint64_t* totalOut)
    {
        std::vector<uint8_t> targets(entries.size());
        uint64_t total = 0;
        for (size_t i = 0; i < entries.size(); i++)
        {
            const PolicyEntry& e = entries[i];
            const uint8_t top = std::min(e.TopMip, e.MinMip);
            // What it wants; finer levels it has already stay while there is room (a cache, dropped first).
            targets[i] = e.Pinned ? top : std::clamp<uint8_t>(std::min(e.Resident, e.Wanted), top, e.MinMip);
            total += TextureBytes::Chain(e.Format, e.Width, e.Height, targets[i]);
        }
        if (budget && total > budget)
        {
            // The least-needed first: detail nothing wants (seen longest ago first), then by priority / last seen.
            using Key = std::tuple<int, double, double, size_t>;
            auto keyOf = [&](size_t i) {
                const PolicyEntry& e = entries[i];
                if (targets[i] < e.Wanted)
                    return Key{ 0, double(e.LastSeen), double(e.Priority), i };
                return Key{ 1, double(e.Priority), double(e.LastSeen), i };
            };
            std::priority_queue<Key, std::vector<Key>, std::greater<Key>> heap;
            for (size_t i = 0; i < entries.size(); i++)
                if (!entries[i].Pinned && targets[i] < entries[i].MinMip)
                    heap.push(keyOf(i));
            while (total > budget && !heap.empty())
            {
                const size_t i = std::get<3>(heap.top());
                heap.pop();
                const PolicyEntry& e = entries[i];
                total -= TextureBytes::Level(e.Format, e.Width, e.Height, targets[i]);
                targets[i]++;
                if (targets[i] < e.MinMip)
                    heap.push(keyOf(i));
            }
            // The room the last drops left (one large level off a needed texture can free more than the rest asked
            // for): given back, most needed first, one level at a time toward what each wants.
            std::vector<size_t> order;
            for (size_t i = 0; i < entries.size(); i++)
                if (!entries[i].Pinned && targets[i] > std::max(entries[i].Wanted, std::min(entries[i].TopMip, entries[i].MinMip)))
                    order.push_back(i);
            std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return entries[a].Priority != entries[b].Priority ? entries[a].Priority > entries[b].Priority : a < b;
            });
            for (bool grew = true; grew;)
            {
                grew = false;
                for (size_t i : order)
                {
                    const PolicyEntry& e = entries[i];
                    if (targets[i] <= std::max(e.Wanted, std::min(e.TopMip, e.MinMip)))
                        continue;
                    const uint64_t more = TextureBytes::Level(e.Format, e.Width, e.Height, targets[i] - 1u);
                    if (total + more > budget)
                        continue;
                    targets[i]--;
                    total += more;
                    grew = true;
                }
            }
        }
        if (totalOut)
            *totalOut = total;
        return targets;
    }

    float TextureStreaming::MipForTexelRatio(float texelsPerPixel)
    {
        if (!(texelsPerPixel > 1.0f))
            return 0.0f;
        return std::min(31.0f, std::log2(texelsPerPixel));
    }

    uint8_t TextureStreaming::ApplyHysteresis(uint8_t wanted, uint8_t frameWanted, uint32_t& held, uint8_t& heldMin, uint32_t delayFrames)
    {
        if (frameWanted <= wanted)
        {
            held = 0; // more (or the same) detail: at once
            return frameWanted;
        }
        heldMin = held == 0 ? frameWanted : std::min(heldMin, frameWanted);
        if (++held < std::max(1u, delayFrames))
            return wanted;
        held = 0;
        return heldMin; // less detail, wanted the whole delay: the finest of what was wanted meanwhile
    }

    float TextureStreaming::WorldTexelRatio(uint32_t textureSize, float uvPerWorldUnit, float distance, float projectionScaleY, float viewportHeight,
                                            bool perspective)
    {
        const float pixelsPerUnit = 0.5f * viewportHeight * std::abs(projectionScaleY) / (perspective ? std::max(distance, 1e-3f) : 1.0f);
        if (!(pixelsPerUnit > 0.0f) || !(uvPerWorldUnit > 0.0f))
            return 0.0f;
        return float(textureSize) * uvPerWorldUnit / pixelsPerUnit;
    }

    // ------------------------------------------------------------------ the runtime
    namespace {
        struct Entry
        {
            Texture2D* Texture = nullptr;
            TextureStreaming::Client* Client = nullptr;
            uint32_t Width = 1, Height = 1;
            ImageFormat Format = ImageFormat::RGBA8;
            uint8_t Levels = 1, Top = 0, Min = 0, Resident = 0, Wanted = 0, Target = 0;
            uint8_t FrameWanted = 255, LastFrameWanted = 0, HeldMin = 0, Moving = 0;
            uint32_t Held = 0;
            float FrameCoverage = 0.0f, Coverage = 0.0f, Priority = 0.0f;
            uint64_t LastSeen = 0;
            bool Pinned = false, InFlight = false, Failed = false, Live = false, Finer = false, Bound = false;
        };

        struct State
        {
            TextureStreaming::Settings Settings;
            std::vector<Entry> Entries;
            std::vector<int32_t> Free;
            TextureStreaming::Stats Stats;
            uint64_t Frame = 0;
            bool DebugView = false;
            bool Synchronous = !AsyncLoader::GetStartupMode(true);
            std::recursive_mutex Mutex; // Register / Unregister may come from a worker (a texture's last owner)
        };

        // Never destroyed: textures of static caches unregister as the program ends.
        State& S()
        {
            static State* s = new State();
            return *s;
        }

        TextureStreaming::PolicyEntry ToPolicy(const Entry& e)
        {
            TextureStreaming::PolicyEntry p;
            p.Width = e.Width;
            p.Height = e.Height;
            p.Format = e.Format;
            p.TopMip = e.Top;
            p.MinMip = e.Min;
            p.Resident = e.Resident;
            p.Wanted = e.Wanted;
            p.Priority = e.Priority;
            p.LastSeen = e.LastSeen;
            p.Pinned = e.Pinned || e.Failed;
            return p;
        }
    }

    void TextureStreaming::SetSettings(const Settings& settings)
    {
        std::lock_guard lock(S().Mutex);
        S().Settings = settings;
        S().Settings.MinResidentSize = std::max(1u, settings.MinResidentSize);
        S().Settings.MaxTransitions = std::max(1u, settings.MaxTransitions);
        S().Settings.UploadBytesPerFrame = std::max<uint64_t>(64 * 1024, settings.UploadBytesPerFrame);
        for (Entry& e : S().Entries)
            if (e.Live)
                e.Min = MinMipFor(e.Width, e.Height, e.Top);
    }

    const TextureStreaming::Settings& TextureStreaming::GetSettings() { return S().Settings; }

    void TextureStreaming::SetBudget(uint64_t bytes)
    {
        std::lock_guard lock(S().Mutex);
        S().Settings.BudgetBytes = bytes;
    }

    uint64_t TextureStreaming::GetBudget() { return S().Settings.BudgetBytes; }
    bool TextureStreaming::IsActive() { return S().Settings.BudgetBytes > 0; }

    uint8_t TextureStreaming::MinMipFor(uint32_t width, uint32_t height, uint8_t topMip)
    {
        const uint32_t levels = TextureBytes::LevelCount(width, height);
        uint32_t level = 0;
        const uint32_t limit = S().Settings.MinResidentSize;
        while (level + 1 < levels && std::max(TextureBytes::LevelSize(width, level), TextureBytes::LevelSize(height, level)) > limit)
            level++;
        return uint8_t(std::clamp<uint32_t>(std::max<uint32_t>(level, topMip), 0, levels - 1));
    }

    int32_t TextureStreaming::Register(Texture2D* texture, Client* client, const EntryDesc& desc)
    {
        std::lock_guard lock(S().Mutex);
        State& s = S();
        if (texture->m_StreamIndex >= 0)
        {
            Update(texture, desc);
            return texture->m_StreamIndex;
        }
        int32_t index;
        if (!s.Free.empty())
        {
            index = s.Free.back();
            s.Free.pop_back();
        }
        else
        {
            index = int32_t(s.Entries.size());
            s.Entries.emplace_back();
        }
        Entry& e = s.Entries[size_t(index)];
        e = Entry();
        e.Texture = texture;
        e.Client = client;
        e.Live = true;
        e.LastSeen = s.Frame;
        texture->m_StreamIndex = index;
        Update(texture, desc);
        e.Wanted = e.Resident; // nothing asked for yet: what it has
        return index;
    }

    void TextureStreaming::Update(Texture2D* texture, const EntryDesc& desc)
    {
        std::lock_guard lock(S().Mutex);
        if (texture->m_StreamIndex < 0)
            return;
        Entry& e = S().Entries[size_t(texture->m_StreamIndex)];
        e.Width = std::max(1u, desc.Width);
        e.Height = std::max(1u, desc.Height);
        e.Format = desc.Format;
        e.Levels = uint8_t(TextureBytes::LevelCount(e.Width, e.Height));
        e.Top = std::min<uint8_t>(desc.TopMip, uint8_t(e.Levels - 1));
        e.Min = MinMipFor(e.Width, e.Height, e.Top);
        e.Resident = std::clamp<uint8_t>(desc.Resident, 0, uint8_t(e.Levels - 1));
        e.Pinned = desc.Pinned;
        e.Failed = false;
        e.Wanted = std::clamp(e.Wanted, e.Top, e.Min);
        e.Target = e.Resident;
    }

    void TextureStreaming::SetResident(Texture2D* texture, uint8_t level, bool failed)
    {
        std::lock_guard lock(S().Mutex);
        if (texture->m_StreamIndex < 0)
            return;
        State& s = S();
        Entry& e = s.Entries[size_t(texture->m_StreamIndex)];
        if (failed)
        {
            e.Failed = true;
            s.Stats.Failed++;
            return;
        }
        if (level < e.Resident)
            s.Stats.StreamedIn++;
        else if (level > e.Resident)
            s.Stats.Dropped++;
        e.Resident = level;
    }

    void TextureStreaming::Unregister(Texture2D* texture)
    {
        std::lock_guard lock(S().Mutex);
        if (texture->m_StreamIndex < 0)
            return;
        Entry& e = S().Entries[size_t(texture->m_StreamIndex)];
        e = Entry();
        S().Free.push_back(texture->m_StreamIndex);
        texture->m_StreamIndex = -1;
    }

    void TextureStreaming::NoteTexelRatio(const Texture2D* texture, float texelsPerPixel, float coverage)
    {
        // (main thread; a texture being drawn is alive, so its entry is too)
        if (!texture || texture->m_StreamIndex < 0)
            return;
        State& s = S();
        Entry& e = s.Entries[size_t(texture->m_StreamIndex)];
        const float mip = MipForTexelRatio(texelsPerPixel) + s.Settings.MipBias;
        const uint8_t level = uint8_t(std::clamp(std::floor(mip), 0.0f, 31.0f));
        e.FrameWanted = std::min(e.FrameWanted, level);
        e.FrameCoverage += std::max(0.0f, coverage);
    }

    void TextureStreaming::NoteBound(const Texture2D* texture)
    {
        if (texture && texture->m_StreamIndex >= 0)
            S().Entries[size_t(texture->m_StreamIndex)].Bound = true;
    }

    void TextureStreaming::NoteQuad(const Texture2D* texture, const glm::mat4& transform, const glm::mat4& viewProjection, const glm::vec2& viewportSize,
                                    const glm::vec2& uvSpan)
    {
        if (!texture || texture->m_StreamIndex < 0 || viewportSize.x <= 0.0f || viewportSize.y <= 0.0f)
            return;
        // The quad's centre and its two edges (a unit quad: -0.5 .. 0.5) in screen pixels.
        const glm::mat4 m = viewProjection * transform;
        const glm::vec4 c = m[3];
        if (c.w <= 1e-5f)
            return; // behind the camera
        auto edge = [&](const glm::vec4& axis) {
            const glm::vec4 a = c + axis * 0.5f;
            if (a.w <= 1e-5f)
                return 0.0f;
            const glm::vec2 d = (glm::vec2(a) / a.w - glm::vec2(c) / c.w) * 0.5f * viewportSize;
            return 2.0f * glm::length(d);
        };
        const float ex = edge(m[0]), ey = edge(m[1]);
        if (ex <= 0.0f && ey <= 0.0f)
            return;
        const float texelsX = float(texture->GetWidth()) * std::abs(uvSpan.x), texelsY = float(texture->GetHeight()) * std::abs(uvSpan.y);
        const float ratio = std::max(ex > 0.0f ? texelsX / ex : 0.0f, ey > 0.0f ? texelsY / ey : 0.0f);
        NoteTexelRatio(texture, ratio, ex * ey / (viewportSize.x * viewportSize.y));
    }

    static bool Immediate() { return S().Synchronous; }
    void TextureStreaming::SetSynchronous(bool synchronous) { S().Synchronous = synchronous; }
    bool TextureStreaming::IsSynchronous() { return S().Synchronous; }

    // One round: wanted levels (when `consumeNotes`), the budget, transitions. Returns whether anything changed.
    static bool Round(bool consumeNotes, bool immediate)
    {
        State& s = S();
        const auto started = std::chrono::steady_clock::now();
        const TextureStreaming::Settings& settings = s.Settings;
        if (consumeNotes)
            s.Frame++;
        const uint8_t skipped = uint8_t(std::clamp(Texture2D::GetSkippedMips(), 0, 15));
        std::vector<size_t> live;
        live.reserve(s.Entries.size());
        for (size_t i = 0; i < s.Entries.size(); i++)
        {
            Entry& e = s.Entries[i];
            if (!e.Live)
                continue;
            live.push_back(i);
            if (!consumeNotes)
                continue;
            // Drawn with a size: the level it asked for; drawn without one (bound only): its finest; not drawn: its
            // minimum. (Levels the quality level skips are never sampled: never wanted either.)
            const bool seen = e.FrameWanted != 255 || e.Bound;
            const uint8_t asked = e.FrameWanted != 255 ? e.FrameWanted : e.Top;
            const uint8_t frameWanted = seen ? std::clamp(std::max(asked, skipped), e.Top, e.Min) : e.Min;
            e.Bound = false;
            e.LastFrameWanted = frameWanted;
            if (seen)
            {
                e.LastSeen = s.Frame;
                e.Coverage = std::max(e.FrameCoverage, e.Coverage * 0.95f);
            }
            else
                e.Coverage *= 0.95f;
            e.Wanted = TextureStreaming::ApplyHysteresis(e.Wanted, frameWanted, e.Held, e.HeldMin, settings.DropDelayFrames);
            e.Priority = e.Coverage / (1.0f + float(s.Frame - e.LastSeen) / 30.0f);
            e.FrameWanted = 255;
            e.FrameCoverage = 0.0f;
        }

        // The targets: what is wanted within the budget, with room kept for the most needed stream-in's swap (its old
        // object lives until the new one is complete).
        std::vector<TextureStreaming::PolicyEntry> policy;
        policy.reserve(live.size());
        for (size_t i : live)
            policy.push_back(ToPolicy(s.Entries[i]));
        uint64_t total = 0;
        std::vector<uint8_t> targets = TextureStreaming::FitBudget(policy, settings.BudgetBytes, &total);
        if (settings.BudgetBytes)
        {
            uint64_t reserve = 0;
            float best = -1.0f;
            for (size_t k = 0; k < live.size(); k++)
            {
                const Entry& e = s.Entries[live[k]];
                if (targets[k] < e.Resident && !e.InFlight && e.Priority > best)
                {
                    best = e.Priority;
                    reserve = TextureBytes::Chain(e.Format, e.Width, e.Height, e.Resident);
                }
            }
            reserve = std::min(reserve, settings.BudgetBytes / 2);
            if (reserve && total + reserve > settings.BudgetBytes)
                targets = TextureStreaming::FitBudget(policy, settings.BudgetBytes - reserve, &total);
        }
        s.Stats.TargetBytes = total;

        // Transitions under way: their uploads within this Update's allowance (most needed first).
        bool changed = false;
        uint64_t allowance = immediate ? UINT64_MAX : settings.UploadBytesPerFrame, uploaded = 0;
        std::vector<size_t> order(live.size());
        for (size_t k = 0; k < live.size(); k++)
            order[k] = k;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            const Entry &x = s.Entries[live[a]], &y = s.Entries[live[b]];
            return x.Priority != y.Priority ? x.Priority > y.Priority : live[a] < live[b];
        });
        for (size_t k : order)
        {
            Entry& e = s.Entries[live[k]];
            e.Target = targets[k];
            if (!e.InFlight)
                continue;
            uint64_t used = 0;
            const bool done = e.Client->StepTransition(immediate ? UINT64_MAX : allowance, immediate, used);
            uploaded += used;
            allowance = allowance > used ? allowance - used : 0;
            if (done)
            {
                e.InFlight = false;
                changed = true;
            }
        }

        // New transitions: drops first (they free memory), then stream-ins by priority while they fit.
        auto residentTotal = [&](uint64_t* reserved = nullptr) {
            uint64_t resident = 0, transient = 0;
            for (size_t i : live)
            {
                const Entry& e = s.Entries[i];
                resident += TextureBytes::Chain(e.Format, e.Width, e.Height, e.Resident);
                if (e.InFlight)
                {
                    const uint64_t allocated = e.Client->GetTransientBytes();
                    transient += allocated;
                    // A stream-in whose new object is not made yet (its levels still being read) has its room reserved.
                    if (reserved && e.Finer)
                        *reserved += std::max<uint64_t>(TextureBytes::Chain(e.Format, e.Width, e.Height, e.Moving), allocated) - allocated;
                }
            }
            return std::pair{ resident, transient };
        };
        uint32_t inFlight = 0;
        for (size_t i : live)
            inFlight += s.Entries[i].InFlight ? 1 : 0;
        for (int pass = 0; pass < 2; pass++)
            for (size_t k : order)
            {
                Entry& e = s.Entries[live[k]];
                if (e.InFlight || e.Failed || e.Target == e.Resident || inFlight >= settings.MaxTransitions)
                    continue;
                const bool finer = e.Target < e.Resident;
                if ((pass == 0) == finer)
                    continue;
                if (finer && settings.BudgetBytes)
                {
                    uint64_t reserved = 0;
                    const auto [resident, transient] = residentTotal(&reserved);
                    if (resident + transient + reserved + TextureBytes::Chain(e.Format, e.Width, e.Height, e.Target) > settings.BudgetBytes)
                        continue; // no room for its new object yet (a drop under way frees some)
                }
                if (!e.Client->BeginTransition(e.Target, immediate))
                    continue;
                e.InFlight = true;
                e.Finer = finer;
                e.Moving = e.Target;
                inFlight++;
                changed = true;
                if (immediate)
                {
                    uint64_t used = 0;
                    while (!e.Client->StepTransition(UINT64_MAX, true, used))
                        uploaded += used;
                    uploaded += used;
                    e.InFlight = false;
                    inFlight--;
                }
            }

        const auto [resident, transient] = residentTotal();
        uint64_t wantedBytes = 0, wholeBytes = 0;
        uint32_t pinned = 0, below = 0, atMin = 0;
        for (size_t i : live)
        {
            const Entry& e = s.Entries[i];
            wantedBytes += TextureBytes::Chain(e.Format, e.Width, e.Height, e.Pinned ? e.Top : e.Wanted);
            wholeBytes += TextureBytes::Chain(e.Format, e.Width, e.Height, e.Top);
            pinned += e.Pinned ? 1 : 0;
            below += e.Resident > e.Wanted && !e.Pinned ? 1 : 0;
            atMin += e.Resident == e.Min ? 1 : 0;
        }
        TextureStreaming::Stats& st = s.Stats;
        st.Budget = settings.BudgetBytes;
        st.ResidentBytes = resident;
        st.TransientBytes = transient;
        st.WantedBytes = wantedBytes;
        st.WholeBytes = wholeBytes;
        st.PeakBytes = std::max(st.PeakBytes, resident + transient);
        st.UploadedBytes += uploaded;
        st.LastFrameUploadBytes = consumeNotes ? uploaded : st.LastFrameUploadBytes + uploaded;
        st.Textures = uint32_t(live.size());
        st.Pinned = pinned;
        st.InFlight = 0;
        for (size_t i : live)
            st.InFlight += s.Entries[i].InFlight ? 1 : 0;
        st.BelowWanted = below;
        st.AtMinimum = atMin;
        if (consumeNotes && settings.BudgetBytes && resident + transient > settings.BudgetBytes)
            st.OverBudgetFrames++;
        st.Frame = s.Frame;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        st.LastUpdateMilliseconds = consumeNotes ? ms : st.LastUpdateMilliseconds + ms;
        st.MaxUpdateMilliseconds = std::max(st.MaxUpdateMilliseconds, st.LastUpdateMilliseconds);
        return changed;
    }

    void TextureStreaming::Update()
    {
        ZM_PROFILE_SCOPE("Texture streaming");
        std::lock_guard lock(S().Mutex);
        Round(true, Immediate());
    }

    void TextureStreaming::Flush(int maxRounds)
    {
        std::lock_guard lock(S().Mutex);
        bool changed = Round(true, true);
        for (int round = 1; changed && round < maxRounds; round++)
            changed = Round(false, true);
    }

    static std::atomic<uint64_t> s_Holes{ 0 };
    void TextureStreaming::NoteHole() { s_Holes++; }

    std::string TextureStreaming::FormatStats(uint64_t frame)
    {
        const Stats st = GetStats();
        return std::format("Texture residency: frame={} resident={} transient={} budget={} peak={} wanted={} whole={} textures={} pinned={} inflight={} below={} "
                           "minimum={} in={} dropped={} failed={} over={} holes={} upload={} uploaded={} update_ms={:.3f} max_update_ms={:.3f}",
                           frame, st.ResidentBytes, st.TransientBytes, st.Budget, st.PeakBytes, st.WantedBytes, st.WholeBytes, st.Textures, st.Pinned, st.InFlight,
                           st.BelowWanted, st.AtMinimum, st.StreamedIn, st.Dropped, st.Failed, st.OverBudgetFrames, st.Holes, st.LastFrameUploadBytes,
                           st.UploadedBytes, st.LastUpdateMilliseconds, st.MaxUpdateMilliseconds);
    }

    TextureStreaming::Stats TextureStreaming::GetStats()
    {
        std::lock_guard lock(S().Mutex);
        Stats st = S().Stats;
        st.Holes = s_Holes.load();
        return st;
    }

    void TextureStreaming::ResetStats()
    {
        std::lock_guard lock(S().Mutex);
        Stats& st = S().Stats;
        const Stats keep = st;
        st = Stats();
        st.Budget = keep.Budget;
        st.ResidentBytes = keep.ResidentBytes; // (the peak starts again at the next Update)
        st.TransientBytes = keep.TransientBytes;
        st.Textures = keep.Textures;
        st.Frame = keep.Frame;
        s_Holes = 0;
    }

    std::vector<TextureStreaming::TextureInfo> TextureStreaming::Inspect()
    {
        std::lock_guard lock(S().Mutex);
        const State& s = S();
        std::vector<TextureInfo> out;
        for (const Entry& e : s.Entries)
        {
            if (!e.Live)
                continue;
            TextureInfo t;
            t.Name = e.Client ? e.Client->GetName() : std::string();
            t.Width = e.Width;
            t.Height = e.Height;
            t.Format = e.Format;
            t.Levels = e.Levels;
            t.TopMip = e.Top;
            t.MinMip = e.Min;
            t.Resident = e.Resident;
            t.Wanted = e.Pinned ? e.Top : e.Wanted;
            t.FrameWanted = e.LastFrameWanted;
            t.Target = e.Target;
            t.ResidentBytes = TextureBytes::Chain(e.Format, e.Width, e.Height, e.Resident);
            t.WantedBytes = TextureBytes::Chain(e.Format, e.Width, e.Height, t.Wanted);
            t.FullBytes = TextureBytes::Chain(e.Format, e.Width, e.Height, e.Top);
            t.Priority = e.Priority;
            t.FramesSinceSeen = s.Frame - e.LastSeen;
            t.Pinned = e.Pinned;
            t.InFlight = e.InFlight;
            t.Failed = e.Failed;
            out.push_back(std::move(t));
        }
        return out;
    }

    void TextureStreaming::SetDebugView(bool enabled) { S().DebugView = enabled; }
    bool TextureStreaming::IsDebugView() { return S().DebugView; }

    glm::vec4 TextureStreaming::DebugColor(int residentMinusWanted, bool streamed)
    {
        if (!streamed)
            return { 0.55f, 0.55f, 0.55f, 1.0f };
        if (residentMinusWanted < 0)
            return { 0.20f, 0.45f, 1.00f, 1.0f }; // finer than needed (kept while there is room)
        if (residentMinusWanted == 0)
            return { 0.15f, 0.85f, 0.25f, 1.0f };
        if (residentMinusWanted == 1)
            return { 1.00f, 0.85f, 0.10f, 1.0f };
        return { 1.00f, 0.20f, 0.15f, 1.0f };
    }

    int TextureStreaming::DebugClass(const Texture2D* texture)
    {
        if (!texture || texture->m_StreamIndex < 0)
            return 0;
        const Entry& e = S().Entries[size_t(texture->m_StreamIndex)];
        const int delta = int(e.Resident) - int(e.Pinned ? e.Top : e.Wanted);
        return delta == 0 ? 1 : delta < 0 ? 2 : delta == 1 ? 3 : 4;
    }

}
