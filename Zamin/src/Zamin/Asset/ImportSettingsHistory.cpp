#include "Zamin/Asset/ImportSettingsHistory.h"

namespace Zamin {

    bool ImportSettingsHistory::Push(Step step)
    {
        if (step.Before == step.After)
            return false;
        m_Steps.erase(m_Steps.begin() + std::ptrdiff_t(m_Current), m_Steps.end());
        m_Steps.push_back(std::move(step));
        if (m_Steps.size() > m_Limit)
            m_Steps.erase(m_Steps.begin(), m_Steps.begin() + std::ptrdiff_t(m_Steps.size() - m_Limit));
        m_Current = m_Steps.size();
        return true;
    }

    std::optional<ImportSettingsHistory::Step> ImportSettingsHistory::Undo()
    {
        if (!CanUndo())
            return std::nullopt;
        return m_Steps[--m_Current];
    }

    std::optional<ImportSettingsHistory::Step> ImportSettingsHistory::Redo()
    {
        if (!CanRedo())
            return std::nullopt;
        return m_Steps[m_Current++];
    }

    void ImportSettingsHistory::Clear()
    {
        m_Steps.clear();
        m_Current = 0;
    }

}
