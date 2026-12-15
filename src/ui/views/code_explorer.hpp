#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "../theme.hpp"

namespace ui {

struct MethodSymbol {
    std::string name;
    std::string returnType;
    std::string parameters;
    std::string rva;
    std::string offset;
    std::string va;
    std::string signature;
};

struct TypeSymbol {
    std::string name;
    std::string namesp;
    std::string kind = "class"; // "class", "struct", "enum", "interface"
    int typeDefIndex = 0;
    std::vector<MethodSymbol> methods;
    std::string rawSource;
};

class CodeExplorer {
public:
    CodeExplorer();
    ~CodeExplorer();

    // Render the C# symbol & decompiled code explorer view
    void Render(float topOffset);

    // Load and parse dump.cs file asynchronously on TaskQueue (non-blocking)
    bool LoadDumpFile(const std::string& dumpCsPath);
    void Clear();

    bool HasData() const { return !m_types.empty(); }
    bool IsLoading() const;
    float GetLoadProgress() const;
    size_t GetTypeCount() const { return m_types.size(); }
    const std::string& GetCurrentDumpPath() const { return m_currentDumpPath; }

private:
    struct AsyncLoadState {
        std::atomic<bool> alive{true};
        std::atomic<uint64_t> generation{0};
        std::atomic<bool> isLoading{false};
        std::atomic<float> progress{0.0f};
        std::atomic<size_t> parsedTypes{0};
        std::atomic<size_t> bytesRead{0};
        std::atomic<size_t> totalBytes{0};
        std::mutex statusMutex;
        std::string statusText;
        std::string errorText;
    };

    std::shared_ptr<AsyncLoadState> m_loadState;
    std::string m_currentDumpPath;
    std::vector<TypeSymbol> m_types;
    std::vector<size_t> m_filteredIndices;

    char m_searchQuery[128] = {0};
    int m_selectedTypeIdx = -1;
    int m_cachedLinesTypeActualIdx = -1;
    std::vector<std::string> m_cachedLines;

    void FilterTypes();
    void UpdateCachedLines();
    void OpenBrowseDialog();
    void RenderLoadingView(const ImVec2& avail);
    void RenderEmptyView(const ImVec2& avail);
    void RenderTypeTree(float width);
    void RenderCodeViewer();
    void RenderHighlightedCode(const std::string& code);
};

} // namespace ui
