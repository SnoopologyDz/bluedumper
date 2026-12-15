#include "code_explorer.hpp"
#include "../animations.hpp"
#include "../../core/task_queue.hpp"
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <windows.h>
#include <commdlg.h>

namespace ui {

namespace {

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), out.data(), len);
    return out;
}

std::string WideToUtf8(const wchar_t* wide) {
    if (!wide || !*wide) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), len, nullptr, nullptr);
    return out;
}

bool StrCaseContains(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](char ch1, char ch2) {
            return std::tolower(static_cast<unsigned char>(ch1)) ==
                   std::tolower(static_cast<unsigned char>(ch2));
        }
    );
    return it != haystack.end();
}

std::string_view TrimView(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

void ParseRvaComment(std::string_view line, MethodSymbol& meth) {
    auto extractAfter = [&](std::string_view key) -> std::string {
        size_t pos = line.find(key);
        if (pos == std::string_view::npos) return {};
        pos += key.size();
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
        size_t end = pos;
        while (end < line.size() && line[end] != ' ' && line[end] != '\t' && line[end] != '\r') ++end;
        return std::string(line.substr(pos, end - pos));
    };

    meth.rva = extractAfter("RVA:");
    meth.offset = extractAfter("Offset:");
    meth.va = extractAfter("VA:");
}

std::vector<TypeSymbol> ParseDumpBuffer(
    const std::string& buffer,
    const std::shared_ptr<void>& /*keepAlive*/,
    std::atomic<float>& progressOut,
    std::atomic<size_t>& parsedTypesOut,
    std::atomic<uint64_t>& generation,
    uint64_t myGen,
    std::mutex& statusMutex,
    std::string& statusText)
{
    std::vector<TypeSymbol> types;
    types.reserve(16384);

    std::string currentNamespace = "-";
    TypeSymbol currentType;
    bool inType = false;
    std::string typeCodeAcc;
    typeCodeAcc.reserve(2048);

    MethodSymbol currentMethod;
    bool pendingMethodRva = false;

    const size_t totalSize = buffer.size();
    size_t pos = 0;
    size_t lineCounter = 0;

    while (pos < totalSize) {
        if (generation.load(std::memory_order_relaxed) != myGen) {
            return {};
        }

        size_t nl = buffer.find('\n', pos);
        if (nl == std::string::npos) nl = totalSize;
        std::string_view line(buffer.data() + pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        pos = nl + 1;
        ++lineCounter;

        if ((lineCounter & 4095) == 0 && totalSize > 0) {
            float parseFrac = static_cast<float>(pos) / static_cast<float>(totalSize);
            progressOut.store(0.20f + 0.78f * parseFrac, std::memory_order_relaxed);
            parsedTypesOut.store(types.size(), std::memory_order_relaxed);
            if ((lineCounter & 16383) == 0) {
                std::lock_guard<std::mutex> lk(statusMutex);
                char buf[128];
                snprintf(buf, sizeof(buf), "Parsing C# types... (%zu types indexed)", types.size());
                statusText = buf;
            }
        }

        // Namespace tracking: // Namespace: UnityEngine
        if (line.size() >= 13 && line.compare(0, 13, "// Namespace:") == 0) {
            std::string_view ns = TrimView(line.substr(13));
            currentNamespace = ns.empty() ? "-" : std::string(ns);
            continue;
        }

        // Method RVA annotation: // RVA: 0x... Offset: 0x... VA: 0x...
        if ((line.size() >= 8 && line.compare(0, 8, "\t// RVA:") == 0) ||
            (line.size() >= 11 && line.compare(0, 11, "    // RVA:") == 0)) {
            ParseRvaComment(line, currentMethod);
            pendingMethodRva = true;
            if (inType) {
                typeCodeAcc.append(line);
                typeCodeAcc.push_back('\n');
            }
            continue;
        }

        // Type definition: public class Foo // TypeDefIndex: 40808
        size_t typeDefIdx = line.find("// TypeDefIndex:");
        if (typeDefIdx != std::string_view::npos &&
            (line.find("class ") != std::string_view::npos ||
             line.find("struct ") != std::string_view::npos ||
             line.find("enum ") != std::string_view::npos ||
             line.find("interface ") != std::string_view::npos)) {
            if (inType) {
                currentType.rawSource = std::move(typeCodeAcc);
                types.push_back(std::move(currentType));
                currentType = TypeSymbol();
                typeCodeAcc.clear();
                typeCodeAcc.reserve(2048);
            }

            inType = true;
            currentType.namesp = currentNamespace;
            pendingMethodRva = false;

            if (line.find("interface ") != std::string_view::npos) currentType.kind = "interface";
            else if (line.find("struct ") != std::string_view::npos) currentType.kind = "struct";
            else if (line.find("enum ") != std::string_view::npos) currentType.kind = "enum";
            else currentType.kind = "class";

            // Extract TypeDefIndex integer
            std::string_view idxView = TrimView(line.substr(typeDefIdx + 16));
            int parsedIdx = 0;
            for (char c : idxView) {
                if (c >= '0' && c <= '9') {
                    parsedIdx = parsedIdx * 10 + (c - '0');
                } else {
                    break;
                }
            }
            currentType.typeDefIndex = parsedIdx;

            // Parse type name
            std::string_view sub = line.substr(0, typeDefIdx);
            size_t kindPos = sub.find(currentType.kind);
            if (kindPos != std::string_view::npos) {
                std::string_view afterKind = sub.substr(kindPos + currentType.kind.length());
                afterKind = TrimView(afterKind);
                size_t colonPos = afterKind.find(':');
                if (colonPos != std::string_view::npos) {
                    afterKind = afterKind.substr(0, colonPos);
                }
                afterKind = TrimView(afterKind);
                if (!afterKind.empty()) {
                    currentType.name = std::string(afterKind);
                }
            }

            typeCodeAcc.append(line);
            typeCodeAcc.push_back('\n');
            continue;
        }

        // Inside a type
        if (inType) {
            typeCodeAcc.append(line);
            typeCodeAcc.push_back('\n');

            if (pendingMethodRva) {
                pendingMethodRva = false;
                currentMethod.signature = std::string(TrimView(line));

                size_t parenOpen = line.find('(');
                if (parenOpen != std::string_view::npos) {
                    std::string_view beforeParen = line.substr(0, parenOpen);
                    size_t space = beforeParen.find_last_of(" \t");
                    if (space != std::string_view::npos) {
                        currentMethod.name = std::string(beforeParen.substr(space + 1));
                    } else {
                        currentMethod.name = std::string(beforeParen);
                    }
                }
                currentType.methods.push_back(std::move(currentMethod));
                currentMethod = MethodSymbol();
            }

            if (line == "}" || line == "};") {
                currentType.rawSource = std::move(typeCodeAcc);
                types.push_back(std::move(currentType));
                currentType = TypeSymbol();
                typeCodeAcc.clear();
                typeCodeAcc.reserve(2048);
                inType = false;
            }
        }
    }

    if (inType) {
        currentType.rawSource = std::move(typeCodeAcc);
        types.push_back(std::move(currentType));
    }

    parsedTypesOut.store(types.size(), std::memory_order_relaxed);
    return types;
}

} // namespace

CodeExplorer::CodeExplorer()
    : m_loadState(std::make_shared<AsyncLoadState>()) {
    m_searchQuery[0] = '\0';
}

CodeExplorer::~CodeExplorer() {
    if (m_loadState) {
        m_loadState->alive.store(false, std::memory_order_release);
        m_loadState->generation.fetch_add(1, std::memory_order_acq_rel);
    }
}

bool CodeExplorer::IsLoading() const {
    return m_loadState && m_loadState->isLoading.load(std::memory_order_acquire);
}

float CodeExplorer::GetLoadProgress() const {
    return m_loadState ? m_loadState->progress.load(std::memory_order_acquire) : 0.0f;
}

void CodeExplorer::Clear() {
    if (m_loadState) {
        m_loadState->generation.fetch_add(1, std::memory_order_acq_rel);
        m_loadState->isLoading.store(false, std::memory_order_release);
        m_loadState->progress.store(0.0f, std::memory_order_release);
        m_loadState->parsedTypes.store(0, std::memory_order_release);
        m_loadState->bytesRead.store(0, std::memory_order_release);
        m_loadState->totalBytes.store(0, std::memory_order_release);
        std::lock_guard<std::mutex> lk(m_loadState->statusMutex);
        m_loadState->statusText.clear();
        m_loadState->errorText.clear();
    }
    m_types.clear();
    m_filteredIndices.clear();
    m_selectedTypeIdx = -1;
    m_cachedLinesTypeActualIdx = -1;
    m_cachedLines.clear();
    m_currentDumpPath.clear();
}

bool CodeExplorer::LoadDumpFile(const std::string& dumpCsPath) {
    if (dumpCsPath.empty()) return false;

    std::error_code ec;
    std::filesystem::path fsPath(Utf8ToWide(dumpCsPath));
    if (!std::filesystem::exists(fsPath, ec) || !std::filesystem::is_regular_file(fsPath, ec)) {
        std::lock_guard<std::mutex> lk(m_loadState->statusMutex);
        m_loadState->errorText = "File not found: " + dumpCsPath;
        return false;
    }

    const uint64_t newGen = m_loadState->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_currentDumpPath = dumpCsPath;
    m_types.clear();
    m_filteredIndices.clear();
    m_selectedTypeIdx = -1;
    m_cachedLinesTypeActualIdx = -1;
    m_cachedLines.clear();

    m_loadState->isLoading.store(true, std::memory_order_release);
    m_loadState->progress.store(0.02f, std::memory_order_release);
    m_loadState->parsedTypes.store(0, std::memory_order_release);
    m_loadState->bytesRead.store(0, std::memory_order_release);
    m_loadState->totalBytes.store(static_cast<size_t>(std::filesystem::file_size(fsPath, ec)), std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(m_loadState->statusMutex);
        m_loadState->statusText = "Opening dump.cs...";
        m_loadState->errorText.clear();
    }

    auto state = m_loadState;
    bluedump::core::TaskQueue::instance().dispatch([this, state, newGen, fsPath, dumpCsPath]() {
        if (!state->alive.load(std::memory_order_acquire) ||
            state->generation.load(std::memory_order_acquire) != newGen) {
            return;
        }

        std::ifstream file(fsPath, std::ios::binary | std::ios::ate);
        if (!file.is_open()) {
            bluedump::core::TaskQueue::instance().post_main([this, state, newGen, dumpCsPath]() {
                if (!state->alive.load(std::memory_order_acquire) ||
                    state->generation.load(std::memory_order_acquire) != newGen) {
                    return;
                }
                {
                    std::lock_guard<std::mutex> lk(state->statusMutex);
                    state->errorText = "Failed to open dump.cs: " + dumpCsPath;
                }
                state->isLoading.store(false, std::memory_order_release);
            });
            return;
        }

        const size_t fileSize = static_cast<size_t>(file.tellg());
        file.seekg(0, std::ios::beg);
        state->totalBytes.store(fileSize, std::memory_order_relaxed);

        std::string buffer;
        buffer.resize(fileSize);

        constexpr size_t kChunkSize = 4 * 1024 * 1024;
        size_t offset = 0;
        while (offset < fileSize) {
            if (!state->alive.load(std::memory_order_acquire) ||
                state->generation.load(std::memory_order_acquire) != newGen) {
                return;
            }
            size_t toRead = (std::min)(kChunkSize, fileSize - offset);
            file.read(buffer.data() + offset, static_cast<std::streamsize>(toRead));
            std::streamsize got = file.gcount();
            if (got <= 0) break;
            offset += static_cast<size_t>(got);
            state->bytesRead.store(offset, std::memory_order_relaxed);

            float readFrac = fileSize > 0 ? static_cast<float>(offset) / static_cast<float>(fileSize) : 1.0f;
            state->progress.store(0.02f + 0.18f * readFrac, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lk(state->statusMutex);
                char msg[128];
                snprintf(msg, sizeof(msg), "Reading dump.cs (%.1f / %.1f MB)...",
                         offset / (1024.0 * 1024.0), fileSize / (1024.0 * 1024.0));
                state->statusText = msg;
            }
        }
        buffer.resize(offset);
        file.close();

        {
            std::lock_guard<std::mutex> lk(state->statusMutex);
            state->statusText = "Indexing C# types & RVA tables...";
        }

        auto parsed = ParseDumpBuffer(
            buffer,
            state,
            state->progress,
            state->parsedTypes,
            state->generation,
            newGen,
            state->statusMutex,
            state->statusText
        );

        if (!state->alive.load(std::memory_order_acquire) ||
            state->generation.load(std::memory_order_acquire) != newGen) {
            return;
        }

        state->progress.store(0.99f, std::memory_order_relaxed);
        bluedump::core::TaskQueue::instance().post_main([this, state, newGen, types = std::move(parsed)]() mutable {
            if (!state->alive.load(std::memory_order_acquire) ||
                state->generation.load(std::memory_order_acquire) != newGen) {
                return;
            }
            m_types = std::move(types);
            FilterTypes();
            if (!m_filteredIndices.empty()) {
                m_selectedTypeIdx = 0;
            } else {
                m_selectedTypeIdx = -1;
            }
            m_cachedLinesTypeActualIdx = -1;
            m_cachedLines.clear();
            state->progress.store(1.0f, std::memory_order_release);
            state->isLoading.store(false, std::memory_order_release);
            ToastManager::Success("Loaded " + std::to_string(m_types.size()) + " C# types from dump.cs");
        });
    });

    return true;
}

void CodeExplorer::FilterTypes() {
    m_filteredIndices.clear();
    std::string_view q = m_searchQuery;

    for (size_t i = 0; i < m_types.size(); ++i) {
        if (q.empty()) {
            m_filteredIndices.push_back(i);
            continue;
        }

        const auto& t = m_types[i];
        if (StrCaseContains(t.name, q) || StrCaseContains(t.namesp, q)) {
            m_filteredIndices.push_back(i);
            continue;
        }

        for (const auto& m : t.methods) {
            if (StrCaseContains(m.name, q) || StrCaseContains(m.rva, q)) {
                m_filteredIndices.push_back(i);
                break;
            }
        }
    }

    if (m_filteredIndices.empty()) {
        m_selectedTypeIdx = -1;
    } else if (m_selectedTypeIdx < 0 || m_selectedTypeIdx >= static_cast<int>(m_filteredIndices.size())) {
        m_selectedTypeIdx = 0;
    }
}

void CodeExplorer::UpdateCachedLines() {
    if (m_selectedTypeIdx < 0 || m_selectedTypeIdx >= static_cast<int>(m_filteredIndices.size())) {
        m_cachedLinesTypeActualIdx = -1;
        m_cachedLines.clear();
        return;
    }

    int actualIdx = static_cast<int>(m_filteredIndices[m_selectedTypeIdx]);
    if (actualIdx == m_cachedLinesTypeActualIdx) {
        return;
    }

    m_cachedLinesTypeActualIdx = actualIdx;
    m_cachedLines.clear();

    const std::string& src = m_types[actualIdx].rawSource;
    size_t pos = 0;
    while (pos < src.size()) {
        size_t nl = src.find('\n', pos);
        if (nl == std::string::npos) nl = src.size();
        m_cachedLines.emplace_back(src.data() + pos, nl - pos);
        pos = nl + 1;
    }
}

void CodeExplorer::OpenBrowseDialog() {
    wchar_t fileBuf[MAX_PATH] = {0};
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = L"dump.cs Files (*.cs)\0*.cs\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (GetOpenFileNameW(&ofn)) {
        std::string u8Path = WideToUtf8(fileBuf);
        if (!u8Path.empty()) {
            LoadDumpFile(u8Path);
        }
    }
}

