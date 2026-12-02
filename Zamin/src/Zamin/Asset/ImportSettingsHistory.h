#pragma once

/// @file
/// @brief Undo / redo of assets' import settings (the editor's texture import settings): every applied change is a step
/// with the settings before and after; undoing one writes the "before" settings back and reimports the asset.

#include "Zamin/Asset/AssetMetadata.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Zamin {

    class ImportSettingsHistory
    {
    public:
        struct Step
        {
            std::string Asset;               ///< asset-relative path
            AssetImportSettings Before, After;
            std::string Name;                ///< what changed ("Max size 512", ...)
        };

        explicit ImportSettingsHistory(size_t limit = 100) : m_Limit(limit ? limit : 1) {}

        /// A change that was applied: the steps that were undone are gone (no redo after a new change). A step whose
        /// settings did not change is not kept. Returns whether it was kept.
        bool Push(Step step);
        bool CanUndo() const { return m_Current > 0; }
        bool CanRedo() const { return m_Current < m_Steps.size(); }
        /// The step to take back (apply its Before) / to do again (apply its After); nullopt when there is none.
        std::optional<Step> Undo();
        std::optional<Step> Redo();
        const Step* PeekUndo() const { return CanUndo() ? &m_Steps[m_Current - 1] : nullptr; }
        const Step* PeekRedo() const { return CanRedo() ? &m_Steps[m_Current] : nullptr; }
        size_t GetSize() const { return m_Steps.size(); }
        size_t GetCurrent() const { return m_Current; }
        void Clear();

    private:
        std::vector<Step> m_Steps;
        size_t m_Current = 0;  // steps before this index are done
        size_t m_Limit;
    };

}
