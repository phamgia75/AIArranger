#include "StudioComponent.h"
#include "importers/sff1/sff1_reader.h"
#include "importers/sff1/sff1_report.h"
#include "jobs/export_specs.h"
#include "jobs/import_kit.h"
#include "media/sf2_check.h"
#include <limits>
#include <thread>

namespace ai_arranger::app {

namespace st = ui::studio;

namespace {
// Tokens from UI spec rev 2 §3.2 (dark): AIArranger's own studio identity.
const juce::Colour kBg(0xff0d0d0f), kSurface(0xff1a1a1f), kSurface2(0xff252530), kAccent(0xff00e5ff), kPending(0xffffb300),
    kExperimental(0xffbf8cff), kText2(0xffa0a0b0);

juce::File toolScript(const char* name) {
    juce::String dir = juce::SystemStats::getEnvironmentVariable("AIARR_TOOLS_DIR", {});
#ifdef AIARR_REPO_TOOLS_DIR
    if (dir.isEmpty()) dir = AIARR_REPO_TOOLS_DIR;
#endif
    return dir.isEmpty() ? juce::File() : juce::File(dir).getChildFile(name);
}

juce::File onPath(const juce::String& exe) {
    for (const auto& d : juce::StringArray::fromTokens(juce::SystemStats::getEnvironmentVariable("PATH", {}), ":", {}))
        if (const auto f = juce::File(d).getChildFile(exe); d.isNotEmpty() && f.existsAsFile()) return f;
    return {};
}
}  // namespace

const char* StudioComponent::domainName(Domain d) {
    switch (d) {
        case Domain::Library: return "Library Workspace";
        case Domain::ImportExport: return "Import / Export Center";
        case Domain::SampleLab: return "Sample Lab";
        case Domain::StyleStudio: return "Style Studio";
        case Domain::Validation: return "Validation & Reports";
    }
    return "";
}

void StudioComponent::styleText(juce::TextEditor& t) {
    t.setMultiLine(true);
    t.setReadOnly(true);
    t.setScrollbarsShown(true);
    t.setFont(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain));
    t.setColour(juce::TextEditor::backgroundColourId, kSurface);
}

// Report panes (#44): no wrap, so selecting and copying gives back exactly the report's text (paths, hashes, tables).
void StudioComponent::styleText(TextView& t) {
    t.setFont(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain));
    t.setColours(kSurface, juce::LookAndFeel::getDefaultLookAndFeel().findColour(juce::TextEditor::textColourId));
}

juce::TextButton& StudioComponent::button(const juce::String& text, std::function<void()> onClick) {
    auto* b = new juce::TextButton(text);
    owned_.add(b);
    b->onClick = std::move(onClick);
    return *b;
}

juce::Label& StudioComponent::label(const juce::String& text, juce::Colour c) {
    auto* l = new juce::Label({}, text);
    owned_.add(l);
    l->setColour(juce::Label::textColourId, c);
    l->setJustificationType(juce::Justification::centredLeft);
    return *l;
}

// The inline reason shown next to a control when it is unavailable (spec §3.4); also its tooltip.
juce::Label& StudioComponent::reasonFor(juce::Button& b) {
    auto& r = reasons_[&b];
    if (!r) { r = &label({}, kPending); r->setMinimumHorizontalScale(1.0f); }
    return *r;
}

void StudioComponent::setUnavailable(juce::Button& b, const juce::String& reason) {
    b.setEnabled(reason.isEmpty());
    b.setTooltip(reason);
    reasonFor(b).setText(reason, juce::dontSendNotification);
}

void StudioComponent::FlowPage::resized() {
    auto r = getLocalBounds();
    for (const auto& row : rows) {
        if (!row.empty() && !row.front().first->isVisible() && std::count(collapse.begin(), collapse.end(), row.front().first)) continue;
        const auto h = row.empty() ? heights.end() : heights.find(row.front().first);
        auto line = r.removeFromTop(h == heights.end() ? 28 : h->second);
        for (const auto& [c, w] : row) {
            c->setBounds(w > 0 ? line.removeFromLeft(w) : line);
            if (w > 0) line.removeFromLeft(8);
        }
        r.removeFromTop(6);
    }
    if (fill) fill->setBounds(r);
}

