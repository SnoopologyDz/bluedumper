#include "offset_updater_view.hpp"
#include "../animations.hpp"
#include "../../core/task_queue.hpp"
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>

namespace ui {

namespace {

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out((size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), out.data(), len);
    return out;
}

std::string WideToUtf8(const wchar_t* wstr) {
    if (!wstr || wstr[0] == L'\0') return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out((size_t)(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

bool StrCaseContains(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        }
    );
    return it != haystack.end();
}

bool BrowseOpenFile(const wchar_t* filter, const wchar_t* title, char* outBuf, size_t outBufSize) {
    wchar_t fileBuf[MAX_PATH] = {0};
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        std::string utf8 = WideToUtf8(fileBuf);
        if (!utf8.empty()) {
            strncpy_s(outBuf, outBufSize, utf8.c_str(), _TRUNCATE);
            return true;
        }
    }
    return false;
}

bool BrowseSaveFile(const wchar_t* filter, const wchar_t* title, const wchar_t* defExt, const std::string& initialName, char* outBuf, size_t outBufSize) {
    wchar_t fileBuf[MAX_PATH] = {0};
    if (!initialName.empty()) {
        std::wstring wInit = Utf8ToWide(initialName);
        wcsncpy_s(fileBuf, wInit.c_str(), _TRUNCATE);
    }
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) {
        std::string utf8 = WideToUtf8(fileBuf);
        if (!utf8.empty()) {
            strncpy_s(outBuf, outBufSize, utf8.c_str(), _TRUNCATE);
            return true;
        }
    }
    return false;
}

bool BrowseFolder(const wchar_t* title, char* outBuf, size_t outBufSize) {
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool shouldUninit = (hrInit == S_OK || hrInit == S_FALSE);

    bool picked = false;
    IFileOpenDialog* pFileOpen = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                                  IID_IFileOpenDialog, reinterpret_cast<void**>(&pFileOpen));
    if (SUCCEEDED(hr) && pFileOpen) {
        DWORD opts = 0;
        if (SUCCEEDED(pFileOpen->GetOptions(&opts))) {
            pFileOpen->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        if (title) pFileOpen->SetTitle(title);
        if (SUCCEEDED(pFileOpen->Show(GetActiveWindow()))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pFileOpen->GetResult(&pItem)) && pItem) {
                PWSTR pszPath = nullptr;
                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                    std::string utf8 = WideToUtf8(pszPath);
                    if (!utf8.empty()) {
                        strncpy_s(outBuf, outBufSize, utf8.c_str(), _TRUNCATE);
                        picked = true;
                    }
                    CoTaskMemFree(pszPath);
                }
                pItem->Release();
            }
        }
        pFileOpen->Release();
    }

    if (shouldUninit) {
        CoUninitialize();
    }
    return picked;
}

void DrawKpiPill(const char* label, size_t value, const ImVec4& col) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%s: %zu", label, value);
    Theme::DrawBadge(buf, col, true, 6.0f);
}

} // namespace

OffsetUpdaterView::OffsetUpdaterView()
    : m_engine(std::make_shared<bluedump::core::OffsetUpdater>()),
      m_asyncState(std::make_shared<AsyncState>()) {
    RefreshSnapshotsFromEngine();
    RefreshPreviewsFromEngine();
}

OffsetUpdaterView::~OffsetUpdaterView() {
    if (m_asyncState) {
        m_asyncState->alive.store(false, std::memory_order_release);
        m_asyncState->generation.fetch_add(1, std::memory_order_acq_rel);
    }
}

bool OffsetUpdaterView::IsBusy() const {
    return m_asyncState && m_asyncState->busy.load(std::memory_order_acquire);
}

void OffsetUpdaterView::SetDumpPaths(const std::string& dumpCsPath, const std::string& scriptJsonPath) {
    strncpy_s(m_dumpPathBuf, dumpCsPath.c_str(), _TRUNCATE);
    if (!scriptJsonPath.empty()) {
        strncpy_s(m_scriptJsonPathBuf, scriptJsonPath.c_str(), _TRUNCATE);
        m_scriptAutoDetected = false;
    } else {
        m_scriptAutoDetected = true;
        AutoDetectSiblingScriptJson(dumpCsPath);
    }
}

void OffsetUpdaterView::SetDefaultOutputDir(const std::string& outputDir) {
    if (!outputDir.empty()) {
        strncpy_s(m_exportDirBuf, outputDir.c_str(), _TRUNCATE);
    }
}

void OffsetUpdaterView::SetDefaultMappingsPath(const std::string& mappingsPath) {
    if (!mappingsPath.empty()) {
        strncpy_s(m_mappingsPathBuf, mappingsPath.c_str(), _TRUNCATE);
    }
}

void OffsetUpdaterView::SetDefaultFingerprintsPath(const std::string& fingerprintsPath) {
    if (!fingerprintsPath.empty()) {
        strncpy_s(m_fingerprintsPathBuf, fingerprintsPath.c_str(), _TRUNCATE);
    }
}

void OffsetUpdaterView::AutoDetectSiblingScriptJson(const std::string& dumpCsPath) {
    if (dumpCsPath.empty()) return;
    std::error_code ec;
    std::filesystem::path p(Utf8ToWide(dumpCsPath));
    std::filesystem::path sibling = p.parent_path() / L"script.json";
    if (std::filesystem::exists(sibling, ec) && std::filesystem::is_regular_file(sibling, ec)) {
        std::string u8 = WideToUtf8(sibling.c_str());
        strncpy_s(m_scriptJsonPathBuf, u8.c_str(), _TRUNCATE);
        m_scriptAutoDetected = true;
    } else if (m_scriptAutoDetected) {
        m_scriptJsonPathBuf[0] = '\0';
    }
}

void OffsetUpdaterView::RefreshSnapshotsFromEngine() {
    m_resultsSnapshot = m_engine->results();
    m_summarySnapshot = m_engine->summary();
    m_mappingsSnapshot = m_engine->mappings();
    m_categoriesSnapshot = m_engine->categories();
    m_warningsSnapshot = m_engine->warnings();
    m_lastWasHybrid = m_engine->last_run_was_hybrid();
    m_fingerprintCount = m_engine->fingerprint_count();

    const auto& sj = m_engine->last_script_json();
    m_hasScriptInitBase = sj.init_base_address.has_value();
    m_scriptInitBaseAddr = sj.init_base_address.value_or(0);
    m_scriptInitBaseSymbol = sj.init_base_symbol;
    m_scriptMetadataCount = sj.metadata_count;
    if (!m_hasScriptInitBase) {
        if (const auto* ib = m_engine->find_result("BaseChain::InitBase");
            ib && !ib->new_offset.empty() && ib->source != "-") {
            if (auto parsed = bluedump::core::parse_hex_offset(ib->new_offset)) {
                m_hasScriptInitBase = true;
                m_scriptInitBaseAddr = *parsed;
                m_scriptInitBaseSymbol = ib->resolved_class;
            }
        }
    }

    if (m_selectedResultIdx >= static_cast<int>(m_resultsSnapshot.size())) {
        m_selectedResultIdx = -1;
    }
}

void OffsetUpdaterView::RefreshPreviewsFromEngine() {
    if (m_resultsSnapshot.empty()) {
        m_previewTexts[0] = "// Run Analyze or Pattern Scan (Hybrid) to generate Offsets.h preview.\n";
        m_previewTexts[1] = "// Run Analyze or Pattern Scan (Hybrid) to generate Bones.h preview.\n";
        m_previewTexts[2] = "No analysis report yet.\nSelect a dump.cs file and click Run Analyze or Scan (Hybrid).\n";
        m_previewTexts[3] = "// No changed/moved offsets yet.\n";
    } else {
        m_previewTexts[0] = m_engine->generate_offsets_h_text(m_lastWasHybrid);
        m_previewTexts[1] = m_engine->generate_bones_h_text(m_lastWasHybrid);
        m_previewTexts[2] = m_engine->generate_report_text(m_lastWasHybrid);
        m_previewTexts[3] = m_engine->generate_changed_only_text();
        if (m_previewTexts[3].empty()) {
            m_previewTexts[3] = "// All resolved offsets match baseline (0 moved/changed).\n";
        }
    }
    for (int i = 0; i < 4; ++i) {
        SplitPreviewLines(i);
    }
}