void CodeExplorer::Render(float topOffset) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 pos = ImVec2(viewport->Pos.x, viewport->Pos.y + topOffset);
    ImVec2 size = ImVec2(viewport->Size.x, viewport->Size.y - topOffset);

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                             ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 16.0f));

    if (ImGui::Begin("##CodeExplorerView", nullptr, flags)) {
        ImVec2 avail = ImGui::GetContentRegionAvail();

        if (IsLoading()) {
            RenderLoadingView(avail);
        } else if (m_types.empty()) {
            RenderEmptyView(avail);
        } else {
            // Split View: Left panel (Types List) ~360px, Right panel (Methods & Decompiled C# Code)
            float leftWidth = 360.0f;
            RenderTypeTree(leftWidth);

            ImGui::SameLine(0, 16.0f);

            RenderCodeViewer();
        }
    }
    ImGui::End();

    ImGui::PopStyleVar();
}

void CodeExplorer::RenderLoadingView(const ImVec2& avail) {
    const float cardW = 500.0f;
    const float cardH = 190.0f;
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2 cardMin(origin.x + (avail.x - cardW) * 0.5f, origin.y + (avail.y - cardH) * 0.42f);
    ImVec2 cardMax(cardMin.x + cardW, cardMin.y + cardH);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    Theme::DrawGlassCard(
        dl, cardMin, cardMax,
        colors::ToU32(colors::ObsidianGlassCard, 0.90f),
        colors::ToU32(colors::NeonCyan, 0.65f),
        14.0f, 0.45f
    );

    // Animated spinning neon ring
    ImVec2 spinnerCenter(cardMin.x + 48.0f, cardMin.y + 52.0f);
    Theme::DrawSpinner(dl, spinnerCenter, 16.0f, colors::ToU32(colors::NeonCyanLight), 2.8f);

    std::string statusCopy;
    {
        std::lock_guard<std::mutex> lk(m_loadState->statusMutex);
        statusCopy = m_loadState->statusText;
    }

    ImGui::SetCursorScreenPos(ImVec2(cardMin.x + 80.0f, cardMin.y + 32.0f));
    ImGui::BeginGroup();
    if (Theme::FontBold) ImGui::PushFont(Theme::FontBold);
    ImGui::TextColored(colors::TextPrimary, "Loading dump.cs Asynchronously");
    if (Theme::FontBold) ImGui::PopFont();
    ImGui::TextColored(colors::NeonCyanLight, "%s", statusCopy.c_str());
    ImGui::EndGroup();

    float frac = m_loadState->progress.load(std::memory_order_acquire);
    size_t typesSoFar = m_loadState->parsedTypes.load(std::memory_order_acquire);
    char overlay[96];
    if (typesSoFar > 0) {
        snprintf(overlay, sizeof(overlay), "%.0f%%  (%zu types)", frac * 100.0f, typesSoFar);
    } else {
        snprintf(overlay, sizeof(overlay), "%.0f%%", frac * 100.0f);
    }

    ImGui::SetCursorScreenPos(ImVec2(cardMin.x + 28.0f, cardMin.y + 96.0f));
    Theme::DrawNeonProgressBar(frac, ImVec2(cardW - 56.0f, 22.0f), overlay);

    ImGui::SetCursorScreenPos(ImVec2(cardMin.x + 28.0f, cardMin.y + 136.0f));
    std::string fileLabel = std::filesystem::path(Utf8ToWide(m_currentDumpPath)).filename().string();
    if (fileLabel.size() > 36) {
        fileLabel = fileLabel.substr(0, 33) + "...";
    }
    ImGui::TextColored(colors::TextMuted, "File: %s", fileLabel.c_str());

    ImGui::SetCursorScreenPos(ImVec2(cardMax.x - 110.0f, cardMin.y + 132.0f));
    if (Theme::DrawCyberButton("Cancel", ImVec2(82.0f, 26.0f), colors::ErrorCoral, false)) {
        Clear();
    }
}