StudioComponent::StudioComponent(std::function<void()> showLiveHost) : showLiveHost_(std::move(showLiveHost)) {
    using D = Domain;
    // ── shared project context: the existing Sounds & Resources pages, chosen by sidebar + segments ──
    res_.tabs().setTabBarDepth(0);
    res_.tabs().getTabbedButtonBar().addChangeListener(this);
    addAndMakeVisible(res_);

    // ── Library Workspace › Sources ──
    styleText(libraryView_);
    libraryView_.setTitle("Source");
    libraryView_.setText("No source open. Open Source... reads a folder (a Pa5X KST backup, a package, or KMP/KSF/WAV samples) "
                         "and shows what it is. Nothing in it is changed.", false);
    auto& openSrc = button("Open Source...", [this] { chooseFolder("Folder to open as a read-only source", [this](juce::File f) { openSource(f); }); });
    toSampleLab_ = &button("Send to Sample Lab", [this] {
        if (source_ && res_.converter().inspectFolder(juce::File(source_->path))) showDomain(D::SampleLab, 0);
    });
    paInspectBtn_ = &button("Inspect Pa-native (read-only)", [this] { inspectPaNative(); });
    sourcesPage_.rows = {{{&openSrc, 150}, {toSampleLab_, 150}, {&reasonFor(*toSampleLab_), 0}},
                         {{paInspectBtn_, 230}, {&reasonFor(*paInspectBtn_), 0}}};
    sourcesPage_.fill = &libraryView_;
    for (auto& row : sourcesPage_.rows) for (auto& [c, w] : row) sourcesPage_.addAndMakeVisible(c);
    sourcesPage_.addAndMakeVisible(libraryView_);

    // ── Import / Export Center: routes into the existing flows ──
    auto route = [this](const juce::String& text, const juce::String& where, D d, int seg) -> std::vector<std::pair<juce::Component*, int>> {
        auto& b = button(text, [this, d, seg] { showDomain(d, seg); });
        return {{&b, 260}, {&label(where, kText2), 0}};
    };
    auto off = [this](const juce::String& text, const juce::String& why) -> std::vector<std::pair<juce::Component*, int>> {
        auto& b = button(text, {});
        setUnavailable(b, why);
        return {{&b, 260}, {&reasonFor(b), 0}};
    };
    // An export route with its job button: the label beside it says where the export comes from, or why it cannot run now.
    auto exportRow = [this](const juce::String& text, D d, int seg, ExportJob j, const juce::String& job, const juce::String& where,
                            std::optional<ExportJob> j2 = {}, const juce::String& job2 = {}) -> std::vector<std::pair<juce::Component*, int>> {
        auto& b = button(text, [this, d, seg] { showDomain(d, seg); });
        auto jobButton = [this](ExportJob k, const juce::String& t, const juce::String& w) -> juce::TextButton& {
            auto& jb = button(t, [this, k] {
                auto pick = [this, k](juce::File f) { exportJob(k, f); };
                if (k == ExportJob::StyleSmf) chooseSave("New Pa5X Style SMF file (never overwrites)", "*.mid", [pick](juce::File f) { pick(f.withFileExtension("mid")); });
                else if (k == ExportJob::StyleUasf) chooseSave("New UASF file (never overwrites)", "*.uasf", [pick](juce::File f) { pick(f.withFileExtension("uasf")); });
                else chooseFolder("Parent folder for the new output (local disk)", [this, k, pick](juce::File parent) {
                    const auto in = res_.converter().model().snapshot();
                    pick(k == ExportJob::KstBackup && source_ ? ResourcesComponent::backupFolderFor(juce::File(source_->path), parent)
                                                              : parent.getChildFile(juce::File::createLegalFileName(
                                                                    juce::String(in ? in->name : "Sound") + (k == ExportJob::KmpFolder ? " KMP" : ""))));
                });
            });
            exportButtons_[k] = {&jb, w};
            return jb;
        };
        auto& jb = jobButton(j, job, where);
        std::vector<std::pair<juce::Component*, int>> row{{&b, 260}, {&jb, 120}};
        if (j2) row.push_back({&jobButton(*j2, job2, where), 120});
        row.push_back({&reasonFor(jb), 0});
        return row;
    };
    ioPage_.rows = {
        {{&label("IMPORT  (sources are only read)", kAccent), 0}},
        route("Keyboard backup (KST) folder", "Library Workspace > Sources: recognise it and show its library", D::Library, 0),
        route("AIArranger package", "Library Workspace > Resource Graph: Open Package...", D::Library, 1),
        route("KMP / KSF / WAV samples", "Sample Lab > Convert Sound: mapping editor, preview, quality checks", D::SampleLab, 0),
        route("AU / VST3 instrument", "Sample Lab > Sample Plugin: offline render into a package", D::SampleLab, 1),
        route("Yamaha style (.sty)", "Style Studio: report and EXPERIMENTAL editing (the source file is never changed)", D::StyleStudio, 0),
        route("Pa-family SET folder", "Library Workspace > Sources: recognise it, then Inspect Pa-native (read-only, EXPERIMENTAL)", D::Library, 0),
        {{&label("EXPORT  (always a NEW local folder)", kAccent), 0}},
        exportRow("Sound package (SF2, TXPROG, WAV)", D::SampleLab, 0, ExportJob::SoundPackage, "Package job...",
                  "The Sound previewed in Sample Lab > Convert Sound (also: Generate Package... there)"),
        exportRow("Verified KST backup", D::Library, 2, ExportJob::KstBackup, "Backup job...",
                  "The KST opened in Library Workspace > Sources: byte copy + SHA-256 manifest (also: Backup KST... in KST Library)"),
        route("Check a USB copy (read-only)", "Validation & Reports: Verify Package against its manifest", D::Validation, 0),
        off("Pa5X KST export", "Not available: needs an authorized native KST writer; LOCKED under Gate 4 / NATIVE_SOUND_WRITE_HOLD (use Pa5X SMF0 Import Kit instead)."),
        {{&button("Pa5X Import Kit (EXPERIMENTAL)...", [this] { showDomain(Domain::ImportExport, 1); }), 260},   // the guided sheet (BL-E1)
         {&label("Sound/Drum Kit packages, KMP folders and Style SMFs in one USB folder with KIT.md (import steps, manual pages): "
                 "STRUCTURALLY VALID, not verified on a Pa5X", kText2), 0}},
        exportRow("KMP / KSF folder (EXPERIMENTAL)", D::SampleLab, 3, ExportJob::KmpFolder, "KMP job...",
                  "The previewed Sound as .KMP + .KSF (Sample Lab > KMP / KSF Writer), verification level L1 only"),
        exportRow("Style as Pa5X SMF (EXPERIMENTAL)", D::StyleStudio, 0, ExportJob::StyleSmf, "SMF job...",
                  "The Style open in Style Studio (L1 = our Korg Style validator; structurally valid, not verified on a Pa5X). UASF: our own format",
                  ExportJob::StyleUasf, "UASF job..."),
        {{(staged_ = &label("STAGED CHANGES: 0", kPending)), 0}},
        {{&label("WRITE RULES: every write goes to NAME.INCOMPLETE and is published by one rename only after its checks pass; "
                 "a cancelled or failed write leaves only NAME.INCOMPLETE.", kText2), 0}},
        {{&label("Mounted volumes (USB sticks) are refused: write locally, copy by hand in Finder, then Check a USB copy.", kText2), 0}},
    };
    // ── the job list: queued, running (progress), done, failed with the reason, cancelled; Cancel and Open Report ──
    styleText(jobView_.list());
    styleText(jobView_.report());
    jobView_.list().setTitle("Export jobs");
    jobView_.report().setTitle("Opened job report");
    jobView_.setList("No export jobs yet.");
    jobPick_.setTitle("Export job");
    jobPick_.onChange = [this] { refreshJobs(); };
    cancelJobBtn_ = &button("Cancel Job", [this] { cancelJob(); });
    reportBtn_ = &button("Open Report", [this] { openJobReport(); });
    rerunBtn_ = &button("Move Leftover Aside and Re-run", [this] { rerunJobCleaning(); });
    ioPage_.rows.push_back({{&label("JOBS  (run one at a time in the order added; this window never waits for them)", kAccent), 0}});
    ioPage_.rows.push_back({{&jobPick_, 300}, {cancelJobBtn_, 100}, {reportBtn_, 110}, {rerunBtn_, 200}});
    workStatus_ = &label("", kPending);
    waitQuitBtn_ = &button("Wait, then Quit", [this] { resolveRunningWork(WorkChoice::Wait); });
    cancelQuitBtn_ = &button("Cancel Jobs and Quit", [this] { resolveRunningWork(WorkChoice::CancelJobsAndQuit); });
    keepWorkingBtn_ = &button("Keep Working", [this] { resolveRunningWork(WorkChoice::KeepWorking); });
    ioPage_.rows.push_back({{workStatus_, 0}});
    ioPage_.rows.push_back({{waitQuitBtn_, 150}, {cancelQuitBtn_, 170}, {keepWorkingBtn_, 120}});
    ioPage_.fill = &jobView_;
    ioPage_.addAndMakeVisible(jobView_);
    queue_ = std::make_unique<jobs::JobQueue>([this, alive = std::weak_ptr<bool>(alive_), posted = jobsPosted_] {
        if (posted->exchange(true)) return;   // one refresh in flight is enough: it reads the latest state
        juce::MessageManager::callAsync([this, alive, posted] {
            posted->store(false);
            if (!alive.expired()) refreshJobs();
        });
    });
    for (auto& row : ioPage_.rows) for (auto& [c, w] : row) ioPage_.addAndMakeVisible(c);
    for (juce::Component* b : {(juce::Component*)workStatus_, (juce::Component*)waitQuitBtn_, (juce::Component*)cancelQuitBtn_, (juce::Component*)keepWorkingBtn_})
        b->setVisible(false);
    ioPage_.collapse = {workStatus_, waitQuitBtn_};   // the quit prompt's rows take no space while it is hidden
    kitSheet_.pickFolder = [this](const juce::String& title, std::function<void(juce::File)> then) { chooseFolder(title, std::move(then)); };
    kitSheet_.enqueueJob = [this](jobs::ExportSpec spec, std::function<void(const jobs::JobState&)> done) { return enqueue(std::move(spec), nullptr, std::move(done)); };
    manager_.enqueueJob = [this](jobs::ExportSpec spec, std::function<void(const jobs::JobState&)> done) { return enqueue(std::move(spec), nullptr, std::move(done)); };
    // Backup KST, Convert Sound Generate and Sample Plugin Generate run in this window's one queue too (job list, busy(), Cancel Job)
    manager_.jobState = [this](uint64_t id) -> std::optional<jobs::JobState> {
        for (const auto& j : queue_->snapshot()) if (j.id == id) return j;
        return std::nullopt;
    };
    res_.setJobPort({manager_.enqueueJob, [this](uint64_t id) { queue_->cancel(id); }, manager_.jobState});
    leftovers_.setColour(juce::Label::textColourId, kPending);
    leftovers_.setColour(juce::Label::backgroundColourId, kSurface2);
    leftovers_.setJustificationType(juce::Justification::centredLeft);
    leftovers_.setMinimumHorizontalScale(1.0f);
    addChildComponent(leftovers_);   // checked by showDomain below (launch) and on every page open

    // ── Sample Lab › Quality Report (the Convert Sound recipe with its measured QUALITY section) ──
    styleText(quality_);
    quality_.setTitle("Quality report");
    quality_.setWrap(true);   // prose (the Sound Recipe), as in Convert Sound
    qualityPage_.fill = &quality_;
    qualityPage_.addAndMakeVisible(quality_);

    // ── Sample Lab › KMP / KSF Writer (E1): the Sound previewed in Convert Sound, as KRONOS-format files ──
    styleText(kmpReport_);
    kmpReport_.setTitle("KMP writer report");
    kmpReport_.setText("Nothing written yet.", false);
    kmpBtn_ = &button("Write KMP/KSF folder (EXPERIMENTAL, L1)...", [this] {
        chooseFolder("Parent folder for the new KMP/KSF folder (local disk)", [this](juce::File parent) {
            const auto in = res_.converter().model().snapshot();
            writeKmp(parent.getChildFile(juce::File::createLegalFileName(juce::String(in ? in->name : "Sound") + " KMP")));
        });
    });
    kmpPage_.rows = {{{kmpBtn_, 300}, {&reasonFor(*kmpBtn_), 0}},
                     {{&label("Writes the Sound previewed in Convert Sound as .KMP + .KSF files (KRONOS Parameter Guide format) into a NEW "
                              "local folder, read back before it is published.", kText2), 0}},
                     {{&label("EXPERIMENTAL. Verification level L1 only; not tested on a KRONOS or a Pa5X (L3 needs an owner hardware test).",
                              kExperimental), 0}}};
    kmpPage_.fill = &kmpReport_;
    for (auto& row : kmpPage_.rows) for (auto& [c, w] : row) kmpPage_.addAndMakeVisible(c);
    kmpPage_.addAndMakeVisible(kmpReport_);

    // ── Sample Lab › Tools (E4): previews are read-only; every write is a new folder ──
    styleText(labReport_);
    labReport_.setTitle("Sample Lab report");
    labReport_.setText("Choose a WAV file (Analyze, Time Slice, Loop) or a folder of WAVs (Batch, duplicates).", false);
    labInput_.setColour(juce::Label::textColourId, juce::Colours::white);
    auto field = [this](juce::TextEditor& t, const char* text) { t.setText(text, false); t.setInputRestrictions(9, "0123456789."); };
    field(labBars_, "1"); field(labBeats_, "4"); field(labStart_, "0"); field(labEnd_, "0"); field(labSnap_, "64"); field(labXfade_, "0");
    auto& chooseWav = button("Choose WAV...", [this] {
        chooseFolder("WAV file to work on (only read)", [this](juce::File f) { setLabInput(f); }, true, "*.wav;*.WAV");
    });
    auto& chooseWavDir = button("Choose WAV Folder...", [this] {
        chooseFolder("Folder of WAVs for Batch (only read)", [this](juce::File f) { setLabInput(f); });
    });
    auto lab = [this](LabTool t, const juce::String& text, const char* suffix) -> juce::TextButton& {
        return *(labButtons_[t] = &button(text, [this, t, suffix] {
            if (t == LabTool::Analyze || t == LabTool::BatchPreview || t == LabTool::DrumMap) { runLabTool(t); return; }
            chooseFolder("Parent folder for the new output folder (local disk)", [this, t, suffix](juce::File parent) {
                runLabTool(t, parent.getChildFile(juce::File::createLegalFileName(labIn_.getFileNameWithoutExtension() + suffix)));
            });
        }));
    };
    auto& an = lab(LabTool::Analyze, "Analyze (preview)", "");
    auto& sl = lab(LabTool::Slice, "Time Slice...", " slices");
    auto& lp = lab(LabTool::Loop, "Loop...", " loop");
    auto& bp = lab(LabTool::BatchPreview, "Batch Preview (duplicates)", "");
    auto& bw = lab(LabTool::Batch, "Batch...", " batch");
    auto& dm = lab(LabTool::DrumMap, "Propose Drum Map", "");
    auto& dt = lab(LabTool::DrumKitTx, "Drum Kit (TXPERF)...", " kit");
    auto& dk = lab(LabTool::DrumKitKmp, "Drum Kit (KMP/KSF)...", " kit KMP");
    labDrumMap_.setMultiLine(true);
    labDrumMap_.setReturnKeyStartsNewLine(true);
    labDrumMap_.setFont(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 12.5f, juce::Font::plain));
    labDrumMap_.setTitle("Drum map (one sample per key; edit, then build)");
    labDrumMap_.setTextToShowWhenEmpty("Choose a WAV folder and press Propose Drum Map: <key> <file> group= choke= level= pan= family=", kText2);
    labDrumMap_.onTextChange = [this] { refreshAvailability(); };
    labPage_.rows = {
        {{&chooseWav, 140}, {&chooseWavDir, 160}, {&labInput_, 0}},
        {{&an, 200}, {&reasonFor(an), 0}},
        {{&label("Bars", kText2), 40}, {&labBars_, 50}, {&label("Beats", kText2), 44}, {&labBeats_, 40}, {&sl, 130}, {&reasonFor(sl), 0}},
        {{&label("Loop start", kText2), 70}, {&labStart_, 90}, {&label("end", kText2), 32}, {&labEnd_, 90}, {&label("snap", kText2), 36},
         {&labSnap_, 50}, {&label("xfade", kText2), 40}, {&labXfade_, 60}},
        {{&lp, 130}, {&reasonFor(lp), 0}},
        {{&labTrim_, 130}, {&labNorm_, 190}, {&labConvert_, 240}, {&bp, 200}, {&reasonFor(bp), 0}},
        {{&bw, 130}, {&reasonFor(bw), 0}},
        {{&labWave_, 0}},
        {{&dm, 160}, {&dt, 170}, {&dk, 170}, {&reasonFor(dt), 0}},
        {{&labDrumMap_, 0}},
    };
    labPage_.heights = {{&labWave_, 110}, {&labDrumMap_, 110}};
    labPage_.fill = &labReport_;
    for (auto& row : labPage_.rows) for (auto& [c, w] : row) labPage_.addAndMakeVisible(c);
    labPage_.addAndMakeVisible(labReport_);

    // ── Style Studio (E3 editing: EXPERIMENTAL; the source Style is only read) ──
    styleText(styleReport_);
    styleReport_.setTitle("Style report");
    styleReport_.setText("No Style open. Open Style... reads a Yamaha SFF1 .sty (or an AIArranger .uasf) for the report and for "
                         "editing. The file is only read; edits are written only as NEW files.", false);
    auto& openSty = button("Open Style...", [this] {
        chooseFolder("Style file to read (.sty, .uasf or a Korg Style SMF .mid)", [this](juce::File f) { openStyle(f); }, true, "*.sty;*.STY;*.uasf;*.mid;*.MID");
    });
    liveFromStyle_ = &button("Open Live Arranger", [this] { if (showLiveHost_) showLiveHost_(); });
    setUnavailable(*liveFromStyle_, showLiveHost_ ? "" : "Needs: the Live Arranger window (open the Studio from it)");
    for (int i = 0; i < st::StyleStudioModel::kOps; ++i) styleOp_.addItem(st::StyleStudioModel::opName(st::StyleStudioModel::Op(i)), i + 1);
    styleOp_.setSelectedId(1, juce::dontSendNotification);
    styleOp_.onChange = [this] { styleValue_.setTextToShowWhenEmpty(st::StyleStudioModel::opHint(st::StyleStudioModel::Op(styleOp_.getSelectedId() - 1)), kText2); };
    styleOp_.onChange();
    styleElem_.onChange = [this] { refreshStyle(); };
    styleTrack_.onChange = [this] { refreshAvailability(); };
    styleStatus_.setColour(juce::Label::textColourId, kAccent);
    applyBtn_ = &button("Apply", [this] { applyStyleOp(); });
    undoBtn_ = &button("Undo", [this] { styleUndo(); });
    redoBtn_ = &button("Redo", [this] { styleRedo(); });
    importSmfBtn_ = &button("Import SMF Track...", [this] {
        chooseFolder("Plain SMF (format 0/1) to import into the chosen track (only read)", [this](juce::File f) { importSmfTrack(f); }, true, "*.mid;*.MID");
    });
    exportSmfBtn_ = &button("Export Pa5X SMF (EXPERIMENTAL)...", [this] {
        chooseSave("New Pa5X Style SMF file (never overwrites)", "*.mid", [this](juce::File f) { exportStyleSmf(f.withFileExtension("mid")); });
    });
    saveUasfBtn_ = &button("Save UASF...", [this] {
        chooseSave("New UASF file (never overwrites)", "*.uasf", [this](juce::File f) { saveStyleUasf(f.withFileExtension("uasf")); });
    });
    pendSave_ = &button("Save UASF, then Open...", [this] {
        chooseSave("New UASF file for the unwritten edits (never overwrites)", "*.uasf",
                   [this](juce::File f) { resolveUnsavedStyle(UnsavedChoice::Save, f.withFileExtension("uasf")); });
    });
    pendDiscard_ = &button("Discard Edits and Open", [this] { resolveUnsavedStyle(UnsavedChoice::Discard); });
    pendCancel_ = &button("Cancel", [this] { resolveUnsavedStyle(UnsavedChoice::Cancel); });
    stylePage_.rows = {{{&openSty, 150}, {liveFromStyle_, 160}, {&label("Load the Style there with Load Style... to audition it.", kText2), 0}},
                       {{&styleKeepFirst_, 0}},
                       {{&label("Element", kText2), 60}, {&styleElem_, 220}, {&label("Track", kText2), 44}, {&styleTrack_, 220}},
                       {{&styleOp_, 170}, {&styleValue_, 170}, {applyBtn_, 80}, {&reasonFor(*applyBtn_), 0}},
                       {{&styleStatus_, 0}},
                       {{pendSave_, 200}, {pendDiscard_, 190}, {pendCancel_, 90}},
                       {{undoBtn_, 170}, {&reasonFor(*undoBtn_), 150}, {redoBtn_, 170}, {&reasonFor(*redoBtn_), 0}},
                       {{importSmfBtn_, 200}, {&reasonFor(*importSmfBtn_), 0}},
                       {{exportSmfBtn_, 260}, {&reasonFor(*exportSmfBtn_), 0}},
                       {{saveUasfBtn_, 200}, {&reasonFor(*saveUasfBtn_), 0}}};
    stylePage_.fill = &styleReport_;
    for (auto& row : stylePage_.rows) for (auto& [c, w] : row) stylePage_.addAndMakeVisible(c);
    for (auto* b : {pendSave_, pendDiscard_, pendCancel_}) b->setVisible(false);
    stylePage_.addAndMakeVisible(styleReport_);

    // ── Style Studio › Style Converter (Phase 6 P6-M4 async single & batch converter) ──
    styleText(convReport_);
    convReport_.setTitle("Style conversion report");
    convReport_.setText(
        "L2 OFFLINE PASS — Hardware Validation HOLD / NOT_TESTED | Native .stg: Structurally Validated Offline (Not Pa5X Hardware-Verified) | NATIVE_SOUND_WRITE_HOLD=ACTIVE\n\n"
        "1. Choose a Yamaha style (.sty/.prs/.sst/.bcs) or a folder.  2. Target: Korg Pa5X & Format (.mid or Native .stg).  3. Choose the destination folder.\n"
        "4. Convert (Faithful — your arrangement is kept; sources are never modified).  5. You get ONE file: <original name>.mid or <original name>.stg.",
        false);
    convBanner_.setText("L2 OFFLINE PASS — Hardware Validation HOLD / NOT_TESTED | Native .stg: Structurally Validated Offline (Not Pa5X Verified)",
                        juce::dontSendNotification);
    convBanner_.setColour(juce::Label::textColourId, kPending);
    convSourceInfo_.setText("Source: none chosen (auto-detects Yamaha Genos/Tyros SFF1/SFF2)", juce::dontSendNotification);
    convSourceInfo_.setColour(juce::Label::textColourId, kText2);
    convOutputInfo_.setText("Destination: none chosen (you are asked before an existing .mid is replaced)", juce::dontSendNotification);
    convOutputInfo_.setColour(juce::Label::textColourId, kText2);
    convStatus_.setText("Status: Ready (background worker idle)", juce::dontSendNotification);
    convStatus_.setColour(juce::Label::textColourId, kAccent);

    auto& pickSrcFile = button("Choose Style File...", [this] {
        chooseFolder("Yamaha style file to convert (read-only)", [this](juce::File f) { setConverterSource(f); },
                     true, "*.sty;*.STY;*.prs;*.PRS;*.sst;*.SST;*.bcs;*.BCS;*.pcs;*.PCS;*.fps;*.FPS");
    });
    auto& pickSrcDir = button("Choose Batch Folder...", [this] {
        chooseFolder("Folder of Yamaha style files for safe offline batch conversion (read-only)",
                     [this](juce::File f) { setConverterSource(f); });
    });
    auto& pickOutDir = button("Choose Output Folder...", [this] {
        chooseFolder("Destination folder for the converted <name>.mid file(s) (never overwrites source)",
                     [this](juce::File f) { setConverterOutputDir(f); });
    });

    convTarget_.addItem(st::targetPlatformUiLabel(intelligence::TargetPlatformId::KorgPa5X), 1);
    convTarget_.addItem(st::targetPlatformUiLabel(intelligence::TargetPlatformId::YamahaGenos2), 2);
    convTarget_.addItem(st::targetPlatformUiLabel(intelligence::TargetPlatformId::KorgPa4XPa1000), 3);
    convTarget_.addItem(st::targetPlatformUiLabel(intelligence::TargetPlatformId::KetronEvent), 4);
    convTarget_.addItem(st::targetPlatformUiLabel(intelligence::TargetPlatformId::RolandEA7BK), 5);
    convTarget_.setSelectedId(1, juce::dontSendNotification);
    convTarget_.onChange = [this] { refreshAvailability(); };

    convOutputFormat_.addItem(st::exportOutputFormatUiLabel(st::ExportOutputFormat::Pa5xSmfMidi), 1);
    convOutputFormat_.addItem(st::exportOutputFormatUiLabel(st::ExportOutputFormat::NativePa5xStg), 2);
    convOutputFormat_.setSelectedId(1, juce::dontSendNotification);
    convOutputFormat_.onChange = [this] { refreshAvailability(); };

    // Exact Section 7.1 labels + Phase 7 Mode 0 Reference; strictly defaults to Mode A (Faithful)!
    convMode_.addItem(st::conversionModeUiLabel(intelligence::ArrangementMode::ModeA_Faithful), 1);
    convMode_.addItem(st::conversionModeUiLabel(intelligence::ArrangementMode::ModeB_IntelligentAdaptation), 2);
    convMode_.addItem(st::conversionModeUiLabel(intelligence::ArrangementMode::ModeC_CreativeEnhancement), 3);
    convMode_.addItem(st::conversionModeUiLabel(intelligence::ArrangementMode::Mode0_Reference), 4);
    convMode_.setSelectedId(1, juce::dontSendNotification);

    convLockTracks_.setTextToShowWhenEmpty("Optional locked tracks CSV, e.g. bass,drum", kText2);
    convAllowOverwrite_.setToggleState(false, juce::dontSendNotification);

    convSingleBtn_ = &button("Convert Single Style", [this] { startStyleConversion(false); });
    convBatchBtn_  = &button("Convert Batch Folder", [this] { startStyleConversion(true); });
    convCancelBtn_ = &button("Cancel Conversion", [this] { cancelStyleConversion(); });
    convOpenOutBtn_ = &button("Open Output Folder", [this] {
        if (convOutputDir_.isDirectory()) convOutputDir_.revealToUser();
    });

    convReportTab_.addItem("Summary & Mode A/B/C Gate", 1);
    convReportTab_.addItem("Track Roles & Sound Map", 2);
    convReportTab_.addItem("Pa5X Style Edit Sheet", 3);
    convReportTab_.addItem("Batch Summary", 4);
    convReportTab_.setSelectedId(1, juce::dontSendNotification);
    convReportTab_.onChange = [this] { refreshConverterUi(); };

    // Phase 7.1: five plain steps; Mode, locks, overwrite and diagnostics live in a collapsed Advanced section.
    convResult_.setText("Result: —", juce::dontSendNotification);
    convResult_.setColour(juce::Label::textColourId, kText2);
    convDiagInfo_.setText("Diagnostics: off (nothing but the .mid is written)", juce::dontSendNotification);
    convDiagInfo_.setColour(juce::Label::textColourId, kText2);
    convDiagnostic_.setToggleState(false, juce::dontSendNotification);
    convDiagnostic_.onClick = [this] { refreshAvailability(); };
    convDiagMidi_.setToggleState(false, juce::dontSendNotification);
    convEmitResManifest_.setToggleState(false, juce::dontSendNotification);
    convStgTemplateInfo_.setText("Template: none (structural .stg builder)", juce::dontSendNotification);
    convStgTemplateInfo_.setColour(juce::Label::textColourId, kText2);
    auto& pickDiagDir = button("Choose Diagnostics Folder...", [this] {
        chooseFolder("Separate folder for the optional diagnostic bundle (not the destination folder)",
                     [this](juce::File f) { setConverterDiagnostic(convDiagnostic_.getToggleState(), f); });
    });
    auto& pickStgTpl = button("Choose .stg Template...", [this] {
        chooseFolder("Optional Pa5X .stg template (read-only; opaque XML preserved)",
                     [this](juce::File f) { setConverterStgTemplate(f); }, true, "*.stg;*.STG");
    });
    auto& clearStgTpl = button("Clear Template", [this] { setConverterStgTemplate({}); });
    convAdvanced_.setToggleState(false, juce::dontSendNotification);
    convAdvanced_.onClick = [this] { setConverterAdvancedVisible(convAdvanced_.getToggleState()); };
    auto& advModeLbl = label("Mode", kText2);
    auto& advLockLbl = label("Lock", kText2);
    auto& advDiagLbl = label("Diagnostics", kText2);
    auto& advStgTplLbl = label(".stg Template", kText2);
    auto& advStgSideLbl = label(".stg Sidecars", kText2);
    auto& advRepLbl = label("Report", kText2);
    converterPage_.rows = {
        {{&convBanner_, 0}},
        {{&label("1  Source style", kText2), 130}, {&pickSrcFile, 160}, {&pickSrcDir, 170}, {&convSourceInfo_, 0}},
        {{&label("2  Target & Format", kText2), 130}, {&convTarget_, 280}, {&convOutputFormat_, 0}},
        {{&label("3  Destination", kText2), 130}, {&pickOutDir, 170}, {convOpenOutBtn_, 150}, {&reasonFor(*convOpenOutBtn_), 150}, {&convOutputInfo_, 0}},
        {{&label("4  Convert", kText2), 130}, {convSingleBtn_, 160}, {&reasonFor(*convSingleBtn_), 220}, {convBatchBtn_, 160}, {&reasonFor(*convBatchBtn_), 0}},
        {{&label("5  Result", kText2), 130}, {&convResult_, 0}},
        {{&convStatus_, 0}},
        {{&convAdvanced_, 0}},
        {{&advModeLbl, 90}, {&convMode_, 420}, {&convAllowOverwrite_, 0}},
        {{&advLockLbl, 90}, {&convLockTracks_, 240}},
        {{&advDiagLbl, 90}, {&convDiagnostic_, 260}, {&pickDiagDir, 200}, {&convDiagInfo_, 0}},
        {{&advStgTplLbl, 90}, {&pickStgTpl, 170}, {&clearStgTpl, 120}, {&convStgTemplateInfo_, 0}},
        {{&advStgSideLbl, 90}, {&convDiagMidi_, 310}, {&convEmitResManifest_, 0}},
        {{convCancelBtn_, 150}, {&reasonFor(*convCancelBtn_), 200}, {&advRepLbl, 54}, {&convReportTab_, 0}},
    };
    convAdvancedComps_ = {&advModeLbl, &convMode_, &convAllowOverwrite_, &advLockLbl, &convLockTracks_,
                          &advDiagLbl, &convDiagnostic_, &pickDiagDir, &convDiagInfo_,
                          &advStgTplLbl, &pickStgTpl, &clearStgTpl, &convStgTemplateInfo_,
                          &advStgSideLbl, &convDiagMidi_, &convEmitResManifest_};
    converterPage_.collapse = {&advModeLbl, &advLockLbl, &advDiagLbl, &advStgTplLbl, &advStgSideLbl};
    converterPage_.fill = &convReport_;
    for (auto& row : converterPage_.rows) for (auto& [c, w] : row) converterPage_.addAndMakeVisible(c);
    converterPage_.addAndMakeVisible(convReport_);
    for (auto* c : convAdvancedComps_) c->setVisible(false);

    // ── Validation & Reports ──
    styleText(jobsLog_);
    target_.setColour(juce::Label::textColourId, juce::Colours::white);
    badges_.setColour(juce::Label::textColourId, kAccent);
    badges_.setFont(juce::FontOptions(18.0f, juce::Font::bold));
    auto& chooseTarget = button("Choose Folder...", [this] {
        chooseFolder("Output or package folder to check (read-only)", [this](juce::File f) { setValidationTarget(f); });
    });
    auto& chooseSf2 = button("Choose SF2...", [this] {
        chooseFolder("SoundFont to check (read-only)", [this](juce::File f) { setValidationTarget(f); }, true, "*.sf2");
    });
    auto& chooseMid = button("Choose MIDI...", [this] {
        chooseFolder("Pa5X Style SMF to check (read-only)", [this](juce::File f) { setValidationTarget(f); }, true, "*.mid;*.MID");
    });
    useSourceBtn_ = &button("Use Library Source", [this] { if (source_) setValidationTarget(juce::File(source_->path)); });
    auto validator = [this](Validator v, const juce::String& text) -> juce::TextButton& {
        return *(validatorButtons_[v] = &button(text, [this, v] { runValidator(v); }));
    };
    auto& vp = validator(Validator::VerifyPackage, "Verify Package (L1, L2)");
    auto& ki = validator(Validator::KstInventory, "KST Inventory");
    auto& sc = validator(Validator::Sf2Check, "SF2 Check (L1)");
    auto& sm = validator(Validator::StyleSmf, "Style SMF Check (L1)");
    auto& sp = validator(Validator::SoundPy, "Sound Validator (Python)");
    auto& dp = validator(Validator::DrumKitPy, "Drum Kit Validator (Python)");
    auto& ls = validator(Validator::LibraryStructure, "Library Structure (KST/SET)");
    l3Btn_ = &button("Attach L3 Record...", [this] {
        chooseFolder("Owner's L3 hardware test record (aiarranger-l3-record)", [this](juce::File f) { attachL3Record(f); }, true, "*.txt;*.md");
    });
    validationPage_.rows = {
        {{&chooseTarget, 150}, {&chooseSf2, 130}, {&chooseMid, 130}, {useSourceBtn_, 150}, {&reasonFor(*useSourceBtn_), 0}},
        {{&target_, 0}},
        {{&vp, 200}, {&reasonFor(vp), 0}},
        {{&ki, 200}, {&reasonFor(ki), 0}},
        {{&sc, 200}, {&reasonFor(sc), 0}},
        {{&sm, 200}, {&reasonFor(sm), 0}},
        {{&sp, 200}, {&reasonFor(sp), 0}},
        {{&dp, 200}, {&reasonFor(dp), 0}},
        {{&ls, 200}, {&reasonFor(ls), 0}},
        {{l3Btn_, 200}, {&reasonFor(*l3Btn_), 0}},
        {{&badges_, 0}},
        {{&label("L1 structural: our validator checked the files.  L2 app: our reader re-opened them.  "
                 "L3 hardware: only an owner's recorded test of this exact output.", kText2), 0}},
        {{&label("Real levels: Sound/Drum Kit package L1+L2.  KMP/KSF folder, Sample Lab folder, Style SMF: L1 only.  L3: owner record only.",
                 kText2), 0}},
    };
    validationPage_.fill = &jobsLog_;
    for (auto& row : validationPage_.rows) for (auto& [c, w] : row) validationPage_.addAndMakeVisible(c);
    validationPage_.addAndMakeVisible(jobsLog_);
    jobsLog_.setText("Jobs (this session)\n", false);

    // ── Validation & Reports › Reports (read-only viewer; Export HTML + CSV is an export job) ──
    styleText(reportView_);
    reportView_.setTitle("Report");
    reportView_.setText("No report open. Open a plan.json or NAME.export.json, or a library folder's inventory or structural validation. "
                        "Everything is only read; Export HTML + CSV writes a NEW folder.", false);
    reportStatus_.setColour(juce::Label::textColourId, juce::Colours::white);
    auto& openJson = button("Open Report File...", [this] {
        chooseFolder("plan.json or NAME.export.json (read-only)", [this](juce::File f) { openReport(ReportSource::JsonFile, f); }, true, "*.json");
    });
    auto& openInv = button("Library Inventory...", [this] {
        chooseFolder("Library folder (Pa5X KST or Pa-family SET; read-only)", [this](juce::File f) { openReport(ReportSource::Inventory, f); });
    });
    auto& openVal = button("Library Validation...", [this] {
        chooseFolder("Library folder to validate (read-only)", [this](juce::File f) { openReport(ReportSource::Validation, f); });
    });
    reportExportBtn_ = &button("Export HTML + CSV...", [this] {
        chooseSave("New report folder (report.html + CSV files)", "*", [this](juce::File f) { exportReport(f); });
    });
    reportsPage_.rows = {
        {{&openJson, 170}, {&openInv, 170}, {&openVal, 170}},
        {{reportExportBtn_, 200}, {&reasonFor(*reportExportBtn_), 0}},
        {{&reportStatus_, 0}},
        {{&label("HTML: one self-contained file (no script, no external reference). CSV: RFC 4180, one file per table, formula cells "
                 "prefixed with '. Not verified on a Pa5X.", kText2), 0}},
    };
    reportsPage_.fill = &reportView_;
    for (auto& row : reportsPage_.rows) for (auto& [c, w] : row) reportsPage_.addAndMakeVisible(c);
    reportsPage_.addAndMakeVisible(reportView_);

    segments_[D::Library] = {{"Sources", -1, &sourcesPage_}, {"Resource Graph", 0}, {"KST Library", 1}, {"Memory Check", 2}, {"Library Manager", -1, &manager_}};
    segments_[D::ImportExport] = {{"Routes", -1, &ioPage_}, {"Pa5X Import Kit", -1, &kitSheet_}};
    segments_[D::SampleLab] = {{"Convert Sound", 3}, {"Sample Plugin", 4}, {"Quality Report", -1, &qualityPage_},
                               {"KMP / KSF Writer", -1, &kmpPage_}, {"Tools", -1, &labPage_}};
    segments_[D::StyleStudio] = {{"Style Editor", -1, &stylePage_}, {"Style Converter", -1, &converterPage_}};
    segments_[D::Validation] = {{"Checks", -1, &validationPage_}, {"Reports", -1, &reportsPage_}};
    for (auto* p : {(juce::Component*)&sourcesPage_, (juce::Component*)&ioPage_, (juce::Component*)&qualityPage_, (juce::Component*)&kmpPage_,
                    (juce::Component*)&labPage_, (juce::Component*)&stylePage_, (juce::Component*)&converterPage_, (juce::Component*)&validationPage_, (juce::Component*)&reportsPage_,
                    (juce::Component*)&manager_, (juce::Component*)&kitSheet_})
        addChildComponent(p);
    for (auto& [d, segs] : segments_)
        for (size_t i = 0; i < segs.size(); ++i) {
            auto& b = button(segs[i].name, [this, d = d, i] { showDomain(d, int(i)); });
            b.setColour(juce::TextButton::buttonOnColourId, kSurface2);
            b.setColour(juce::TextButton::textColourOnId, kAccent);
            setUnavailable(b, segs[i].unavailable);
            segmentBar_.addChildComponent(b);
            segmentBar_.addChildComponent(reasonFor(b));
            segmentButtons_[d].push_back(&b);
        }

    // ── sidebar: our own grouping (spec §2), domains of this slice ──
    auto group = [this](const char* text) { sidebar_.addAndMakeVisible(label(text, kText2)); };
    auto entry = [this](D d) {
        auto& b = button(domainName(d), [this, d] { showDomain(d); });
        b.setRadioGroupId(1);
        b.setColour(juce::TextButton::buttonColourId, kSurface);
        b.setColour(juce::TextButton::buttonOnColourId, kSurface2);
        b.setColour(juce::TextButton::textColourOnId, kAccent);
        domainButtons_.push_back(&b);
        sidebar_.addAndMakeVisible(b);
    };
    group("LIBRARY");  entry(D::Library);
    group("CREATE");   entry(D::SampleLab); entry(D::StyleStudio);
    group("PERFORM");
    liveBtn_ = &button("Live Arranger", [this] { if (showLiveHost_) showLiveHost_(); });
    setUnavailable(*liveBtn_, showLiveHost_ ? "" : "Needs: the Live Arranger window");
    sidebar_.addAndMakeVisible(*liveBtn_);
    sidebar_.addAndMakeVisible(reasonFor(*liveBtn_));
    group("SHIP");     entry(D::ImportExport);
    group("VERIFY");   entry(D::Validation);
    addAndMakeVisible(sidebar_);

    title_.setFont(juce::FontOptions(22.0f, juce::Font::bold));
    title_.setColour(juce::Label::textColourId, juce::Colours::white);
    addAndMakeVisible(title_);
    addAndMakeVisible(segmentBar_);
    styleText(inspector_);
    inspector_.setColour(juce::TextEditor::backgroundColourId, kSurface);
    addAndMakeVisible(inspector_);

    // VoiceOver reads a pane or field by its title (UX a11y audit A1); report TextViews are titled at setup above,
    // and buttons already speak their text and reason.
    for (auto [c, t] : std::initializer_list<std::pair<juce::Component*, const char*>>{
             {&inspector_, "Inspector"}, {&labBars_, "Bars"}, {&labBeats_, "Beats"}, {&labStart_, "Loop start"},
             {&labEnd_, "Loop end"}, {&labSnap_, "Loop snap"}, {&labXfade_, "Loop crossfade"},
             {&styleElem_, "Style element"}, {&styleTrack_, "Style track"}, {&styleOp_, "Edit operation"},
             {&styleValue_, "Edit value"}, {&jobsLog_, "Validation results"},
             {&convTarget_, "Target platform"}, {&convOutputFormat_, "Output format"},
             {&convMode_, "Conversion mode"},
             {&convLockTracks_, "Locked tracks"}, {&convReportTab_, "Conversion report view"}})
        c->setTitle(t);
    setWantsKeyboardFocus(true);
    refreshAvailability();
    setSize(1440, 900);
    showDomain(D::Library, 0);
}