void OffsetUpdaterView::SplitPreviewLines(int tabIdx) {
    auto& out = m_previewLines[tabIdx];
    out.clear();
    const std::string& src = m_previewTexts[tabIdx];
    size_t pos = 0;
    while (pos < src.size()) {
        size_t nl = src.find('\n', pos);
        if (nl == std::string::npos) nl = src.size();
        size_t len = nl - pos;
        if (len > 0 && src[pos + len - 1] == '\r') --len;
        out.emplace_back(src.data() + pos, len);
        pos = nl + 1;
    }
}

void OffsetUpdaterView::StartAnalyzeTask() {
    if (IsBusy()) return;
    std::string dumpPath = m_dumpPathBuf;
    std::string scriptPath = m_scriptJsonPathBuf;
    if (dumpPath.empty()) {
        ToastManager::Warning("Select a dump.cs file first.");
        return;
    }

    const uint64_t gen = m_asyncState->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_asyncState->busy.store(true, std::memory_order_release);
    m_asyncState->progress.store(0.02f, std::memory_order_release);
    m_asyncState->taskKind.store(ActiveTaskKind::Analyze, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(m_asyncState->statusMutex);
        m_asyncState->statusText = "Starting Analyze on dump.cs...";
    }

    auto engine = m_engine;
    auto state = m_asyncState;
    bluedump::core::TaskQueue::instance().dispatch([this, engine, state, gen, dumpPath, scriptPath]() {
        bool ok = engine->analyze(dumpPath, scriptPath, [state](float frac, const std::string& status) {
            state->progress.store(frac, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lk(state->statusMutex);
            state->statusText = status;
        });

        bluedump::core::TaskQueue::instance().post_main([this, engine, state, gen, ok]() {
            if (!state->alive.load(std::memory_order_acquire) ||
                state->generation.load(std::memory_order_acquire) != gen) {
                return;
            }
            RefreshSnapshotsFromEngine();
            RefreshPreviewsFromEngine();
            state->progress.store(1.0f, std::memory_order_release);
            state->busy.store(false, std::memory_order_release);
            state->taskKind.store(ActiveTaskKind::None, std::memory_order_release);

            if (ok) {
                char msg[160];
                snprintf(msg, sizeof(msg), "Analyze complete: %zu OK, %zu Changed, %zu NotFound",
                         m_summarySnapshot.ok, m_summarySnapshot.changed, m_summarySnapshot.not_found);
                ToastManager::Success(msg);
            } else {
                ToastManager::Error("Failed to parse dump.cs for Analyze.");
            }
        });
    });
}

void OffsetUpdaterView::StartLearnTask() {
    if (IsBusy()) return;
    std::string oldPath = m_oldDumpPathBuf;
    if (oldPath.empty()) {
        ToastManager::Warning("Select an OLD baseline dump.cs first.");
        return;
    }

    const uint64_t gen = m_asyncState->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_asyncState->busy.store(true, std::memory_order_release);
    m_asyncState->progress.store(0.02f, std::memory_order_release);
    m_asyncState->taskKind.store(ActiveTaskKind::LearnFingerprints, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(m_asyncState->statusMutex);
        m_asyncState->statusText = "Learning structural fingerprints from OLD dump.cs...";
    }

    auto engine = m_engine;
    auto state = m_asyncState;
    std::string saveFpPath = m_fingerprintsPathBuf;
    bluedump::core::TaskQueue::instance().dispatch([this, engine, state, gen, oldPath, saveFpPath]() {
        size_t count = engine->learn_fingerprints(oldPath, [state](float frac, const std::string& status) {
            state->progress.store(frac, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lk(state->statusMutex);
            state->statusText = status;
        });

        std::string saveErr;
        bool saved = false;
        if (count > 0 && !saveFpPath.empty()) {
            saved = engine->save_fingerprints(saveFpPath, &saveErr);
        }

        bluedump::core::TaskQueue::instance().post_main([this, engine, state, gen, count, saved, saveFpPath]() {
            if (!state->alive.load(std::memory_order_acquire) ||
                state->generation.load(std::memory_order_acquire) != gen) {
                return;
            }
            m_fingerprintCount = engine->fingerprint_count();
            m_warningsSnapshot = engine->warnings();
            state->progress.store(1.0f, std::memory_order_release);
            state->busy.store(false, std::memory_order_release);
            state->taskKind.store(ActiveTaskKind::None, std::memory_order_release);

            if (count > 0) {
                std::string msg = "Learned " + std::to_string(count) + " structural fingerprints";
                if (saved) msg += " -> " + saveFpPath;
                ToastManager::Success(msg);
            } else {
                ToastManager::Error("Learned 0 fingerprints — check OLD dump.cs path.");
            }
        });
    });
}

void OffsetUpdaterView::StartHybridScanTask() {
    if (IsBusy()) return;
    std::string newPath = m_dumpPathBuf;
    std::string scriptPath = m_scriptJsonPathBuf;
    if (newPath.empty()) {
        ToastManager::Warning("Select a NEW target dump.cs first.");
        return;
    }
    if (m_fingerprintCount == 0) {
        ToastManager::Warning("Learn from OLD dump.cs or load fingerprints.json first (running name-only scan otherwise).");
    }

    const uint64_t gen = m_asyncState->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_asyncState->busy.store(true, std::memory_order_release);
    m_asyncState->progress.store(0.02f, std::memory_order_release);
    m_asyncState->taskKind.store(ActiveTaskKind::HybridScan, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(m_asyncState->statusMutex);
        m_asyncState->statusText = "Running Hybrid Pattern Scan on NEW dump.cs...";
    }

    auto engine = m_engine;
    auto state = m_asyncState;
    bluedump::core::TaskQueue::instance().dispatch([this, engine, state, gen, newPath, scriptPath]() {
        bool ok = engine->hybrid_scan(newPath, scriptPath, [state](float frac, const std::string& status) {
            state->progress.store(frac, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lk(state->statusMutex);
            state->statusText = status;
        });

        bluedump::core::TaskQueue::instance().post_main([this, engine, state, gen, ok]() {
            if (!state->alive.load(std::memory_order_acquire) ||
                state->generation.load(std::memory_order_acquire) != gen) {
                return;
            }
            RefreshSnapshotsFromEngine();
            RefreshPreviewsFromEngine();
            state->progress.store(1.0f, std::memory_order_release);
            state->busy.store(false, std::memory_order_release);
            state->taskKind.store(ActiveTaskKind::None, std::memory_order_release);

            if (ok) {
                char msg[192];
                snprintf(msg, sizeof(msg), "Hybrid Scan: %zu HIGH, %zu MID, %zu LOW, %zu MOVED",
                         m_summarySnapshot.high, m_summarySnapshot.mid, m_summarySnapshot.low, m_summarySnapshot.moved);
                ToastManager::Success(msg);
            } else {
                ToastManager::Error("Failed to scan NEW dump.cs.");
            }
        });
    });
}

void OffsetUpdaterView::ApplyCandidateOverride(const std::string& fieldKey, const std::string& hexOffset, const std::string& note) {
    if (IsBusy()) return;
    if (m_engine->override_result_offset(fieldKey, hexOffset, note)) {
        RefreshSnapshotsFromEngine();
        RefreshPreviewsFromEngine();
        ToastManager::Success("Overrode " + fieldKey + " -> " + hexOffset);
    } else {
        ToastManager::Error("Invalid hex offset: " + hexOffset);
    }
}

void OffsetUpdaterView::OpenMappingEditorForAdd() {
    m_editingExistingMapping = false;
    m_origMappingCategory.clear();
    m_origMappingField.clear();
    strncpy_s(m_editCatBuf, "Custom", _TRUNCATE);
    m_editFieldBuf[0] = '\0';
    strncpy_s(m_editOffsetBuf, "0x0", _TRUNCATE);
    m_editObfBuf[0] = '\0';
    strncpy_s(m_editTypeBuf, "ptr", _TRUNCATE);
    strncpy_s(m_editClassBuf, "Player", _TRUNCATE);
    m_editRealFieldBuf[0] = '\0';
    m_editNoteBuf[0] = '\0';
    m_editSkipVerify = false;
    m_openMappingEditor = true;
}

void OffsetUpdaterView::OpenMappingEditorForEdit(const bluedump::core::MappingEntry& e) {
    m_editingExistingMapping = true;
    m_origMappingCategory = e.category;
    m_origMappingField = e.field_name;
    strncpy_s(m_editCatBuf, e.category.c_str(), _TRUNCATE);
    strncpy_s(m_editFieldBuf, e.field_name.c_str(), _TRUNCATE);
    strncpy_s(m_editOffsetBuf, e.offset.c_str(), _TRUNCATE);
    strncpy_s(m_editObfBuf, e.obf.c_str(), _TRUNCATE);
    strncpy_s(m_editTypeBuf, e.type.c_str(), _TRUNCATE);
    strncpy_s(m_editClassBuf, e.target_class.c_str(), _TRUNCATE);
    strncpy_s(m_editRealFieldBuf, e.real_field.c_str(), _TRUNCATE);
    strncpy_s(m_editNoteBuf, e.note.c_str(), _TRUNCATE);
    m_editSkipVerify = e.skip_verify;
    m_openMappingEditor = true;
}

void OffsetUpdaterView::ExportHeadersToDir() {
    if (IsBusy()) return;
    if (m_resultsSnapshot.empty()) {
        ToastManager::Warning("Run Analyze or Pattern Scan before generating headers.");
        return;
    }

    std::string dirStr = m_exportDirBuf[0] ? m_exportDirBuf : "offsets_out";
    std::error_code ec;
    std::filesystem::path dir(Utf8ToWide(dirStr));
    std::filesystem::create_directories(dir, ec);

    std::string offsetsPath = WideToUtf8((dir / L"Offsets.h").c_str());
    std::string bonesPath = WideToUtf8((dir / L"Bones.h").c_str());
    std::string err1, err2;
    bool ok1 = m_engine->write_offsets_h(offsetsPath, m_lastWasHybrid, &err1);
    bool ok2 = m_engine->write_bones_h(bonesPath, m_lastWasHybrid, &err2);
    if (ok1 && ok2) {
        ToastManager::Success("Generated Offsets.h & Bones.h in " + dirStr);
    } else {
        ToastManager::Error("Export failed: " + (!ok1 ? err1 : err2));
    }
}

void OffsetUpdaterView::ExportReportToDir() {
    if (IsBusy()) return;
    if (m_resultsSnapshot.empty()) {
        ToastManager::Warning("Run Analyze or Pattern Scan before exporting report.");
        return;
    }

    std::string dirStr = m_exportDirBuf[0] ? m_exportDirBuf : "offsets_out";
    std::error_code ec;
    std::filesystem::path dir(Utf8ToWide(dirStr));
    std::filesystem::create_directories(dir, ec);

    std::string reportPath = WideToUtf8((dir / L"analysis_report.txt").c_str());
    std::string err;
    if (m_engine->write_report(reportPath, m_lastWasHybrid, &err)) {
        ToastManager::Success("Exported report to " + reportPath);
    } else {
        ToastManager::Error("Report export failed: " + err);
    }
}

void OffsetUpdaterView::SaveActivePreviewAs() {
    const wchar_t* filter = L"C++ Header (*.h)\0*.h\0Text Report (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    const wchar_t* defExt = (m_previewTab == PreviewTab::Report) ? L"txt" : L"h";
    std::string defName = "Offsets.h";
    if (m_previewTab == PreviewTab::BonesH) defName = "Bones.h";
    else if (m_previewTab == PreviewTab::Report) defName = "analysis_report.txt";
    else if (m_previewTab == PreviewTab::ChangedOnly) defName = "ChangedOffsets.txt";

    char outPath[1024] = {0};
    if (BrowseSaveFile(filter, L"Save Preview As", defExt, defName, outPath, sizeof(outPath))) {
        std::ofstream ofs(Utf8ToWide(outPath), std::ios::binary);
        if (ofs.is_open()) {
            const std::string& content = m_previewTexts[static_cast<int>(m_previewTab)];
            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
            ToastManager::Success(std::string("Saved ") + outPath);
        } else {
            ToastManager::Error(std::string("Failed to write ") + outPath);
        }
    }
}

void OffsetUpdaterView::Render(float topOffset) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 pos(viewport->Pos.x, viewport->Pos.y + topOffset);
    ImVec2 size(viewport->Size.x, viewport->Size.y - topOffset);

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                             ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 12.0f));

    if (ImGui::Begin("##OffsetUpdaterView", nullptr, flags)) {
        float availW = ImGui::GetContentRegionAvail().x;

        RenderHeaderAndTabs(availW);
        ImGui::Spacing();

        if (IsBusy()) {
            RenderProgressBanner(availW);
            ImGui::Spacing();
        }

        RenderInputsBar(availW);
        ImGui::Spacing();

        if (m_activeTab == WorkflowTab::Mappings) {
            RenderMappingsTab();
        } else {
            RenderSplitWorkspace();
        }

        RenderMappingEditorModal();
    }
    ImGui::End();

    ImGui::PopStyleVar();
}