void CodeExplorer::RenderEmptyView(const ImVec2& avail) {
    std::string errCopy;
    {
        std::lock_guard<std::mutex> lk(m_loadState->statusMutex);
        errCopy = m_loadState->errorText;
    }

    ImGui::SetCursorPos(ImVec2(avail.x * 0.25f, avail.y * 0.35f));
    ImGui::BeginGroup();
    if (Theme::FontBold) ImGui::PushFont(Theme::FontBold);
    ImGui::TextColored(colors::TextPrimary, "No C# dump.cs file currently loaded");
    if (Theme::FontBold) ImGui::PopFont();
    ImGui::Spacing();
    ImGui::TextColored(colors::TextMuted, "Select an app from the grid to dump its IL2CPP symbols, or browse an existing dump.cs:");
    if (!errCopy.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(colors::ErrorCoral, "%s", errCopy.c_str());
    }
    ImGui::Spacing();

    if (Theme::DrawCyberButton("  Browse dump.cs...  ", ImVec2(190.0f, 36.0f), colors::CyberViolet, true)) {
        OpenBrowseDialog();
    }
    ImGui::EndGroup();
}

void CodeExplorer::RenderTypeTree(float width) {
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(22, 6, 9, 160));
    ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::GlassBorder, 0.40f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 12.0f));

    if (ImGui::BeginChild("##TypeTreePanel", ImVec2(width, avail.y), true)) {
        // Search bar + Browse button
        ImGui::SetNextItemWidth(width - 104.0f);
        if (ImGui::InputTextWithHint("##SymbolSearch", "Filter types or RVAs...", m_searchQuery, sizeof(m_searchQuery))) {
            FilterTypes();
        }
        ImGui::SameLine(0, 6.0f);
        if (Theme::DrawCyberButton("Open...", ImVec2(72.0f, 28.0f), colors::CyberVioletLight, false)) {
            OpenBrowseDialog();
        }

        ImGui::Spacing();
        char countStr[64];
        snprintf(countStr, sizeof(countStr), "Showing %zu / %zu types", m_filteredIndices.size(), m_types.size());
        ImGui::TextColored(colors::TextMuted, "%s", countStr);
        ImGui::Separator();
        ImGui::Spacing();

        // Virtualized List using ImGuiListClipper for high performance
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(m_filteredIndices.size()));

        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                size_t actualIdx = m_filteredIndices[i];
                const auto& type = m_types[actualIdx];

                bool isSelected = (m_selectedTypeIdx == i);
                ImGui::PushID(static_cast<int>(actualIdx));

                ImVec4 kindCol = colors::CyberViolet;
                if (type.kind == "struct") kindCol = colors::NeonCyan;
                else if (type.kind == "enum") kindCol = colors::WarningAmber;
                else if (type.kind == "interface") kindCol = colors::EmeraldGreen;

                float rowAvailW = ImGui::GetContentRegionAvail().x;
                float badgeAreaW = 84.0f;
                float labelW = (std::max)(80.0f, rowAvailW - badgeAreaW);
                ImVec2 rowMin = ImGui::GetCursorScreenPos();

                std::string displayName = type.name;
                bool truncated = false;
                if (ImGui::CalcTextSize(displayName.c_str()).x > labelW - 8.0f) {
                    truncated = true;
                    if (displayName.size() > 64) displayName.resize(64);
                    while (displayName.size() > 4 &&
                           ImGui::CalcTextSize((displayName + "...").c_str()).x > labelW - 8.0f) {
                        displayName.pop_back();
                    }
                    displayName += "...";
                }

                std::string itemLabel = displayName + "##" + std::to_string(actualIdx);
                ImGui::PushClipRect(rowMin, ImVec2(rowMin.x + labelW, rowMin.y + 24.0f), true);
                if (ImGui::Selectable(itemLabel.c_str(), isSelected, 0, ImVec2(labelW, 22.0f))) {
                    m_selectedTypeIdx = i;
                }
                ImGui::PopClipRect();

                if (truncated && ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", type.name.c_str());
                }

                ImGui::SameLine(0, 6.0f);
                ImGui::TextColored(kindCol, "[%s]", type.kind.c_str());

                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void CodeExplorer::RenderCodeViewer() {
    ImVec2 avail = ImGui::GetContentRegionAvail();

    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(16, 4, 7, 170));
    ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::GlassBorder, 0.40f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 16.0f));

    if (ImGui::BeginChild("##CodeViewerPanel", avail, true)) {
        if (m_selectedTypeIdx >= 0 && m_selectedTypeIdx < static_cast<int>(m_filteredIndices.size())) {
            size_t actualIdx = m_filteredIndices[m_selectedTypeIdx];
            const auto& type = m_types[actualIdx];

            ImGui::TextColored(colors::TextMuted, "Namespace: %s  |  TypeDefIndex: %d",
                               type.namesp.c_str(), type.typeDefIndex);
            if (Theme::FontBold) ImGui::PushFont(Theme::FontBold);
            ImGui::TextColored(colors::TextPrimary, "%s %s", type.kind.c_str(), type.name.c_str());
            if (Theme::FontBold) ImGui::PopFont();

            ImGui::SameLine(avail.x - 140.0f);
            if (Theme::DrawCyberButton("Copy C# Code", ImVec2(120.0f, 26.0f), colors::NeonCyan, false)) {
                ImGui::SetClipboardText(type.rawSource.c_str());
            }

            ImGui::Separator();
            ImGui::Spacing();

            if (!type.methods.empty()) {
                ImGui::TextColored(colors::NeonCyan, "METHODS & RVAS (%zu)", type.methods.size());

                ImGuiTableFlags tableFlags = ImGuiTableFlags_Borders |
                                             ImGuiTableFlags_RowBg |
                                             ImGuiTableFlags_Resizable |
                                             ImGuiTableFlags_ScrollY;

                if (ImGui::BeginTable("##MethodsTable", 4, tableFlags, ImVec2(0, 160.0f))) {
                    ImGui::TableSetupColumn("Method Name", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("RVA", ImGuiTableColumnFlags_WidthFixed, 105.0f);
                    ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, 105.0f);
                    ImGui::TableSetupColumn("VA", ImGuiTableColumnFlags_WidthFixed, 115.0f);
                    ImGui::TableHeadersRow();

                    ImGuiListClipper mClipper;
                    mClipper.Begin(static_cast<int>(type.methods.size()));
                    while (mClipper.Step()) {
                        for (int m = mClipper.DisplayStart; m < mClipper.DisplayEnd; ++m) {
                            const auto& meth = type.methods[m];
                            ImGui::TableNextRow();
                            ImGui::PushID(m);

                            ImGui::TableSetColumnIndex(0);
                            if (ImGui::Selectable(meth.name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) {
                                ImGui::SetClipboardText(meth.rva.c_str());
                            }
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("Click to copy RVA: %s\nSignature: %s",
                                                  meth.rva.c_str(), meth.signature.c_str());
                            }

                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextColored(colors::CyberVioletLight, "%s", meth.rva.c_str());

                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextColored(colors::NeonCyan, "%s", meth.offset.c_str());

                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextColored(colors::TextSecondary, "%s", meth.va.c_str());

                            ImGui::PopID();
                        }
                    }
                    ImGui::EndTable();
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
            }

            ImGui::TextColored(colors::NeonCyan, "DECOMPILED C# DEFINITION");
            ImGui::Spacing();

            UpdateCachedLines();
            RenderHighlightedCode(type.rawSource);
        } else {
            ImGui::TextColored(colors::TextMuted, "Select a type from the list to view its methods and decompiled code");
        }
    }
    ImGui::EndChild();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void CodeExplorer::RenderHighlightedCode(const std::string& /*code*/) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(6, 8, 12, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));

    if (ImGui::BeginChild("##CodeEditorBox", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar)) {
        if (Theme::FontCode) ImGui::PushFont(Theme::FontCode);

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(m_cachedLines.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const std::string& line = m_cachedLines[i];
                ImGui::TextColored(colors::TextMuted, "%4d  ", i + 1);
                ImGui::SameLine(0, 0);

                size_t firstNonWs = line.find_first_not_of(" \t");
                if (firstNonWs != std::string::npos && line.compare(firstNonWs, 2, "//") == 0) {
                    ImGui::TextColored(colors::EmeraldLight, "%s", line.c_str());
                } else if (line.find("class ") != std::string::npos ||
                           line.find("struct ") != std::string::npos ||
                           line.find("enum ") != std::string::npos ||
                           line.find("interface ") != std::string::npos) {
                    ImGui::TextColored(colors::CyberVioletLight, "%s", line.c_str());
                } else if (line.find("public ") != std::string::npos ||
                           line.find("private ") != std::string::npos ||
                           line.find("protected ") != std::string::npos ||
                           line.find("internal ") != std::string::npos) {
                    ImGui::TextColored(colors::TextPrimary, "%s", line.c_str());
                } else {
                    ImGui::TextColored(colors::TextSecondary, "%s", line.c_str());
                }
            }
        }

        if (Theme::FontCode) ImGui::PopFont();
    }
    ImGui::EndChild();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

} // namespace ui