StudioComponent::~StudioComponent() {
    res_.tabs().getTabbedButtonBar().removeChangeListener(this);
    convDetectLatest_->store(std::numeric_limits<uint64_t>::max(), std::memory_order_release);
    converter_.cancel();
    *alive_ = false;
}

juce::StringArray StudioComponent::segmentNames(Domain d) const {
    juce::StringArray s;
    for (const auto& seg : segments_.at(d)) s.add(seg.name);
    return s;
}

juce::Component& StudioComponent::page(Domain d) {
    switch (d) {
        case Domain::Library: return sourcesPage_;
        case Domain::ImportExport: return ioPage_;
        case Domain::SampleLab: return qualityPage_;
        case Domain::StyleStudio: return stylePage_;
        case Domain::Validation: return validationPage_;
    }
    return sourcesPage_;
}

void StudioComponent::showDomain(Domain d, int segment) {
    checkLeftovers();   // a page opens: the banner reflects the folder as it is now
    const auto& segs = segments_.at(d);
    if (segment < 0 || segment >= int(segs.size()) || segs[size_t(segment)].unavailable.isNotEmpty()) segment = 0;
    domain_ = d;
    segment_ = segment;
    for (int i = 0; i < kDomains; ++i) domainButtons_[size_t(i)]->setToggleState(false, juce::dontSendNotification);
    for (auto* b : domainButtons_) if (b->getButtonText() == domainName(d)) b->setToggleState(true, juce::dontSendNotification);
    title_.setText(domainName(d), juce::dontSendNotification);

    // segmented control, same place on every screen (spec §2); built once per domain
    for (auto& [dd, bs] : segmentButtons_)
        for (size_t i = 0; i < bs.size(); ++i) {
            bs[i]->setVisible(dd == d);
            reasonFor(*bs[i]).setVisible(dd == d && !bs[i]->isEnabled());
            bs[i]->setToggleState(dd == d && int(i) == segment, juce::dontSendNotification);
        }

    const auto& seg = segs[size_t(segment)];
    for (auto* p : {(juce::Component*)&sourcesPage_, (juce::Component*)&ioPage_, (juce::Component*)&qualityPage_, (juce::Component*)&kmpPage_,
                    (juce::Component*)&labPage_, (juce::Component*)&stylePage_, (juce::Component*)&converterPage_, (juce::Component*)&validationPage_, (juce::Component*)&reportsPage_,
                    (juce::Component*)&manager_, (juce::Component*)&kitSheet_})
        p->setVisible(p == seg.page);
    res_.setVisible(seg.resTab >= 0);
    if (seg.resTab >= 0) {
        lastTab_ = seg.resTab;
        if (res_.tabs().getCurrentTabIndex() != seg.resTab) res_.tabs().setCurrentTabIndex(seg.resTab);
    }
    if (seg.page == &qualityPage_)
        quality_.setText(res_.converter().recipeText().isEmpty() ? "Nothing built yet. In Convert Sound, choose a KMP/KSF/WAV folder and "
                                                                    "press Preview: the measured quality checks appear here."
                                                                  : res_.converter().recipeText(), false);
    resized();
    refreshInspector();
    // BL-A3: JUCE's focus outline on every control that takes keyboard focus (LookAndFeel_V4 alone only shifts a focused
    // button's saturation, invisible on grey). Walked here because a TabbedComponent parents only its current page.
    std::function<void(juce::Component&)> outline = [&outline](juce::Component& c) {
        c.setHasFocusOutline(c.getWantsKeyboardFocus());
        for (auto* k : c.getChildren()) outline(*k);
        if (auto* t = dynamic_cast<juce::TabbedComponent*>(&c))
            for (int i = 0; i < t->getNumTabs(); ++i)
                if (auto* pg = t->getTabContentComponent(i); pg && pg->getParentComponent() != t) outline(*pg);
    };
    for (auto* k : getChildren()) outline(*k);   // not the Studio itself: no outline round the whole window
}