void OffsetUpdaterView::RenderHeaderAndTabs(float availWidth) {
    ImVec2 pMin = ImGui::GetCursorScreenPos();
    const float barH = 46.0f;
    ImVec2 pMax(pMin.x + availWidth, pMin.y + barH);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    Theme::DrawGlassCard(
        dl, pMin, pMax,
        colors::ToU32(colors::ObsidianGlassCard, 0.85f),
        colors::ToU32(colors::GlassBorder, 0.45f),
        10.0f, 0.15f
    );

    ImGui::SetCursorScreenPos(ImVec2(pMin.x + 12.0f, pMin.y + 8.0f));
    auto drawTab = [&](const char* label, WorkflowTab tab, const ImVec4& accent) {
        bool active = (m_activeTab == tab);
        if (Theme::DrawCyberButton(label, ImVec2(0, 30.0f), active ? accent : colors::TextMuted, active)) {
            m_activeTab = tab;
        }
    };

    drawTab("  Analyze  ", WorkflowTab::Analyze, colors::CyberViolet);
    ImGui::SameLine(0, 8.0f);
    drawTab("  Pattern Scan (Hybrid)  ", WorkflowTab::PatternScan, colors::NeonCyan);
    ImGui::SameLine(0, 8.0f);
    drawTab("  Mappings  ", WorkflowTab::Mappings, colors::CyberVioletLight);

    // Right status badges (right-aligned dynamically)
    char mapBadge[48];
    snprintf(mapBadge, sizeof(mapBadge), "Mappings: %zu", m_mappingsSnapshot.size());
    char fpBadge[48];
    snprintf(fpBadge, sizeof(fpBadge), "Fingerprints: %zu", m_fingerprintCount);
    char ibBadge[64];
    if (m_hasScriptInitBase) {
        snprintf(ibBadge, sizeof(ibBadge), "InitBase: %s", bluedump::core::format_hex(m_scriptInitBaseAddr).c_str());
    } else {
        snprintf(ibBadge, sizeof(ibBadge), "InitBase: Manual/Baseline");
    }

    auto badgeW = [](const char* txt) { return ImGui::CalcTextSize(txt).x + 16.0f; };
    float totalBadgesW = badgeW(mapBadge) + badgeW(fpBadge) + badgeW(ibBadge) + 16.0f;
    float badgeX = (std::max)(pMin.x + 470.0f, pMax.x - totalBadgesW - 12.0f);
    ImGui::SetCursorScreenPos(ImVec2(badgeX, pMin.y + 11.0f));
    ImGui::BeginGroup();

    Theme::DrawBadge(mapBadge, colors::CyberVioletLight, false, 6.0f);
    ImGui::SameLine(0, 8.0f);
    Theme::DrawBadge(fpBadge, m_fingerprintCount > 0 ? colors::EmeraldGreen : colors::TextMuted, m_fingerprintCount > 0, 6.0f);
    ImGui::SameLine(0, 8.0f);
    Theme::DrawBadge(ibBadge, m_hasScriptInitBase ? colors::NeonCyan : colors::TextMuted, m_hasScriptInitBase, 6.0f);

    ImGui::EndGroup();

    ImGui::SetCursorScreenPos(ImVec2(pMin.x, pMax.y + 2.0f));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void OffsetUpdaterView::RenderProgressBanner(float availWidth) {
    ImVec2 pMin = ImGui::GetCursorScreenPos();
    const float bannerH = 54.0f;
    ImVec2 pMax(pMin.x + availWidth, pMin.y + bannerH);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    Theme::DrawGlassCard(
        dl, pMin, pMax,
        colors::ToU32(colors::ObsidianGlassCard, 0.92f),
        colors::ToU32(colors::NeonCyan, 0.70f),
        10.0f, 0.45f
    );

    Theme::DrawSpinner(dl, ImVec2(pMin.x + 28.0f, pMin.y + bannerH * 0.5f), 13.0f, colors::ToU32(colors::NeonCyanLight), 2.5f);

    std::string statusCopy;
    {
        std::lock_guard<std::mutex> lk(m_asyncState->statusMutex);
        statusCopy = m_asyncState->statusText;
    }

    float frac = m_asyncState->progress.load(std::memory_order_acquire);
    char overlay[64];
    snprintf(overlay, sizeof(overlay), "%.0f%%", frac * 100.0f);

    ImGui::SetCursorScreenPos(ImVec2(pMin.x + 54.0f, pMin.y + 8.0f));
    ImGui::TextColored(colors::NeonCyanLight, "%s", statusCopy.c_str());

    ImGui::SetCursorScreenPos(ImVec2(pMin.x + 54.0f, pMin.y + 28.0f));
    Theme::DrawNeonProgressBar(frac, ImVec2(availWidth - 74.0f, 16.0f), overlay, 0, 0, frac < 0.02f);

    ImGui::SetCursorScreenPos(ImVec2(pMin.x, pMax.y + 2.0f));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void OffsetUpdaterView::RenderInputsBar(float availWidth) {
    if (m_activeTab == WorkflowTab::Mappings) {
        return;
    }

    ImVec2 pMin = ImGui::GetCursorScreenPos();
    const float barH = (m_activeTab == WorkflowTab::PatternScan) ? 92.0f : 52.0f;
    ImVec2 pMax(pMin.x + availWidth, pMin.y + barH);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    Theme::DrawGlassCard(
        dl, pMin, pMax,
        colors::ToU32(colors::ObsidianGlassCard, 0.80f),
        colors::ToU32(colors::GlassBorder, 0.40f),
        10.0f, 0.10f
    );

    bool busy = IsBusy();
    if (busy) ImGui::BeginDisabled();

    if (m_activeTab == WorkflowTab::Analyze) {
        ImGui::SetCursorScreenPos(ImVec2(pMin.x + 12.0f, pMin.y + 11.0f));

        float actionW = 148.0f;
        float browseW = 72.0f;
        float label1W = 68.0f;
        float label2W = 78.0f;
        float remW = availWidth - 24.0f - actionW - browseW * 2.0f - label1W - label2W - 52.0f;
        float dumpInW = (std::max)(180.0f, remW * 0.56f);
        float scriptInW = (std::max)(140.0f, remW * 0.44f);

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(colors::TextSecondary, "dump.cs:");
        ImGui::SameLine(0, 6.0f);
        ImGui::SetNextItemWidth(dumpInW);
        if (ImGui::InputTextWithHint("##AnalyzeDumpPath", "Path to dump.cs...", m_dumpPathBuf, sizeof(m_dumpPathBuf))) {
            AutoDetectSiblingScriptJson(m_dumpPathBuf);
        }
        ImGui::SameLine(0, 4.0f);
        if (Theme::DrawCyberButton("Browse##AnDump", ImVec2(browseW, 28.0f), colors::CyberVioletLight, false)) {
            if (BrowseOpenFile(L"dump.cs (*.cs)\0*.cs\0All Files (*.*)\0*.*\0", L"Select dump.cs", m_dumpPathBuf, sizeof(m_dumpPathBuf))) {
                AutoDetectSiblingScriptJson(m_dumpPathBuf);
            }
        }

        ImGui::SameLine(0, 12.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(colors::TextSecondary, "script.json:");
        ImGui::SameLine(0, 6.0f);
        ImGui::SetNextItemWidth(scriptInW);
        if (ImGui::InputTextWithHint("##AnalyzeScriptPath", "Optional (auto-detected)...", m_scriptJsonPathBuf, sizeof(m_scriptJsonPathBuf))) {
            m_scriptAutoDetected = false;
        }
        ImGui::SameLine(0, 4.0f);
        if (Theme::DrawCyberButton("Browse##AnScript", ImVec2(browseW, 28.0f), colors::TextSecondary, false)) {
            if (BrowseOpenFile(L"script.json (*.json)\0*.json\0All Files (*.*)\0*.*\0", L"Select script.json", m_scriptJsonPathBuf, sizeof(m_scriptJsonPathBuf))) {
                m_scriptAutoDetected = false;
            }
        }

        ImGui::SameLine(0, 12.0f);
        if (Theme::DrawCyberButton("  Run Analyze  ", ImVec2(actionW, 30.0f), colors::CyberViolet, true)) {
            StartAnalyzeTask();
        }
    } else {
        // Pattern Scan (Hybrid) - Row 1: OLD dump + Learn + Save/Load fingerprints.json
        ImGui::SetCursorScreenPos(ImVec2(pMin.x + 12.0f, pMin.y + 10.0f));
        float browseW = 72.0f;
        float learnBtnW = 165.0f;
        float fpBtnW = 136.0f;
        float row1InputW = (std::max)(220.0f, availWidth - 24.0f - 96.0f - browseW - learnBtnW - fpBtnW * 2.0f - 44.0f);

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(colors::TextSecondary, "OLD dump.cs:");
        ImGui::SameLine(0, 6.0f);
        ImGui::SetNextItemWidth(row1InputW);
        ImGui::InputTextWithHint("##OldDumpPath", "Known-good baseline dump.cs...", m_oldDumpPathBuf, sizeof(m_oldDumpPathBuf));
        ImGui::SameLine(0, 4.0f);
        if (Theme::DrawCyberButton("Browse##OldDump", ImVec2(browseW, 28.0f), colors::CyberVioletLight, false)) {
            BrowseOpenFile(L"OLD dump.cs (*.cs)\0*.cs\0All Files (*.*)\0*.*\0", L"Select OLD Baseline dump.cs", m_oldDumpPathBuf, sizeof(m_oldDumpPathBuf));
        }
        ImGui::SameLine(0, 10.0f);
        if (Theme::DrawCyberButton("1. Learn Fingerprints", ImVec2(learnBtnW, 28.0f), colors::CyberViolet, true)) {
            StartLearnTask();
        }
        ImGui::SameLine(0, 8.0f);
        if (Theme::DrawCyberButton("Load fingerprints", ImVec2(fpBtnW, 28.0f), colors::NeonCyan, false)) {
            char chosen[1024] = {0};
            if (BrowseOpenFile(L"Fingerprints JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0", L"Load fingerprints.json", chosen, sizeof(chosen))) {
                strncpy_s(m_fingerprintsPathBuf, chosen, _TRUNCATE);
                std::string err;
                if (m_engine->load_fingerprints(chosen, &err)) {
                    m_fingerprintCount = m_engine->fingerprint_count();
                    ToastManager::Success("Loaded " + std::to_string(m_fingerprintCount) + " fingerprints");
                } else {
                    ToastManager::Error("Load failed: " + err);
                }
            }
        }
        ImGui::SameLine(0, 6.0f);
        if (Theme::DrawCyberButton("Save fingerprints", ImVec2(fpBtnW, 28.0f), colors::EmeraldGreen, false)) {
            if (m_fingerprintCount == 0) {
                ToastManager::Warning("Learn or load fingerprints before saving.");
            } else {
                char chosen[1024] = {0};
                if (BrowseSaveFile(L"Fingerprints JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0", L"Save fingerprints.json", L"json", "fingerprints.json", chosen, sizeof(chosen))) {
                    strncpy_s(m_fingerprintsPathBuf, chosen, _TRUNCATE);
                    std::string err;
                    if (m_engine->save_fingerprints(chosen, &err)) {
                        ToastManager::Success(std::string("Saved fingerprints to ") + chosen);
                    } else {
                        ToastManager::Error("Save failed: " + err);
                    }
                }
            }
        }

        // Row 2: NEW dump + script.json + 2. Scan (Hybrid)
        ImGui::SetCursorScreenPos(ImVec2(pMin.x + 12.0f, pMin.y + 49.0f));
        float scanBtnW = 165.0f;
        float remW = availWidth - 24.0f - 96.0f - 78.0f - browseW * 2.0f - scanBtnW - 44.0f;
        float newInW = (std::max)(180.0f, remW * 0.56f);
        float scrInW = (std::max)(140.0f, remW * 0.44f);

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(colors::TextSecondary, "NEW dump.cs:");
        ImGui::SameLine(0, 6.0f);
        ImGui::SetNextItemWidth(newInW);
        if (ImGui::InputTextWithHint("##NewDumpPath", "Fresh target dump.cs...", m_dumpPathBuf, sizeof(m_dumpPathBuf))) {
            AutoDetectSiblingScriptJson(m_dumpPathBuf);
        }
        ImGui::SameLine(0, 4.0f);
        if (Theme::DrawCyberButton("Browse##NewDump", ImVec2(browseW, 28.0f), colors::CyberVioletLight, false)) {
            if (BrowseOpenFile(L"NEW dump.cs (*.cs)\0*.cs\0All Files (*.*)\0*.*\0", L"Select NEW Target dump.cs", m_dumpPathBuf, sizeof(m_dumpPathBuf))) {
                AutoDetectSiblingScriptJson(m_dumpPathBuf);
            }
        }
        ImGui::SameLine(0, 10.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(colors::TextSecondary, "script.json:");
        ImGui::SameLine(0, 6.0f);
        ImGui::SetNextItemWidth(scrInW);
        if (ImGui::InputTextWithHint("##ScanScriptPath", "Optional (auto-detected)...", m_scriptJsonPathBuf, sizeof(m_scriptJsonPathBuf))) {
            m_scriptAutoDetected = false;
        }
        ImGui::SameLine(0, 4.0f);
        if (Theme::DrawCyberButton("Browse##ScanScript", ImVec2(browseW, 28.0f), colors::TextSecondary, false)) {
            if (BrowseOpenFile(L"script.json (*.json)\0*.json\0All Files (*.*)\0*.*\0", L"Select script.json", m_scriptJsonPathBuf, sizeof(m_scriptJsonPathBuf))) {
                m_scriptAutoDetected = false;
            }
        }
        ImGui::SameLine(0, 10.0f);
        if (Theme::DrawCyberButton("2. Scan (Hybrid)", ImVec2(scanBtnW, 30.0f), colors::NeonCyan, true)) {
            StartHybridScanTask();
        }
    }

    if (busy) ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(pMin.x, pMax.y + 2.0f));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void OffsetUpdaterView::RenderSplitWorkspace() {
    ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.y < 120.0f || avail.x < 300.0f) return;

    float leftW = avail.x * 0.54f;
    float rightW = avail.x - leftW - 12.0f;

    RenderResultsPane(leftW, avail.y);
    ImGui::SameLine(0, 12.0f);
    RenderPreviewPane(rightW, avail.y);
}

void OffsetUpdaterView::RenderResultsPane(float width, float height) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(18, 5, 8, 165));
    ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::GlassBorder, 0.42f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));

    if (ImGui::BeginChild("##ResultsPane", ImVec2(width, height), true)) {
        // Summary KPI Strip
        DrawKpiPill("Total", m_summarySnapshot.total, colors::TextSecondary);
        ImGui::SameLine(0, 6.0f);
        if (m_lastWasHybrid) {
            DrawKpiPill("High", m_summarySnapshot.high, colors::EmeraldGreen);
            ImGui::SameLine(0, 6.0f);
            DrawKpiPill("Mid", m_summarySnapshot.mid, colors::WarningAmber);
            ImGui::SameLine(0, 6.0f);
            DrawKpiPill("Low", m_summarySnapshot.low, colors::ErrorCoral);
            ImGui::SameLine(0, 6.0f);
            DrawKpiPill("Miss", m_summarySnapshot.miss, colors::ErrorCoral);
            ImGui::SameLine(0, 6.0f);
            DrawKpiPill("Moved", m_summarySnapshot.moved, colors::NeonCyan);
        } else {
            DrawKpiPill("OK", m_summarySnapshot.ok, colors::EmeraldGreen);
            ImGui::SameLine(0, 6.0f);
            DrawKpiPill("Changed", m_summarySnapshot.changed, colors::NeonCyan);
            ImGui::SameLine(0, 6.0f);
            DrawKpiPill("NotFound", m_summarySnapshot.not_found, colors::ErrorCoral);
            ImGui::SameLine(0, 6.0f);
            DrawKpiPill("Skip", m_summarySnapshot.skip, colors::TextMuted);
        }

        ImGui::Spacing();

        // Filter pills + search
        auto drawFilterPill = [&](const char* label, ResultFilter f, const ImVec4& col) {
            bool active = (m_resultFilter == f);
            if (Theme::DrawCyberButton(label, ImVec2(0, 24.0f), active ? col : colors::TextMuted, active)) {
                m_resultFilter = f;
            }
        };

        drawFilterPill("All", ResultFilter::All, colors::CyberVioletLight);
        ImGui::SameLine(0, 4.0f);
        drawFilterPill("Changed", ResultFilter::Changed, colors::NeonCyan);
        ImGui::SameLine(0, 4.0f);
        drawFilterPill("High >=0.90", ResultFilter::High, colors::EmeraldGreen);
        ImGui::SameLine(0, 4.0f);
        drawFilterPill("Mid", ResultFilter::Mid, colors::WarningAmber);
        ImGui::SameLine(0, 4.0f);
        drawFilterPill("Low", ResultFilter::Low, colors::ErrorCoral);
        ImGui::SameLine(0, 4.0f);
        drawFilterPill("Miss/Not Found", ResultFilter::MissOrNotFound, colors::ErrorCoral);

        ImGui::SameLine(0, 10.0f);
        float remSearchW = ImGui::GetContentRegionAvail().x;
        if (remSearchW > 90.0f) {
            ImGui::SetNextItemWidth(remSearchW);
            ImGui::InputTextWithHint("##ResSearch", "Search field, class, hex...", m_resultsSearchBuf, sizeof(m_resultsSearchBuf));
        }

        ImGui::Spacing();
        ImGui::Separator();

        // Filter indices
        std::vector<size_t> filtered;
        filtered.reserve(m_resultsSnapshot.size());
        std::string_view q = m_resultsSearchBuf;
        for (size_t i = 0; i < m_resultsSnapshot.size(); ++i) {
            const auto& r = m_resultsSnapshot[i];
            bool matchFilter = true;
            switch (m_resultFilter) {
                case ResultFilter::All: break;
                case ResultFilter::Changed:
                    matchFilter = (r.moved || r.analyze_status == bluedump::core::AnalyzeStatus::Changed);
                    break;
                case ResultFilter::High:
                    matchFilter = (r.hybrid_status == bluedump::core::HybridStatus::High);
                    break;
                case ResultFilter::Mid:
                    matchFilter = (r.hybrid_status == bluedump::core::HybridStatus::Mid);
                    break;
                case ResultFilter::Low:
                    matchFilter = (r.hybrid_status == bluedump::core::HybridStatus::Low);
                    break;
                case ResultFilter::MissOrNotFound:
                    matchFilter = (r.hybrid_status == bluedump::core::HybridStatus::Miss ||
                                   r.analyze_status == bluedump::core::AnalyzeStatus::NotFound);
                    break;
            }
            if (!matchFilter) continue;

            if (!q.empty()) {
                if (!StrCaseContains(r.key, q) &&
                    !StrCaseContains(r.target_class, q) &&
                    !StrCaseContains(r.resolved_class, q) &&
                    !StrCaseContains(r.obf_name, q) &&
                    !StrCaseContains(r.old_offset, q) &&
                    !StrCaseContains(r.new_offset, q)) {
                    continue;
                }
            }
            filtered.push_back(i);
        }

        if (m_resultsSnapshot.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(colors::TextMuted, "No results yet. Pick a dump.cs file above and click Run Analyze or Scan (Hybrid).");
        } else {
            ImGuiTableFlags tFlags = ImGuiTableFlags_Borders |
                                     ImGuiTableFlags_RowBg |
                                     ImGuiTableFlags_Resizable |
                                     ImGuiTableFlags_ScrollY |
                                     ImGuiTableFlags_SizingStretchProp;

            if (ImGui::BeginTable("##OffsetResultsTable", 7, tFlags, ImVec2(0, 0))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthStretch, 1.35f);
                ImGui::TableSetupColumn("Class", ImGuiTableColumnFlags_WidthStretch, 0.95f);
                ImGui::TableSetupColumn("Old", ImGuiTableColumnFlags_WidthFixed, 68.0f);
                ImGui::TableSetupColumn("New", ImGuiTableColumnFlags_WidthFixed, 78.0f);
                ImGui::TableSetupColumn("Confidence", ImGuiTableColumnFlags_WidthFixed, 108.0f);
                ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed, 62.0f);
                ImGui::TableSetupColumn("Candidates", ImGuiTableColumnFlags_WidthFixed, 92.0f);
                ImGui::TableHeadersRow();

                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(filtered.size()));
                while (clipper.Step()) {
                    for (int rowPos = clipper.DisplayStart; rowPos < clipper.DisplayEnd; ++rowPos) {
                        size_t idx = filtered[rowPos];
                        const auto& r = m_resultsSnapshot[idx];
                        ImGui::TableNextRow();
                        ImGui::PushID(static_cast<int>(idx));

                        // Col 0: Field key
                        ImGui::TableSetColumnIndex(0);
                        bool isSel = (m_selectedResultIdx == static_cast<int>(idx));
                        if (ImGui::Selectable(r.key.c_str(), isSel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, 22.0f))) {
                            m_selectedResultIdx = static_cast<int>(idx);
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Obf: %s\nReason: %s\nNote: %s",
                                              r.obf_name.empty() ? "-" : r.obf_name.c_str(),
                                              r.reason.c_str(),
                                              r.note.empty() ? "-" : r.note.c_str());
                        }

                        // Col 1: Class
                        ImGui::TableSetColumnIndex(1);
                        const std::string& clsDisplay = !r.resolved_class.empty() ? r.resolved_class : r.target_class;
                        ImGui::TextColored(colors::TextSecondary, "%s", clsDisplay.empty() ? "-" : clsDisplay.c_str());

                        // Col 2: Old Offset
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextColored(colors::TextMuted, "%s", r.old_offset.empty() ? "-" : r.old_offset.c_str());

                        // Col 3: New Offset
                        ImGui::TableSetColumnIndex(3);
                        ImVec4 newCol = colors::TextMuted;
                        if (r.user_overridden) newCol = colors::CyberVioletLight;
                        else if (r.moved) newCol = colors::NeonCyanLight;
                        else if (r.hybrid_status == bluedump::core::HybridStatus::High) newCol = colors::EmeraldLight;
                        else if (r.hybrid_status == bluedump::core::HybridStatus::Mid) newCol = colors::WarningAmber;
                        else if (!r.new_offset.empty()) newCol = colors::ErrorCoral;
                        ImGui::TextColored(newCol, "%s", r.new_offset.empty() ? "—" : r.new_offset.c_str());

                        // Col 4: Confidence badge
                        ImGui::TableSetColumnIndex(4);
                        char confBuf[32];
                        ImVec4 badgeCol = colors::TextMuted;
                        if (r.analyze_status == bluedump::core::AnalyzeStatus::Skip && r.new_offset.empty()) {
                            snprintf(confBuf, sizeof(confBuf), "SKIP");
                            badgeCol = colors::TextMuted;
                        } else if (m_lastWasHybrid) {
                            switch (r.hybrid_status) {
                                case bluedump::core::HybridStatus::High:
                                    snprintf(confBuf, sizeof(confBuf), "HIGH %.2f", r.confidence);
                                    badgeCol = r.moved ? colors::NeonCyan : colors::EmeraldGreen;
                                    break;
                                case bluedump::core::HybridStatus::Mid:
                                    snprintf(confBuf, sizeof(confBuf), "MID %.2f", r.confidence);
                                    badgeCol = colors::WarningAmber;
                                    break;
                                case bluedump::core::HybridStatus::Low:
                                    snprintf(confBuf, sizeof(confBuf), "LOW %.2f", r.confidence);
                                    badgeCol = colors::ErrorCoral;
                                    break;
                                case bluedump::core::HybridStatus::Miss:
                                    snprintf(confBuf, sizeof(confBuf), "MISS");
                                    badgeCol = colors::ErrorCoral;
                                    break;
                            }
                        } else {
                            switch (r.analyze_status) {
                                case bluedump::core::AnalyzeStatus::Ok:
                                    snprintf(confBuf, sizeof(confBuf), "OK");
                                    badgeCol = colors::EmeraldGreen;
                                    break;
                                case bluedump::core::AnalyzeStatus::Changed:
                                    snprintf(confBuf, sizeof(confBuf), "CHANGED");
                                    badgeCol = colors::NeonCyan;
                                    break;
                                case bluedump::core::AnalyzeStatus::NotFound:
                                    snprintf(confBuf, sizeof(confBuf), "NOT FOUND");
                                    badgeCol = colors::ErrorCoral;
                                    break;
                                case bluedump::core::AnalyzeStatus::Skip:
                                    snprintf(confBuf, sizeof(confBuf), "SKIP");
                                    badgeCol = colors::TextMuted;
                                    break;
                            }
                        }
                        Theme::DrawBadge(confBuf, badgeCol, true, 5.0f);

                        // Col 5: Source
                        ImGui::TableSetColumnIndex(5);
                        ImVec4 srcCol = colors::TextSecondary;
                        if (r.source == "NAME") srcCol = colors::EmeraldLight;
                        else if (r.source == "FP") srcCol = colors::CyberVioletLight;
                        else if (r.source == "SCRIPT") srcCol = colors::NeonCyanLight;
                        else if (r.source == "MANUAL") srcCol = colors::WarningAmber;
                        ImGui::TextColored(srcCol, "%s", r.source.c_str());

                        // Col 6: Interactive Candidate Picker
                        ImGui::TableSetColumnIndex(6);
                        char pickLabel[32];
                        if (!r.candidates.empty()) {
                            snprintf(pickLabel, sizeof(pickLabel), "Pick (%zu)", r.candidates.size());
                        } else {
                            snprintf(pickLabel, sizeof(pickLabel), "Override");
                        }
                        if (ImGui::SmallButton(pickLabel)) {
                            m_overridePopupKey = r.key;
                            strncpy_s(m_manualOverrideBuf, r.effective_offset(false).c_str(), _TRUNCATE);
                            ImGui::OpenPopup("##CandPickerPopup");
                        }

                        if (ImGui::BeginPopup("##CandPickerPopup")) {
                            ImGui::TextColored(colors::NeonCyanLight, "%s", r.key.c_str());
                            ImGui::TextColored(colors::TextMuted, "Baseline: %s  |  Class: %s",
                                               r.old_offset.c_str(), clsDisplay.c_str());
                            ImGui::Separator();
                            ImGui::Spacing();

                            if (!r.candidates.empty()) {
                                ImGui::TextColored(colors::TextSecondary, "Top Structural Candidates (click to apply):");
                                for (size_t ci = 0; ci < r.candidates.size(); ++ci) {
                                    const auto& cand = r.candidates[ci];
                                    ImGui::PushID(static_cast<int>(ci));
                                    ImVec4 cCol = cand.score >= 0.90 ? colors::EmeraldGreen :
                                                  (cand.score >= 0.60 ? colors::WarningAmber : colors::ErrorCoral);
                                    char rowTxt[256];
                                    snprintf(rowTxt, sizeof(rowTxt), "[%.2f] %s  (%s %s)  %s",
                                             cand.score, cand.offset_hex.c_str(),
                                             cand.field_type.c_str(), cand.field_name.c_str(),
                                             cand.reason.c_str());
                                    ImGui::PushStyleColor(ImGuiCol_Text, cCol);
                                    if (ImGui::Selectable(rowTxt, cand.offset_hex == r.new_offset)) {
                                        ApplyCandidateOverride(r.key, cand.offset_hex, "candidate: " + cand.reason);
                                        ImGui::CloseCurrentPopup();
                                    }
                                    ImGui::PopStyleColor();
                                    ImGui::PopID();
                                }
                                ImGui::Spacing();
                                ImGui::Separator();
                                ImGui::Spacing();
                            }

                            ImGui::TextColored(colors::TextSecondary, "Manual Hex Override:");
                            ImGui::SetNextItemWidth(120.0f);
                            ImGui::InputTextWithHint("##ManualHexInput", "0x...", m_manualOverrideBuf, sizeof(m_manualOverrideBuf));
                            ImGui::SameLine();
                            if (Theme::DrawCyberButton("Apply", ImVec2(64.0f, 24.0f), colors::CyberViolet, true)) {
                                ApplyCandidateOverride(r.key, m_manualOverrideBuf, "manual override");
                                ImGui::CloseCurrentPopup();
                            }
                            ImGui::SameLine();
                            if (Theme::DrawCyberButton("Use Old", ImVec2(72.0f, 24.0f), colors::TextSecondary, false)) {
                                ApplyCandidateOverride(r.key, r.old_offset, "reverted to baseline");
                                ImGui::CloseCurrentPopup();
                            }
                            ImGui::EndPopup();
                        }

                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::EndChild();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void OffsetUpdaterView::RenderPreviewPane(float width, float height) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(8, 11, 18, 236));
    ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::GlassBorder, 0.42f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));

    if (ImGui::BeginChild("##PreviewExportPane", ImVec2(width, height), true)) {
        // Preview tabs
        auto drawPrevTab = [&](const char* label, PreviewTab tab) {
            bool active = (m_previewTab == tab);
            if (Theme::DrawCyberButton(label, ImVec2(0, 26.0f), active ? colors::NeonCyan : colors::TextMuted, active)) {
                m_previewTab = tab;
            }
        };

        drawPrevTab("Offsets.h", PreviewTab::OffsetsH);
        ImGui::SameLine(0, 4.0f);
        drawPrevTab("Bones.h", PreviewTab::BonesH);
        ImGui::SameLine(0, 4.0f);
        drawPrevTab("Report", PreviewTab::Report);
        ImGui::SameLine(0, 4.0f);
        drawPrevTab("Changed Only", PreviewTab::ChangedOnly);

        ImGui::SameLine(0, 12.0f);
        if (Theme::DrawCyberButton("Copy", ImVec2(58.0f, 26.0f), colors::CyberVioletLight, false)) {
            const std::string& txt = m_previewTexts[static_cast<int>(m_previewTab)];
            ImGui::SetClipboardText(txt.c_str());
            ToastManager::Success("Copied preview to clipboard.");
        }
        ImGui::SameLine(0, 4.0f);
        if (Theme::DrawCyberButton("Save As...", ImVec2(76.0f, 26.0f), colors::TextSecondary, false)) {
            SaveActivePreviewAs();
        }

        ImGui::Spacing();

        // Export Dir + Generate Offsets.h & Bones.h / Export Report buttons
        float expBtnW = 196.0f;
        float repBtnW = 104.0f;
        float dirBrowseW = 30.0f;
        float dirInputW = (std::max)(80.0f, ImGui::GetContentRegionAvail().x - expBtnW - repBtnW - dirBrowseW - 50.0f);

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(colors::TextMuted, "Out:");
        ImGui::SameLine(0, 4.0f);
        ImGui::SetNextItemWidth(dirInputW);
        ImGui::InputText("##ExportDir", m_exportDirBuf, sizeof(m_exportDirBuf));
        ImGui::SameLine(0, 4.0f);
        if (Theme::DrawCyberButton("...##ExpDir", ImVec2(dirBrowseW, 28.0f), colors::TextSecondary, false)) {
            BrowseFolder(L"Select Export Output Folder", m_exportDirBuf, sizeof(m_exportDirBuf));
        }
        ImGui::SameLine(0, 6.0f);
        if (Theme::DrawCyberButton("Generate Offsets.h & Bones.h", ImVec2(expBtnW, 28.0f), colors::EmeraldGreen, true)) {
            ExportHeadersToDir();
        }
        ImGui::SameLine(0, 6.0f);
        if (Theme::DrawCyberButton("Export Report", ImVec2(repBtnW, 28.0f), colors::CyberViolet, false)) {
            ExportReportToDir();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Syntax & Diff Highlighted Preview Box
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(5, 7, 11, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));

        if (ImGui::BeginChild("##PreviewCodeBox", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar)) {
            if (Theme::FontCode) ImGui::PushFont(Theme::FontCode);

            const auto& lines = m_previewLines[static_cast<int>(m_previewTab)];
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(lines.size()));
            while (clipper.Step()) {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                    const std::string& line = lines[i];

                    // Subtle diff highlight strip behind moved/review/not-found lines
                    bool isChanged = (line.find("CHANGED") != std::string::npos || line.find("MOVED") != std::string::npos);
                    bool isReview = (line.find("REVIEW") != std::string::npos || line.find("MID") != std::string::npos);
                    bool isNotFound = (line.find("NOT_FOUND") != std::string::npos || line.find("MISS") != std::string::npos || line.find("LOW") != std::string::npos);
                    bool isManual = (line.find("MANUAL") != std::string::npos);

                    if (isChanged || isReview || isNotFound || isManual) {
                        ImVec2 rowMin = ImGui::GetCursorScreenPos();
                        float rowH = ImGui::GetTextLineHeight();
                        ImVec2 rowMax(rowMin.x + ImGui::GetContentRegionAvail().x, rowMin.y + rowH);
                        ImU32 bgCol = isChanged ? colors::ToU32(colors::NeonCyan, 0.10f) :
                                      (isManual ? colors::ToU32(colors::CyberViolet, 0.12f) :
                                      (isReview ? colors::ToU32(colors::WarningAmber, 0.10f) :
                                                  colors::ToU32(colors::ErrorCoral, 0.12f)));
                        ImGui::GetWindowDrawList()->AddRectFilled(rowMin, rowMax, bgCol);
                    }

                    ImGui::TextColored(colors::TextMuted, "%4d  ", i + 1);
                    ImGui::SameLine(0, 0);

                    ImVec4 textCol = colors::TextPrimary;
                    if (isNotFound) textCol = colors::ErrorCoral;
                    else if (isReview) textCol = colors::WarningAmber;
                    else if (isChanged) textCol = colors::NeonCyanLight;
                    else if (isManual) textCol = colors::CyberVioletLight;
                    else if (line.rfind("#", 0) == 0 || line.find("namespace ") != std::string::npos) textCol = colors::CyberVioletLight;
                    else if (line.find("OK") != std::string::npos) textCol = colors::EmeraldLight;
                    else {
                        size_t firstWs = line.find_first_not_of(" \t");
                        if (firstWs != std::string::npos && line.compare(firstWs, 2, "//") == 0) {
                            textCol = colors::EmeraldLight;
                        }
                    }

                    ImGui::PushStyleColor(ImGuiCol_Text, textCol);
                    ImGui::TextUnformatted(line.c_str());
                    ImGui::PopStyleColor();
                }
            }

            if (Theme::FontCode) ImGui::PopFont();
        }
        ImGui::EndChild();

        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void OffsetUpdaterView::RenderMappingsTab() {
    ImVec2 avail = ImGui::GetContentRegionAvail();

    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(18, 5, 8, 170));
    ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::GlassBorder, 0.42f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));

    if (ImGui::BeginChild("##MappingsManagerPanel", avail, true)) {
        bool busy = IsBusy();
        if (busy) ImGui::BeginDisabled();

        // Toolbar
        if (Theme::DrawCyberButton("+ Add Mapping", ImVec2(126.0f, 28.0f), colors::EmeraldGreen, true)) {
            OpenMappingEditorForAdd();
        }
        ImGui::SameLine(0, 8.0f);
        if (Theme::DrawCyberButton("Load mappings.json", ImVec2(148.0f, 28.0f), colors::NeonCyan, false)) {
            char chosen[1024] = {0};
            if (BrowseOpenFile(L"Mappings JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0", L"Load mappings.json", chosen, sizeof(chosen))) {
                strncpy_s(m_mappingsPathBuf, chosen, _TRUNCATE);
                std::string err;
                if (m_engine->load_mappings_json(chosen, &err)) {
                    RefreshSnapshotsFromEngine();
                    ToastManager::Success("Loaded " + std::to_string(m_mappingsSnapshot.size()) + " mappings");
                } else {
                    ToastManager::Error("Failed to load mappings: " + err);
                }
            }
        }
        ImGui::SameLine(0, 6.0f);
        if (Theme::DrawCyberButton("Save mappings.json", ImVec2(148.0f, 28.0f), colors::CyberVioletLight, false)) {
            char chosen[1024] = {0};
            if (BrowseSaveFile(L"Mappings JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0", L"Save mappings.json", L"json", "mappings.json", chosen, sizeof(chosen))) {
                strncpy_s(m_mappingsPathBuf, chosen, _TRUNCATE);
                std::string err;
                if (m_engine->save_mappings_json(chosen, &err)) {
                    ToastManager::Success(std::string("Saved mappings to ") + chosen);
                } else {
                    ToastManager::Error("Failed to save mappings: " + err);
                }
            }
        }
        ImGui::SameLine(0, 6.0f);
        if (Theme::DrawCyberButton("Reset Defaults", ImVec2(118.0f, 28.0f), colors::WarningAmber, false)) {
            m_engine->reset_default_mappings();
            m_mappingsCategoryIdx = 0;
            RefreshSnapshotsFromEngine();
            ToastManager::Info("Reset to built-in Free Fire Max MAPPINGS");
        }

        ImGui::SameLine(0, 16.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(colors::TextSecondary, "Category:");
        ImGui::SameLine(0, 6.0f);
        ImGui::SetNextItemWidth(160.0f);
        const char* curCatLabel = (m_mappingsCategoryIdx == 0 || m_mappingsCategoryIdx > static_cast<int>(m_categoriesSnapshot.size()))
                                  ? "All Categories"
                                  : m_categoriesSnapshot[m_mappingsCategoryIdx - 1].c_str();
        if (ImGui::BeginCombo("##CatFilter", curCatLabel)) {
            if (ImGui::Selectable("All Categories", m_mappingsCategoryIdx == 0)) {
                m_mappingsCategoryIdx = 0;
            }
            for (int c = 0; c < static_cast<int>(m_categoriesSnapshot.size()); ++c) {
                bool sel = (m_mappingsCategoryIdx == c + 1);
                if (ImGui::Selectable(m_categoriesSnapshot[c].c_str(), sel)) {
                    m_mappingsCategoryIdx = c + 1;
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine(0, 10.0f);
        float remW = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth((std::max)(140.0f, remW));
        ImGui::InputTextWithHint("##MappingsSearch", "Filter field, obf, class, note...", m_mappingsSearchBuf, sizeof(m_mappingsSearchBuf));

        if (busy) ImGui::EndDisabled();

        ImGui::Spacing();
        ImGui::Separator();

        // Filter mappings
        std::vector<size_t> visible;
        visible.reserve(m_mappingsSnapshot.size());
        std::string selectedCat = (m_mappingsCategoryIdx > 0 && m_mappingsCategoryIdx <= static_cast<int>(m_categoriesSnapshot.size()))
                                  ? m_categoriesSnapshot[m_mappingsCategoryIdx - 1]
                                  : "";
        std::string_view q = m_mappingsSearchBuf;
        for (size_t i = 0; i < m_mappingsSnapshot.size(); ++i) {
            const auto& m = m_mappingsSnapshot[i];
            if (!selectedCat.empty() && m.category != selectedCat) continue;
            if (!q.empty()) {
                if (!StrCaseContains(m.category, q) &&
                    !StrCaseContains(m.field_name, q) &&
                    !StrCaseContains(m.obf, q) &&
                    !StrCaseContains(m.target_class, q) &&
                    !StrCaseContains(m.type, q) &&
                    !StrCaseContains(m.note, q)) {
                    continue;
                }
            }
            visible.push_back(i);
        }

        ImGuiTableFlags tFlags = ImGuiTableFlags_Borders |
                                 ImGuiTableFlags_RowBg |
                                 ImGuiTableFlags_Resizable |
                                 ImGuiTableFlags_ScrollY |
                                 ImGuiTableFlags_SizingStretchProp;

        if (ImGui::BeginTable("##MappingsTable", 9, tFlags, ImVec2(0, 0))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthFixed, 120.0f);
            ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, 76.0f);
            ImGui::TableSetupColumn("Obf Name", ImGuiTableColumnFlags_WidthStretch, 0.9f);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 96.0f);
            ImGui::TableSetupColumn("Target Class", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Skip", ImGuiTableColumnFlags_WidthFixed, 44.0f);
            ImGui::TableSetupColumn("Note", ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 112.0f);
            ImGui::TableHeadersRow();

            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(visible.size()));
            while (clipper.Step()) {
                for (int rowPos = clipper.DisplayStart; rowPos < clipper.DisplayEnd; ++rowPos) {
                    size_t idx = visible[rowPos];
                    const auto& m = m_mappingsSnapshot[idx];
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(idx));

                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextColored(colors::CyberVioletLight, "%s", m.category.c_str());

                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextColored(colors::TextPrimary, "%s", m.field_name.c_str());

                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextColored(colors::NeonCyan, "%s", m.offset.c_str());

                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextColored(m.obf.empty() ? colors::TextMuted : colors::TextSecondary,
                                       "%s", m.obf.empty() ? "-" : m.obf.c_str());

                    ImGui::TableSetColumnIndex(4);
                    ImGui::TextColored(colors::TextSecondary, "%s", m.type.c_str());

                    ImGui::TableSetColumnIndex(5);
                    ImGui::TextColored(colors::TextSecondary, "%s", m.target_class.empty() ? "-" : m.target_class.c_str());

                    ImGui::TableSetColumnIndex(6);
                    ImGui::TextColored(m.skip_verify ? colors::WarningAmber : colors::TextMuted,
                                       "%s", m.skip_verify ? "Yes" : "No");

                    ImGui::TableSetColumnIndex(7);
                    ImGui::TextColored(colors::TextMuted, "%s", m.note.empty() ? "-" : m.note.c_str());

                    ImGui::TableSetColumnIndex(8);
                    if (busy) ImGui::BeginDisabled();
                    if (ImGui::SmallButton("Edit")) {
                        OpenMappingEditorForEdit(m);
                    }
                    ImGui::SameLine(0, 4.0f);
                    ImGui::PushStyleColor(ImGuiCol_Button, colors::ToU32(colors::ErrorCoral, 0.25f));
                    if (ImGui::SmallButton("Del")) {
                        if (m_engine->remove_mapping(m.category, m.field_name)) {
                            RefreshSnapshotsFromEngine();
                            ToastManager::Info("Removed " + m.category + "::" + m.field_name);
                        }
                    }
                    ImGui::PopStyleColor();
                    if (busy) ImGui::EndDisabled();

                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void OffsetUpdaterView::RenderMappingEditorModal() {
    if (m_openMappingEditor) {
        ImGui::OpenPopup("##MappingEntryEditorModal");
        m_openMappingEditor = false;
    }

    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 modalSize(520.0f, 430.0f);
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + (viewport->Size.x - modalSize.x) * 0.5f,
                                   viewport->Pos.y + (viewport->Size.y - modalSize.y) * 0.5f),
                            ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(modalSize, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(20, 6, 9, 225));
    ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::CyberViolet, 0.75f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f, 16.0f));

    if (ImGui::BeginPopupModal("##MappingEntryEditorModal", nullptr, ImGuiWindowFlags_NoResize)) {
        if (Theme::FontBold) ImGui::PushFont(Theme::FontBold);
        ImGui::TextColored(colors::TextPrimary, m_editingExistingMapping ? "Edit Mapping Entry" : "Add Custom Mapping Entry");
        if (Theme::FontBold) ImGui::PopFont();
        ImGui::Separator();
        ImGui::Spacing();

        auto rowInput = [](const char* label, const char* id, char* buf, size_t bufSize, const char* hint) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(colors::TextSecondary, "%-14s", label);
            ImGui::SameLine(130.0f);
            ImGui::SetNextItemWidth(350.0f);
            ImGui::InputTextWithHint(id, hint, buf, bufSize);
        };

        rowInput("Category:", "##EdCat", m_editCatBuf, sizeof(m_editCatBuf), "e.g. Player, Camera, Bones");
        rowInput("Field Name:", "##EdField", m_editFieldBuf, sizeof(m_editFieldBuf), "e.g. Head, ViewMatrix");
        rowInput("Baseline Hex:", "##EdOff", m_editOffsetBuf, sizeof(m_editOffsetBuf), "e.g. 0x44C");
        rowInput("Obf Name:", "##EdObf", m_editObfBuf, sizeof(m_editObfBuf), "Optional obfuscated field name");
        rowInput("Type:", "##EdType", m_editTypeBuf, sizeof(m_editTypeBuf), "e.g. ptr, bool, float, Vector3");
        rowInput("Target Class:", "##EdCls", m_editClassBuf, sizeof(m_editClassBuf), "e.g. Player, MatchGame");
        rowInput("Real Field:", "##EdReal", m_editRealFieldBuf, sizeof(m_editRealFieldBuf), "Optional un-obfuscated field name");
        rowInput("Note:", "##EdNote", m_editNoteBuf, sizeof(m_editNoteBuf), "Optional description");

        ImGui::Spacing();
        ImGui::Checkbox("Skip Verification (constant / manual runtime chain)", &m_editSkipVerify);

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (Theme::DrawCyberButton("Save Entry", ImVec2(120.0f, 30.0f), colors::EmeraldGreen, true)) {
            bluedump::core::MappingEntry entry;
            entry.category = m_editCatBuf;
            entry.field_name = m_editFieldBuf;
            entry.offset = m_editOffsetBuf;
            entry.obf = m_editObfBuf;
            entry.type = m_editTypeBuf;
            entry.target_class = m_editClassBuf;
            entry.real_field = m_editRealFieldBuf;
            entry.note = m_editNoteBuf;
            entry.skip_verify = m_editSkipVerify;

            if (entry.category.empty() || entry.field_name.empty()) {
                ToastManager::Warning("Category and Field Name are required.");
            } else {
                bool ok = false;
                if (m_editingExistingMapping) {
                    ok = m_engine->update_mapping(m_origMappingCategory, m_origMappingField, entry);
                } else {
                    ok = m_engine->add_mapping(entry);
                }
                if (ok) {
                    RefreshSnapshotsFromEngine();
                    ToastManager::Success("Saved mapping " + entry.category + "::" + entry.field_name);
                    ImGui::CloseCurrentPopup();
                } else {
                    ToastManager::Error("Failed to save mapping (duplicate key or not found).");
                }
            }
        }
        ImGui::SameLine(0, 10.0f);
        if (Theme::DrawCyberButton("Cancel", ImVec2(90.0f, 30.0f), colors::TextMuted, false)) {
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

} // namespace ui
