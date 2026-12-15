#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "../theme.hpp"
#include "../../core/offset_updater.hpp"

namespace ui {

class OffsetUpdaterView {
public:
    enum class WorkflowTab {
        Analyze = 0,
        PatternScan = 1,
        Mappings = 2
    };

    enum class ResultFilter {
        All = 0,
        Changed = 1,
        High = 2,
        Mid = 3,
        Low = 4,
        MissOrNotFound = 5
    };

    enum class PreviewTab {
        OffsetsH = 0,
        BonesH = 1,
        Report = 2,
        ChangedOnly = 3
    };

    OffsetUpdaterView();
    ~OffsetUpdaterView();

    void Render(float topOffset);

    /// Auto-populate dump.cs (and optional script.json; auto-detects sibling script.json if empty)
    void SetDumpPaths(const std::string& dumpCsPath, const std::string& scriptJsonPath = "");

    /// Optional defaults wired from AppSettings
    void SetDefaultOutputDir(const std::string& outputDir);
    void SetDefaultMappingsPath(const std::string& mappingsPath);
    void SetDefaultFingerprintsPath(const std::string& fingerprintsPath);

    void SetActiveTab(WorkflowTab tab) { m_activeTab = tab; }
    bool IsBusy() const;

private:
    enum class ActiveTaskKind {
        None,
        Analyze,
        LearnFingerprints,
        HybridScan
    };

    struct AsyncState {
        std::atomic<bool> alive{true};
        std::atomic<uint64_t> generation{0};
        std::atomic<bool> busy{false};
        std::atomic<float> progress{0.0f};
        std::atomic<ActiveTaskKind> taskKind{ActiveTaskKind::None};
        std::mutex statusMutex;
        std::string statusText = "Ready";
    };

    std::shared_ptr<bluedump::core::OffsetUpdater> m_engine;
    std::shared_ptr<AsyncState> m_asyncState;

    WorkflowTab m_activeTab = WorkflowTab::Analyze;
    ResultFilter m_resultFilter = ResultFilter::All;
    PreviewTab m_previewTab = PreviewTab::OffsetsH;

    // Input paths
    char m_dumpPathBuf[1024] = {0};
    char m_scriptJsonPathBuf[1024] = {0};
    char m_oldDumpPathBuf[1024] = {0};
    char m_fingerprintsPathBuf[1024] = "fingerprints.json";
    char m_mappingsPathBuf[1024] = "mappings.json";
    char m_exportDirBuf[1024] = "offsets_out";
    bool m_scriptAutoDetected = false;

    // Filters & selection
    char m_resultsSearchBuf[128] = {0};
    char m_mappingsSearchBuf[128] = {0};
    int m_mappingsCategoryIdx = 0;
    int m_selectedResultIdx = -1;
    char m_manualOverrideBuf[64] = {0};
    std::string m_overridePopupKey;

    // Mapping editor modal state
    bool m_openMappingEditor = false;
    bool m_editingExistingMapping = false;
    std::string m_origMappingCategory;
    std::string m_origMappingField;
    char m_editCatBuf[128] = {0};
    char m_editFieldBuf[128] = {0};
    char m_editOffsetBuf[64] = {0};
    char m_editObfBuf[128] = {0};
    char m_editTypeBuf[128] = {0};
    char m_editClassBuf[128] = {0};
    char m_editRealFieldBuf[128] = {0};
    char m_editNoteBuf[256] = {0};
    bool m_editSkipVerify = false;

    // UI-thread snapshots (safe to read every frame without locking engine)
    std::vector<bluedump::core::OffsetResultRow> m_resultsSnapshot;
    bluedump::core::AnalysisSummary m_summarySnapshot;
    std::vector<bluedump::core::MappingEntry> m_mappingsSnapshot;
    std::vector<std::string> m_categoriesSnapshot;
    std::vector<std::string> m_warningsSnapshot;
    bool m_lastWasHybrid = false;
    size_t m_fingerprintCount = 0;
    bool m_hasScriptInitBase = false;
    uint64_t m_scriptInitBaseAddr = 0;
    std::string m_scriptInitBaseSymbol;
    size_t m_scriptMetadataCount = 0;

    // Live previews
    std::string m_previewTexts[4];
    std::vector<std::string> m_previewLines[4];

    // Helpers
    void AutoDetectSiblingScriptJson(const std::string& dumpCsPath);
    void RefreshSnapshotsFromEngine();
    void RefreshPreviewsFromEngine();
    void SplitPreviewLines(int tabIdx);

    void StartAnalyzeTask();
    void StartLearnTask();
    void StartHybridScanTask();

    void ApplyCandidateOverride(const std::string& fieldKey, const std::string& hexOffset, const std::string& note);
    void OpenMappingEditorForAdd();
    void OpenMappingEditorForEdit(const bluedump::core::MappingEntry& entry);

    void ExportHeadersToDir();
    void ExportReportToDir();
    void SaveActivePreviewAs();

    // Rendering sections
    void RenderHeaderAndTabs(float availWidth);
    void RenderProgressBanner(float availWidth);
    void RenderInputsBar(float availWidth);
    void RenderSplitWorkspace();
    void RenderResultsPane(float width, float height);
    void RenderPreviewPane(float width, float height);
    void RenderMappingsTab();
    void RenderMappingEditorModal();
};

} // namespace ui