// A hand-off inside the shared ResourcesComponent (a finished package opens in Resource Graph) follows its tab.
void StudioComponent::changeListenerCallback(juce::ChangeBroadcaster*) {
    const int t = res_.tabs().getCurrentTabIndex();
    if (t == lastTab_) return;   // our own switch, announced asynchronously (the user may have moved on since)
    if (t <= 2) showDomain(Domain::Library, t + 1);
    else showDomain(Domain::SampleLab, t - 3);
}

bool StudioComponent::keyPressed(const juce::KeyPress& k) {
    if (auto* top = getTopLevelComponent(); top && top->isOnDesktop() && !isShowing()) return false;
    const int c = k.getKeyCode() - '1';
    if (k.getModifiers().isCommandDown() && c >= 0 && c < kDomains) {
        static const Domain order[] = {Domain::Library, Domain::SampleLab, Domain::StyleStudio, Domain::ImportExport, Domain::Validation};
        showDomain(order[c]);
        return true;
    }
    // BL-A7: Cmd-Z / Shift-Cmd-Z on the page on screen, as its Undo / Redo buttons (a focused text field takes them first)
    const bool redo = k == juce::KeyPress('z', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0);
    if (redo || k == juce::KeyPress('z', juce::ModifierKeys::commandModifier, 0)) {
        const auto* page = segments_.at(domain_)[size_t(segment_)].page;
        if (page == &stylePage_ || page == &manager_) return undoOnPage(redo);   // nothing to undo there: not taken
    }
    if (k == juce::KeyPress::escapeKey && k.getModifiers().getRawFlags() == 0) {   // BL-A9: Esc is an inline prompt's safe choice
        if (workPromptShown()) { resolveRunningWork(WorkChoice::KeepWorking); return true; }
        if (unsavedPromptShown()) { resolveUnsavedStyle(UnsavedChoice::Cancel); return true; }
    }
    return false;
}

bool StudioComponent::canUndoOnPage(bool redo) const {
    using A = LibraryManagerComponent::Action;
    const auto* page = segments_.at(domain_)[size_t(segment_)].page;
    if (page == &stylePage_) return (redo ? redoBtn_ : undoBtn_)->isEnabled();   // as its Undo / Redo button
    if (page == &manager_) return manager_.unavailable(redo ? A::Redo : A::Undo).isEmpty();
    return false;
}

bool StudioComponent::undoOnPage(bool redo) {
    if (!canUndoOnPage(redo)) return false;
    if (segments_.at(domain_)[size_t(segment_)].page == &stylePage_) return redo ? styleRedo() : styleUndo();
    redo ? manager_.redo() : manager_.undo();   // refuses while a job holds the plan; nothing on disk changes
    return true;
}

void StudioComponent::chooseFolder(const juce::String& title, std::function<void(juce::File)> then, bool files, const juce::String& pattern) {
    chooser_ = std::make_shared<juce::FileChooser>(title, juce::File(), pattern);
    auto c = chooser_;
    c->launchAsync(juce::FileBrowserComponent::openMode |
                       (files ? juce::FileBrowserComponent::canSelectFiles : juce::FileBrowserComponent::canSelectDirectories),
                   [c, then, alive = std::weak_ptr<bool>(alive_)](const juce::FileChooser& fc) {
                       if (!alive.expired() && fc.getResult() != juce::File()) then(fc.getResult());
                   });
}

void StudioComponent::openSource(const juce::File& dir) {
    ++jobs_;
    libraryView_.setText("Reading " + dir.getFullPathName() + " (read-only: names and sizes only)...", false);
    std::weak_ptr<bool> alive = alive_;
    std::thread([this, alive, d = dir.getFullPathName().toStdString()] {
        auto probe = std::make_shared<st::SourceProbe>(st::probeSource(d));
        juce::MessageManager::callAsync([this, alive, probe] {
            if (alive.expired()) return;
            --jobs_;
            libraryView_.setText(juce::String::fromUTF8(st::libraryView(*probe).c_str()), false);
            if (probe->layout) source_ = *probe;
            if (probe->kind == st::SourceProbe::Kind::AiaPackage) res_.openPackage(juce::File(probe->path));   // also in Resource Graph
            refreshAvailability();
            refreshInspector();
        });
    }).detach();
}

void StudioComponent::openStyle(const juce::File& sty) {
    if (style_.dirty()) {   // never drop unwritten edits silently: ask on the page
        pendingQuit_ = nullptr;
        pendingStyle_ = sty;
        askUnsaved("Open " + sty.getFileName(), "Open");
        return;
    }
    pendingStyle_ = juce::File();   // this open supersedes one still waiting for its Save job (Codex F2)
    loadStyle(sty, false);
}

bool StudioComponent::requestQuit(std::function<void()> quit) {
    if (pendingWorkQuit_) { pendingWorkQuit_ = std::move(quit); return false; }   // already asking (or waiting)
    if (!busy()) return quitIfStyleWritten(std::move(quit));
    askRunningWork(std::move(quit));
    return false;
}

// The work guard's prompt (Import / Export page): Wait, then Quit / Cancel Jobs and Quit / Keep Working.
void StudioComponent::askRunningWork(std::function<void()> quit) {
    int n = 0;
    for (const auto& j : queue_->snapshot()) n += !jobs::finished(j.phase);
    juce::StringArray what;
    if (n) what.add(juce::String(n) + " export job(s) running or queued");
    if (converter_.isRunning()) what.add("a Style Converter background conversion");
    if (manager_.busy() || manager_.computing()) what.add("a Library Manager scan, report or plan");
    if (kitSheet_.busy()) what.add("a Pa5X Import Kit review or check");
    if (res_.backingUp()) what.add("a KST backup or backup check");
    if (res_.loading()) what.add("a package or evidence load");
    if (res_.converter().busy()) what.add("Convert Sound work");
    if (res_.sampler().busy()) what.add("a Sample Plugin render or Generate");
    if (res_.kstScanning()) what.add("a KST Inventory, Compare Folders or Merge Plan scan (read-only; it cannot be stopped, quit waits for it)");
    if (otherBusy_ && otherBusy_()) what.add(otherWhat_);
    if (jobs_ > 0 || what.isEmpty()) what.add("a read or check in progress");
    pendingWorkQuit_ = std::move(quit);
    showDomain(Domain::ImportExport);
    workStatus_->setText("Still running: " + what.joinIntoString(", ") + ". Quit AI Arranger anyway? Wait for it, cancel the jobs, or keep working.",
                         juce::dontSendNotification);
    for (juce::Component* b : {(juce::Component*)workStatus_, (juce::Component*)waitQuitBtn_, (juce::Component*)cancelQuitBtn_, (juce::Component*)keepWorkingBtn_})
        b->setVisible(true);
    ioPage_.resized();
}

void StudioComponent::resolveRunningWork(WorkChoice c) {
    if (!pendingWorkQuit_) return;
    if (c == WorkChoice::KeepWorking) {
        pendingWorkQuit_ = nullptr;
        quitWhenIdle_ = false;
        styleDiscardedAt_.reset();   // a later quit asks about unwritten Style edits again
        for (auto* b : {waitQuitBtn_, cancelQuitBtn_, keepWorkingBtn_}) b->setVisible(false);
        workStatus_->setText("Quit cancelled: the work keeps running.", juce::dontSendNotification);
        ioPage_.resized();
        return;
    }
    if (c == WorkChoice::CancelJobsAndQuit) {
        const auto all = queue_->snapshot();   // newest first: a queued job is cancelled before the running one can end and free the worker
        for (auto j = all.rbegin(); j != all.rend(); ++j) if (!jobs::finished(j->phase)) queue_->cancel(j->id);
        converter_.cancel();
        manager_.stopWork();
        kitSheet_.stopWork();
        res_.cancelJobs();   // all Sounds & Resources work: a backup or check, a render, Convert Sound / Sample Plugin jobs (never published)
        if (otherCancel_) otherCancel_();
        workStatus_->setText("Cancelling: a cancelled job stops at its next check and leaves only NAME.INCOMPLETE (never deleted); nothing is "
                             "published half-way. The app quits once everything has stopped.", juce::dontSendNotification);
    } else {
        workStatus_->setText("Waiting for the running work to finish; the app quits then.", juce::dontSendNotification);
    }
    waitQuitBtn_->setVisible(false);
    ioPage_.resized();
    const bool polling = quitWhenIdle_;
    quitWhenIdle_ = true;
    if (!polling) quitWhenIdle();
}

void StudioComponent::quitWhenIdle() {
    if (!quitWhenIdle_ || !pendingWorkQuit_) return;
    if (busy()) {
        juce::Timer::callAfterDelay(50, [this, alive = std::weak_ptr<bool>(alive_)] { if (!alive.expired()) quitWhenIdle(); });
        return;
    }
    auto quit = std::move(pendingWorkQuit_);
    pendingWorkQuit_ = nullptr;
    quitWhenIdle_ = false;
    for (juce::Component* b : {(juce::Component*)workStatus_, (juce::Component*)waitQuitBtn_, (juce::Component*)cancelQuitBtn_, (juce::Component*)keepWorkingBtn_})
        b->setVisible(false);
    workStatus_->setText("", juce::dontSendNotification);
    ioPage_.resized();
    finishQuit(std::move(quit));
}

// Right before the app terminates: unwritten Style edits quit only when Discard was chosen for exactly this Style; an
// edit, undo or redo since then (or a Save that failed, was cancelled or was overtaken by an edit) asks again.
void StudioComponent::finishQuit(std::function<void()> quit) {
    const bool discarded = styleDiscardedAt_ && *styleDiscardedAt_ == style_.uasfBytes();
    styleDiscardedAt_.reset();
    if (discarded) { quit(); return; }
    quitIfStyleWritten(std::move(quit));
}

bool StudioComponent::quitIfStyleWritten(std::function<void()> quit) {
    if (!style_.dirty()) { quit(); return true; }
    pendingStyle_ = juce::File();
    pendingQuit_ = std::move(quit);
    showDomain(Domain::StyleStudio);
    askUnsaved("Quit AI Arranger", "Quit");
    return false;
}

void StudioComponent::askUnsaved(const juce::String& what, const juce::String& then) {
    styleStatus_.setText("The open Style has edits not written yet. " + what + " anyway? Save them, discard them, or cancel.", juce::dontSendNotification);
    pendSave_->setButtonText("Save UASF, then " + then + "...");
    pendDiscard_->setButtonText("Discard Edits and " + then);
    for (auto* b : {pendSave_, pendDiscard_, pendCancel_}) b->setVisible(true);
}

