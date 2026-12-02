#pragma once
// The Texture Residency panel (docs/Rendering.md#texture-residency): every texture read from a file with its resident /
// wanted / target mip level and exact GPU bytes, the active quality level's texture budget as a bar, filters and
// sorting, the mip debug view of the viewport, and the selected texture's import settings (max size, compression,
// streaming, sRGB ...) applied with a reimport and kept in their own undo / redo history.
namespace Zamin {
    class ImportSettingsHistory;
    struct TextureResidencyResult
    {
        bool ProjectChanged = false; // the active level's texture budget was edited: the .zproject is written
    };
    bool* TextureResidencyPanelOpen();
    TextureResidencyResult DrawTextureResidencyPanel();
    // Import setting changes of textures (this panel and the asset inspector): undo / redo write the settings back and
    // reimport the texture. Ctrl+Z / Ctrl+Y while the panel has focus.
    ImportSettingsHistory& TextureImportHistory();
    bool UndoTextureImport();
    bool RedoTextureImport();
    // The panel's window has keyboard focus (the editor routes Ctrl+Z / Ctrl+Y here instead of the scene's undo).
    bool TextureResidencyPanelFocused();
}