void StudioComponent::resolveUnsavedStyle(UnsavedChoice c, const juce::File& saveAs) {
    const auto next = pendingStyle_;
    auto quit = pendingQuit_;
    if (next == juce::File() && !quit) return;
    if (c == UnsavedChoice::Save) {   // an export job: the open waits for it; the quit goes through the work guard
        const bool otherWork = busy();
        auto landed = [this, next] {
            if (next == juce::File() || pendingStyle_ != next) return;   // asked about another Style meanwhile
            if (style_.dirty()) {   // failed, cancelled, or edited during the job: nothing opened, ask again
                const auto why = styleStatus_.getText();
                askUnsaved("Open " + next.getFileName(), "Open");
                styleStatus_.setText(why + ". " + styleStatus_.getText(), juce::dontSendNotification);
                return;
            }
            pendingStyle_ = juce::File();
            loadStyle(next, false);
        };
        if (!saveStyleUasf(saveAs, quit ? std::function<void()>{} : std::function<void()>(landed))) return;   // not started: keep asking
        for (auto* b : {pendSave_, pendDiscard_, pendCancel_}) b->setVisible(false);
        if (!quit) return;   // pendingStyle_ stays until the job lands
        pendingQuit_ = nullptr;
        styleDiscardedAt_.reset();   // Save holds only once nothing is unwritten (finishQuit checks)
        if (pendingWorkQuit_) pendingWorkQuit_ = std::move(quit);
        else askRunningWork(std::move(quit));
        if (!otherWork) resolveRunningWork(WorkChoice::Wait);   // only the save runs: quit once it has landed
        return;
    }
    pendingStyle_ = juce::File();
    pendingQuit_ = nullptr;
    for (auto* b : {pendSave_, pendDiscard_, pendCancel_}) b->setVisible(false);
    if (c == UnsavedChoice::Cancel) {
        styleStatus_.setText((quit ? "Quit cancelled: " : "Cancelled: ") + juce::String(style_.path().filename().string()) +
                                 " stays open with its edits.", juce::dontSendNotification);
        refreshStyle();
        return;
    }
    if (quit) {   // Discarded: quit, but only through the work guard (an export may have started meanwhile)
        styleDiscardedAt_ = style_.uasfBytes();   // for the Style exactly as it is now
        if (!busy()) { finishQuit(std::move(quit)); return; }
        if (pendingWorkQuit_) pendingWorkQuit_ = std::move(quit);
        else askRunningWork(std::move(quit));
        return;
    }
    loadStyle(next, c == UnsavedChoice::Discard);
}

void StudioComponent::loadStyle(const juce::File& sty, bool discard) {
    std::string report;
    if (!sty.hasFileExtension("uasf;mid")) {
        importers::sff1::Sff1Reader reader;
        const auto r = reader.parseFile(sty.getFullPathName().toStdString());
        report = "Style: " + sty.getFileName().toStdString() + "  (read-only; nothing is written to it)\n" + sty.getFullPathName().toStdString() +
                 "\n\n" + importers::sff1::Sff1ReportGenerator::generateReport(r);
    }
    std::string err;
    const bool ok = style_.load(sty.getFullPathName().toStdString(), &err, discard,
                                styleKeepFirst_.getToggleState() ? style_edit::SoundLoss::KeepFirst : style_edit::SoundLoss::Refuse);
    styleStatus_.setText(ok ? "Opened for editing: " + sty.getFileName() : "Not editable: " + juce::String(err), juce::dontSendNotification);
    if (!ok) {   // the read-only report may still be shown, but only when no other Style is open for editing
        if (!style_.loaded()) sff1Report_ = report;
        refreshStyle();
        return;
    }
    sff1Report_ = report;
    styleElem_.clear(juce::dontSendNotification);   // refreshStyle() fills the element choices of the new Style
    refreshStyle();
    styleElem_.setSelectedId(1, juce::dontSendNotification);
}

void StudioComponent::setValidationTarget(const juce::File& f) {
    validationTarget_ = f;
    verification_ = {};
    verificationIsPackage_ = false;
    verificationDomain_ = Domain::Validation;
    refreshAvailability();
    refreshInspector();
}

juce::String StudioComponent::validatorUnavailable(Validator v) const {
    if (jobs_ > 0) return "Needs: the running job to finish";
    if (validationTarget_ == juce::File()) return "Needs: a folder or file to check (Choose Folder... or Choose SF2...)";
    const bool isDir = validationTarget_.isDirectory();
    switch (v) {
        case Validator::VerifyPackage:
        case Validator::KstInventory:
        case Validator::LibraryStructure: return isDir ? "" : "Needs: a folder (the target is a file)";
        case Validator::Sf2Check: return !isDir && validationTarget_.hasFileExtension("sf2") ? "" : "Needs: an .sf2 file (Choose SF2...)";
        case Validator::StyleSmf: return !isDir && validationTarget_.hasFileExtension("mid") ? "" : "Needs: a Style .mid file (Choose MIDI...)";
        case Validator::SoundPy:
        case Validator::DrumKitPy: {
            if (!isDir) return "Needs: a package folder";
            const char* script = v == Validator::SoundPy ? "validate_sound_package.py" : "validate_drumkit_package.py";
            if (!toolScript(script).existsAsFile()) return juce::String("Needs: tools/") + script + " from the AIArranger repo (set AIARR_TOOLS_DIR)";
            if (onPath("python3") == juce::File()) return "Needs: python3 on PATH";
            if (v == Validator::SoundPy && onPath("fluidsynth") == juce::File()) return "Needs: fluidsynth on PATH (this validator renders the SF2)";
            return "";
        }
    }
    return "";
}

void StudioComponent::runValidator(Validator v) {
    if (validatorUnavailable(v).isNotEmpty()) return;
    const auto target = validationTarget_.getFullPathName().toStdString();
    std::weak_ptr<bool> alive = alive_;
    using Out = std::pair<juce::String, std::optional<st::Verification>>;
    switch (v) {
        case Validator::VerifyPackage:
            runJob("Verify Package", [target, alive]() -> Out {   // the real level of any output folder (package, KMP/KSF, Sample Lab)
                const auto r = st::verifyOutput(target, [alive] { return !alive.expired(); });
                return {r.text, r.level};
            });
            break;
        case Validator::KstInventory:
            runJob("KST Inventory", [target]() -> Out {
                return {juce::String(ui::ResourceBrowserModel::kst(ui::ResourceBrowserModel::KstAction::Inventory, target)) +
                            "\nFile level only: an inventory sets no badge (the structural check is Library Structure (KST/SET)).", std::nullopt};
            });
            break;
        case Validator::LibraryStructure:
            runJob("Library Structure", [target, alive]() -> Out {   // E8 validator: the rule table of the detected layout
                const auto r = library::validate(target, [alive] { return !alive.expired(); });
                st::Verification ver;
                ver.l1 = {!r.ok ? st::Check::NotRun : r.count(library::Severity::Error) ? st::Check::Failed : st::Check::Passed,
                          "library structure (file level): " + std::to_string(r.count(library::Severity::Error)) + " error(s)"};
                ver.l2 = {st::Check::NotRun, "not applicable: file content is not decoded"};
                return {juce::String(library::validationText(r)), r.ok ? std::optional<st::Verification>(ver) : std::nullopt};
            });
            break;
        case Validator::Sf2Check:
            runJob("SF2 Check", [target]() -> Out {
                const auto r = media::sf2::checkFile(target);
                st::Verification ver;
                ver.l1 = {r.ok && r.overlapping() == 0 ? st::Check::Passed : st::Check::Failed, "sf2-check"};
                return {juce::String(media::sf2::format(r)), ver};
            });
            break;
        case Validator::StyleSmf:
            runJob("Style SMF Check", [target]() -> Out {
                const auto v = st::StyleStudioModel::checkStyleSmf(target);
                return {"Style SMF: " + juce::String(v.l1.detail) + " (EXPERIMENTAL; structurally valid, not verified on a Pa5X)", v};
            });
            break;
        case Validator::SoundPy:
        case Validator::DrumKitPy: {
            const auto script = toolScript(v == Validator::SoundPy ? "validate_sound_package.py" : "validate_drumkit_package.py");
            const auto py = onPath("python3");
            runJob(script.getFileName(), [script, py, target]() -> Out {
                juce::ChildProcess p;
                if (!p.start(juce::StringArray{py.getFullPathName(), "-I", script.getFullPathName(), juce::String(target)}))
                    return {"could not start " + py.getFullPathName(), std::nullopt};
                const auto out = p.readAllProcessOutput();
                return {out + "\nexit code " + juce::String(int(p.getExitCode())) +
                            " (independent tool evidence; it does not change the badges)", std::nullopt};
            });
            break;
        }
    }
}

void StudioComponent::runJob(const juce::String& name, std::function<std::pair<juce::String, std::optional<st::Verification>>()> work) {
    ++jobs_;
    const auto target = validationTarget_;
    addJob(juce::Time::getCurrentTime().formatted("%H:%M:%S") + "  " + name + "  " + target.getFullPathName() + "  running...");
    refreshAvailability();
    std::weak_ptr<bool> alive = alive_;
    std::thread([this, alive, name, target, work = std::move(work)] {
        auto result = std::make_shared<std::pair<juce::String, std::optional<st::Verification>>>(work());
        juce::MessageManager::callAsync([this, alive, name, target, result] {
            if (alive.expired()) return;
            --jobs_;
            if (target == validationTarget_ && result->second) {
                verification_ = *result->second;
                verificationIsPackage_ = name == "Verify Package" || name == "L3 record";
                verificationDomain_ = Domain::Validation;
            }
            addJob(juce::Time::getCurrentTime().formatted("%H:%M:%S") + "  " + name + "  done" +
                   (result->second ? "  " + juce::String::fromUTF8(st::badgeLine(*result->second).c_str()) : juce::String()) + "\n" +
                   result->first + "\n");
            refreshAvailability();
            refreshInspector();
        });
    }).detach();
}

void StudioComponent::openReport(ReportSource s, const juce::File& f) {
    namespace rp = jobs::report;
    ++jobs_;
    const auto gen = ++reportGen_;
    reportLatest_->store(gen);   // a read still running for an older request stops at its next check
    reportStatus_.setText("Reading " + f.getFullPathName() + " (read-only, on a worker thread)...", juce::dontSendNotification);
    refreshAvailability();
    std::weak_ptr<bool> alive = alive_;
    std::thread([this, alive, s, gen, latest = reportLatest_, path = f.getFullPathName().toStdString()] {
        auto r = std::make_shared<rp::Report>();
        std::string err;
        auto text = std::make_shared<std::string>();
        const auto going = [alive, latest, gen] { return !alive.expired() && latest->load() == gen; };
        try {   // a detached thread: an allocation failure (or anything else) is reported, never terminates the app (Codex r2 #1)
            if (s == ReportSource::JsonFile) err = rp::loadJsonReport(path, r.get(), going);
            else if (s == ReportSource::Inventory) {
                const auto L = library::load(path, going);
                *r = rp::fromInventory(L);
                if (!L.ok) err = "library not read: " + L.error;
            } else {
                const auto v = library::validate(path, going);
                *r = rp::fromValidation(v);
                if (!v.ok) err = "NOT validated: " + v.error;
            }
            if (err.empty()) *text = rp::text(*r);
        } catch (const std::bad_alloc&) {
            err = "not enough memory to read this report";
        } catch (const std::exception& e) {
            err = std::string("cannot read this report: ") + e.what();
        }
        if (!err.empty()) { r = std::make_shared<rp::Report>(); text->clear(); }   // free a partial result before landing
        juce::MessageManager::callAsync([this, alive, gen, r, err, text] {
            if (alive.expired()) return;
            --jobs_;
            if (gen == reportGen_) {   // a newer open wins
                if (err.empty()) report_ = r;
                else report_.reset();
                reportView_.setText(juce::String::fromUTF8(text->c_str()), false);
                reportStatus_.setText(err.empty() ? "Showing (read-only): " + juce::String::fromUTF8(r->title.c_str())
                                                  : "Not shown: " + juce::String::fromUTF8(err.c_str()), juce::dontSendNotification);
            }
            refreshAvailability();
        });
    }).detach();
}

juce::String StudioComponent::reportUnavailable() const {
    if (jobs_ > 0) return "Needs: the running read to finish";
    return report_ ? "" : "Needs: a report open (Open Report File..., Library Inventory... or Library Validation...)";
}

uint64_t StudioComponent::exportReport(const juce::File& dest) {
    if (reportUnavailable().isNotEmpty()) return 0;
    reportStatus_.setText("Exporting " + juce::String::fromUTF8(report_->title.c_str()) + " as an export job...", juce::dontSendNotification);
    return enqueue(jobs::reportExport(report_, dest.getFullPathName().toStdString()), nullptr, [this](const jobs::JobState& j) {
        reportStatus_.setText(j.phase == jobs::Phase::Done ? "Exported: " + juce::String::fromUTF8(j.dest.c_str()) + "  " +
                                                                 juce::String::fromUTF8(st::badgeLine(j.level).c_str())
                                                           : "Report NOT written: " + juce::String::fromUTF8(j.reason.c_str()),
                              juce::dontSendNotification);
    });
}

// The record is applied against a FRESH L1/L2 check: files changed since the last Verify Package never get L3.
void StudioComponent::attachL3Record(const juce::File& record) {
    if (!verificationIsPackage_ || jobs_ > 0) return;
    const auto out = validationTarget_.getFullPathName().toStdString(), rec = record.getFullPathName().toStdString();
    std::weak_ptr<bool> alive = alive_;
    runJob("L3 record", [out, rec, alive]() -> std::pair<juce::String, std::optional<st::Verification>> {
        const auto c = st::verifyOutput(out, [alive] { return !alive.expired(); });
        auto v = *c.level;
        v.l3 = st::checkL3Record(rec, out, v.l1);
        return {"L3 record " + juce::String(rec) + ": " + juce::String(v.l3.detail) + "\nL1/L2 re-checked first: " + juce::String(c.text), v};
    });
}

void StudioComponent::runOutputJob(const juce::String& name, TextView& out, std::function<st::JobResult()> work) {
    ++jobs_;
    out.setText(name + ": working...", false);
    addJob(juce::Time::getCurrentTime().formatted("%H:%M:%S") + "  " + name + "  running...");
    refreshAvailability();
    std::weak_ptr<bool> alive = alive_;
    std::thread([this, alive, name, &out, from = domain_, work = std::move(work)] {
        auto r = std::make_shared<st::JobResult>(work());
        juce::MessageManager::callAsync([this, alive, name, &out, from, r] {
            if (alive.expired()) return;
            --jobs_;
            out.setText(juce::String::fromUTF8(r->text.c_str()), false);
            if (r->level && !r->output.empty()) {   // a new output: it becomes the verification target, at its real level
                validationTarget_ = juce::File(juce::String::fromUTF8(r->output.c_str()));
                verification_ = *r->level;
                verificationIsPackage_ = true;   // it has a PACKAGE.sha256, so an owner L3 record can name it
                verificationDomain_ = from;
            }
            addJob(juce::Time::getCurrentTime().formatted("%H:%M:%S") + "  " + name + "  done" +
                   (r->level ? "  " + juce::String::fromUTF8(st::badgeLine(*r->level).c_str()) + "  " + juce::String(r->output) : juce::String()) +
                   "\n" + juce::String::fromUTF8(r->text.substr(0, r->text.find('\n')).c_str()) + "\n");
            refreshInspector();
        });
    }).detach();
}

void StudioComponent::chooseSave(const juce::String& title, const juce::String& pattern, std::function<void(juce::File)> then) {
    chooser_ = std::make_shared<juce::FileChooser>(title, juce::File(), pattern);
    auto c = chooser_;
    c->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                   [c, then, alive = std::weak_ptr<bool>(alive_)](const juce::FileChooser& fc) {
                       if (!alive.expired() && fc.getResult() != juce::File()) then(fc.getResult());
                   });
}

// ── Library › Sources: Pa-native SET inspect (E5) ──
juce::String StudioComponent::paNativeUnavailable() const {
    using K = st::SourceProbe::Kind;
    if (jobs_ > 0) return "Needs: the running job to finish";
    if (source_ && (source_->kind == K::Pa5xUserData || source_->kind == K::KstBackupCopy))
        return "Not available for a Pa5X KST: its file container is UNKNOWN (no Pa5X-made file has been studied yet)";
    return source_ && st::canInspectPaNative(*source_) ? "" : "Needs: a SET folder as the open source";
}

void StudioComponent::inspectPaNative() {
    if (paNativeUnavailable().isNotEmpty()) return;
    const auto probe = *source_;
    runOutputJob("Pa-native inspect", libraryView_, [probe] {
        auto r = st::paNativeInspect(probe.path);
        r.text = st::libraryView(probe) + "\n" + r.text;
        return r;
    });
}

// ── Sample Lab › KMP / KSF Writer (E1) ──
juce::String StudioComponent::kmpUnavailable() {
    if (jobs_ > 0 || res_.converter().busy()) return "Needs: the running job to finish";
    return res_.converter().model().built() ? "" : "Needs: a previewed Sound (Sample Lab > Convert Sound: choose a folder, Preview)";
}

void StudioComponent::writeKmp(const juce::File& dest) {
    if (kmpUnavailable().isNotEmpty()) return;
    const auto in = res_.converter().model().snapshot();   // immutable; shared with the worker without copying audio
    enqueue(jobs::kmpFolder(in, dest.getFullPathName().toStdString()), &kmpReport_);
}

// ── Sample Lab › Tools (E4) ──
void StudioComponent::setLabInput(const juce::File& f) {
    labIn_ = f;
    labInput_.setText((f.isDirectory() ? "Folder: " : "File: ") + f.getFullPathName() + "  (only read)", juce::dontSendNotification);
    refreshAvailability();
}

juce::String StudioComponent::labUnavailable(LabTool t) const {
    if (jobs_ > 0) return "Needs: the running job to finish";
    const bool folder = t == LabTool::BatchPreview || t == LabTool::Batch || t == LabTool::DrumMap || t == LabTool::DrumKitTx || t == LabTool::DrumKitKmp;
    if (folder && !labIn_.isDirectory()) return "Needs: a folder of WAVs (Choose WAV Folder...)";
    if ((t == LabTool::DrumKitTx || t == LabTool::DrumKitKmp) && labDrumMap_.isEmpty()) return "Needs: a drum map (Propose Drum Map, then edit)";
    if (folder) return "";
    return labIn_.existsAsFile() && labIn_.hasFileExtension("wav") ? "" : "Needs: a WAV file (Choose WAV...)";
}

void StudioComponent::runLabTool(LabTool t, const juce::File& dest) {
    if (labUnavailable(t).isNotEmpty()) return;
    const auto in = labIn_.getFullPathName().toStdString(), out = dest.getFullPathName().toStdString();
    const auto n = [](juce::TextEditor& e) { return e.getText().getDoubleValue(); };
    switch (t) {
        case LabTool::Analyze: {
            runOutputJob("Sample Lab analyze", labReport_, [in] { return st::labAnalyze(in); });
            ++jobs_;   // the waveform is read on a worker too
            std::thread([this, alive = std::weak_ptr<bool>(alive_), in] {
                std::string err;
                auto d = WaveView::load(in, &err);
                juce::MessageManager::callAsync([this, alive, d] {
                    if (alive.expired()) return;
                    --jobs_;
                    labWave_.setData(d);
                    refreshAvailability();
                });
            }).detach();
            break;
        }
        case LabTool::DrumMap: {   // the folder listing is file work: a worker, then the text lands in the map editor
            ++jobs_;
            refreshAvailability();
            std::thread([this, alive = std::weak_ptr<bool>(alive_), in] {
                std::string text;
                const auto err = media::samplelab::proposeDrumMap(in, &text);
                juce::MessageManager::callAsync([this, alive, err, text] {
                    if (alive.expired()) return;
                    --jobs_;
                    if (err.empty()) labDrumMap_.setText(juce::String::fromUTF8(text.c_str()), false);
                    labReport_.setText(err.empty() ? juce::String("Drum map proposed (one key per WAV from C2). Edit groups, choke, level, pan, family; then build.")
                                                   : "Drum map not proposed: " + juce::String::fromUTF8(err.c_str()), false);
                    refreshAvailability();
                });
            }).detach();
            break;
        }
        case LabTool::DrumKitTx:
        case LabTool::DrumKitKmp: {
            const auto name = labIn_.getFileName().substring(0, 20).trim().toStdString();
            enqueue(jobs::drumKitFromFolder(in, name.empty() ? "Drum Kit" : name, labDrumMap_.getText().toStdString(), t == LabTool::DrumKitKmp, out), &labReport_);
            break;
        }
        case LabTool::Slice: enqueue(jobs::labSlice(in, n(labBars_), n(labBeats_), out), &labReport_); break;
        case LabTool::Loop:
            enqueue(jobs::labLoop(in, uint32_t(n(labStart_)), uint32_t(n(labEnd_)), uint32_t(n(labSnap_)), uint32_t(n(labXfade_)), out), &labReport_);
            break;
        case LabTool::BatchPreview:   // read-only: nothing is written, so no export job
            runOutputJob("Sample Lab batch preview", labReport_, [in, tr = labTrim_.getToggleState(), no = labNorm_.getToggleState(), cv = labConvert_.getToggleState()] {
                return st::labBatch(in, tr, no, {}, cv);
            });
            break;
        case LabTool::Batch:
            enqueue(jobs::labBatch(in, labTrim_.getToggleState(), labNorm_.getToggleState(), out, labConvert_.getToggleState()), &labReport_);
            break;
    }
}

// ── Style Studio editing (E3) ──
void StudioComponent::refreshStyle() {
    if (style_.loaded()) {
        // Element choices follow the Style after every edit, undo and redo (copy adds one, rename relabels it); the chosen
        // one stays chosen while it exists, else All elements.
        const int keepElem = styleElem_.getSelectedId();
        styleElem_.clear(juce::dontSendNotification);
        styleElem_.addItem("All elements", 1);
        for (size_t i = 0; i < style_.style().sections.size(); ++i)
            styleElem_.addItem("[" + juce::String(int(i)) + "] " + juce::String(style_.style().sections[i].name), int(i) + 2);
        styleElem_.setSelectedId(styleElem_.indexOfItemId(keepElem) >= 0 ? keepElem : 1, juce::dontSendNotification);
        const int keep = styleTrack_.getSelectedId(), sec = styleElem_.getSelectedId() - 2;
        styleTrack_.clear(juce::dontSendNotification);
        styleTrack_.addItem("All tracks", 1);
        if (sec >= 0 && size_t(sec) < style_.style().sections.size())
            for (size_t t = 0; t < style_.style().sections[size_t(sec)].tracks.size(); ++t)
                styleTrack_.addItem("[" + juce::String(int(t)) + "] " + juce::String(style_.style().sections[size_t(sec)].tracks[t].name), int(t) + 2);
        styleTrack_.setSelectedId(styleTrack_.indexOfItemId(keep) >= 0 ? keep : 1, juce::dontSendNotification);
        styleReport_.setText(juce::String::fromUTF8((style_.browser() + (sff1Report_.empty() ? "" : "\n" + sff1Report_)).c_str()), false);
    } else {
        styleTrack_.clear(juce::dontSendNotification);
        styleElem_.clear(juce::dontSendNotification);
        if (!sff1Report_.empty()) styleReport_.setText(juce::String::fromUTF8(sff1Report_.c_str()), false);
    }
    undoBtn_->setButtonText(style_.undoLabel().empty() ? juce::String("Undo") : "Undo " + juce::String(style_.undoLabel()));
    redoBtn_->setButtonText(style_.redoLabel().empty() ? juce::String("Redo") : "Redo " + juce::String(style_.redoLabel()));
    refreshInspector();
}

void StudioComponent::applyStyleOp() {
    if (!style_.loaded()) return;
    const int e = styleElem_.getSelectedId() - 2, t = styleTrack_.getSelectedId() - 2;
    const auto op = st::StyleStudioModel::Op(styleOp_.getSelectedId() - 1);
    const auto why = style_.apply(op, e >= 0 ? std::optional<size_t>(size_t(e)) : std::nullopt, t >= 0 ? std::optional<size_t>(size_t(t)) : std::nullopt,
                                  styleValue_.getText().trim().toStdString());
    styleStatus_.setText(why.empty() ? juce::String("Done: ") + st::StyleStudioModel::opName(op) + " (Undo to take it back; nothing written yet)"
                                     : "Refused, nothing changed: " + juce::String(why),
                         juce::dontSendNotification);
    refreshStyle();
}

bool StudioComponent::styleUndo() { const bool ok = style_.undo(); refreshStyle(); return ok; }
bool StudioComponent::styleRedo() { const bool ok = style_.redo(); refreshStyle(); return ok; }

void StudioComponent::importSmfTrack(const juce::File& mid) {
    const int e = styleElem_.getSelectedId() - 2, t = styleTrack_.getSelectedId() - 2;
    if (!style_.loaded() || e < 0 || t < 0) return;
    size_t dropped = 0;
    const auto why = style_.importSmfTrack(mid.getFullPathName().toStdString(), size_t(e), size_t(t), &dropped);
    styleStatus_.setText(why.empty() ? "Imported " + mid.getFileName() + " into the track" + (dropped ? " (" + juce::String(int(dropped)) + " events past the element end dropped)" : juce::String())
                                     : "Refused, nothing changed: " + juce::String(why),
                         juce::dontSendNotification);
    refreshStyle();
}

void StudioComponent::exportStyleSmf(const juce::File& mid) {
    // An export job like the Import / Export Center's (staged, read back, L1 check, then published); lands in styleStatus_
    styleStatus_.setText("Exporting " + mid.getFullPathName() + " (export job; Import / Export Center lists every job)...", juce::dontSendNotification);
    if (exportJob(ExportJob::StyleSmf, mid) == 0)
        styleStatus_.setText("Not written: " + exportUnavailable(ExportJob::StyleSmf), juce::dontSendNotification);
}

bool StudioComponent::saveStyleUasf(const juce::File& f, std::function<void()> landed) {
    styleStatus_.setText("Saving " + f.getFullPathName() + " (export job; Import / Export Center lists every job)...", juce::dontSendNotification);
    if (exportJob(ExportJob::StyleUasf, f, std::move(landed)) != 0) return true;
    styleStatus_.setText("Not written: " + exportUnavailable(ExportJob::StyleUasf), juce::dontSendNotification);
    return false;
}

// ── Export jobs (E6): one serial queue; each finished job lands on the page that started it and becomes the
// verification target at the level its verifier gave (L3 never: only an owner record, Validation & Reports) ──
juce::String StudioComponent::exportUnavailable(ExportJob j) {
    using K = st::SourceProbe::Kind;
    switch (j) {
        case ExportJob::SoundPackage:
        case ExportJob::KmpFolder:
            if (res_.converter().busy()) return "Needs: the Convert Sound work to finish";
            return res_.converter().model().built() ? "" : "Needs: a previewed Sound (Sample Lab > Convert Sound: choose a folder, Preview)";
        case ExportJob::KstBackup:
            return source_ && (source_->kind == K::Pa5xUserData || source_->kind == K::KstBackupCopy) ? ""
                                                                                                     : "Needs: a Pa5X KST folder opened in Library Workspace > Sources";
        case ExportJob::StyleSmf:
        case ExportJob::StyleUasf: return style_.loaded() ? "" : "Needs: a Style opened for editing in Style Studio";
    }
    return "";
}

uint64_t StudioComponent::exportJob(ExportJob j, const juce::File& dest, std::function<void()> landed) {
    if (exportUnavailable(j).isNotEmpty()) return 0;
    const std::string d = dest.getFullPathName().toStdString();
    auto& cv = res_.converter();
    switch (j) {
        case ExportJob::SoundPackage: return enqueue(jobs::soundPackage(cv.model().snapshot(), cv.model().folder(), cv.ksfNotes(), d), nullptr);
        case ExportJob::KmpFolder: return enqueue(jobs::kmpFolder(cv.model().snapshot(), d), &kmpReport_);
        case ExportJob::KstBackup: return enqueue(jobs::kstBackup(source_->path, d), nullptr);
        case ExportJob::StyleSmf:
        case ExportJob::StyleUasf: {
            // The Style as it is now (the editor keeps working); once a UASF is written, these bytes count as written (staged -> 0).
            // A Pa5X SMF does not keep element names or track roles, so after it the edits stay staged.
            // GAP-P6-02: StyleSmf runs exportPa5xSmf strictly off the message thread via jobs::styleSmfAsync!
            const auto uasf = style_.uasfBytes();
            const auto path = style_.path();
            auto spec = j == ExportJob::StyleSmf
                            ? jobs::styleSmfAsync(path.filename().string(), style_.style(), style_.notes(), d, path)
                            : jobs::styleUasf(path.filename().string(), uasf, d, path);
            const bool smf = j == ExportJob::StyleSmf;
            return enqueue(std::move(spec), nullptr, [this, uasf, path, smf, landed = std::move(landed)](const jobs::JobState& s) {
                const bool ok = s.phase == jobs::Phase::Done;
                styleStatus_.setText(ok ? "Wrote " + juce::String(s.dest) + "  " + juce::String::fromUTF8(st::badgeLine(s.level).c_str()) + (smf ? " (EXPERIMENTAL)" : "")
                                        : "Not written: " + juce::String(s.reason),
                                     juce::dontSendNotification);
                if (ok && !smf && style_.path() == path) style_.markWritten(uasf);
                refreshStyle();
                if (landed) landed();
            });
        }
    }
    return 0;
}

// E9: every visible entry of `outputs` (packages, KMP folders, Style .mid files) into the new kit `dest`, as a job. The
// folder is listed by the job on its worker thread, never here on the message thread.
uint64_t StudioComponent::importKitJob(const juce::File& outputs, const juce::File& dest) {
    return enqueue(jobs::kit::importKit({}, dest.getFullPathName().toStdString(), outputs.getFullPathName().toStdString()), nullptr);
}

// shortcut: lists the recorded output folders (at most jobs::kRecordedFolders) on the message thread (fast on a local
// disk); move it to a worker if an output folder can be a slow network volume.
void StudioComponent::checkLeftovers() {   // the record and folder listings are file reads: a worker does them (Codex r2 #2)
    const auto gen = ++leftoverGen_;
    std::weak_ptr<bool> alive = alive_;
    std::thread([this, alive, gen] {
        auto report = std::make_shared<const std::vector<std::pair<std::string, std::vector<std::string>>>>(jobs::leftoverReport());
        juce::MessageManager::callAsync([this, alive, gen, report] {
            if (alive.expired() || gen != leftoverGen_) return;   // a newer listing lands instead
            leftoverShown_ = gen;
            showLeftovers(*report);
        });
    }).detach();
}

void StudioComponent::showLeftovers(const std::vector<std::pair<std::string, std::vector<std::string>>>& report) {
    juce::StringArray parts;
    for (const auto& [dir, names] : report) {
        juce::StringArray shown;
        for (size_t i = 0; i < names.size() && i < 4; ++i) shown.add(juce::String::fromUTF8(names[i].c_str()));
        if (names.size() > 4) shown.add("and " + juce::String(int(names.size() - 4)) + " more");
        parts.add("in " + juce::String::fromUTF8(dir.c_str()) + ": " + shown.joinIntoString(", "));
    }
    const bool show = !parts.isEmpty();
    leftovers_.setText(show ? "Unfinished writes " + parts.joinIntoString("; ") +
                                  ". Nothing is deleted by the app: check them, then move them aside or delete them in Finder."
                            : juce::String(),
                       juce::dontSendNotification);
    leftovers_.setTooltip(leftovers_.getText());   // the whole list when the banner line is cut
    if (show != leftovers_.isVisible()) { leftovers_.setVisible(show); resized(); }
}

uint64_t StudioComponent::enqueue(jobs::ExportSpec spec, TextView* out, std::function<void(const jobs::JobState&)> done) {
    const juce::String type(spec.type);
    JobHome home{spec, out, domain_, std::move(done)};
    const auto id = queue_->enqueue(std::move(spec));
    jobHomes_[id] = std::move(home);
    if (out) out->setText(type + ": queued as export job #" + juce::String(id) + " (Import / Export Center lists every job)...", false);
    addJob(juce::Time::getCurrentTime().formatted("%H:%M:%S") + "  " + type + "  queued as job #" + juce::String(id));
    jobPick_.addItem("#" + juce::String(id), int(id));
    jobPick_.setSelectedId(int(id), juce::dontSendNotification);
    refreshJobs(false);   // never lands here: a job's `done` always runs later, never inside the caller's enqueue
    return id;
}

void StudioComponent::refreshJobs(bool land) {
    using P = jobs::Phase;
    const auto all = queue_->snapshot();
    const auto badge = [](const jobs::JobState& j) { return juce::String::fromUTF8(st::badgeLine(j.level).c_str()); };
    const auto state = [&](const jobs::JobState& j) -> juce::String {
        switch (j.phase) {
            case P::Queued: return "queued";
            case P::Done: return "done  " + badge(j);
            case P::Failed: return "FAILED at " + juce::String(jobs::phaseName(j.stoppedAt)) + ": " + juce::String(j.reason);
            case P::Cancelled: return "cancelled: " + juce::String(j.reason);
            default: return "running " + juce::String(int(j.progress * 100)) + "%  (" + jobs::phaseName(j.phase) + ")";
        }
    };
    // Land each finished job once: its page shows the result, a checked output becomes the verification target.
    for (const auto& j : all) {
        auto h = jobHomes_.find(j.id);
        if (!land || !jobs::finished(j.phase) || h == jobHomes_.end() || h->second.landed) continue;
        h->second.landed = true;
        const bool ok = j.phase == P::Done;
        juce::String warn;
        for (const auto& w : j.warnings) warn << "\nWarning: " << juce::String::fromUTF8(w.c_str());
        if (h->second.out)
            h->second.out->setText(ok ? "Job #" + juce::String(j.id) + " done. Written: " + juce::String(j.dest) + "\n" + juce::String::fromUTF8(j.verifyText.c_str()) +
                                            "\n" + badge(j) + "\nReport: " + juce::String(j.reportPath) + warn + "\n\n" + juce::String::fromUTF8(j.writerText.c_str())
                                      : juce::String::fromUTF8(j.reason.c_str()) + "\n(job #" + juce::String(j.id) + " " + jobs::phaseName(j.phase) + " at " +
                                            jobs::phaseName(j.stoppedAt) + ")",
                                   false);
        if (ok && j.level.l1.state != st::Check::NotRun) {
            validationTarget_ = juce::File(juce::String::fromUTF8(j.dest.c_str()));
            verification_ = j.level;
            verificationIsPackage_ = j.packageManifest;   // checked by the job's worker: no file I/O here
            verificationDomain_ = h->second.from;
        }
        addJob(juce::Time::getCurrentTime().formatted("%H:%M:%S") + "  " + juce::String(j.type) + "  " +
               (ok ? "done  " + badge(j) + "  " + juce::String(j.dest) : state(j)));
        if (h->second.done) h->second.done(j);
    }
    const int picked = jobPick_.getSelectedId();
    jobPick_.clear(juce::dontSendNotification);
    juce::String t;
    const jobs::JobState* sel = nullptr;
    for (auto it = all.rbegin(); it != all.rend(); ++it) {   // newest first
        jobPick_.addItem("#" + juce::String(it->id) + "  " + juce::String(it->type) + "  " + jobs::phaseName(it->phase), int(it->id));
        t << "#" << int(it->id) << "  " << juce::String(it->type) << "  " << state(*it) << "\n     -> " << juce::String(it->dest)
          << (it->reportPath.empty() ? juce::String() : "\n     report: " + juce::String(it->reportPath)) << "\n";
        if (int(it->id) == picked) sel = &*it;
    }
    jobPick_.setSelectedId(picked, juce::dontSendNotification);
    if (all.empty()) t = "No export jobs yet. Each export button queues a job; it runs here while you keep working.";
    jobView_.setList(t);
    // The opened report is rebuilt only when what it shows changes (another job, or its report written), not per tick.
    const jobs::JobState* rj = nullptr;
    for (const auto& j : all) if (j.id == reportJob_) rj = &j;
    const juce::String key = rj ? juce::String(int(rj->id)) + "|" + juce::String(rj->reportPath) + "|" + juce::String(int64_t(rj->reportMd.size())) : juce::String();
    if (key != shownReportKey_) {
        shownReportKey_ = key;
        jobView_.setReport(rj ? "\n──── REPORT, job #" + juce::String(int(rj->id)) + "  (" +
                                    juce::String(rj->reportPath.empty() ? "in memory only: nothing was published" : rj->reportPath) + ") ────\n" +
                                    juce::String::fromUTF8(rj->reportMd.c_str())
                              : juce::String());
    }
    // Actions show only when they apply to the chosen job (no disabled button without a reason).
    cancelJobBtn_->setVisible(sel && !jobs::finished(sel->phase));
    reportBtn_->setVisible(sel && jobs::finished(sel->phase) && !sel->reportMd.empty());
    rerunBtn_->setVisible(sel && sel->phase == P::Failed && sel->reason.find("Re-run with consent") != std::string::npos);
    refreshInspector();
}

void StudioComponent::selectJob(uint64_t id) { jobPick_.setSelectedId(int(id), juce::dontSendNotification); refreshJobs(); }
void StudioComponent::cancelJob() { if (jobPick_.getSelectedId() > 0) queue_->cancel(uint64_t(jobPick_.getSelectedId())); }
void StudioComponent::openJobReport() { reportJob_ = uint64_t(std::max(0, jobPick_.getSelectedId())); refreshJobs(); }

uint64_t StudioComponent::rerunJobCleaning() {
    const auto h = jobHomes_.find(uint64_t(std::max(0, jobPick_.getSelectedId())));
    if (h == jobHomes_.end() || !rerunBtn_->isVisible()) return 0;
    auto spec = h->second.spec;
    spec.moveLeftoverAside = true;   // the user's explicit consent, for this one job (renamed aside, never deleted: D17)
    return enqueue(std::move(spec), h->second.out, h->second.done);
}

void StudioComponent::addJob(const juce::String& line) {
    jobsLog_.moveCaretToEnd();
    jobsLog_.insertTextAtCaret(line + "\n");
}

void StudioComponent::refreshAvailability() {
    using K = st::SourceProbe::Kind;
    const bool samples = source_ && (source_->kind == K::KorgSamplingData || source_->kind == K::WavFolder);
    setUnavailable(*toSampleLab_, samples ? "" : "Needs: a KMP/KSF or WAV folder as the open source");
    setUnavailable(*useSourceBtn_, source_ ? "" : "Needs: a source opened in Library Workspace");
    setUnavailable(*reportExportBtn_, reportUnavailable());
    setUnavailable(*paInspectBtn_, paNativeUnavailable());
    setUnavailable(*kmpBtn_, kmpUnavailable());
    for (auto& [t, b] : labButtons_) setUnavailable(*b, labUnavailable(t));
    const juce::String noStyle = style_.loaded() ? "" : "Needs: a Style opened for editing (Open Style...)";
    setUnavailable(*applyBtn_, noStyle);
    setUnavailable(*undoBtn_, noStyle.isNotEmpty() ? noStyle : style_.undoLabel().empty() ? "Nothing to undo" : "");
    setUnavailable(*redoBtn_, noStyle.isNotEmpty() ? noStyle : style_.redoLabel().empty() ? "Nothing to redo" : "");
    setUnavailable(*importSmfBtn_, noStyle.isNotEmpty() ? noStyle
                                   : styleElem_.getSelectedId() < 2 || styleTrack_.getSelectedId() < 2 ? "Needs: one element and one track chosen" : "");
    setUnavailable(*exportSmfBtn_, noStyle);
    setUnavailable(*saveUasfBtn_, noStyle);
    const bool convBusy = converter_.isRunning();
    const bool convDetecting = (convDetectShown_ != convDetectGen_);
    const bool hasOutDir = convOutputDir_ != juce::File();
    const bool convNativeStg = (converterOutputFormat() == st::ExportOutputFormat::NativePa5xStg);
    const bool convTargetMismatch = convNativeStg && (convTarget_.getSelectedId() != 1);
    setUnavailable(*convSingleBtn_, convBusy ? "Needs: current conversion to finish or cancel"
                                  : convDetecting ? "Needs: source detection to finish"
                                  : convSourcePath_ == juce::File() ? "Needs: a source Yamaha style file"
                                  : convSourceIsDir_ ? "Needs: a single style file (folder selected — use Convert Batch Folder)"
                                  : !convSourceSupported_ ? "Needs: a supported Yamaha .sty/.prs/.sst/.bcs/.pcs/.fps file"
                                  : convTargetMismatch ? "Needs: Korg Pa5X target for Native .stg export"
                                  : !hasOutDir ? "Needs: a destination folder"
                                  : (convDiagnostic_.getToggleState() && convDiagDir_ == juce::File()) ? "Needs: a diagnostics folder (Advanced)" : "");
    setUnavailable(*convBatchBtn_, convBusy ? "Needs: current conversion to finish or cancel"
                                 : convDetecting ? "Needs: source folder scan to finish"
                                 : convSourcePath_ == juce::File() ? "Needs: a source batch folder"
                                 : !convSourceIsDir_ ? "Needs: a folder of style files (single file selected — use Convert Single Style)"
                                 : !convSourceSupported_ ? "Needs: at least one Yamaha style file in the chosen folder"
                                 : convTargetMismatch ? "Needs: Korg Pa5X target for Native .stg export"
                                 : !hasOutDir ? "Needs: a destination folder"
                                 : (convDiagnostic_.getToggleState() && convDiagDir_ == juce::File()) ? "Needs: a diagnostics folder (Advanced)" : "");
    setUnavailable(*convCancelBtn_, convBusy ? "" : "No conversion running");
    setUnavailable(*convOpenOutBtn_, convOutputDir_.isDirectory() ? "" : "Needs: an existing output folder");
    for (auto& [v, b] : validatorButtons_) setUnavailable(*b, validatorUnavailable(v));
    for (auto& [j, b] : exportButtons_) {
        setUnavailable(*b.first, exportUnavailable(j));
        if (b.first->isEnabled()) reasonFor(*b.first).setText(b.second, juce::dontSendNotification);   // available: where it comes from
    }
    setUnavailable(*l3Btn_, jobs_ > 0 ? "Needs: the running job to finish"
                            : !verificationIsPackage_ || verification_.l1.state != st::Check::Passed
                                ? "Needs: Verify Package with L1 passed on this target first" : "");
    target_.setText("Target: " + (validationTarget_ == juce::File() ? juce::String("none chosen") : validationTarget_.getFullPathName()),
                    juce::dontSendNotification);
    badges_.setText(juce::String::fromUTF8(st::badgeLine(verification_).c_str()), juce::dontSendNotification);
}

void StudioComponent::refreshInspector() {
    refreshAvailability();
    juce::String t;
    t << "SOURCE\n"
      << (source_ ? juce::String::fromUTF8(st::sourceHeader(*source_).c_str()) + "\n" + source_->path
                  : juce::String("No source open.\nLibrary Workspace > Sources > Open Source..."));
    if (domain_ == Domain::StyleStudio)
        t << "\n\nSTYLE\n"
          << (style_.loaded() ? juce::String(style_.path().filename().string()) + " (the file is only read)\nUASF validator: passed when opened; every "
                                "edit is re-validated. In memory only: L1 belongs to an exported Style SMF."
                              : juce::String("No Style open for editing."));
    // Badges only for an output of this page (or on Validation & Reports itself): never attached to another page's output.
    t << "\n\nVERIFICATION\n";
    if (domain_ == Domain::Validation || domain_ == verificationDomain_)
        t << (validationTarget_ == juce::File() ? juce::String("No target checked yet.") : validationTarget_.getFileName()) << "\n"
          << juce::String::fromUTF8(st::badgeLine(verification_).c_str()) << "\n" << juce::String::fromUTF8(st::spokenBadges(verification_).c_str());
    else
        t << "No output of this page checked yet. The last check is in Validation & Reports.";
    const bool dirty = style_.dirty();
    t << "\n\nSTAGED CHANGES\n"
      << (dirty ? juce::String("Style Studio edits not written yet. Save UASF... writes them all to a NEW file (Export Pa5X SMF... "
                               "does not keep element names or track roles); the source Style is never changed.")
                : juce::String("0. Nothing is written until an export job runs, always into a new local folder."))
      << "\n\nNOT VERIFIED\nLoading on a Pa5X. L3 comes only from an owner's recorded hardware test.";
    inspector_.setText(t, false);
    staged_->setText(juce::String("STAGED CHANGES: ") + (dirty ? "Style Studio edits not written yet" : "0") +
                         ". Sources are never changed in place; Style Studio edits are staged until Save UASF... "
                         "writes a new file (a Pa5X SMF does not keep them all).", juce::dontSendNotification);
    badges_.setTitle(st::spokenBadges(verification_));   // VoiceOver reads the meaning, not the glyphs
}

void StudioComponent::paint(juce::Graphics& g) {
    g.fillAll(kBg);
    g.setColour(kSurface);
    g.fillRect(sidebar_.getBounds());
}

void StudioComponent::resized() {
    auto r = getLocalBounds();
    sidebar_.setBounds(r.removeFromLeft(220));
    {
        auto s = sidebar_.getLocalBounds().reduced(8, 12);
        for (auto* c : sidebar_.getChildren()) {
            const auto* l = dynamic_cast<juce::Label*>(c);
            const bool isLabel = l != nullptr;
            if (isLabel && l->getText().isEmpty()) continue;   // an empty reason (the control is available) takes no space
            if (isLabel) s.removeFromTop(8);
            c->setBounds(s.removeFromTop(isLabel ? 20 : 30));
            s.removeFromTop(4);
        }
    }
    inspector_.setBounds(r.removeFromRight(300).reduced(8, 12));
    r.reduce(16, 12);
    title_.setBounds(r.removeFromTop(32));
    r.removeFromTop(6);
    segmentBar_.setBounds(r.removeFromTop(28));
    {
        auto s = segmentBar_.getLocalBounds();
        const auto& bs = segmentButtons_[domain_];
        for (auto* b : bs) { b->setBounds(s.removeFromLeft(140)); s.removeFromLeft(4); }
        for (auto* b : bs) if (!b->isEnabled()) { s.removeFromLeft(6); reasonFor(*b).setBounds(s); }
    }
    r.removeFromTop(10);
    if (leftovers_.isVisible()) { leftovers_.setBounds(r.removeFromTop(40)); r.removeFromTop(8); }
    for (auto* p : {(juce::Component*)&res_, (juce::Component*)&sourcesPage_, (juce::Component*)&ioPage_, (juce::Component*)&qualityPage_,
                    (juce::Component*)&kmpPage_, (juce::Component*)&labPage_, (juce::Component*)&stylePage_, (juce::Component*)&converterPage_, (juce::Component*)&validationPage_, (juce::Component*)&reportsPage_,
                    (juce::Component*)&manager_, (juce::Component*)&kitSheet_})
        p->setBounds(r);
}

// ── Style Studio › Style Converter (Phase 6 P6-M4) ──
void StudioComponent::setConverterSource(const juce::File& fileOrFolder) {
    convSourcePath_ = fileOrFolder;
    const auto gen = ++convDetectGen_;
    convDetectLatest_->store(gen, std::memory_order_release);
    convSourceIsDir_ = false;
    convSourceSupported_ = false;
    convSourceInfo_.setText("Source: " + fileOrFolder.getFileName() + " — scanning (read-only, off UI thread)...",
                            juce::dontSendNotification);
    refreshAvailability();

    std::weak_ptr<bool> alive = alive_;
    std::thread([this, alive, gen, latest = convDetectLatest_,
                 path = fileOrFolder.getFullPathName().toStdString(),
                 fileName = fileOrFolder.getFileName()] {
        auto det = std::make_shared<st::SourceDetectionResult>();
        try {
            const auto shouldCancel = [alive, latest, gen] {
                return alive.expired() || latest->load(std::memory_order_acquire) != gen;
            };
            *det = st::detectStyleSource(path, shouldCancel);
        } catch (const std::exception& e) {
            det->supported = false;
            det->platform_label = std::string("Source scan failed: ") + e.what();
        } catch (...) {
            det->supported = false;
            det->platform_label = "Source scan failed";
        }
        juce::MessageManager::callAsync([this, alive, gen, det, fileName] {
            if (alive.expired() || gen != convDetectGen_) return;   // newer source selection wins
            convDetectShown_ = gen;
            convSourceIsDir_ = det->is_batch_folder;
            convSourceSupported_ = det->supported;
            convSourceInfo_.setText("Source: " + fileName + " — " + juce::String::fromUTF8(det->platform_label.c_str()),
                                    juce::dontSendNotification);
            refreshAvailability();
        });
    }).detach();
}

void StudioComponent::setConverterOutputDir(const juce::File& dir) {
    convOutputDir_ = dir;
    convOutputInfo_.setText("Output folder: " + dir.getFullPathName(), juce::dontSendNotification);
    refreshAvailability();
}

void StudioComponent::setConverterMode(intelligence::ArrangementMode mode) {
    const int id = (mode == intelligence::ArrangementMode::ModeB_IntelligentAdaptation) ? 2
                 : (mode == intelligence::ArrangementMode::ModeC_CreativeEnhancement) ? 3
                 : (mode == intelligence::ArrangementMode::Mode0_Reference) ? 4 : 1;
    convMode_.setSelectedId(id, juce::dontSendNotification);
}

void StudioComponent::setConverterTarget(intelligence::TargetPlatformId target) {
    int id = 1;
    switch (target) {
        case intelligence::TargetPlatformId::KorgPa5X: id = 1; break;
        case intelligence::TargetPlatformId::YamahaGenos2: id = 2; break;
        case intelligence::TargetPlatformId::KorgPa4XPa1000: id = 3; break;
        case intelligence::TargetPlatformId::KetronEvent: id = 4; break;
        case intelligence::TargetPlatformId::RolandEA7BK: id = 5; break;
    }
    convTarget_.setSelectedId(id, juce::dontSendNotification);
}

void StudioComponent::setConverterLockedTracks(const juce::String& csv) {
    convLockTracks_.setText(csv, juce::dontSendNotification);
}

void StudioComponent::setConverterAllowOverwrite(bool allow) {
    convAllowOverwrite_.setToggleState(allow, juce::dontSendNotification);
}

void StudioComponent::setConverterOutputFormat(ui::studio::ExportOutputFormat fmt) {
    convOutputFormat_.setSelectedId(fmt == st::ExportOutputFormat::NativePa5xStg ? 2 : 1, juce::dontSendNotification);
    refreshAvailability();
}

ui::studio::ExportOutputFormat StudioComponent::converterOutputFormat() const {
    return convOutputFormat_.getSelectedId() == 2 ? st::ExportOutputFormat::NativePa5xStg
                                                  : st::ExportOutputFormat::Pa5xSmfMidi;
}

void StudioComponent::setConverterStgTemplate(const juce::File& stgTemplate) {
    convStgTemplate_ = stgTemplate;
    convStgTemplateInfo_.setText(
        stgTemplate == juce::File()
            ? juce::String("Template: none (structural .stg builder)")
            : ("Template: " + stgTemplate.getFileName()),
        juce::dontSendNotification);
    refreshAvailability();
}

void StudioComponent::setConverterNativeSidecars(bool diagnosticMidi, bool resourceManifest) {
    convDiagMidi_.setToggleState(diagnosticMidi, juce::dontSendNotification);
    convEmitResManifest_.setToggleState(resourceManifest, juce::dontSendNotification);
}

void StudioComponent::setConverterDiagnostic(bool on, const juce::File& dir) {
    convDiagnostic_.setToggleState(on, juce::dontSendNotification);
    if (dir != juce::File()) convDiagDir_ = dir;
    convDiagInfo_.setText(on ? "Diagnostics: " + (convDiagDir_ == juce::File() ? juce::String("choose a folder") : convDiagDir_.getFullPathName())
                             : juce::String("Diagnostics: off (nothing but the .mid is written)"), juce::dontSendNotification);
    refreshAvailability();
}

void StudioComponent::setConverterAdvancedVisible(bool on) {
    convAdvanced_.setToggleState(on, juce::dontSendNotification);
    for (auto* c : convAdvancedComps_) c->setVisible(on);
    converterPage_.resized();
}

void StudioComponent::setConverterReportTab(int tabIndex) {
    convReportTab_.setSelectedId(std::clamp(tabIndex + 1, 1, 4), juce::dontSendNotification);
    refreshConverterUi();
}

bool StudioComponent::startStyleConversion(bool batchMode) {
    st::StyleConvertRequest req{};
    req.source_path = convSourcePath_.getFullPathName().toStdString();
    req.output_dir  = convOutputDir_.getFullPathName().toStdString();
    req.batch_mode  = batchMode;
    req.allow_overwrite = convAllowOverwrite_.getToggleState();
    req.diagnostic_export = convDiagnostic_.getToggleState();
    req.diagnostic_dir = convDiagDir_.getFullPathName().toStdString();
    req.output_format = converterOutputFormat();
    if (req.output_format == st::ExportOutputFormat::NativePa5xStg) {
        if (convStgTemplate_ != juce::File()) {
            req.stg_template_path = convStgTemplate_.getFullPathName().toStdString();
        }
        req.emit_diagnostic_midi = convDiagMidi_.getToggleState();
        req.emit_resource_manifest = convEmitResManifest_.getToggleState();
    }
    // Single file: if <stem>.mid or <stem>.stg already exists, ask before replacing it (the pre-check in the controller still refuses).
    if (!batchMode && !req.allow_overwrite) {
        const auto outPath = (req.output_format == st::ExportOutputFormat::NativePa5xStg)
                                 ? st::conv_detail::deriveOutputStgPath(req.source_path, req.output_dir)
                                 : st::conv_detail::deriveOutputMidPath(req.source_path, req.output_dir);
        std::error_code mec;
        if (std::filesystem::exists(outPath, mec)) {
            const juce::String name = juce::String::fromUTF8(outPath.filename().string().c_str());
            const auto askedFmt = req.output_format;
            auto proceed = [this, alive = std::weak_ptr<bool>(alive_), outPath, askedFmt](bool yes) {
                if (alive.expired() || !yes) return;
                // The answer applies to exactly the file that was asked about; a changed source/destination/format asks again.
                const auto curOut = (askedFmt == st::ExportOutputFormat::NativePa5xStg)
                                        ? st::conv_detail::deriveOutputStgPath(convSourcePath_.getFullPathName().toStdString(),
                                                                               convOutputDir_.getFullPathName().toStdString())
                                        : st::conv_detail::deriveOutputMidPath(convSourcePath_.getFullPathName().toStdString(),
                                                                               convOutputDir_.getFullPathName().toStdString());
                if (converterOutputFormat() != askedFmt || curOut != outPath) return;
                convAllowOverwrite_.setToggleState(true, juce::dontSendNotification);
                startStyleConversion(false);
                convAllowOverwrite_.setToggleState(false, juce::dontSendNotification);
            };
            convStatus_.setText("Status: " + name + " already exists — replace it?", juce::dontSendNotification);
            if (confirmOverwrite) confirmOverwrite(name, proceed);
            else {
                juce::AlertWindow::showAsync(juce::MessageBoxOptions()
                                                 .withIconType(juce::MessageBoxIconType::QuestionIcon)
                                                 .withTitle("Replace existing file?")
                                                 .withMessage(name + " already exists in the destination folder. Replace it?")
                                                 .withButton("Replace").withButton("Cancel"),
                                             [proceed](int r) { proceed(r == 1); });
            }
            return false;
        }
    }

    const int modeId = convMode_.getSelectedId();
    req.mode = (modeId == 2) ? intelligence::ArrangementMode::ModeB_IntelligentAdaptation
             : (modeId == 3) ? intelligence::ArrangementMode::ModeC_CreativeEnhancement
             : (modeId == 4) ? intelligence::ArrangementMode::Mode0_Reference
                             : intelligence::ArrangementMode::ModeA_Faithful;

    const int targetId = convTarget_.getSelectedId();
    switch (targetId) {
        case 2: req.target = intelligence::TargetPlatformId::YamahaGenos2; break;
        case 3: req.target = intelligence::TargetPlatformId::KorgPa4XPa1000; break;
        case 4: req.target = intelligence::TargetPlatformId::KetronEvent; break;
        case 5: req.target = intelligence::TargetPlatformId::RolandEA7BK; break;
        default: req.target = intelligence::TargetPlatformId::KorgPa5X; break;
    }

    const std::string lockCsv = convLockTracks_.getText().trim().toStdString();
    if (!lockCsv.empty() && !st::parseLockedTracksCsv(lockCsv, req.locked_channels)) {
        convStatus_.setText("Status: Invalid locked tracks CSV (use bass,drum,perc,acc1..acc5)", juce::dontSendNotification);
        return false;
    }

    std::string err;
    const bool started = converter_.start(req, [this, alive = std::weak_ptr<bool>(alive_), posted = convPosted_] {
        if (posted->exchange(true)) return;
        juce::MessageManager::callAsync([this, alive, posted] {
            posted->store(false);
            if (!alive.expired()) refreshConverterUi();
        });
    }, &err);
    if (!started && !err.empty()) {
        convStatus_.setText("Status: " + juce::String::fromUTF8(err.c_str()), juce::dontSendNotification);
    }
    refreshConverterUi();
    return started;
}

void StudioComponent::cancelStyleConversion() {
    converter_.cancel();
    convStatus_.setText("Status: Cancelling background conversion...", juce::dontSendNotification);
    refreshAvailability();
}

std::string StudioComponent::converterResultHeading(const st::StyleConvertSnapshot& s) {
    if (s.rollback_incomplete) return "FAILED / ROLLBACK_INCOMPLETE";
    if (s.cancelled) return "CANCELLED";
    return st::exportStatusLabel(s.status);
}

juce::String StudioComponent::converterResultLine(const st::StyleConvertSnapshot& s) {
    const bool native = s.output_format == st::ExportOutputFormat::NativePa5xStg;
    // 1. Rollback uncertainty is never hidden by cancellation or status: files may remain on disk.
    if (s.rollback_incomplete) {
        juce::String paths;
        for (const auto& p : s.rollback_retained_paths) {
            paths += (paths.isEmpty() ? "" : ", ") + juce::String::fromUTF8(p.c_str());
        }
        juce::String r = "FAILED / ROLLBACK_INCOMPLETE — files may remain; manual recovery required";
        if (paths.isNotEmpty()) r += " (" + paths + ")";
        if (s.cancelled) r += " | CANCELLED";
        return r;
    }
    // 2. Cancellation: never show a stale file name or the structural-success label.
    if (s.cancelled) {
        if (s.batch_mode && s.batch_succeeded > 0u) {
            return "CANCELLED — " + juce::String(s.batch_succeeded) + " item(s) published before cancel (see batch report)";
        }
        return "CANCELLED — (nothing published)";
    }
    // 3. Normal outcome.
    const auto& outFile = native ? s.output_stg_path : s.output_mid_path;
    const juce::String name = outFile.empty() ? juce::String("(nothing written)")
                                              : juce::String::fromUTF8(outFile.filename().string().c_str());
    juce::String r = juce::String(st::exportStatusLabel(s.status)) + " — " + (s.batch_mode ? juce::String("batch") : name);
    if (native && s.ok && !s.epistemic_label.empty()) {
        r += " (" + juce::String::fromUTF8(s.epistemic_label.c_str()) + ")";
    } else if (native && !s.ok && s.template_compatibility_audited && !s.template_blocked_families.empty()) {
        std::string fams;
        for (size_t i = 0u; i < s.template_blocked_families.size(); ++i) {
            if (i > 0u) fams += ", ";
            fams += s.template_blocked_families[i];
        }
        r += " (Template blocked: " + juce::String::fromUTF8(fams.c_str()) + ")";
    }
    return r;
}

void StudioComponent::refreshConverterUi() {
    const auto s = converter_.snapshot();
    const int pct = static_cast<int>(std::clamp(s.progress_0_1, 0.0, 1.0) * 100.0);
    juce::String status = "Status: " + juce::String::fromUTF8(s.stage_text.c_str());
    if (s.running) status += " (" + juce::String(pct) + "%)";
    if (!s.running && s.finished && !s.error.empty() && !s.ok) {
        status += " — " + juce::String::fromUTF8(s.error.c_str());
    }
    convStatus_.setText(status, juce::dontSendNotification);
    if (s.finished && (s.status != st::ExportStatus::None || s.cancelled || s.rollback_incomplete)) {
        const juce::String resultStr = converterResultLine(s);
        convResult_.setText(resultStr, juce::dontSendNotification);
        convResult_.setColour(juce::Label::textColourId,
                              (s.status == st::ExportStatus::Rejected || s.cancelled || s.rollback_incomplete) ? kPending : kAccent);
    }

    const int tab = convReportTab_.getSelectedId();
    std::string body;
    if (tab == 2) body = s.track_inspection_text.empty() ? s.summary_report_text : s.track_inspection_text;
    else if (tab == 3) body = s.style_edit_sheet_text.empty() ? s.summary_report_text : s.style_edit_sheet_text;
    else if (tab == 4) body = s.batch_summary_text.empty() ? s.summary_report_text : s.batch_summary_text;
    else body = s.mode_comparison_text.empty() ? s.summary_report_text : s.mode_comparison_text;
    if (tab != 2 && tab != 3 && s.finished && (s.status != st::ExportStatus::None || s.cancelled || s.rollback_incomplete)) {
        std::string head = "RESULT: " + converterResultHeading(s) + "\n";
        for (const auto& w : s.warnings) head += "  - " + w + "\n";
        if (s.diagnostic_requested && !s.diagnostic_ok) head += "  - DIAGNOSTIC BUNDLE FAILED: " + s.diagnostic_error + "\n";
        body = head + "\n" + body;
    }

    if (!body.empty()) {
        const juce::String nextText = juce::String::fromUTF8(body.c_str());
        if (nextText != convReport_.getText()) {
            convReport_.setText(nextText, false);
        }
    }
    refreshAvailability();
}

}  // namespace ai_arranger::app
