#include "versus/mixer/mixer_widget.h"
#include "versus/mixer/browser_source.h"
#include "versus/mixer/audio_monitor.h"
#include "versus/mixer/program_recorder.h"
#include "replay_buffer.h"
#include "versus/mixer/isolated_source.h"
#include "versus/mixer/gpu_compositor.h"
#include "versus/mixer/local_outputs.h"
#include "versus/mixer/audio_processor.h"
#include "versus/mixer/six_channel_audio.h"
#include "versus/mixer/guest_return.h"
#include "versus/mixer/global_hotkeys.h"
#include "versus/mixer/show_files.h"
#include "chat_panel.h"
#include "layout_import.h"
#include "studio_icons.h"
#include "studio_action_layout.h"
#include "recording_recovery.h"
#include "rundown.h"
#include "encoder_check.h"
#include <QDockWidget>
#include <QDateTime>
#include <QKeySequenceEdit>
#include <QProcess>
#include <QProgressBar>
#include <QStorageInfo>
#include <QMenu>
#include <optional>
#include <QToolButton>
#include "versus/video/video_encoder.h"
#include <QThreadPool>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include "versus/mixer/audio_level_meter.h"
#include "versus/app/versus_app.h"
#include "versus/app/encoder_recovery_policy.h"
#include <QApplication>
#include <QAccessible>
#include "versus/ui/studio_preferences.h"
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QListWidget>
#include <QTabBar>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include "versus/app/performance_trace.h"
#include <QSignalBlocker>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QStyle>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>
#include <algorithm>
#include <array>
#include "versus/mixer/frame_image.h"
#include <cmath>
#include <climits>
#include <deque>
#include <mutex>
#include <thread>
#include <QtEndian>

namespace versus::mixer {
using ui::studioText;
namespace {
using Profile = app::detail::PerformanceTrace;
QThreadPool &imageLoadPool() {
    static QThreadPool pool;
    static const bool configured = [] { pool.setMaxThreadCount(2); return true; }();
    (void)configured;
    return pool;
}
constexpr int Width = 1280, Height = 720;
struct CanvasFormat { int width, height, fps; };
// Indices are persisted in shows and used by the API; append new presets.
constexpr std::array<CanvasFormat, 8> CanvasFormats{{
    {1280,720,30}, {1920,1080,30}, {1920,1080,60}, {1280,720,60},
    {1080,1920,30}, {720,1280,30}, {720,1280,60}, {1080,1920,60}}};
QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
void announce(QWidget *widget, const QString &text) {
    if (!widget->isVisible() || !QAccessible::isActive() || text.isEmpty()) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QAccessibleAnnouncementEvent event(widget, text);
#else
    QAccessibleEvent event(widget, QAccessible::NameChanged);
#endif
    QAccessible::updateAccessibility(&event);
}
int64_t now100ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
}
struct Layer {
    QString source;
    QRectF rect{0, 0, 1, 1};
    bool visible = true;
    double opacity = 1;
    bool locked = false;
    QRectF crop{0, 0, 1, 1};
    QString fit = "fit";
    bool operator==(const Layer &) const = default;
};
struct Scene {
    QString id = newId(), name;
    QColor background{"#101722"};
    std::vector<Layer> layers;
    bool operator==(const Scene &) const = default;
};
struct SceneAudioRoute {
    float from = 0, to = 0;
    int64_t start = 0;
    float at(int64_t time) const {
        return start ? from+(to-from)*std::clamp(float(time-start)/4000000.f, 0.f, 1.f) : to;
    }
};
constexpr int64_t MediaPresentationDelay100ns = 500000; // 50 ms for decoder/IPC jitter.
constexpr int64_t BrowserPresentationDelay100ns = 500000;
constexpr int64_t BrowserFrameInterval100ns = 10000000/30; // Opaque browser capture is capped at 30 fps.
struct Source {
    QString id = newId(), name, kind, locator, invite, error, browserStatusMessage;
    bool layoutPlaceholder = false;
    QColor color{"#183657"};
    std::mutex imageMutex, audioMutex;
    QImage image;
    struct TimedImage { QImage image; int64_t timestamp; };
    std::deque<TimedImage> mediaFrames; // imageMutex; bounded local-file presentation queue.
    std::deque<TimedImage> browserFrames; // imageMutex; at most three opaque browser pictures.
    std::deque<int64_t> browserArrivals; // imageMutex; bounded cadence observation, no pixels.
    bool browserRegular = false; // imageMutex; only pace sustained near-30-fps arrivals.
    int64_t browserPresentAt = 0; // imageMutex; paced independently of arrival jitter.
    std::atomic<bool> bufferedBrowser{false};
    std::atomic<int64_t> mediaFrameInterval{333333};
    bool imageStraightAlpha = false; // Protected by imageMutex, alongside image.
    std::deque<float> samples;
    int64_t audioReadyAt = 0; // Protected by audioMutex; file-playback priming.
    std::deque<float> delayedSamples;
    std::atomic<int> audioDelayMs{0};
    int appliedDelayMs = -1;
    audio::AudioResamplerState resampler;
    std::atomic<float> gain{1}, peak{0};
    std::atomic<int> voiceRole{0};
    float ride=1.f; // audio thread only
    std::atomic<bool> noiseSuppression{false}, noiseGate{false}, compression{false};
    AudioProcessor processor;
    std::atomic<int> inputChannels{2}, receivedChannels{0};
    SixChannelAudio sixAudio; // audioMutex; used only by opt-in six-channel inputs.
    std::atomic<bool> muted{false}, followsScene{true}, onProgram{false};
    std::atomic<bool> programAudio{true};
    std::atomic<int> channelMode{0}; // stereo, mono mix, left to both, right to both
    std::atomic<std::shared_ptr<const SceneAudioRoute>> audioRoute{std::make_shared<const SceneAudioRoute>()};
    std::atomic<bool> monitored{true};
    std::atomic<bool> audioActive{false};
    bool transparent = false;
    bool preserveColorMetadata = false;
    int browserWidth = 1280, browserHeight = 720;
    bool mediaLoop = true, mediaPaused = false;
    bool mediaRestartOnTake = false;
    bool starting = false;
    int retryAttempts = 0;
    int64_t retryAt = 0;
    QString windowTitle, windowExecutable, returnId, returnMode = "video";
    std::atomic<bool> admitted{true};
    std::atomic<std::shared_ptr<GuestReturn>> guestReturn;
    std::shared_ptr<std::atomic<bool>> captureValid = std::make_shared<std::atomic<bool>>(true);
    std::shared_future<void> cleanup;
    std::unique_ptr<IsolatedSource> media;
    int cameraWidth = Width, cameraHeight = Height;
    double cameraFps = 30;
    QJsonObject cameraControls;
    unsigned cameraGeneration = 0;
    std::atomic<int64_t> lastFrame{0}, lastSignal{0};
    int64_t openedAt = 0;
    std::atomic<unsigned> frames{0};
    std::unique_ptr<IsolatedSource> window;
    std::unique_ptr<IsolatedSource> camera;
    std::unique_ptr<IsolatedSource> spout;
    std::unique_ptr<IsolatedSource> audio;
    QPointer<BrowserSource> browser;
    std::deque<int64_t> browserRestarts;
    QJsonObject guestVideo() const {
        if (kind!="guest" && kind!="wireless") return {};
        if (!error.isEmpty()) return {{"state","error"}};
        if (browser) {
            const auto sample=browser->guestVideo();
            if (!sample.isEmpty()) return sample;
        }
        return {{"state",browserRestarts.empty()?"starting":"reconnecting"}};
    }
    ~Source() {
        if (window) window->stopCapture();
        if (camera) camera->stopCapture();
        if (spout) spout->stopCapture();
        if (audio) audio->StopCapture();
        delete browser.data();
    }
    bool hasAudio() const {
        return kind == "window" || kind == "microphone" || kind == "desktop" ||
            kind == "browser" || kind == "guest" || kind == "wireless" || kind == "media";
    }
    bool hasVideo() const { return kind != "microphone" && kind != "desktop" && (kind != "media" || !media || media->hasVideo()); }
    bool supportsSixChannels() const { return kind == "microphone" || kind == "media"; }
    QString channelKey(int channel) const { return id+":channel:"+QString::number(channel+1); }
    QString inputStatus() const {
        if (inputChannels != 6) return {};
        const int count=receivedChannels;
        if (!count) return "Six-channel input: waiting for audio.";
        if (count<6) return QString("Six-channel input requires at least 6 channels; this source supplies %1. Audio is silent.").arg(count);
        return QString("Using inputs 1-6 (%1 supplied). Program and headphones use a stereo mix.").arg(count);
    }
};

class Canvas : public QWidget {
public:
    QListWidget *dragSource=nullptr;
    std::function<bool(QString,QPointF)> dropped;
    QImage image;
    bool safeArea = false;
    QRectF selection;
    std::function<void(QPointF)> pressed;
    std::function<void(QPointF)> dragged;
    std::function<void()> released;
    explicit Canvas(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumSize(240, 135);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    void present(const QImage &frame, const QRectF &selected = {}) {
        if (image.cacheKey() == frame.cacheKey() && selection == selected) return;
        image = frame; selection = selected; update();
    }
    QRectF viewport() const {
        QSizeF size(image.isNull() ? QSize(Width, Height) : image.size()); size.scale(this->size(), Qt::KeepAspectRatio);
        return {(width() - size.width()) / 2, (height() - size.height()) / 2, size.width(), size.height()};
    }
    QPointF relative(QPointF point) const {
        const auto view = viewport();
        return {(point.x() - view.x()) / view.width(), (point.y() - view.y()) / view.height()};
    }
protected:
    void dragEnterEvent(QDragEnterEvent *event) override {
        if(dragSource && event->source()==dragSource && dragSource->currentItem() && dropped) {
            event->setDropAction(Qt::CopyAction);event->accept();
        }
    }
    void dragMoveEvent(QDragMoveEvent *event) override {
        if(dragSource && event->source()==dragSource && viewport().contains(event->position())){
            event->setDropAction(Qt::CopyAction);event->accept();
        } else event->ignore();
    }
    void dropEvent(QDropEvent *event) override {
        if(dragSource && event->source()==dragSource && dragSource->currentItem() && viewport().contains(event->position()) && dropped &&
           dropped(dragSource->currentItem()->data(Qt::UserRole).toString(),relative(event->position()))) {
            event->setDropAction(Qt::CopyAction);event->accept();
        }
    }
    void paintEvent(QPaintEvent*) override {
        Profile::Scope profile(Profile::CanvasPaint);
        QPainter painter(this);
        painter.fillRect(rect(), QColor("#080b11"));
        painter.drawImage(viewport(), image);
        if (safeArea) {
            const auto view = viewport(); painter.setPen(QPen(QColor(255,210,100,190),1,Qt::DashLine));
            painter.drawRect(view.adjusted(view.width()*.1,view.height()*.1,-view.width()*.1,-view.height()*.1));
        }
        if (!selection.isEmpty()) {
            const auto view = viewport();
            painter.setPen(QPen(QColor("#7ca8ff"), 2));
            const QRectF rect(view.x() + selection.x()*view.width(), view.y() + selection.y()*view.height(),
                selection.width()*view.width(), selection.height()*view.height());
            painter.drawRect(rect); painter.setBrush(QColor("#7ca8ff"));
            for (const auto &point : {rect.topLeft(), rect.topRight(), rect.bottomLeft(), rect.bottomRight()})
                painter.drawRect(QRectF(point.x()-4, point.y()-4, 8, 8));
        }
    }
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && pressed) pressed(relative(event->position()));
    }
    void mouseReleaseEvent(QMouseEvent *event) override { if (event->button() == Qt::LeftButton && released) released(); }
    void mouseMoveEvent(QMouseEvent *event) override {
        if ((event->buttons() & Qt::LeftButton) && dragged) dragged(relative(event->position()));
    }
};
QPushButton *button(const QString &text, const QString &name, QBoxLayout *layout, QWidget *parent) {
    auto *result = new QPushButton(studioText(text.toUtf8().constData()), parent);
    result->setObjectName(name);
    if (text.size() > 1) result->setAccessibleName(result->text());
    ui::accessibleWidget(result);
    layout->addWidget(result); return result;
}
void buttonIcon(QAbstractButton *button, StudioIcon symbol, const char *color="#bed0e2", bool iconOnly=false) {
    button->setIcon(studioIcon(symbol,QColor(color)));button->setIconSize(QSize(18,18));
    if(button->toolTip().isEmpty())button->setToolTip(button->text());
    if(iconOnly){if(button->accessibleName().isEmpty())button->setAccessibleName(button->text());button->setText({});button->setFixedWidth(34);}
}
class MonitorCaption final : public QLabel {
public:
    using QLabel::QLabel;
    void setCaption(const QString &text) {
        if (caption_ == text) return;
        caption_ = text;
        setToolTip(text);
        setAccessibleName(text);
        fitCaption();
    }
protected:
    void resizeEvent(QResizeEvent *event) override {
        QLabel::resizeEvent(event);
        // A headless window can receive its first layout during grab().
        fitCaption();
    }
    void changeEvent(QEvent *event) override {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::FontChange) fitCaption();
    }
private:
    QString caption_;
    void fitCaption() {
        setText(fontMetrics().elidedText(caption_, Qt::ElideRight, contentsRect().width()));
    }
};
void activeButton(QAbstractButton *button, bool active) {
    if(button->property("active").toBool()==active)return;
    button->setProperty("active",active);button->style()->unpolish(button);button->style()->polish(button);
}
bool webUrl(const QString &value) {
    const QUrl url(value, QUrl::StrictMode);
    return url.isValid() && !url.host().isEmpty() && (url.scheme() == "http" || url.scheme() == "https");
}
} // namespace

struct MixerWidget::Impl {
    MixerWidget *q;
    app::VersusApp *core;
    int Width = 1280, Height = 720, canvasFps = 30;
    std::chrono::steady_clock::time_point nextRender{};
    ProgramRecorder recorder;
    ProgramRecorder memoryRecorder;
    std::shared_ptr<ReplayBuffer> replay;
    QFutureWatcher<QString> clipWriter;
    bool replayArmed=false, replayShared=false, clipPending=false;
    int replayLength=30;
    QString clipFolder=QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    QString lastClip,clipStatus,recordMode="auto";
    QPushButton *replayButton=nullptr,*saveClipButton=nullptr,*healthButton=nullptr;
    QComboBox *recordEncoder=nullptr;
    QComboBox *monitorRate=nullptr;
    bool reducedMonitors=false;
    int renderTicks=0, pressureSamples=0, stableSamples=0;
    int64_t nextMonitorTick=0;
    uint64_t lastStreamDrops=0, lastRecordingDrops=0, lastFailures=0;
    double renderFps=0;

    void sampleMonitorLoad(qint64 elapsed) {
        // Measure missed render deadlines and new losses, never the lifetime
        // total. Exclude intentional queue replacements during encoder startup.
        renderFps=renderTicks*1000.0/std::max<qint64>(1,elapsed);
        renderTicks=0;
        const auto metrics=core->isLive()?core->getStreamMetrics():app::StreamMetrics{};
        const auto drops=recorder.active()?recorder.dropped():0;
        const auto replaced=recorder.startupReplaced();
        const auto lost=drops>replaced?drops-replaced:0;
        const bool pressure=renderFps<canvasFps*.90 || lost>=lastRecordingDrops+2 ||
            metrics.videoFramesDropped>=lastStreamDrops+2 || metrics.videoEncodeFailures>lastFailures;
        lastRecordingDrops=lost;
        lastStreamDrops=metrics.videoFramesDropped;
        lastFailures=metrics.videoEncodeFailures;
        pressureSamples=pressure?std::min(pressureSamples+1,2):0;
        stableSamples=pressure?0:std::min(stableSamples+1,8);
        if (monitorRate->currentData()=="auto") {
            if (pressureSamples>=2) reducedMonitors=true;
            if (stableSamples>=8) reducedMonitors=false;
        }
    }
    QElapsedTimer recordClock, liveClock;
    QStringList lastAudioNames;
    bool rehearsalTake = false;
    EncoderCheck encoderCheck;
    int streamBitrate() const {
        const auto bitrate=q->property("streamBitrate").toInt();
        return bitrate>0 ? bitrate : 4000;
    }
    QString lastOutputError;
    QPushButton *destinations = nullptr;
    struct RecordingPlan {
        int diskKbps=0;
        QStringList audioIds;
        struct AudioRoute { QString source; int channel = -1; };
        std::vector<AudioRoute> audioRoutes;
        struct Iso { QString id; std::shared_ptr<ProgramRecorder> recorder; QSize size; };
        std::vector<Iso> isos;
    };
    QStringList recordAudioSources, recordIsoSources;
    std::atomic<std::shared_ptr<const RecordingPlan>> recordingPlan{std::make_shared<const RecordingPlan>()};
    LocalOutputs localOutputs;
    QCheckBox *spoutOutput = nullptr, *virtualCamera = nullptr, *guestReturnEnabled = nullptr;
    std::atomic<bool> privateTalkback{false};
    std::atomic<bool> privateBreak{false}, microphonesMuted{false}, heldTalkback{false};
    QImage breakSlate;
    QPushButton *breakButton = nullptr, *microphonesButton = nullptr;
    QPushButton *talkbackButton = nullptr;
    GlobalHotkeys globalHotkeys;
    bool hotkeysEnabled = false;
    QStringList hotkeyKeys;
    std::array<GpuCompositor,3> gpu;
    QComboBox *renderer = nullptr;
    QLabel *recordingStatus = nullptr;
    QString announcedRecordingStatus;
    RecordingRecovery recordingRecovery;
    QStringList currentRecordingPaths;
    QFrame *recoveryBanner = nullptr;
    QLabel *recoveryLabel = nullptr;
    QPushButton *recoverRecording = nullptr;
    QComboBox *canvasFormat = nullptr;
    QCheckBox *layerLock = nullptr, *snap = nullptr;
    QComboBox *fitMode = nullptr;
    std::array<QDoubleSpinBox*, 4> cropControls{};
    int resizeCorner = -1;
    struct EditState { std::vector<Scene> scenes; std::vector<std::shared_ptr<Source>> sources; int selectedScene; QString selectedSource; QJsonArray cues; };
    std::vector<EditState> history;
    size_t historyIndex = 0;
    bool restoring = false;
    QPushButton *undoButton = nullptr, *redoButton = nullptr;
    QTimer videoTimer, saveTimer;
    QElapsedTimer transition;
    bool fading = false, rebuilding = false, loading = false;
    bool studioMode = QSettings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer").value("mixer/studioMode", false).toBool();
    std::mutex sourcesMutex;
    std::vector<std::shared_ptr<Source>> sources;
    std::vector<Scene> scenes;
    Scene program, previous;
    QJsonArray cues;
    int stagedCue=-1, currentCue=-1;
    QElapsedTimer cueClock;
    QWidget *cueBar=nullptr;
    MonitorCaption *cueLabel=nullptr;
    QPushButton *stageButton=nullptr;
    QComboBox *cueChoice=nullptr;
    int selectedScene = 0;
    QString selectedSource;
    QPointF dragStart;
    QRectF dragRect;
    bool draggingLayer = false;
    struct CompositionKey {
        qint64 frame;
        QRectF target;
        double opacity;
        bool straightAlpha;
        QRectF crop;
        bool operator==(const CompositionKey &) const = default;
    };
    struct CompositionCache {
        QColor background;
        std::vector<CompositionKey> layers;
        QImage image;
        // Preview, Program and fades can reuse the same finished picture.
        QString renderer = "pending";
        QString error;
    };
    // Bounded to Preview, Program and the outgoing transition scene.
    std::array<CompositionCache, 3> compositions;
    QListWidget *sceneList = nullptr, *sourceList = nullptr;
    QComboBox *workspaceChoice=nullptr;
    QTabBar *inspectorTabs=nullptr;
    QList<QPushButton*> occasional,extras,quickActions;
    StudioActionLayout *actions=nullptr;
    QElapsedTimer thumbClock;
    Canvas *previewView = nullptr, *programView = nullptr;
    QPointer<Canvas> outputView;
    QWidget *programPanel = nullptr;
    QGroupBox *sourceBox = nullptr, *audioBox = nullptr;
    QHBoxLayout *monitors = nullptr;
    QSplitter *panels = nullptr;
    QPushButton *takeButton = nullptr, *fadeButton = nullptr;
    QPointer<BrowserSource> chatDock;
    QString chatDockSource;
    QPointer<BrowserSource> liteDock;
    ChatPanel *chatPanel = nullptr;
    QDockWidget *nativeChatDock = nullptr;
    QPushButton *chatToggle = nullptr;
    bool narrowWorkspace = false, autoFoldedChat = false;
    QVBoxLayout *studioLayout = nullptr;
    QPointer<BrowserSource> talkback;
    QString room = "mix"+newId().remove('-').left(24), roomPassword = newId().remove('-');
    QLabel *sourceHealth = nullptr, *outputStatus = nullptr;
    QPushButton *startOutput = nullptr, *recordOutput = nullptr, *cameraSettingsButton = nullptr;
    QCheckBox *monitorEnable = nullptr;
    QComboBox *monitorDevice = nullptr;
    std::atomic<bool> monitoring{false};
    std::atomic<std::shared_ptr<const QString>> monitorDeviceKey{std::make_shared<const QString>("default")};
    bool monitorDevicesRefreshing = false;
    std::atomic<float> monitorGain{0.5f};
    QElapsedTimer healthClock;
    unsigned lastFrameCount = 0;
    QString healthSource;
    QLabel *status = nullptr;
    MonitorCaption *previewTitle = nullptr, *programTitle = nullptr;
    QVBoxLayout *audioRows = nullptr;
    std::vector<std::pair<std::weak_ptr<Source>, AudioLevelMeter*>> meters;
    AudioLevelMeter *masterMeter = nullptr;
    QDoubleSpinBox *x = nullptr, *y = nullptr, *w = nullptr, *h = nullptr;
    QSlider *opacity = nullptr;
    std::atomic<bool> running{true};
    std::atomic<float> masterGain{1}, masterPeak{0};
    std::atomic<bool> levelVoices{false}, duckBed{false};
    std::atomic<float> bedGain{1};
    std::thread audioThread;
    QString projectPath;
    QHash<QString,qint64> backupTimes;
    bool collectionBusy = false;
    QString collectionStatus;
    std::shared_ptr<std::atomic<bool>> collectionCancelled = std::make_shared<std::atomic<bool>>(false);
    QPointer<QProcess> exportProcess;
    QString exportStatus, exportPath, exportState = "idle";

    Impl(MixerWidget *widget, app::VersusApp *appCore) : q(widget), core(appCore) {
        projectPath = showFileAccess().path();
        buildUi();
        recordingRecovery.load(projectPath);updateRecoveryUi();
        if (!load(projectPath) && QFileInfo::exists(projectPath)) {
            // Preserve a damaged/unrecognized show before autosave creates a fresh one.
            const auto backup = projectPath+".recovery-"+newId();
            if (!QFile::copy(projectPath, backup)) projectPath += ".recovered.mixer.json";
            message("The previous show could not be loaded. Its original file has been preserved.");
        }
        if (scenes.empty()) {
            auto slate = std::make_shared<Source>();
            slate->name = "Starting soon"; slate->kind = "title"; slate->locator = "Starting soon";
            sources.push_back(slate); startSource(slate);
            Scene opening; opening.name = "Opening"; opening.layers.push_back({slate->id}); scenes.push_back(opening);
            Scene main; main.name = "Main"; scenes.push_back(main);
            auto breakTitle = std::make_shared<Source>();
            breakTitle->name = "Be right back"; breakTitle->kind = "title"; breakTitle->locator = "Be right back";
            sources.push_back(breakTitle); startSource(breakTitle);
            Scene pause; pause.name = "Break"; pause.layers.push_back({breakTitle->id}); scenes.push_back(pause);
        }
        selectedScene = 0; program = scenes[0];
        rebuild(); updateAudioRouting(); updateModeUi();
        configureHotkeys(false);
        saveTimer.setSingleShot(true);
        QObject::connect(&saveTimer, &QTimer::timeout, q, [this] { save(projectPath); });
        videoTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&videoTimer, &QTimer::timeout, q, [this] { render(); });
        videoTimer.start(1000/canvasFps);
        remember();
        healthClock.start();
        audioThread = std::thread([this] { mixAudio(); });
    }
    ~Impl() {
        shutdown();
    }
    void shutdown() {
        encoderCheck.cancel();
        globalHotkeys.clear();
        if (!running.exchange(false)) return;
        *collectionCancelled = true;
        if (exportProcess) {
            QObject::disconnect(exportProcess,nullptr,q,nullptr);
            exportProcess->kill(); exportProcess->waitForFinished(1000);
            delete exportProcess.data(); exportProcess = nullptr;
        }
        videoTimer.stop(); saveTimer.stop(); save(projectPath);
        if (audioThread.joinable()) audioThread.join();
        recorder.stop();
        memoryRecorder.stop();
        clipWriter.waitForFinished();
        for (const auto &iso : recordingPlan.load()->isos) iso.recorder->stop();
        finishRecordingRecovery();
        for (const auto &item : sources) { if (auto output = item->guestReturn.exchange({})) QThreadPool::globalInstance()->start([output] { output->stop(); }); stopSource(item); }
        delete outputView.data();
        delete chatDock.data();
        delete liteDock.data();
        delete talkback.data();
        sources.clear();
    }
    Scene &preview() { return scenes[static_cast<size_t>(selectedScene)]; }
    std::shared_ptr<Source> source(const QString &id) {
        for (const auto &item : sources) if (item->id == id) return item;
        return {};
    }
    Layer *selectedLayer() {
        for (auto &layer : preview().layers) if (layer.source == selectedSource) return &layer;
        return nullptr;
    }
    bool canvasEditable(const Layer &layer) {
        if ((!studioMode && privateBreak) || layer.locked || !layer.visible || layer.opacity <= 0) return false;
        const auto item = source(layer.source);
        return item && item->hasVideo() && (studioMode || item->admitted);
    }
    QRectF canvasSelection() {
        const auto *layer = selectedLayer();
        return layer && canvasEditable(*layer) ? layer->rect : QRectF();
    }
    void changed() {
        if (loading) return;
        if (!studioMode && !scenes.empty()) {
            program = preview(); fading = false;
            updateAudioRouting();
        }
        saveTimer.start(500);
        if (stagedCue>=0 && (!studioMode || preview().id!=cues[stagedCue].toObject()["scene"].toString())) stagedCue=-1;
        if (!studioMode && currentCue>=0 && program.id!=cues[currentCue].toObject()["scene"].toString()) currentCue=-1;
        if (!draggingLayer) remember();
    }
    void remember() {
        if (loading || restoring || scenes.empty()) return;
        if (!history.empty() && history[historyIndex].scenes == scenes && history[historyIndex].sources == sources && history[historyIndex].cues == cues) return;
        if (auto *row = sceneList->item(selectedScene)) row->setIcon(sceneDiagram(preview()));
        if (!history.empty()) history.resize(historyIndex+1);
        history.push_back({scenes, sources, selectedScene, selectedSource, cues});
        if (history.size() > 65) history.erase(history.begin());
        historyIndex = history.size()-1;
        if (undoButton) undoButton->setEnabled(historyIndex > 0);
        if (redoButton) redoButton->setEnabled(false);
    }
    void undo(bool redo) {
        if (history.empty() || (!redo && historyIndex == 0) || (redo && historyIndex+1 >= history.size())) return;
        historyIndex = redo ? historyIndex+1 : historyIndex-1;
        const auto state = history[historyIndex]; restoring = true;
        for (const auto &item : sources) if (std::find(state.sources.begin(), state.sources.end(), item) == state.sources.end()) {
            if (auto output = item->guestReturn.exchange({})) QThreadPool::globalInstance()->start([output] { output->stop(); });
            stopSource(item);
        }
        const auto old = sources;
        { std::lock_guard lock(sourcesMutex); sources = state.sources; }
        for (const auto &item : sources) if (std::find(old.begin(), old.end(), item) == old.end()) startSource(item);
        if (cues!=state.cues) replaceCues(state.cues);
        scenes = state.scenes; selectedScene = std::clamp(state.selectedScene, 0, int(scenes.size())-1); selectedSource = state.selectedSource;
        // An undo must never leave Program holding references to deleted sources.
        if (studioMode) for (auto &layer : program.layers) if (!source(layer.source)) layer.visible = false;
        rebuild(); changed(); updateAudioRouting(); refreshGuestReturns(); restoring = false;
        undoButton->setEnabled(historyIndex > 0); redoButton->setEnabled(historyIndex+1 < history.size());
    }
    bool recordingBusy() const {
        if (recorder.busy()) return true;
        for (const auto &iso : recordingPlan.load()->isos) if (iso.recorder->busy()) return true;
        return false;
    }
    bool recordingActive() const {
        if (recorder.active()) return true;
        for (const auto &iso : recordingPlan.load()->isos) if (iso.recorder->active()) return true;
        return false;
    }
    void stopRecording() {
        recorder.requestStop(); for (const auto &iso : recordingPlan.load()->isos) iso.recorder->requestStop();
    }
    QStringList pendingRecovery() const {
        auto pending = recordingRecovery.pending();
        for (const auto &path : currentRecordingPaths) pending.removeAll(path);
        return pending;
    }
    void updateRecoveryUi() {
        const auto pending = pendingRecovery();
        recoveryBanner->setVisible(!pending.isEmpty());
        if (pending.isEmpty()) return;
        recoveryLabel->setText(studioText("A recording may be unfinished:")+" "+QFileInfo(pending.first()).fileName()+
            (pending.size()>1 ? QString(" (+%1)").arg(pending.size()-1) : QString())+". "+studioText("Recover an MP4 copy; the original is kept."));
        recoverRecording->setProperty("recordingPath",pending.first());
        recoverRecording->setEnabled(!exportProcess);
    }
    void finishRecordingRecovery() {
        if (currentRecordingPaths.isEmpty() || recordingBusy()) return;
        QStringList finished;
        if (recorder.saved()) finished.append(recorder.path());
        for (const auto &iso:recordingPlan.load()->isos)
            if (iso.recorder->saved()) finished.append(iso.recorder->path());
        recordingRecovery.writersStopped(currentRecordingPaths, finished);
        currentRecordingPaths.clear();
        updateRecoveryUi();
    }
    void exportRecordingDialog(const QString &input) {
        const auto info=QFileInfo(input);auto suggestion=info.absolutePath()+"/"+info.completeBaseName()+".mp4";
        for (int n=1;QFileInfo::exists(suggestion);++n) suggestion=info.absolutePath()+"/"+info.completeBaseName()+QString("-recovered-%1.mp4").arg(n);
        const auto output=QFileDialog::getSaveFileName(q,"Export MP4 (original recording preserved)",suggestion,"MP4 video (*.mp4)");
        if (output.isEmpty()) return;
        const auto error=exportRecording(input,output.endsWith(".mp4",Qt::CaseInsensitive)?output:output+".mp4");
        if (!error.isEmpty()) message(error);
    }
    QString prepareTracks(const QStringList &audioIds, const QStringList &isoIds, RecordingPlan &plan, QStringList &names) {
        if (audioIds.size() > 16 || isoIds.size() > 4) return "Choose at most 16 separate audio tracks and four separate video recordings.";
        for (const auto &id : audioIds) {
            auto item = source(id); int channel=-1;
            if (!item) for (const auto &candidate:sources) if (candidate->inputChannels==6)
                for (int n=0;n<6;++n) if (candidate->channelKey(n)==id) { item=candidate;channel=n; }
            if (!item || !item->hasAudio() || plan.audioIds.contains(id)) return "Choose unique existing audio sources or input channels.";
            plan.audioIds.append(id);plan.audioRoutes.push_back({item->id,channel});
            names.append(channel<0 ? item->name : item->name+QString(" - Input %1").arg(channel+1));
        }
        for (const auto &id : isoIds) {
            auto item = source(id); if (!item || !item->hasVideo()) return "Choose existing video sources for separate recordings.";
            if (std::any_of(plan.isos.begin(),plan.isos.end(),[&](const auto &iso) { return iso.id == id; })) return "Choose each video source once.";
            QSize size; { std::lock_guard lock(item->imageMutex); size = item->image.size(); }
            if (size.isEmpty()) size = QSize(Width,Height);
            size = QSize(std::max(2,size.width()/2*2),std::max(2,size.height()/2*2));
            plan.isos.push_back({id,std::make_shared<ProgramRecorder>(),size});
        }
        return {};
    }
    int64_t recordingSecondsLeft() const {
        const auto plan=recordingPlan.load();
        const auto available=recorder.availableBytes();
        if (available<0 || plan->diskKbps<=0) return -1;
        return std::max<int64_t>(0,available-ProgramRecorder::diskReserve)/(125LL*plan->diskKbps);
    }
    QString startRecording(const QString &path, const QStringList &audioIds, const QStringList &isoIds) {
        if (recordingBusy()) return "Recording is already active or finalizing.";
        output::Config config;
        config.protocol = output::Protocol::Recording;
        config.url = path.toStdString();
        if (const auto error = output::validateConfig(config); !error.empty()) return QString::fromStdString(error);
        auto plan = std::make_shared<RecordingPlan>(); QStringList names;
        const auto trackError = prepareTracks(audioIds, isoIds, *plan, names);
        if (!trackError.isEmpty()) return trackError;
        auto isoPath = [&](const QString &id) { return QFileInfo(path).absoluteDir().filePath(QFileInfo(path).completeBaseName()+"-source-"+id+".mkv"); };
        for (const auto &iso : plan->isos) if (QFileInfo::exists(isoPath(iso.id))) return "A separate source recording already exists. Choose a new recording name.";
        plan->diskKbps=ProgramRecorder::diskRate(Width,Height,canvasFps,names.size());
        for(const auto &iso:plan->isos)
            plan->diskKbps+=ProgramRecorder::diskRate(iso.size.width(),iso.size.height(),canvasFps);
        const auto available=ProgramRecorder::freeBytes(path);
        if (available>=0 && available<=ProgramRecorder::diskReserve)
            return "Less than 128 MB of usable disk space. Free space or choose a different folder.";
        finishRecordingRecovery();
        QStringList paths{QFileInfo(path).absoluteFilePath()};
        for (const auto &iso:plan->isos) paths.append(isoPath(iso.id));
        if (!recordingRecovery.begin(paths)) return "Could not save recording recovery details. Save the show in a writable folder and try again.";
        // Publish the immutable mapping before audio begins. Missing/removed
        // sources retain a silent track instead of changing track identity.
        const auto previousPlan = recordingPlan.exchange(plan);
        if (!recorder.start(path,Width,Height,canvasFps,names,recordMode)) {
            recordingPlan.store(previousPlan);
            recordingRecovery.writersStopped(paths, paths);
            return recorder.status();
        }
        rehearsalTake = false;
        recordClock.restart();
        lastAudioNames=names;
        currentRecordingPaths=paths;updateRecoveryUi();
        for (const auto &iso : plan->isos) iso.recorder->start(isoPath(iso.id),iso.size.width(),iso.size.height(),canvasFps);
        return {};
    }
    static QString elapsedLabel(const QElapsedTimer &timer) {
        return durationLabel(timer.isValid()?timer.elapsed():0);
    }
    static QString durationLabel(qint64 milliseconds) {
        const qint64 secs=milliseconds/1000;
        return QString("%1:%2:%3").arg(secs/3600,2,10,QChar('0')).arg((secs/60)%60,2,10,QChar('0')).arg(secs%60,2,10,QChar('0'));
    }
    QString recordingCounters() const {
        const auto startup=recorder.startupReplaced();
        const auto dropped=recorder.dropped();
        auto text=studioText(" · %1 dropped · %2 repeated").arg(dropped>=startup?dropped-startup:0).arg(recorder.repeated());
        if(startup)text+=studioText(" · %1 replaced during startup").arg(startup);
        return text;
    }
    static QLabel *note(QVBoxLayout *box,const QString &text) {
        auto *label=new QLabel(text);
        label->setTextFormat(Qt::PlainText);label->setWordWrap(true);box->addWidget(label);
        return label;
    }
    void showRecordingSummary() {
        if (recordingBusy()) { message(studioText("Wait for the recording to finish.")); return; }
        finishRecordingRecovery();
        QDialog dialog(q);
        dialog.setWindowTitle(studioText("Last recording"));
        auto *box=new QVBoxLayout(&dialog);
        const auto path=recordingRecovery.lastPath();
        const bool current=!path.isEmpty() && QFileInfo(path)==QFileInfo(recorder.path());
        auto *files=new QComboBox(&dialog);
        files->setAccessibleName(studioText("Recording file")); files->setObjectName("recordingFilesList");
        files->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        if (!path.isEmpty()) files->addItem(studioText("Program")+" · "+QFileInfo(path).fileName(),path);
        if (current) {
            for (const auto &iso : recordingPlan.load()->isos) {
                const auto item=source(iso.id);
                files->addItem((item?item->name:studioText("Separate video"))+" · "+QFileInfo(iso.recorder->path()).fileName(),iso.recorder->path());
            }
        }
        for(const auto &file:recordingRecovery.pending())
            if(files->findData(file)<0) files->addItem(studioText("Recovery")+" · "+QFileInfo(file).fileName(),file);
        box->addWidget(files);
        auto *description=note(box,{});
        description->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);
        auto *preview=new QLabel(&dialog);preview->setAlignment(Qt::AlignCenter);
        preview->setObjectName("recordingPreview");preview->setFixedSize(448,252);
        preview->setStyleSheet("background:#090f16; color:#bfd5e7;");box->addWidget(preview,0,Qt::AlignCenter);
        auto *row=new QHBoxLayout; box->addLayout(row);
        auto *play=button("Preview video","previewRecording",row,&dialog);
        auto *player=button("Open in player","playRecording",row,&dialog);
        auto *folder=button("Folder","recordingFolder",row,&dialog);
        auto *mp4=button("Export MP4","summaryExport",row,&dialog);
        auto *feedback=note(box,{});
        QProcess playback;
        playback.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args){args->flags|=CREATE_NO_WINDOW;});
        QByteArray frames;
        QObject::connect(&playback,&QProcess::readyReadStandardOutput,&dialog,[&]{
            frames+=playback.readAllStandardOutput();
            constexpr int bytes=448*252*3;
            if (frames.size()<bytes) return;
            const int used=int(frames.size()/bytes)*bytes;
            preview->setPixmap(QPixmap::fromImage(QImage(reinterpret_cast<const uchar*>(frames.constData()+used-bytes),448,252,QImage::Format_RGB888).copy()));
            frames.remove(0,used);
        });
        const auto update=[&] {
            const auto file=files->currentData().toString();
            const QFileInfo info(file);
            const bool available=info.isFile() && info.suffix().compare("mkv",Qt::CaseInsensitive)==0;
            QString text=files->count()?QDir::toNativeSeparators(file):studioText("No recording yet. Start a rehearsal from Setup.");
            if (available) {
                text+="\n"+QString::number(info.size()/1048576.0,'f',1)+" MB";
                if (recordingRecovery.pending().contains(file)) text+=studioText(" · Unfinished. Export a recovery copy.");
                else if (file==path && current) {
                    text+=" · "+durationLabel(recorder.durationMs())+recordingCounters();
                    text+="\n"+studioText("Audio tracks · Program");
                    if(!lastAudioNames.isEmpty()) text+=" · "+lastAudioNames.join(" · ");
                }
            } else if(files->count()) text+="\n"+studioText("Recording unavailable");
            description->setText(text);
            preview->setText(studioText("Private, silent preview"));
            play->setEnabled(available);player->setEnabled(available);folder->setEnabled(available);
            mp4->setEnabled(available && !exportProcess);
        };
        QObject::connect(files,&QComboBox::currentIndexChanged,&dialog,update);
        QObject::connect(play,&QPushButton::clicked,&dialog,[&] {
            if (playback.state()!=QProcess::NotRunning) {playback.kill();return;}
            frames.clear(); files->setEnabled(false);play->setText(studioText("Stop preview"));
            const auto file=files->currentData().toString();
            playback.start(QString::fromStdString(video::VideoEncoder::resolveFfmpegPath()),
                {"-nostdin","-v","error","-re","-i",file,"-an","-vf","fps=12,scale=448:252:force_original_aspect_ratio=decrease,pad=448:252:(ow-iw)/2:(oh-ih)/2","-pix_fmt","rgb24","-f","rawvideo","pipe:1"});
        });
        const auto stopped=[&]{files->setEnabled(true);play->setText(studioText("Preview video"));};
        QObject::connect(&playback,&QProcess::finished,&dialog,[&](int code,QProcess::ExitStatus status) {
            stopped();
            if(status==QProcess::NormalExit && code) feedback->setText(studioText("Preview failed. Try the MP4 recovery option."));
        });
        QObject::connect(&playback,&QProcess::errorOccurred,&dialog,[&](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart){stopped();feedback->setText(studioText("Could not start the preview."));}
        });
        QObject::connect(player,&QPushButton::clicked,&dialog,[&]{QDesktopServices::openUrl(QUrl::fromLocalFile(files->currentData().toString()));});
        QObject::connect(folder,&QPushButton::clicked,&dialog,[&]{QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(files->currentData().toString()).absolutePath()));});
        QObject::connect(mp4,&QPushButton::clicked,&dialog,[&]{
            const auto file=files->currentData().toString();
            const QFileInfo info(file);
            const auto out=info.absolutePath()+"/"+info.completeBaseName()+".mp4";
            if(QFileInfo::exists(out)) exportRecordingDialog(file);
            else {const auto error=exportRecording(file,out); if(!error.isEmpty()){feedback->setText(error);return;}}
            if(exportProcess){dialog.accept();message(exportStatus);}
        });
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close);box->addWidget(close);
        QObject::connect(close,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        update();dialog.resize(550,460);dialog.exec();
        if(playback.state()!=QProcess::NotRunning){playback.kill();playback.waitForFinished(2000);}
    }
    void armReplay(bool enabled) {
        replayArmed=enabled;
        recorder.tap({});
        memoryRecorder.requestStop();
        replay.reset();
        if(enabled)clipStatus.clear();
        refreshReplay();
    }
    void refreshReplay() {
        // A new encoder has a new timeline and codec header. Never concatenate
        // packets from different generations when recording starts or stops.
        if(replayArmed && replay && replayShared!=recorder.active()) {
            recorder.tap({});
            memoryRecorder.requestStop();
            replay.reset();
        }
        if(replayArmed && !replay && !memoryRecorder.busy()) {
            replay=std::make_shared<ReplayBuffer>(QSize(Width,Height),canvasFps,replayLength);
            replayShared=recorder.active();
            if(replayShared)recorder.tap(replay);
            else memoryRecorder.start({},Width,Height,canvasFps,{},recordMode,replay);
        }
        if(replayArmed && replay && !replayShared && !memoryRecorder.busy()) {
            clipStatus=studioText("Replay stopped. ")+memoryRecorder.status();
            message(clipStatus);
            replay.reset();replayArmed=false;
        }
        const auto seconds=replay ? replay->seconds():0;
        replayButton->setText(replayArmed?studioText("Replay · %1s").arg(seconds):studioText("Replay"));
        replayButton->setChecked(replayArmed);
        saveClipButton->setVisible(replayArmed);
        saveClipButton->setEnabled(seconds>0 && !clipPending);
        recordEncoder->setEnabled(!recordingBusy() && !replayArmed);
    }
    QString saveClip(QString path={}) {
        if(!replayArmed || !replay || !replay->seconds())return studioText("Enable Replay and wait for video first.");
        if(clipPending)return studioText("Finish saving the previous clip first.");
        if(path.isEmpty())path=QDir(clipFolder).filePath("Studio clip "+QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss")+"-"+newId().left(6)+".mkv");
        const QFileInfo file(path);
        if(!file.isAbsolute() || file.suffix().toLower()!="mkv" || !file.dir().exists() || file.exists())
            return studioText("Choose a new MKV in an existing folder.");
        const auto end=replay->endTime();
        clipStatus=studioText("Saving replay…");
        message(clipStatus);
        // Keep the request exclusive until the UI has processed completion,
        // including the interval after the worker exits but before its signal.
        clipPending=true;
        clipWriter.setProperty("path",path);
        clipWriter.setFuture(QtConcurrent::run([buffer=replay,path,end]{return buffer->save(path,end);}));
        return {};
    }
    void showReplay() {
        QDialog dialog(q);dialog.setWindowTitle(studioText("Instant replay"));
        auto *box=new QVBoxLayout(&dialog);
        note(box,studioText("Capture recent Program video and sound in memory. Save clip writes an MKV from the nearest preceding keyframe. No clip goes on air automatically."));
        auto *length=new QComboBox;length->setObjectName("replayLength");
        for(int n:{15,30,60})length->addItem(studioText("Last %1 seconds").arg(n),n);
        length->setCurrentIndex(length->findData(replayLength));length->setEnabled(!replayArmed);box->addWidget(length);
        note(box,studioText("Up to 192 MiB of buffered media. Recording and replay share one encoder. Starting or stopping recording resets the replay history."));
        auto *folder=note(box,QDir::toNativeSeparators(clipFolder));
        auto *choose=button("Choose clip folder","clipFolder",box,&dialog);
        QObject::connect(choose,&QPushButton::clicked,&dialog,[&]{
            const auto path=QFileDialog::getExistingDirectory(&dialog,studioText("Clip folder"),clipFolder);
            if(!path.isEmpty()){clipFolder=path;folder->setText(QDir::toNativeSeparators(path));}
        });
        auto *state=note(box,{});
        auto *row=new QHBoxLayout;box->addLayout(row);
        auto *toggle=button(replayArmed?"Stop replay":"Start replay","armReplay",row,&dialog);
        auto *save=button("Save clip","clipNow",row,&dialog);
        auto *open=button("Last clip","lastClip",row,&dialog);
        QTimer timer;
        const auto update=[&]{
            save->setEnabled(replay && replay->seconds()>0 && !clipPending);
            open->setEnabled(!lastClip.isEmpty());
            toggle->setText(studioText(replayArmed?"Stop replay":"Start replay"));
            state->setText((replayArmed?studioText("Buffered %1s · ").arg(replay?replay->seconds():0)+(replayShared?recorder.encoder():memoryRecorder.encoder()):studioText("Replay off"))+"\n"+clipStatus);
        };
        QObject::connect(&timer,&QTimer::timeout,&dialog,update);timer.start(250);update();
        QObject::connect(toggle,&QPushButton::clicked,&dialog,[&]{
            if(!replayArmed && !chatPanel->confirmPracticeOutput())return;
            replayLength=length->currentData().toInt();
            armReplay(!replayArmed);dialog.accept();
        });
        QObject::connect(save,&QPushButton::clicked,&dialog,[&]{const auto error=saveClip();if(!error.isEmpty())clipStatus=error;});
        QObject::connect(open,&QPushButton::clicked,&dialog,[&]{QDesktopServices::openUrl(QUrl::fromLocalFile(lastClip));});
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close);box->addWidget(close);
        QObject::connect(close,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        dialog.resize(480,320);dialog.exec();
    }
    QJsonObject preflight() {
        QJsonArray issues;
        const auto warn=[&](const QString &code, const QString &text, const Source *item=nullptr) {
            QJsonObject row{{"code",code},{"message",item ? item->name+" · "+text : text}};
            if (item) row["source"]=item->id;
            issues.append(row);
        };
        const auto now=now100ns();
        bool picture=false;
        for (const auto &item:sources) {
            auto *s=item.get();
            const bool visible=s->hasVideo() && std::any_of(program.layers.begin(),program.layers.end(),
                [&](const auto &layer){return layer.source==s->id && layer.visible && layer.opacity>0;});
            const bool routed=s->hasAudio() && s->programAudio && (s->onProgram || !s->followsScene);
            if (!visible && !routed) continue;
            if (!s->admitted) {
                if (visible) warn("backstage",studioText("Still backstage. Check guest access before putting this guest on air."),s);
                continue;
            }
            picture |= visible;
            if (s->layoutPlaceholder) { warn("placeholder",studioText("Replace this slot with a source."),s); continue; }
            if (!s->error.isEmpty() || (s->media && !s->media->error().isEmpty())) {
                warn("source_error",studioText("Check the device or file, then reconnect."),s); continue;
            }
            if (s->starting) { warn("starting",studioText("Waiting for the source to start."),s); continue; }
            if (visible) {
                const auto last=s->lastFrame.load();
                const bool continuous=s->kind=="camera" || s->kind=="media" || s->kind=="spout" ||
                                      s->kind=="guest" || s->kind=="wireless";
                const auto video=s->guestVideo()["state"].toString();
                if (video=="waiting" || video=="interrupted")
                    warn("guest_video",studioText("No guest video. Check the camera or reconnect in Guests & slots."),s);
                else if (s->media && s->media->ended()) warn("ended",studioText("Clip ended. Restart it or switch scenes."),s);
                else if (!last && now-s->openedAt>30000000) {
                    std::lock_guard lock(s->imageMutex);
                    if (s->image.isNull()) warn("no_picture",studioText("No picture yet. Check the source connection."),s);
                } else if (continuous && last && !s->mediaPaused && now-last>30000000)
                    warn("stalled",studioText("No new frames for 3 seconds. Check playback or reconnect."),s);
            }
            if (!routed || privateBreak) continue;
            if (s->inputChannels==6 && s->receivedChannels>0 && s->receivedChannels<6)
                warn("channel_count",studioText("Fewer than six inputs. Choose stereo or check the audio device."),s);
            if (s->kind!="microphone") continue;
            if (s->muted || microphonesMuted || s->gain<=0)
                warn("mic_muted",studioText("Microphone muted or at zero gain. Check the mixer."),s);
            else if (now-std::max(s->openedAt,s->lastSignal.load())>50000000)
                warn("mic_quiet",studioText("No mic signal for 5 seconds. Speak and check the input meter."),s);
        }
        if (!picture) warn("no_video",studioText("No picture source on Program. Check the selected scene."));
        if (privateBreak) warn("private_break",studioText("Private break is on. Viewers see a silent slate."));
        else if (masterGain<=0) warn("master_muted",studioText("Master volume is zero. Raise it in Audio mixer."));
        if (chatPanel->engine.settings.practice) warn("practice",studioText("Practice chat is on. Turn it off before broadcasting."));
        if (!recorder.busy() && !recorder.saved() && !recorder.status().isEmpty())
            warn("recording_failed",studioText("Last recording failed. Check the folder and compare encoders."));
        const auto comparison=encoderCheck.state({Width,Height},canvasFps,streamBitrate());
        if (comparison["current"].toBool() && !comparison["busy"].toBool()) {
            if (comparison["state"]=="unavailable" || comparison["state"]=="failed")
                warn("encoder_check",studioText("No encoder passed both trials. Compare again at a smaller canvas size."));
            const auto mode=q->property("streamEncoder").toString();
            for (const auto &entry:comparison["results"].toArray()) {
                const auto option=entry.toObject();
                if (comparison["state"]=="complete" && option["mode"]==mode && !option["passed"].toBool())
                    warn("encoder_unreliable",studioText("The selected stream encoder failed a trial. Review Compare encoders."));
            }
        }
        const auto destination=q->property("destinationCheck").toString();
        if (!destination.isEmpty() && !q->property("outputBusy").toBool()) warn("destination",destination);
        return {{"program",program.id},{"issues",issues},{"ready",issues.isEmpty()}};
    }
    QJsonObject streamHealth() {
        return streamHealth(core->getOutputStatus(),core->getStreamMetrics());
    }
    QJsonObject streamHealth(const output::Status &out,const app::StreamMetrics &metrics) {
        QJsonArray alerts;
        const auto warn=[&](const QString &code, const QString &text, int index=0) {
            QJsonObject issue{{"code",code},{"message",text}};
            if (index) issue["index"]=index;
            alerts.append(issue);
        };
        int live=0, enabled=0;
        for (const auto &d:out.destinations) {
            if (!d.enabled) continue;
            ++enabled;
            if (d.state==output::State::Live) ++live;
        }
        for (int n=0;n<int(out.destinations.size());++n) {
            const auto &d=out.destinations[n];
            if (!d.enabled) continue;
            const auto label=studioText("Destination %1").arg(n+1)+" · ";
            if (d.state==output::State::Reconnecting)
                warn("reconnecting",label+studioText("Reconnecting automatically. Check the network or receiver."),n+1);
            else if (d.state==output::State::Error)
                warn("failed",label+(d.message.find("FFmpeg could not start")!=std::string::npos
                    ? studioText("Check the local FFmpeg installation, then retry this feed in Destinations.")
                    : studioText("Resolve the output error, then retry this feed in Destinations.")),n+1);
        }
        if (core->isLive()) {
            if (out.destinations.empty() && out.state==output::State::Reconnecting)
                warn("reconnecting",studioText("Reconnecting automatically. Check the receiver and network."));
            if (metrics.videoEncodeFailures>0)
                warn("encoder",studioText("Video encode failures detected. Check GPU load and compare encoders after the show."));
            if (metrics.videoFramesDropped>0)
                warn("drops",studioText("Dropped stream frames. Check upload capacity and encoder load."));
        }
        if (reducedMonitors && monitorRate->currentData()=="auto")
            warn("monitor_load",studioText("Studio reduced preview load. Check frame delivery in Health."));
        const auto remaining=recordingSecondsLeft();
        if (recordingBusy() && remaining>=0 && remaining<300)
            warn("disk",studioText("Less than 5 minutes of recording space estimated. Free space or finish recording."));
        return {{"alerts",alerts},{"enabled_destinations",enabled},{"live_destinations",live},
                {"monitor_policy",monitorRate->currentData().toString()},{"monitors_reduced",reducedMonitors},
                {"render_fps",renderFps},{"monitor_fps_limit",reducedMonitors?std::min(canvasFps,15):canvasFps},
                {"fps",core->isLive()?metrics.frameRate:0.0},{"video_kbps",core->isLive()?metrics.videoBitrateKbps:0.0},
                {"queued_bytes",qint64(out.queuedBytes)},{"reconnects",qint64(out.reconnects)},
                {"dropped_frames",qint64(metrics.videoFramesDropped)},{"encode_failures",qint64(metrics.videoEncodeFailures)}};
    }
    // Imported walls can have dozens of empty slots. Keep the actionable
    // checks and the mixer controls in view without discarding source names.
    class WarningList final : public QWidget {
        QLabel *summary = new QLabel;
        QPushButton *toggle = new QPushButton;
        QPlainTextEdit *details = new QPlainTextEdit;
        QJsonArray previous;
    public:
        explicit WarningList(QVBoxLayout *box) {
            box->addWidget(this);
            auto *layout=new QVBoxLayout(this);
            layout->setContentsMargins(0,0,0,0);
            summary->setTextFormat(Qt::PlainText);
            summary->setWordWrap(true);
            summary->setStyleSheet("color:#edc378");
            layout->addWidget(summary);
            toggle->setAutoDefault(false);
            toggle->setCheckable(true);
            layout->addWidget(toggle,0,Qt::AlignLeft);
            details->setReadOnly(true);
            details->setAccessibleName(studioText("All warnings"));
            details->setFixedHeight(details->fontMetrics().lineSpacing()*6+12);
            details->setTabChangesFocus(true);
            layout->addWidget(details);
            connect(toggle,&QPushButton::toggled,this,[this](bool expanded) {
                details->setVisible(expanded);
                updateButton();
            });
            details->hide();
            hide();
        }
        void expand() {
            if (!toggle->isHidden() && !toggle->isChecked()) toggle->click();
        }
        void updateButton() {
            toggle->setText(toggle->isChecked() ? studioText("Hide details")
                : studioText("Review all warnings (%1)").arg(previous.size()));
        }
        void setIssues(const QJsonArray &issues) {
            if (previous==issues) return;
            previous=issues;
            QStringList all, lines;
            QString firstSlot;
            int empty=0;
            for (const auto &issue:issues) {
                const auto row=issue.toObject();
                const auto message=row["message"].toString().simplified();
                all<<message;
                if (row["code"]=="placeholder") {
                    if (empty==0) firstSlot=message;
                    ++empty;
                } else lines<<message;
            }
            if (empty==1) lines<<firstSlot;
            else if (empty>1) lines<<studioText("%1 empty slots on Program. Assign pictures in Guests & slots.").arg(empty);
            const bool grouped=empty>1 || lines.size()>4;
            summary->setText(lines.mid(0,4).join("\n"));
            if (!grouped) toggle->setChecked(false);
            toggle->setVisible(grouped);
            updateButton();
            details->setPlainText(grouped ? all.join("\n") : QString());
            setVisible(!issues.isEmpty());
        }
    };
    void showHealth(QImage *snapshot=nullptr, bool expandWarnings=false) {
        QDialog dialog(q);dialog.setWindowTitle(studioText("Stream health"));
        auto *box=new QVBoxLayout(&dialog);
        auto *heading=note(box,{});heading->setStyleSheet("font-size:18px;font-weight:600");
        auto *stats=note(box,{});stats->setObjectName("healthStats");
        auto *action=new WarningList(box);
        auto *feeds=note(box,{});
        auto *local=note(box,{});
        auto *sourcesInfo=note(box,{});
        auto *manage=button("Manage destinations","healthDestinations",box,&dialog);
        QObject::connect(manage,&QPushButton::clicked,&dialog,[this]{showDestinations();});
        QTimer timer;
        const auto update=[&] {
            const auto out=core->getOutputStatus();
            const auto metrics=core->getStreamMetrics();
            const bool active=core->isLive();
            auto alerts=streamHealth(out,metrics)["alerts"].toArray();
            const auto checks=preflight()["issues"].toArray();
            for (const auto &issue:checks) if (active || issue.toObject()["code"]!="destination") alerts.append(issue);
            action->setIssues(alerts);
            heading->setText(active ? q->property("destination").toString()+"   "+elapsedLabel(liveClock) : studioText("Off air"));
            stats->setText(active ? QString("%1 × %2   ·   %3 fps   ·   %4 kbps video\n%5   ·   %6 dropped   ·   %7 encode failures")
               .arg(Width).arg(Height).arg(metrics.frameRate,0,'f',1).arg(qRound(metrics.videoBitrateKbps))
               .arg(QString::fromStdString(core->getVideoEncoderName())).arg(metrics.videoFramesDropped).arg(metrics.videoEncodeFailures)
               : studioText("Program · %1 × %2 at %3 fps").arg(Width).arg(Height).arg(canvasFps));
            QStringList lines;
            if(active) {
                lines<<QString::fromStdString(out.message);
                lines<<studioText("Queued %1 KB · Reconnects %2").arg(out.queuedBytes/1024).arg(out.reconnects);
                for(const auto &d:out.destinations)lines<<QString::fromStdString(d.message);
                const auto why=QString::fromStdString(core->getVideoEncoderFallbackReason());
                if(!why.isEmpty())lines<<why;
            } else if(!lastOutputError.isEmpty())lines<<lastOutputError;
            if (reducedMonitors) lines<<studioText("Studio monitors limited to 15 fps. Program settings unchanged.");
            manage->setVisible(out.destinations.size()==2);
            feeds->setText(lines.join("\n"));
            const auto recordingInfo=recordingBusy()?recordingStatus->text()+"\n"+recorder.encoder()+recordingCounters():studioText("Recording off");
            local->setText(recordingInfo+"\n"+
                (replayArmed?studioText("Replay · %1s ready").arg(replay?replay->seconds():0):studioText("Replay off"))+"   "+clipStatus);
            lines.clear();
            for(const auto &s:sources)if(!s->error.isEmpty() || s->starting)lines<<s->name+" · "+(s->starting?studioText("Starting"):s->error.left(90));
            const auto chat=chatPanel->state();
            lines<<studioText("Chat · %1 comments · %2 waiting").arg(chat["count"].toInt()).arg(chat["pending_comments"].toInt());
            sourcesInfo->setText(lines.mid(0,6).join("\n"));
        };
        QObject::connect(&timer,&QTimer::timeout,&dialog,update);timer.start(500);update();
        box->addStretch(1);
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close);box->addWidget(close);
        QObject::connect(close,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        dialog.resize(620,420);
        if (snapshot) {
            if (expandWarnings) action->expand();
            *snapshot=dialog.grab().toImage();
            return;
        }
        dialog.exec();
    }
    void compareEncoders() {
        if (core->isLive() || q->property("outputBusy").toBool() || recordingBusy() || replayArmed) {
            message(studioText("Stop streaming, recording and replay before comparing encoders."));return;
        }
        emit q->encoderCheckRequested();
    }
    void showDestinations() {
        QDialog dialog(q);dialog.setWindowTitle(studioText("Destinations"));
        auto *box=new QVBoxLayout(&dialog);
        note(box,studioText("Both outputs share one H.264 picture and the same audio mix. Stop output ends both feeds."));
        std::array<QLabel*,2> info;
        std::array<QPushButton*,2> toggle;
        for (int n=0;n<2;++n) {
            info[n]=note(box,{});
            toggle[n]=button("Stop destination",QString("toggleDestination%1").arg(n+1),box,&dialog);
            QObject::connect(toggle[n],&QPushButton::clicked,&dialog,[&,n]{
                core->setDestinationEnabled(n,toggle[n]->property("enableDestination").toBool());
            });
        }
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close);box->addWidget(close);
        QObject::connect(close,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        QTimer timer;
        const auto update=[&] {
            const auto d=core->getOutputStatus().destinations;
            if (d.size()!=2) {dialog.reject();return;}
            for(int n=0;n<2;++n) {
                const auto counts=studioText("Reconnects %1 · Video packets %2").arg(d[n].reconnects).arg(d[n].videoPackets);
                info[n]->setText(QString("%1. %2\n%3 · %4").arg(n+1).arg(QString::fromStdString(d[n].label),
                    QString::fromStdString(d[n].message),counts));
                const bool failed=d[n].state==output::State::Error;
                toggle[n]->setText(studioText(failed?"Retry destination %1":d[n].enabled?"Stop destination %1":"Restart destination %1").arg(n+1));
                toggle[n]->setProperty("enableDestination",failed || !d[n].enabled);
                toggle[n]->setAccessibleName(toggle[n]->text());
                toggle[n]->setEnabled(failed || (d[n].enabled ? d[1-n].enabled && d[1-n].state!=output::State::Error
                                                              : d[n].state==output::State::Stopped));
            }
        };
        QObject::connect(&timer,&QTimer::timeout,&dialog,update);timer.start(300);update();
        dialog.resize(470,260); dialog.exec();
    }
    void recordingOptions() {
        if (recordingBusy()) { message("Stop recording before changing its tracks."); return; }
        QDialog dialog(q); dialog.setWindowTitle(studioText("Recording tracks")); auto *layout = new QVBoxLayout(&dialog);
        auto *note = new QLabel(studioText("Program is always recorded. Add up to 16 named audio tracks inside its MKV and four separate source MKVs. Selected sources record even off-screen. Mute, On air, Backstage and Private break still protect audio; Backstage and Private break hide separate video. Extra videos each require an encoder."),&dialog);
        note->setWordWrap(true); layout->addWidget(note);
        auto *scroll = new QScrollArea(&dialog); scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::StyledPanel);
        auto *contents = new QWidget; auto *form = new QFormLayout(contents); scroll->setWidget(contents); layout->addWidget(scroll);
        std::vector<std::pair<QString,QCheckBox*>> audio,video;
        for (const auto &item : sources) {
            if (item->hasAudio()) { auto *check = new QCheckBox(studioText("Separate audio track")); check->setObjectName("record_audio_"+item->id); check->setAccessibleName(item->name+" separate audio track"); check->setChecked(recordAudioSources.contains(item->id)); form->addRow(item->name,check); audio.emplace_back(item->id,check); }
            if (item->inputChannels==6) for (int n=0;n<6;++n) {
                const auto key=item->channelKey(n);auto *check=new QCheckBox(studioText("Separate input track"));
                check->setObjectName("record_audio_"+key);check->setAccessibleName(item->name+QString(" input %1 separate audio track").arg(n+1));
                check->setChecked(recordAudioSources.contains(key));form->addRow(item->name+QString(" - Input %1").arg(n+1),check);audio.emplace_back(key,check);
            }
            if (item->hasVideo()) { auto *check = new QCheckBox(studioText("Separate video file")); check->setObjectName("record_video_"+item->id); check->setAccessibleName(item->name+" separate video file"); check->setChecked(recordIsoSources.contains(item->id)); form->addRow(item->name,check); video.emplace_back(item->id,check); }
        }
        auto *feedback = new QLabel(&dialog); layout->addWidget(feedback);
        QDialogButtonBox buttons(QDialogButtonBox::Save|QDialogButtonBox::Cancel); layout->addWidget(&buttons);
        QObject::connect(&buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        QObject::connect(&buttons,&QDialogButtonBox::accepted,&dialog,[&] {
            QStringList a,v; for (const auto &[id,check] : audio) if (check->isChecked()) a.append(id); for (const auto &[id,check] : video) if (check->isChecked()) v.append(id);
            if (a.size()>16 || v.size()>4) { feedback->setText(studioText("Choose at most 16 audio tracks and four video files.")); return; }
            recordAudioSources=a; recordIsoSources=v; changed(); dialog.accept();
        });
        dialog.resize(540,480); dialog.exec();
    }
    void record() {
        if (recordingActive()) { stopRecording(); return; }
        if (recordingBusy()) return;
        if (!chatPanel->confirmPracticeOutput()) return;
        const auto path = QFileDialog::getSaveFileName(q, "Record Program", QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)+"/Desktop Studio recording.mkv", "Matroska video (*.mkv)");
        if (path.isEmpty()) return;
        const auto error = startRecording(path.endsWith(".mkv", Qt::CaseInsensitive) ? path : path+".mkv",recordAudioSources,recordIsoSources);
        if (!error.isEmpty()) message(error);
    }
    QString exportRecording(const QString &input, const QString &output) {
        if (exportProcess) return "A recording export is already running.";
        // File identity matters on Windows, where case variants can name the
        // same open recording. Do not retire a live writer's recovery entry.
        const QFileInfo file(input);
        if (recorder.busy() && file == QFileInfo(recorder.path())) return "Stop recording before exporting this file.";
        for (const auto &iso : recordingPlan.load()->isos)
            if (iso.recorder->busy() && file == QFileInfo(iso.recorder->path())) return "Stop recording before exporting this file.";
        if (!file.isAbsolute() || !file.isFile() || !input.endsWith(".mkv",Qt::CaseInsensitive)) return "Choose an existing absolute MKV recording path.";
        if (!QFileInfo(output).isAbsolute() || !output.endsWith(".mp4",Qt::CaseInsensitive) || QFileInfo::exists(output)) return "Choose a new absolute MP4 path; existing files are never overwritten.";
        const auto ffmpeg = QString::fromStdString(video::VideoEncoder::resolveFfmpegPath(""));
        if (ffmpeg.isEmpty()) return "FFmpeg is unavailable.";
        // Hold a read-only share until remux completes. This also catches
        // open writers in other Studio instances and other names for a file.
        const auto native = QDir::toNativeSeparators(file.absoluteFilePath()).toStdWString();
        const auto handle = CreateFileW(native.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return GetLastError() == ERROR_SHARING_VIOLATION ? "Stop recording before exporting this file."
                                                           : "Could not open the recording for export.";
        const std::shared_ptr<void> inputGuard(handle, CloseHandle);
        auto job = std::shared_ptr<void>(CreateJobObjectW(nullptr,nullptr),[](void *handle) { if (handle) CloseHandle(handle); });
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&limits,sizeof(limits))) return "Could not isolate the MP4 export process.";
        auto *process = new QProcess(q); exportProcess = process; exportPath = output; exportState = "exporting"; exportStatus = "Exporting MP4...";
        process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) { args->flags |= CREATE_NO_WINDOW; });
        QObject::connect(process,&QProcess::started,q,[this,process,job] {
            const auto child = OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE,FALSE,DWORD(process->processId()));
            const bool isolated = child && AssignProcessToJobObject(job.get(),child);
            if (child) CloseHandle(child);
            if (!isolated) { process->kill(); message("Could not isolate the MP4 export process. Original recording preserved."); }
        });
        process->setProcessChannelMode(QProcess::MergedChannels);
        QObject::connect(process, &QProcess::readyRead, q, [process] { process->readAll(); });
        QObject::connect(process, &QProcess::errorOccurred, q, [this,process](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            exportState = "failed";
            exportStatus = "Could not start MP4 export. Original recording preserved."; message(exportStatus); exportProcess = nullptr; process->deleteLater();updateRecoveryUi();
        });
        const auto recoveryShow=projectPath;
        QObject::connect(process, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), q, [this,process,input,recoveryShow,inputGuard](int code,QProcess::ExitStatus status) {
            const bool saved = code == 0 && status == QProcess::NormalExit && QFileInfo(exportPath).size() > 0;
            exportState = saved ? "succeeded" : "failed";
            exportStatus = saved ? "MP4 saved: "+QFileInfo(exportPath).fileName() : "MP4 export failed. Original recording preserved; choose a new filename to retry.";
            if (saved) {
                if (projectPath == recoveryShow) recordingRecovery.finished({input});
                else if (auto lease = showFileAccess().reserve(recoveryShow); lease.allowed) {
                    RecordingRecovery previousShow;
                    previousShow.load(recoveryShow);
                    previousShow.finished({input});
                }
            }
            message(exportStatus); exportProcess = nullptr; process->deleteLater();
            updateRecoveryUi();
        });
        process->setProgram(ffmpeg); process->setArguments({"-nostdin","-hide_banner","-loglevel","error","-n","-i",input,"-map","0:v:0","-map","0:a?","-c","copy","-movflags","+faststart",output}); process->start();
        updateRecoveryUi();message(exportStatus); return {};
    }
    void updateModeUi() {
        audioBox->setMinimumWidth(180);
        audioBox->show();
        programPanel->setVisible(studioMode);
        takeButton->setVisible(studioMode); fadeButton->setVisible(studioMode);
        sourceBox->setTitle(studioText("Sources"));
        sourceBox->setToolTip(studioMode?studioText("Checked sources appear in Preview. Take to update Program."):studioText("Checked sources appear in output immediately."));
        previewView->setAccessibleName(studioMode ? "Preview canvas" : "Output canvas - edits go live");
    }
    void message(const QString &text) {
        if (status->text() == text) return;
        status->setText(text);
        announce(status, text);
    }

    QStringList hotkeyNames() const {
        QStringList names{"Private break", "Mute microphones", "Take / Cut", "Hold private talkback"};
        for (int n=1; n<=9; ++n) names << QString("Scene %1 (Preview in Studio mode)").arg(n);
        names<<"Save replay clip"<<"Hide comment"<<"Preview next saved comment"<<"Show selected comment";
        return names;
    }
    void configureHotkeys(bool dialog) {
        const auto names = hotkeyNames();
        if (hotkeyKeys.isEmpty()) {
            hotkeyKeys = {"Ctrl+Alt+B", "Ctrl+Alt+M", "Ctrl+Alt+Return", "Ctrl+Alt+T"};
            for (int n=1; n<=9; ++n) hotkeyKeys << QString("Ctrl+Alt+%1").arg(n);
            hotkeyKeys<<"Ctrl+Alt+R"<<"Ctrl+Alt+H"<<"Ctrl+Alt+N"<<"Ctrl+Alt+S";
            if (qApp->property("studioShow").toString().isEmpty()) {
                QSettings settings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer");
                hotkeysEnabled = settings.value("mixer/globalHotkeys", false).toBool();
                const auto saved = settings.value("mixer/globalHotkeyKeys").toStringList();
                if(saved.size()==13 || saved.size()==hotkeyKeys.size()) {
                    for(int n=0;n<hotkeyKeys.size();++n)hotkeyKeys[n]=saved.value(n);
                }
            }
        }
        auto apply = [this, names]() {
            globalHotkeys.clear(); QStringList errors;
            if (hotkeysEnabled) for (int n=0; n<hotkeyKeys.size(); ++n) {
                const auto error = globalHotkeys.add(n, QKeySequence(hotkeyKeys[n]), [this,n](bool pressed) {
                    if (n == 3) { heldTalkback = pressed; return; }
                    if (!pressed || !running) return;
                    if (n == 0) breakButton->toggle();
                    else if (n == 1) microphonesButton->toggle();
                    else if (n == 2) { if (studioMode) takeScene(false); }
                    else if(n==13){const auto error=saveClip();if(!error.isEmpty())message(error);}
                    else if(n==14)chatPanel->hideComment();
                    else if(n==15)chatPanel->nextSaved();
                    else if(n==16)chatPanel->command({{"command","chat.show"}});
                    else if (n-4 < int(scenes.size())) sceneList->setCurrentRow(n-4);
                });
                if (!error.isEmpty()) errors << names[n]+": "+error;
            }
            // Apply all-or-none so a conflict cannot silently disable a safety key.
            if (!errors.isEmpty()) { globalHotkeys.clear(); hotkeysEnabled = false; }
            return errors.join('\n');
        };
        if (!dialog) { const auto error = apply(); if (!error.isEmpty()) message("Global hotkeys disabled: "+error); return; }
        QDialog window(q); window.setWindowTitle(studioText("Global hotkeys"));
        auto *outer=new QVBoxLayout(&window);
        auto *list=new QScrollArea(&window);list->setWidgetResizable(true);
        auto *content=new QWidget;auto *form = new QFormLayout(content);
        list->setWidget(content);outer->addWidget(list);window.resize(540,480);
        note(outer,studioText("Stream Deck · Add System → Hotkey and enter a shortcut above. Enable global shortcuts for use outside Studio."));
        QCheckBox enabled(studioText("Enable shortcuts while other applications have focus")); enabled.setObjectName("globalHotkeysEnabled"); enabled.setChecked(hotkeysEnabled); form->addRow(&enabled);
        std::vector<QKeySequenceEdit*> editors;
        for (int n=0; n<names.size(); ++n) {
            auto *edit = new QKeySequenceEdit(QKeySequence(hotkeyKeys[n]), &window);
            edit->setMaximumSequenceLength(1); edit->setObjectName(QString("globalHotkey_%1").arg(n)); edit->setAccessibleName(names[n]);
            form->addRow(names[n], edit); editors.push_back(edit);
        }
        QLabel feedback; feedback.setWordWrap(true); outer->addWidget(&feedback);
        QDialogButtonBox buttons(QDialogButtonBox::Save|QDialogButtonBox::Cancel); outer->addWidget(&buttons);
        QObject::connect(&buttons, &QDialogButtonBox::rejected, &window, &QDialog::reject);
        QObject::connect(&buttons, &QDialogButtonBox::accepted, &window, [&] {
            hotkeysEnabled = enabled.isChecked();
            for (int n=0; n<int(editors.size()); ++n) hotkeyKeys[n] = editors[n]->keySequence().toString();
            const auto error = apply();
            if (qApp->property("studioShow").toString().isEmpty()) {
                QSettings settings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer"); settings.setValue("mixer/globalHotkeys", hotkeysEnabled); settings.setValue("mixer/globalHotkeyKeys", hotkeyKeys);
            }
            if (!error.isEmpty()) { feedback.setText("Global hotkeys disabled. "+error); enabled.setChecked(false); return; }
            window.accept();
        });
        // Release registrations while entering new combinations.
        globalHotkeys.clear(); window.exec();
        const auto error = apply(); if (!error.isEmpty()) message("Global hotkeys disabled: "+error);
    }

    void buildUi() {
        q->setMinimumSize(720, 390);
        q->setStyleSheet("QPushButton, QToolButton#exportShow { background:#192b3d; color:#eaf4ff; border:1px solid #304358; border-radius:5px; padding:6px 8px; }"
            "QToolButton#exportShow { padding-right:20px; font-weight:700; } QToolButton#exportShow::menu-button { width:16px; border-left:1px solid #304358; }"
            "QPushButton:hover, QToolButton#exportShow:hover { background:#253c52; } QPushButton:focus, QToolButton:focus { border:1px solid #9fd2f7; }"
            "QPushButton:checked { background:#21445a; border:1px solid #71bcdf; } QPushButton:disabled { color:#708397; border-color:#243444; }"
            "QPushButton#takeScene, QPushButton#studioStartOutput { background:#126583; border-color:#359cbd; color:#f3fcff; font-weight:700; }"
            "QPushButton#studioStartOutput[active=\"true\"], QPushButton#studioRecord[active=\"true\"] { background:#7e293b; border-color:#f28899; color:white; }"
            "QPushButton#privateBreak:checked, QPushButton#muteMicrophones:checked, QPushButton#guestTalkback:checked { background:#654b21; border-color:#e8bd67; color:#fff1cf; }"
            "QFrame#studioCommandBar { background:#101c2a; border:1px solid #283c50; border-radius:7px; }"
            "QListWidget::indicator { width:14px; height:14px; border:1px solid #647b91; border-radius:3px; }"
            "QListWidget::indicator:checked { background:#00c2ff; } QListWidget::indicator:unchecked { background:#101b27; }");
        auto *workspace = new QVBoxLayout(q);workspace->setContentsMargins(7,5,7,5);workspace->setSpacing(5);
        auto *commandBar=new QFrame(q);commandBar->setObjectName("studioCommandBar");commandBar->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);auto *commandLayout=new QVBoxLayout(commandBar);commandLayout->setContentsMargins(10,6,10,6);commandLayout->setSpacing(6);workspace->addWidget(commandBar);
        auto *split = new QSplitter(Qt::Horizontal,q); workspace->addWidget(split,1);
        auto *studio = new QWidget(split);
        auto *root = new QVBoxLayout(studio); root->setContentsMargins(2,2,5,0);root->setSpacing(4);
        studioLayout = root;
        nativeChatDock = new QDockWidget(studioText("Chat"),split);
        nativeChatDock->setFeatures(QDockWidget::DockWidgetClosable);
        nativeChatDock->setFixedWidth(320);
        auto *chatScroll=new QScrollArea(nativeChatDock);chatScroll->setWidgetResizable(true);chatScroll->setFrameShape(QFrame::NoFrame);chatScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);chatScroll->setAccessibleName(studioText("Chat panel"));
        chatPanel = new ChatPanel(chatScroll);chatPanel->setMinimumWidth(280);chatScroll->setWidget(chatPanel);nativeChatDock->setWidget(chatScroll);
        QObject::connect(qApp,&QApplication::focusChanged,chatScroll,[chatScroll](QWidget *,QWidget *focused){if(focused&&chatScroll->isAncestorOf(focused)){chatScroll->ensureWidgetVisible(focused,0,4);QTimer::singleShot(0,chatScroll,[chatScroll,target=QPointer<QWidget>(focused)]{if(target)chatScroll->ensureWidgetVisible(target,0,4);});}});
        split->setStretchFactor(0,1);split->setStretchFactor(1,0);
        chatPanel->advanced = [this]{setupSocialStream(false);};
        chatPanel->lite = [this]{setupSocialStream(true);};
        chatPanel->changed = [this]{changed();};
        chatPanel->outputActive = [this]{return core->isLive()||recordingBusy()||replayArmed||(spoutOutput&&spoutOutput->isChecked())||(virtualCamera&&virtualCamera->isChecked());};
        auto *toolbar = new QHBoxLayout;
        auto *setup = button("Setup", "studioSetup", toolbar, q);
        buttonIcon(setup,StudioIcon::Settings,"#87dbcc");
        setup->setToolTip(studioText("Choose a template, check devices and record a ten-second rehearsal."));
        QObject::connect(setup,&QPushButton::clicked,q,[this]{showSetup();});
        destinations = button("Destinations", "studioDestinations", toolbar, q);
        destinations->hide();
        QObject::connect(destinations,&QPushButton::clicked,q,[this]{showDestinations();});
        auto *invite = button("Invite guest", "inviteGuest", toolbar, q);
        auto *wireless = button("Wireless camera", "inviteCamera", toolbar, q);
        auto *chat = button("Chat", "socialChat", toolbar, q);chat->setCheckable(true);chat->setChecked(true);
        QObject::connect(&chatPanel->engine,&ChatEngine::supportReceived,q,[this,chat]{
            if(nativeChatDock->isHidden()){chat->setProperty("newSupport",true);chat->setToolTip(studioText("New support event. Open Chat to review privately."));}
        });
        QObject::connect(chat,&QPushButton::toggled,q,[chat](bool visible){
            if(visible){chat->setProperty("newSupport",false);chat->setToolTip(studioText("Chat"));}
        });
        auto *talk = button("Guest talkback", "guestTalkback", toolbar, q);
        talkbackButton = talk;
        auto *output = button("Output settings", "mixerOutput", toolbar, q);
        QObject::connect(invite, &QPushButton::clicked, q, [this] { addInvite(false); });
        QObject::connect(wireless, &QPushButton::clicked, q, [this] { addInvite(true); });
        chatToggle = chat;
        QObject::connect(chat,&QPushButton::clicked,q,[this]{ autoFoldedChat=false; });
        QObject::connect(chat, &QPushButton::toggled, nativeChatDock, &QDockWidget::setVisible);
        QObject::connect(nativeChatDock, &QDockWidget::visibilityChanged,chat,[this,chat](bool){
            // Hiding the Studio tab hides its children without changing the user's choice.
            // Feeding that temporary visibility back into toggled() would close chat.
            const QSignalBlocker block(chat);chat->setChecked(!nativeChatDock->isHidden());
        });
        QObject::connect(&chatPanel->engine,&ChatEngine::updated,chat,[this,chat]{
            const int count=chatPanel->engine.model.rowCount()+chatPanel->engine.model.pendingCount();
            const auto label=chat->property("newSupport").toBool() && count ? studioText("Chat · Thanks") :
                nativeChatDock->isVisible()||!count?studioText("Chat"):studioText("Chat")+" ("+QString::number(count)+")";
            if(chat->text()!=label)chat->setText(label);
        });
        talk->setText(studioText("Private talkback")); talk->setCheckable(true);
        talk->setToolTip(studioText("While enabled, microphone inputs go only to guests and are removed from Program. Add your microphone as a source first."));
        QObject::connect(talk, &QPushButton::toggled, q, [this](bool enabled) {
            privateTalkback = enabled;
            message(enabled ? "PRIVATE TALKBACK: microphone inputs are off air and sent only to guests. Click Private talkback again to return them to Program." : "Private talkback ended. Normal microphone routing restored.");
        });
        QObject::connect(output, &QPushButton::clicked, q, [this] { emit q->outputRequested(); });
        auto *outputBar = new QHBoxLayout;
        startOutput = button("Start output", "studioStartOutput", outputBar, q);
        recordOutput = button("Record...", "studioRecord", outputBar, q);
        breakButton = button("Private break", "privateBreak", outputBar, q); breakButton->setCheckable(true);
        breakButton->setToolTip(studioText("Show a Be right back slate and silence all Program audio. Recording and streaming continue. Admitted guests and host microphones can still converse privately. Click again to resume the selected Program."));
        QObject::connect(breakButton, &QPushButton::toggled, q, [this](bool enabled) {
            privateBreak = enabled; breakButton->setText(enabled ? "Resume show" : "Private break");
            breakButton->setAccessibleName(breakButton->text());
            breakButton->setIcon(studioIcon(enabled ? StudioIcon::Play : StudioIcon::Pause,QColor("#edc378")));
            message(enabled ? "PRIVATE BREAK: Program shows a slate and is silent. Guest conversation continues privately." : "Show resumed. Program picture and audio are on air.");
        });
        microphonesButton = button("Mute mics", "muteMicrophones", outputBar, q); microphonesButton->setCheckable(true);
        microphonesButton->setToolTip(studioText("Mute all local microphone inputs, including monitoring and guest returns. Individual track mute settings are preserved."));
        QObject::connect(microphonesButton, &QPushButton::toggled, q, [this](bool enabled) {
            microphonesMuted = enabled; microphonesButton->setText(enabled ? "Unmute mics" : "Mute mics");
            microphonesButton->setAccessibleName(microphonesButton->text());
        });
        auto *hotkeys = button("Hotkeys...", "globalHotkeys", outputBar, q);
        QObject::connect(hotkeys, &QPushButton::clicked, q, [this] { configureHotkeys(true); });
        auto *recordingFiles = button("Recordings", "recordingFiles", outputBar, q);
        auto *recordingMenu = new QMenu(recordingFiles); recordingFiles->setMenu(recordingMenu);
        recordingMenu->addAction(studioText("Recording tracks..."),q,[this] { recordingOptions(); });
        recordingMenu->addAction(studioText("Last recording..."),q,[this]{showRecordingSummary();});
        QObject::connect(recordingMenu->addAction(studioText("Open recording folder")), &QAction::triggered, q, [this] {
            const auto path=recordingRecovery.lastPath();
            QDesktopServices::openUrl(QUrl::fromLocalFile(path.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) : QFileInfo(path).absolutePath()));
        });
        QObject::connect(recordingMenu->addAction(studioText("Export recording as MP4...")), &QAction::triggered, q, [this] {
            const auto input = QFileDialog::getOpenFileName(q,"Choose recording to export",recordingRecovery.lastPath(),"Matroska recording (*.mkv)"); if (input.isEmpty()) return;
            exportRecordingDialog(input);
        });
        outputStatus = new QLabel(studioText("Configure a destination in Output settings, or record to a file."), q);
        outputStatus->setObjectName("studioOutputStatus");outputStatus->setTextFormat(Qt::PlainText);outputStatus->setWordWrap(true);outputStatus->setMinimumWidth(0);outputStatus->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);outputStatus->hide();
        QObject::connect(startOutput, &QPushButton::clicked, q, [this] { emit q->toggleOutputRequested(); });
        QObject::connect(recordOutput, &QPushButton::clicked, q, [this] { record(); });
        recordingStatus = new QLabel(q); recordingStatus->setObjectName("recordingStatus");recordingStatus->setTextFormat(Qt::PlainText);recordingStatus->setWordWrap(true);recordingStatus->hide();
        canvasFormat = new QComboBox(q); canvasFormat->setObjectName("canvasFormat");
        canvasFormat->setToolTip(studioText("Choose the show resolution and frame rate before starting outputs. Stop streaming, recording, guest returns and local outputs to change it."));
        for (const auto &format : CanvasFormats)
            canvasFormat->addItem(QString("%1x%2 / %3 fps%4").arg(format.width).arg(format.height).arg(format.fps)
                .arg(format.height > format.width ? studioText(" (Portrait)") : QString()));
        auto *videoSettings=button("Video", "studioVideoSettings",outputBar,q);videoSettings->setAccessibleName(studioText("Video settings"));
        auto *videoOptions=new QDialog(q);videoOptions->setWindowTitle(studioText("Video settings"));auto *videoForm=new QFormLayout(videoOptions);videoForm->setContentsMargins(16,16,16,16);videoForm->addRow(studioText("Canvas"),canvasFormat);
        QObject::connect(videoSettings,&QPushButton::clicked,videoOptions,[videoOptions]{videoOptions->exec();});
        recordEncoder=new QComboBox(videoOptions);recordEncoder->setObjectName("programEncoder");
        recordEncoder->addItem(studioText("Auto"),"auto");
        recordEncoder->addItem("NVIDIA NVENC","nvenc");recordEncoder->addItem("Intel Quick Sync","qsv");
        recordEncoder->addItem("AMD AMF","amf");recordEncoder->addItem(studioText("Software"),"software");
        videoForm->addRow(studioText("Program recording and replay"),recordEncoder);
        monitorRate=new QComboBox(videoOptions);
        monitorRate->addItem(studioText("Automatic"),"auto");
        monitorRate->addItem(studioText("Full frame rate"),"full");
        monitorRate->addItem(studioText("Up to 15 fps"),"reduced");
        videoForm->addRow(studioText("Studio monitors"),monitorRate);
        auto *hint=new QLabel(studioText("Automatic slows previews and thumbnails under sustained load. Program and recording settings stay unchanged."));
        hint->setWordWrap(true); videoForm->addRow(hint);
        QObject::connect(monitorRate,&QComboBox::currentIndexChanged,q,[this]{
            reducedMonitors=monitorRate->currentData()=="reduced";
            pressureSamples=stableSamples=0;nextMonitorTick=0;
        });
        QObject::connect(recordEncoder,&QComboBox::currentIndexChanged,q,[this]{recordMode=recordEncoder->currentData().toString();});
        auto *localBar = new QHBoxLayout;
        outputBar->removeWidget(hotkeys); outputBar->removeWidget(recordingFiles);
        spoutOutput = new QCheckBox(studioText("Spout output"), q); spoutOutput->setObjectName("spoutOutput"); localBar->addWidget(spoutOutput);
        virtualCamera = new QCheckBox(studioText("Virtual camera"), q); virtualCamera->setObjectName("virtualCamera"); localBar->addWidget(virtualCamera);
        auto *removeCamera = button("Unregister camera", "unregisterCamera", localBar, q);
        guestReturnEnabled = new QCheckBox(studioText("Guest Program return"), q); guestReturnEnabled->setObjectName("guestProgramReturn"); localBar->addWidget(guestReturnEnabled);
        QObject::connect(guestReturnEnabled, &QCheckBox::toggled, q, [this] { refreshGuestReturns(); changed(); });
        auto *toolsButton=button("Tools", "studioTools",outputBar,q);auto *toolsMenu=new QMenu(toolsButton);toolsButton->setMenu(toolsMenu);
        auto *localOptions=new QDialog(q);localOptions->setWindowTitle(studioText("Local outputs"));auto *localLayout=new QVBoxLayout(localOptions);localLayout->setContentsMargins(16,16,16,16);
        while(auto *entry=localBar->takeAt(0)){if(auto *widget=entry->widget())localLayout->addWidget(widget);delete entry;}delete localBar;
        auto *localClose=new QDialogButtonBox(QDialogButtonBox::Close,localOptions);localLayout->addWidget(localClose);QObject::connect(localClose,&QDialogButtonBox::rejected,localOptions,&QDialog::reject);
        toolsMenu->addAction(studioText("Show rundown..."),q,[this]{showRundown();});
        toolsMenu->addAction(studioText("Compare encoders..."),q,[this]{compareEncoders();});
        toolsMenu->addAction(studioText("Voice and music..."),q,[this]{voiceTools();});
        toolsMenu->addAction(studioText("Local outputs..."),localOptions,[localOptions]{localOptions->exec();});
        recordingMenu->setTitle(studioText("Recordings"));toolsMenu->addMenu(recordingMenu);recordingFiles->hide();
        toolsMenu->addAction(studioText("Hotkeys..."),hotkeys,&QPushButton::click);hotkeys->hide();
        replayButton=button("Replay","studioReplay",toolbar,q);replayButton->setCheckable(true);
        saveClipButton=button("Save clip","studioSaveClip",toolbar,q);saveClipButton->hide();
        healthButton=button("Health","studioHealth",toolbar,q);
        QObject::connect(healthButton,&QPushButton::clicked,q,[this]{showHealth();});
        QObject::connect(replayButton,&QPushButton::clicked,q,[this]{replayButton->setChecked(replayArmed);showReplay();});
        QObject::connect(saveClipButton,&QPushButton::clicked,q,[this]{const auto error=saveClip();if(!error.isEmpty())message(error);});
        QObject::connect(&clipWriter,&QFutureWatcher<QString>::finished,q,[this]{
            clipPending=false;
            clipStatus=clipWriter.result();
            if(clipStatus.isEmpty()){lastClip=clipWriter.property("path").toString();clipStatus=studioText("Clip saved · ")+QFileInfo(lastClip).fileName();}
            message(clipStatus);
        });
        toolsMenu->addSeparator();
        for(auto *b:{videoSettings,output,invite,wireless,talk,healthButton,replayButton})
            toolsMenu->addAction(b->text(),b,&QPushButton::click);
        buttonIcon(invite,StudioIcon::Guest,"#c9b0ff");buttonIcon(wireless,StudioIcon::Camera,"#87dbcc");buttonIcon(chat,StudioIcon::Chat,"#8bc7f1");buttonIcon(talk,StudioIcon::Mic,"#edc378");buttonIcon(output,StudioIcon::Settings);
        buttonIcon(startOutput,StudioIcon::Live,"#bcefff");buttonIcon(recordOutput,StudioIcon::Record,"#ff8a9c");buttonIcon(breakButton,StudioIcon::Pause,"#edc378");buttonIcon(microphonesButton,StudioIcon::Mic,"#edc378");buttonIcon(videoSettings,StudioIcon::Video,"#87dbcc");buttonIcon(toolsButton,StudioIcon::Tools);
        for(auto *control:{setup,destinations,invite,wireless,chat,talk,output,startOutput,recordOutput,breakButton,microphonesButton,videoSettings,toolsButton})control->setFixedHeight(36);
        // Reserve Stop recording's width so starting a recording does not move
        // the neighboring privacy controls under the operator's pointer.
        const auto recordLabel=recordOutput->text();recordOutput->setText(studioText("Stop recording"));recordOutput->ensurePolished();
        recordOutput->setMinimumWidth(recordOutput->sizeHint().width());recordOutput->setText(recordLabel);
        actions=new StudioActionLayout;commandLayout->addLayout(actions);
        workspaceChoice=new QComboBox(commandBar);
        workspaceChoice->setObjectName("studioWorkspace");workspaceChoice->setAccessibleName(studioText("Workspace"));
        workspaceChoice->setToolTip(studioText("Choose visible tools. Changing workspace keeps Program and Preview intact."));
        workspaceChoice->addItem(studioText("Simple"),"simple");workspaceChoice->addItem(studioText("Studio"),"balanced");
        workspaceChoice->addItem(studioText("Advanced"),"advanced");workspaceChoice->addItem(studioText("Podcast"),"podcast");
        workspaceChoice->addItem(studioText("Production"),"production");workspaceChoice->setFixedHeight(32);
        actions->addWidget(workspaceChoice);
        QObject::connect(workspaceChoice,&QComboBox::activated,q,[this]{q->setWorkspaceLayout(workspaceChoice->currentData().toString());});
        occasional={invite,output};extras={wireless,talk,videoSettings};
        QPushButton *previousAction=nullptr;
        for(auto *control:{startOutput,recordOutput,breakButton,microphonesButton,setup,destinations,invite,wireless,chat,talk,output,videoSettings,replayButton,saveClipButton,healthButton,toolsButton}) {
            control->setFixedHeight(32);
            toolbar->removeWidget(control);outputBar->removeWidget(control);actions->addWidget(control);
            if(previousAction)QWidget::setTabOrder(previousAction,control);previousAction=control;
        }
        delete toolbar;delete outputBar;
        commandLayout->addWidget(outputStatus);commandLayout->addWidget(recordingStatus);
        recoveryBanner=new QFrame(q);recoveryBanner->setObjectName("recordingRecoveryBanner");
        auto *recoveryRow=new QHBoxLayout(recoveryBanner);recoveryRow->setContentsMargins(0,3,0,3);
        recoveryLabel=new QLabel(recoveryBanner);recoveryLabel->setTextFormat(Qt::PlainText);recoveryLabel->setWordWrap(true);recoveryLabel->setStyleSheet("color:#edc378;");recoveryLabel->setMinimumWidth(0);recoveryRow->addWidget(recoveryLabel,1);
        recoverRecording=button("Recover recording...","recoverRecording",recoveryRow,recoveryBanner);
        QObject::connect(recoverRecording,&QPushButton::clicked,q,[this]{exportRecordingDialog(recoverRecording->property("recordingPath").toString());});
        commandLayout->addWidget(recoveryBanner);recoveryBanner->hide();
        cueBar=new QWidget(q);cueBar->setObjectName("rundownBar");
        auto *cueRow=new QHBoxLayout(cueBar);
        cueRow->setContentsMargins(0,2,0,2);
        cueLabel=new MonitorCaption;
        cueLabel->setTextFormat(Qt::PlainText);cueLabel->setMinimumWidth(0);
        cueLabel->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        cueRow->addWidget(cueLabel,2);
        cueChoice=new QComboBox;
        cueChoice->setAccessibleName(studioText("Segment to stage"));
        cueChoice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        cueChoice->setMinimumContentsLength(10);
        cueRow->addWidget(cueChoice,1);
        stageButton=button("Stage","stageSegment",cueRow,cueBar);
        QObject::connect(stageButton,&QPushButton::clicked,q,[this]{
            const auto error=stageCue(cueChoice->currentIndex());
            if (!error.isEmpty()) message(error);
        });
        auto *editCues=button("Edit rundown","editRundown",cueRow,cueBar);
        QObject::connect(editCues,&QPushButton::clicked,q,[this]{showRundown();});
        commandLayout->addWidget(cueBar);cueBar->hide();
        QObject::connect(spoutOutput, &QCheckBox::toggled, q, [this] { localOutputs.configure(spoutOutput->isChecked(), virtualCamera->isChecked(), canvasFps); });
        const auto registerCamera = [this,removeCamera](bool install) {
            virtualCamera->setEnabled(false); removeCamera->setEnabled(false);
            auto *watcher = new QFutureWatcher<QString>(q);
            QObject::connect(watcher,&QFutureWatcher<QString>::finished,q,[this,removeCamera,watcher,install] {
                const auto error = watcher->result(); watcher->deleteLater();
                virtualCamera->setEnabled(true); removeCamera->setEnabled(true);
                if (!error.isEmpty()) { message(error); const QSignalBlocker block(virtualCamera); virtualCamera->setChecked(false); }
                else message(install ? "Select Desktop Studio Virtual Camera in another app. Camera output carries video; select your microphone there separately." : "Virtual camera removed from this Windows account.");
                localOutputs.configure(spoutOutput->isChecked(),virtualCamera->isChecked(),canvasFps);
            });
            watcher->setFuture(QtConcurrent::run([install] { return LocalOutputs::registerCamera(install); }));
        };
        QObject::connect(virtualCamera, &QCheckBox::toggled, q, [this,registerCamera](bool on) {
            if (on) registerCamera(true);
            else { localOutputs.configure(spoutOutput->isChecked(),false,canvasFps); message("Virtual camera stopped."); }
        });
        QObject::connect(removeCamera, &QPushButton::clicked, q, [this,registerCamera] { virtualCamera->setChecked(false); registerCamera(false); });
        renderer = new QComboBox(q); renderer->setObjectName("compositorBackend"); renderer->addItems({"GPU composition", "CPU composition"});videoForm->addRow(studioText("Compositor"),renderer);
        canvasFormat->setAccessibleName(studioText("Canvas format"));renderer->setAccessibleName(studioText("Compositor"));
        auto *videoClose=new QDialogButtonBox(QDialogButtonBox::Close,videoOptions);videoForm->addRow(videoClose);QObject::connect(videoClose,&QDialogButtonBox::rejected,videoOptions,&QDialog::reject);
        // The default 720p mix is cheaper on CPU while outputs require readback.
        // Keep GPU available for workloads where its scaling/compositing wins.
        renderer->setCurrentIndex(1);
        QObject::connect(renderer, &QComboBox::currentIndexChanged, q, [this] { compositions = {}; changed(); });
        QObject::connect(canvasFormat, &QComboBox::currentIndexChanged, q, [this](int index) {
            if (loading || rebuilding) return;
            if (index < 0 || index >= int(CanvasFormats.size())) return;
            if (core->isLive() || recordingBusy() || replayArmed) { message("Stop streaming, replay and recording before changing the canvas format."); return; }
            const auto &format = CanvasFormats[index];
            Width = format.width; Height = format.height; canvasFps = format.fps;
            compositions = {}; nextRender = {}; videoTimer.setInterval(1000/canvasFps);
            // Window/Spout workers negotiate their size and pacing at startup.
            // Retune existing sources too, including when moving from 30 to 60 fps.
            for (const auto &item : sources)
                if (item->kind == "title" || item->kind == "color" || item->kind == "window" || item->kind == "spout") { stopSource(item); startSource(item); }
            for (int n=0; n<sceneList->count(); ++n) sceneList->item(n)->setIcon(sceneDiagram(scenes[n]));
            changed();
        });
        monitors = new QHBoxLayout;
        auto monitor = [&](const QString &name, Canvas *&view, MonitorCaption *&title) {
            auto *panel = new QWidget(q);
            auto *box = new QVBoxLayout(panel); box->setContentsMargins(0, 0, 0, 0);
            title = new MonitorCaption(name, q);title->setTextFormat(Qt::PlainText);title->setMinimumWidth(0);title->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
            title->setStyleSheet(name=="Preview"?"font-weight:700;color:#83dac7;":"font-weight:700;color:#96c6ff;");
            box->addWidget(title); view = new Canvas(q); view->setObjectName(name.toLower()+"Canvas");
            view->setAccessibleName(name+" canvas");
            view->setAccessibleDescription("Rendered scene. Select a source in the Sources list and use the position, size, crop and opacity controls to edit it with the keyboard.");
            box->addWidget(view, 1); monitors->addWidget(panel, 1);
            return panel;
        };
        monitor("Preview", previewView, previewTitle);
        programPanel = monitor("Program", programView, programTitle);
        root->addLayout(monitors, 4);
        auto *transport = new QHBoxLayout;
        auto *mode = new QCheckBox(studioText("Studio mode"), q); mode->setObjectName("studioMode");
        QWidget::setTabOrder(toolsButton,mode);
        mode->setChecked(studioMode);
        mode->setToolTip(studioText("Stage scenes in Preview before taking them live. Turning Studio mode off takes Preview to output and enables direct editing."));
        transport->addWidget(mode);
        undoButton = button("Undo", "undoEdit", transport, q); redoButton = button("Redo", "redoEdit", transport, q);
        undoButton->setEnabled(false); redoButton->setEnabled(false);
        QObject::connect(undoButton, &QPushButton::clicked, q, [this] { undo(false); });
        QObject::connect(redoButton, &QPushButton::clicked, q, [this] { undo(true); });
        auto shortcut = [this](const QKeySequence &keys, std::function<void()> action) {
            auto *key = new QShortcut(keys, q); key->setContext(Qt::WidgetWithChildrenShortcut);
            QObject::connect(key, &QShortcut::activated, q, std::move(action));
        };
        shortcut(QKeySequence::Undo, [this] { undo(false); }); shortcut(QKeySequence::Redo, [this] { undo(true); });
        shortcut(QKeySequence("Ctrl+Shift+M"), [this] { if (auto item = source(selectedSource)) { item->muted = !item->muted; rebuildAudio(); changed(); } });
        shortcut(QKeySequence("Ctrl+Shift+L"), [this] {
            auto item = source(selectedSource);
            const bool track = item && item->hasAudio();
            const float peak = track ? item->peak.load() : masterPeak.load();
            const auto value = peak >= 1 ? QString("Clipping") : peak <= .001f ? QString("Silent, below -60 dBFS") : QString::number(20*std::log10(peak), 'f', 1)+" dBFS";
            const auto label = (track ? item->name : QString("Master"))+": "+value;
            // Repeating the shortcut must speak again even if the value is stable.
            announce(q, label);
        });
        shortcut(QKeySequence("Ctrl+Return"), [this] { if (studioMode) takeScene(false); });
        for (int i = 0; i < 9; ++i) shortcut(QKeySequence(QString("Ctrl+%1").arg(i+1)), [this, i] {
            if (i < int(scenes.size())) sceneList->setCurrentRow(i);
        });
        QObject::connect(mode, &QCheckBox::toggled, q, [this](bool enabled) {
            studioMode = enabled; draggingLayer = false;
            if (qApp->property("studioShow").toString().isEmpty())
                QSettings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer").setValue("mixer/studioMode", enabled);
            changed(); updateModeUi(); rebuildSources();
            message(enabled ? "Studio mode: layout edits stay in Preview until you Take." : "Single canvas: the selected scene is on output. Edits apply immediately.");
        });
        takeButton = button("Take / Cut", "takeScene", transport, q);
        fadeButton = button("Fade (400 ms)", "fadeScene", transport, q);
        transport->addStretch();
        auto *popout = button("Program window", "programWindow", transport, q);
        auto *safeArea = new QCheckBox(studioText("Safe area"),q); safeArea->setObjectName("safeArea"); transport->addWidget(safeArea);
        safeArea->setToolTip(studioText("Show a generic 10% margin in the editing canvas only. Keep important text inside; platform controls may cover additional space. Guides are never recorded or streamed."));
        QObject::connect(safeArea,&QCheckBox::toggled,q,[this](bool enabled) { previewView->safeArea = enabled; previewView->update(); });
        auto *exportShow = new QToolButton(q); exportShow->setText(studioText("Save a copy...")); exportShow->setObjectName("exportShow");
        exportShow->setAccessibleName(studioText("Save a copy")); exportShow->setPopupMode(QToolButton::MenuButtonPopup); transport->addWidget(exportShow);
        auto *projectMenu = new QMenu(exportShow); exportShow->setMenu(projectMenu);
        projectMenu->addAction(studioText("Save As active show..."),q,[this] {
            if (recordingBusy() || replayArmed) { message("Stop recording and replay before changing the active show. You can still save a copy."); return; }
            const auto path = QFileDialog::getSaveFileName(q,"Save As active show",projectPath,"Mixer show (*.mixer.json)");
            if (!path.isEmpty()) saveAs(path.endsWith(".mixer.json",Qt::CaseInsensitive) ? path : path+".mixer.json");
        });
        projectMenu->addAction(studioText("Collect show and assets..."),q,[this] {
            const auto path = QFileDialog::getSaveFileName(q,"New folder for collected show",QFileInfo(projectPath).absolutePath()+"/Collected show");
            if (!path.isEmpty()) { const auto error = collect(path); if (!error.isEmpty()) message(error); }
        });
        projectMenu->addAction(studioText("Relink missing assets from folder..."),q,[this] {
            const auto path = QFileDialog::getExistingDirectory(q,"Folder containing missing assets");
            if (!path.isEmpty()) message(QString("Relinked %1 missing assets by filename.").arg(relink(path)));
        });
        exportShow->setToolTip(studioText("Export a show snapshot. Later edits continue autosaving in the current workspace; save another copy to update the exported file. Local assets inside the destination folder use relative paths."));
        auto *importShow = button("Open show...", "importShow", transport, q);
        buttonIcon(undoButton,StudioIcon::Undo,"#bed0e2",true);buttonIcon(redoButton,StudioIcon::Redo,"#bed0e2",true);
        buttonIcon(takeButton,StudioIcon::Play,"#bcefff");buttonIcon(fadeButton,StudioIcon::Layers,"#a8ccff");
        buttonIcon(popout,StudioIcon::Popout,"#bed0e2",true);buttonIcon(importShow,StudioIcon::Folder,"#edc378",true);
        exportShow->setIcon(studioIcon(StudioIcon::Save));exportShow->setIconSize(QSize(18,18));exportShow->setText({});exportShow->setFixedWidth(48);
        transport->setSpacing(6);
        QObject::connect(takeButton, &QPushButton::clicked, q, [this] { takeScene(false); });
        QObject::connect(fadeButton, &QPushButton::clicked, q, [this] { takeScene(true); });
        QObject::connect(popout, &QPushButton::clicked, q, [this] {
            if (!outputView) {
                outputView = new Canvas;
                outputView->setWindowTitle("Desktop Studio - Program");
                outputView->setAttribute(Qt::WA_DeleteOnClose);
                outputView->setAttribute(Qt::WA_QuitOnClose, false);
                outputView->resize(1280, 720);
                auto *full = new QShortcut(QKeySequence(Qt::Key_F11), outputView);
                QObject::connect(full, &QShortcut::activated, outputView, [this] {
                    if (outputView->isFullScreen()) outputView->showNormal(); else outputView->showFullScreen();
                });
            }
            outputView->show(); outputView->raise();
        });
        QObject::connect(exportShow, &QToolButton::clicked, q, [this] {
            const auto path = QFileDialog::getSaveFileName(q, "Save show (includes source URLs and invite links)", {}, "Mixer show (*.mixer.json)");
            if (!path.isEmpty() && save(path)) message("Show copy saved. Later edits autosave in this workspace; save another copy to update that file.");
        });
        QObject::connect(importShow, &QPushButton::clicked, q, [this] {
            if (core->isLive() || recordingBusy() || replayArmed || virtualCamera->isChecked() || spoutOutput->isChecked()) { message("Stop streaming, recording, replay and local outputs before opening another show."); return; }
            const auto path = QFileDialog::getOpenFileName(q, "Open show", {}, "Mixer show (*.mixer.json)");
            if (path.isEmpty()) return;
            auto lease = showFileAccess().reserve(path);
            if (!lease.allowed) { message("This show is open in another instance, or its folder cannot be locked."); return; }
            if (!save(projectPath)) return;
            if (load(path)) {
                activateProject(std::move(lease));
                selectedScene = 0; selectedSource.clear(); program = scenes[0]; fading = false;
                history.clear(); historyIndex = 0; rebuild(); updateAudioRouting(); changed();
            } else {
                // Source retries can replace the status line while the user reads
                // an import error. Keep this explicit action's result visible.
                QMessageBox::warning(q, studioText("Could not open show"),
                    status->text()+"\n\n"+studioText("Your current show has been kept."));
            }
        });
        root->addLayout(transport);
        auto *presets=new StudioActionLayout;
        root->addLayout(presets);
        for (const auto &[label,id] : std::initializer_list<std::pair<QString,QString>>{
                 {"Solo","Solo"},{"Side by side","Side by side"},{"Stack","Stacked"},{"Inset","Picture in picture"},
                 {"Grid","Grid"},{"Spotlight","Spotlight"},{"Guests && slots...","Slots"}}) {
            auto *action=new QPushButton(studioText(label.toUtf8().constData()),q);
            action->setObjectName("quick"+QString(id).remove(' '));
            if(id!="Slots")quickActions<<action;
            presets->addWidget(action);
            action->setToolTip(id=="Slots" ? studioText("Assign pictures in this scene and manage guest access.") :
                studioText("Arrange visible, unlocked pictures. Select a picture first for Solo or Spotlight. Undo restores the previous layout."));
            QObject::connect(action,&QPushButton::clicked,q,[this,id]{
                if(id=="Slots") showSlots(); else applyLayout(id,true);
            });
        }

        panels = new QSplitter(Qt::Horizontal, q);
        auto *sceneBox = new QGroupBox(studioText("Scenes"), panels); auto *sceneLayout = new QVBoxLayout(sceneBox);
        sceneList = new QListWidget(sceneBox); sceneList->setObjectName("sceneList"); sceneLayout->addWidget(sceneList);
        sceneList->setIconSize(QSize(36,22));
        sceneList->setTextElideMode(Qt::ElideRight);sceneList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *sceneButtons = new QHBoxLayout;
        auto *newScene = button("+", "addScene", sceneButtons, q);
        auto *duplicate = button("Duplicate", "duplicateScene", sceneButtons, q);
        auto *sceneButtons2 = new QHBoxLayout;
        auto *rename = button("Rename", "renameScene", sceneButtons2, q);
        auto *removeScene = button("-", "removeScene", sceneButtons, q); sceneLayout->addLayout(sceneButtons);
        buttonIcon(duplicate,StudioIcon::Layers,"#bed0e2",true);
        sceneLayout->addLayout(sceneButtons2);
        auto *rundownButton=button("Rundown...","showRundown",sceneLayout,q);
        QObject::connect(rundownButton,&QPushButton::clicked,q,[this]{showRundown();});
        auto *importButton = button("Import layouts...", "importLayouts", sceneLayout, q);
        importButton->setToolTip(studioText("Add scenes from a VDO.Ninja Mixer export, layout link or Live Studio template."));
        QObject::connect(importButton, &QPushButton::clicked, q, [this] { importLayouts(); });
        auto *background = new QPushButton(studioText("Background color"), q); sceneLayout->addWidget(background);
        QObject::connect(sceneList, &QListWidget::itemSelectionChanged, q, [this] {
            const int row = sceneList->selectedItems().isEmpty() ? -1 : sceneList->row(sceneList->selectedItems().front());
            if (rebuilding || row < 0 || row >= static_cast<int>(scenes.size())) return;
            if(sceneList->currentRow()!=row){const QSignalBlocker block(sceneList);sceneList->setCurrentRow(row,QItemSelectionModel::NoUpdate);}
            selectedScene = row; rebuildSources(); syncInspector(); changed();
        });
        QObject::connect(newScene, &QPushButton::clicked, q, [this] {
            if (scenes.size() >= 64) { message("A show supports up to 64 scenes."); return; }
            bool ok; const auto name = QInputDialog::getText(q, "New scene", "Scene name", QLineEdit::Normal, "Scene " + QString::number(scenes.size()+1), &ok);
            if (!ok || name.trimmed().isEmpty()) return;
            Scene scene; scene.name = name.trimmed(); scenes.push_back(scene); selectedScene = static_cast<int>(scenes.size())-1; rebuild(); changed();
        });
        QObject::connect(duplicate, &QPushButton::clicked, q, [this] {
            if (scenes.size() >= 64) { message("A show supports up to 64 scenes."); return; }
            duplicateScene(selectedScene);
        });
        QObject::connect(rename, &QPushButton::clicked, q, [this] {
            bool ok; const auto name = QInputDialog::getText(q, "Rename scene", "Scene name", QLineEdit::Normal, preview().name, &ok);
            if (ok && !name.trimmed().isEmpty()) { preview().name = name.trimmed(); rebuild(); changed(); }
        });
        QObject::connect(removeScene, &QPushButton::clicked, q, [this] {
            if (scenes.size() == 1) { message("Keep at least one scene."); return; }
            forgetScene(preview().id);
            scenes.erase(scenes.begin()+selectedScene);
            selectedScene=std::min(selectedScene,int(scenes.size())-1);
            rebuild(); changed();
        });
        QObject::connect(background, &QPushButton::clicked, q, [this] {
            const QColor color = QColorDialog::getColor(preview().background, q);
            if (color.isValid()) { preview().background = color; changed(); }
        });

        sourceBox = new QGroupBox(studioText("Sources"), panels);
        auto *sourceLayout = new QVBoxLayout(sourceBox);
        sourceList = new QListWidget(sourceBox); sourceList->setObjectName("mixerSources"); sourceLayout->addWidget(sourceList);
        sourceList->setDragEnabled(true);sourceList->setDragDropMode(QAbstractItemView::DragOnly);
        sourceList->setDefaultDropAction(Qt::CopyAction);
        previewView->setAcceptDrops(true);previewView->dragSource=sourceList;
        previewView->dropped=[this](const QString &id,QPointF pos) {
            if (!studioMode && privateBreak) return false;
            const auto s=source(id);
            if(!s || !s->hasVideo() || s->kind=="chat" || (!studioMode && !s->admitted)) {
                message(studioText("Choose a picture. Backstage guests can be placed in Preview."));return false;
            }
            auto &layers=preview().layers;
            auto it=std::find_if(layers.begin(),layers.end(),[&](const Layer &layer){return layer.source==id;});
            if(it!=layers.end() && it->locked){message(studioText("Unlock this layer to move it."));return false;}
            if(it==layers.end()) {layers.push_back({id});it=std::prev(layers.end());it->rect={0,0,.4,.4};}
            if(it->rect==QRectF(0,0,1,1))it->rect={0,0,.4,.4};
            it->visible=true;
            it->rect.moveTo(std::clamp(pos.x()-it->rect.width()/2,0.,std::max(0.,1-it->rect.width())),
                            std::clamp(pos.y()-it->rect.height()/2,0.,std::max(0.,1-it->rect.height())));
            selectedSource=id;
            {const QSignalBlocker block(sourceList);if(sourceList->currentItem())sourceList->currentItem()->setCheckState(Qt::Checked);}
            syncInspector();changed();
            message(studioMode?studioText("Placed in Preview. Take when ready."):studioText("Picture placed on Program."));
            return true;
        };
        sourceList->setTextElideMode(Qt::ElideRight);sourceList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *sourceButtons = new QHBoxLayout;
        auto *add = button("+ Add source", "addSource", sourceButtons, q);
        auto *remove = button("Remove", "removeSource", sourceButtons, q);
        auto *interact = button("Open / Invite", "interactSource", sourceButtons, q);
        sourceLayout->addLayout(sourceButtons);
        auto *editButtons = new QHBoxLayout;
        auto *edit = button("Edit source", "editSource", editButtons, q);
        editButtons->removeWidget(edit);
        auto *primaryActions=new QHBoxLayout;
        sourceButtons->removeWidget(add);primaryActions->addWidget(add);primaryActions->addWidget(edit);
        sourceLayout->insertLayout(0,primaryActions);
        sourceLayout->setSpacing(4);
        sourceList->setMinimumHeight(64);
        auto *reconnect = button("Reconnect", "reconnectSource", editButtons, q);
        cameraSettingsButton = button("Camera settings...", "cameraSettings", editButtons, q);
        cameraSettingsButton->setEnabled(false);
        auto *admit = button("Admit / Backstage", "admitGuest", sourceButtons, q);
        buttonIcon(add,StudioIcon::Plus,"#87dbcc");add->setText(studioText("Add source"));interact->setText(studioText("Open / Invite"));admit->setText(studioText("Guest access"));cameraSettingsButton->setText(studioText("Camera..."));
        admit->setToolTip(studioText("Admission enables guest conversation. With On air enabled, their voice can enter Program immediately, subject to Scene and Mute. Studio mode stages their picture for Take. Backstage removes picture and voice from Program."));
        QObject::connect(admit, &QPushButton::clicked, q, [this] {
            const auto item = source(selectedSource); if (!item || (item->kind != "guest" && item->kind != "wireless")) { message("Select a guest or wireless camera."); return; }
            item->admitted = !item->admitted;
            if (studioMode || !item->admitted) {
                for (auto *scene : {&program, &previous}) for (auto &layer : scene->layers) if (layer.source == item->id) layer.visible = false;
            }
            if (item->admitted) {
                auto *layer = selectedLayer(); if (layer) layer->visible = true; else preview().layers.push_back({item->id});
            }
            updateAudioRouting(); rebuildSources(); changed();
            message(item->admitted ? (studioMode ? (!item->followsScene && !item->muted && item->programAudio && !privateBreak
                ? "Guest admitted. Audio is on Program; Take when ready to show their picture."
                : "Guest admitted to Preview. Take when ready; audio follows its mixer controls.")
                : "Guest admitted. Picture and audio follow the scene and mixer controls.")
                : "Guest is backstage. Picture and audio are off air; Program return continues.");
        });
        auto *playback = button("Playback", "mediaPlayback", editButtons, q);
        QObject::connect(playback, &QPushButton::clicked, q, [this] {
            auto item = source(selectedSource); if (!item || !item->media) { message("Select a video or audio file source."); return; }
            QDialog dialog(q); dialog.setWindowTitle("Media playback"); auto *layout = new QVBoxLayout(&dialog);
            auto *pause = new QCheckBox(studioText("Paused"), &dialog); pause->setObjectName("mediaPaused"); pause->setChecked(item->mediaPaused || item->media->ended()); layout->addWidget(pause);
            auto *loop = new QCheckBox(studioText("Loop"), &dialog); loop->setObjectName("mediaLoop"); loop->setChecked(item->mediaLoop); layout->addWidget(loop);
            auto *restart = new QPushButton(studioText("Restart from beginning"), &dialog); restart->setObjectName("mediaRestart"); layout->addWidget(restart);
            QObject::connect(pause, &QCheckBox::toggled, &dialog, [this, item](bool value) { item->mediaPaused = value; if (item->media) item->media->setPaused(value); changed(); });
            QObject::connect(loop, &QCheckBox::toggled, &dialog, [this, item](bool value) { item->mediaLoop = value; if (item->media) item->media->setLoop(value); changed(); });
            QObject::connect(restart, &QPushButton::clicked, &dialog, [item, pause] { pause->setChecked(false); if (item->media) item->media->restart(); });
            auto *onTake = new QCheckBox(studioText("Restart when this source enters Program"),&dialog); onTake->setObjectName("mediaRestartOnTake"); onTake->setChecked(item->mediaRestartOnTake); layout->addWidget(onTake);
            onTake->setToolTip(studioText("Start from the beginning when the source changes from off-screen to visible in Program. Shared sources that remain visible keep playing."));
            QObject::connect(onTake,&QCheckBox::toggled,&dialog,[this,item](bool value) { item->mediaRestartOnTake = value; changed(); });
            auto *timeLabel = new QLabel(&dialog); timeLabel->setObjectName("mediaTime"); timeLabel->setWordWrap(true); layout->addWidget(timeLabel);
            auto *seek = new QSlider(Qt::Horizontal,&dialog); seek->setObjectName("mediaSeek"); seek->setAccessibleName(studioText("Playback position"));
            seek->setRange(0,int(std::min<int64_t>(INT_MAX,item->media->durationMs()))); seek->setSingleStep(1000); seek->setPageStep(5000); layout->addWidget(seek);
            seek->setToolTip(studioText("Seek within the clip. A paused video shows the picture at the new position without resuming audio."));
            QElapsedTimer cueIdle;
            QObject::connect(seek,&QSlider::sliderReleased,&dialog,[item,seek,&cueIdle] { cueIdle.restart(); if (item->media) item->media->seek(seek->value()); });
            QObject::connect(seek,&QSlider::valueChanged,&dialog,[item,seek,&cueIdle](int value) { cueIdle.restart(); if (!seek->isSliderDown() && item->media) item->media->seek(value); });
            QTimer clock; QObject::connect(&clock,&QTimer::timeout,&dialog,[item,timeLabel,seek,&cueIdle] {
                if (item->media) {
                    const bool durationKnown = item->media->durationMs() > 0;
                    seek->setEnabled(durationKnown);
                    if (durationKnown) timeLabel->setText(QString("%1 / %2 s  (%3 s remaining)").arg(item->media->positionMs()/1000.0,0,'f',1).arg(item->media->durationMs()/1000.0,0,'f',1).arg(std::max<int64_t>(0,item->media->durationMs()-item->media->positionMs())/1000.0,0,'f',1));
                    else timeLabel->setText(QString("%1 s - duration unavailable.").arg(item->media->positionMs()/1000.0,0,'f',1) +
                        (item->locator.endsWith(".mkv", Qt::CaseInsensitive) ? "\nTo restore seeking for an interrupted recording, use Recordings > Export recording as MP4..." : ""));
                    // Worker position reports trail input. Do not overwrite a
                    // keyboard repeat or rapid clicks with an older cue.
                    if (!seek->isSliderDown() && (!cueIdle.isValid() || cueIdle.elapsed()>=500)) { const QSignalBlocker block(seek); seek->setMaximum(int(std::min<int64_t>(INT_MAX,item->media->durationMs()))); seek->setValue(int(item->media->positionMs())); }
                }
            }); clock.start(200);
            QDialogButtonBox close(QDialogButtonBox::Close); layout->addWidget(&close); QObject::connect(&close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); dialog.exec();
        });
        QObject::connect(cameraSettingsButton, &QPushButton::clicked, q, [this] { openCameraSettings(); });
        sourceLayout->addLayout(editButtons);
        sourceHealth = new QLabel(studioText("Select a source to inspect its status."), q);
        sourceHealth->setObjectName("sourceHealth"); sourceHealth->setWordWrap(true); sourceLayout->addWidget(sourceHealth);
        QObject::connect(edit, &QPushButton::clicked, q, [this] { addSourceDialog(true); });
        QObject::connect(reconnect, &QPushButton::clicked, q, [this] {
            if (auto item = source(selectedSource)) {
                if (item->kind == "window") addSourceDialog(true, true);
                else { item->browserRestarts.clear(); stopSource(item); startSource(item); message("Reconnect requested: " + item->name); }
            }
        });
        QObject::connect(add, &QPushButton::clicked, q, [this] { addSourceDialog(); });
        QObject::connect(remove, &QPushButton::clicked, q, [this] { removeSource(selectedSource); });
        QObject::connect(interact, &QPushButton::clicked, q, [this] {
            auto item = source(selectedSource); if (!item) return;
            if (!item->invite.isEmpty()) showInvite(item);
            else if (item->kind == "chat") openChatSource(item);
            else if (item->browser) item->browser->interact();
            else message(item->error.isEmpty() ? item->name : item->error);
        });
        QObject::connect(sourceList, &QListWidget::itemSelectionChanged, q, [this] {
            if (rebuilding) return;
            auto *item = sourceList->selectedItems().isEmpty() ? nullptr : sourceList->selectedItems().front();
            if(item&&sourceList->currentItem()!=item){const QSignalBlocker block(sourceList);sourceList->setCurrentItem(item,QItemSelectionModel::NoUpdate);}
            selectedSource = item ? item->data(Qt::UserRole).toString() : QString(); syncInspector();
            if (auto selected = source(selectedSource); selected && !selected->error.isEmpty()) message(selected->error);
        });
        QObject::connect(sourceList, &QListWidget::itemChanged, q, [this](QListWidgetItem *item) {
            if (rebuilding) return;
            const auto id = item->data(Qt::UserRole).toString();
            if (id == "comments") { chatPanel->layer.enabled=item->checkState()==Qt::Checked;chatPanel->refresh();changed();return; }
            auto &layers = preview().layers;
            auto found = std::find_if(layers.begin(), layers.end(), [&](const auto &l) { return l.source == id; });
            if (found != layers.end()) found->visible = item->checkState() == Qt::Checked;
            else if (item->checkState() == Qt::Checked) layers.push_back({id});
            syncInspector(); changed();
        });
        auto *layouts = new QHBoxLayout;
        for (const auto &name : {"Full", "Side by side", "Stacked", "Picture in picture"}) {
            auto *preset = button(name, QString("layout-")+name, layouts, q);
            if (QString(name) == "Stacked") preset->setToolTip(studioText("Stack visible, unlocked pictures vertically and Fill each tile. Lock backgrounds and overlays first to preserve their placement. Use Fit afterward to show the entire source."));
            QObject::connect(preset, &QPushButton::clicked, q, [this, name] { applyLayout(name); });
        }
        sourceLayout->addLayout(layouts);
        auto *geometry = new QHBoxLayout;
        auto makeCoordinate = [&](const QString &label, QDoubleSpinBox *&spin) {
            geometry->addWidget(new QLabel(label, q)); spin = new QDoubleSpinBox(q);
            spin->setObjectName("layer"+label); spin->setRange(label == "X" || label == "Y" ? 0 : 1, 100);
            spin->setSuffix("%"); spin->setDecimals(1); geometry->addWidget(spin);
            QObject::connect(spin, &QDoubleSpinBox::valueChanged, q, [this] {
                if (rebuilding) return;
                if (auto *layer = selectedLayer(); layer && !layer->locked) {
                    layer->rect = QRectF(x->value()/100, y->value()/100, w->value()/100, h->value()/100); changed();
                }
            });
        };
        makeCoordinate("X", x); makeCoordinate("Y", y); makeCoordinate("W", w); makeCoordinate("H", h);
        sourceLayout->addLayout(geometry);
        auto *transform = new QHBoxLayout;
        layerLock = new QCheckBox(studioText("Lock"), q); layerLock->setObjectName("layerLock"); transform->addWidget(layerLock);
        snap = new QCheckBox(studioText("Snap"), q); snap->setObjectName("snapLayers"); snap->setChecked(true); transform->addWidget(snap);
        fitMode = new QComboBox(q); fitMode->setObjectName("layerFit");
        fitMode->addItem(studioText("Fit"), "fit"); fitMode->addItem(studioText("Fill"), "fill"); fitMode->addItem(studioText("Stretch"), "stretch"); transform->addWidget(fitMode);
        sourceLayout->addLayout(transform);
        QObject::connect(layerLock, &QCheckBox::toggled, q, [this](bool locked) { if (!rebuilding) if (auto *layer = selectedLayer()) { layer->locked = locked; syncInspector(); changed(); } });
        QObject::connect(fitMode, &QComboBox::currentIndexChanged, q, [this] { if (!rebuilding) if (auto *layer = selectedLayer(); layer && !layer->locked) { layer->fit = fitMode->currentData().toString(); changed(); } });
        auto *cropRow = new QHBoxLayout;
        int edge = 0;
        for (const auto &label : {"Left", "Top", "Right", "Bottom"}) {
            auto *spin = new QDoubleSpinBox(q); spin->setObjectName(QString("crop")+label); spin->setRange(0, 95); spin->setSuffix("%"); spin->setDecimals(1);
            cropControls[edge++] = spin; cropRow->addWidget(new QLabel(label, q)); cropRow->addWidget(spin);
            QObject::connect(spin, &QDoubleSpinBox::valueChanged, q, [this] {
                if (rebuilding) return;
                if (auto *layer = selectedLayer(); layer && !layer->locked) {
                    const double left = cropControls[0]->value()/100, top = cropControls[1]->value()/100;
                    layer->crop = {left, top, std::max(.01, 1-left-cropControls[2]->value()/100), std::max(.01, 1-top-cropControls[3]->value()/100)};
                    syncInspector(); changed();
                }
            });
        }
        sourceLayout->addLayout(cropRow);
        auto *layerButtons = new QHBoxLayout;
        auto *front = button("Bring forward", "layerForward", layerButtons, q);
        auto *back = button("Send back", "layerBack", layerButtons, q);
        layerButtons->addWidget(new QLabel(studioText("Opacity"), q));
        opacity = new QSlider(Qt::Horizontal, q); opacity->setObjectName("layerOpacity"); opacity->setRange(0, 100); opacity->setValue(100); layerButtons->addWidget(opacity);
        sourceLayout->addLayout(layerButtons);
        QObject::connect(front, &QPushButton::clicked, q, [this] { moveLayer(1); });
        QObject::connect(back, &QPushButton::clicked, q, [this] { moveLayer(-1); });
        QObject::connect(opacity, &QSlider::valueChanged, q, [this](int value) {
            if (!rebuilding) if (auto *layer = selectedLayer(); layer && !layer->locked) { layer->opacity = value/100.0; changed(); }
        });
        previewView->pressed = [this](QPointF point) {
            draggingLayer = false; resizeCorner = -1;
            if (auto *layer = selectedLayer(); layer && canvasEditable(*layer)) {
                const auto bounds = previewView->viewport(); const auto rect = layer->rect;
                const std::array<QPointF,4> corners{rect.topLeft(), rect.topRight(), rect.bottomLeft(), rect.bottomRight()};
                for (int i = 0; i < 4; ++i) if (std::abs(corners[i].x()-point.x())*bounds.width() <= 9 && std::abs(corners[i].y()-point.y())*bounds.height() <= 9) resizeCorner = i;
                if (resizeCorner >= 0) { draggingLayer = true; dragRect = rect; dragStart = point; return; }
            }
            for (auto it = preview().layers.rbegin(); it != preview().layers.rend(); ++it) {
                if (it->rect.contains(point) && canvasEditable(*it)) {
                    selectedSource = it->source; dragRect = it->rect; dragStart = point; draggingLayer = true;
                    rebuildSources(); syncInspector(); break;
                }
            }
        };
        previewView->dragged = [this](QPointF point) {
            if (!draggingLayer) return;
            if (auto *layer = selectedLayer(); layer && canvasEditable(*layer)) {
                const auto delta = point-dragStart;
                auto snapCoordinate = [this](double value, bool horizontal) {
                    if (!snap->isChecked() || QApplication::keyboardModifiers().testFlag(Qt::AltModifier)) return value;
                    std::vector<double> guides{0, .5, 1};
                    for (const auto &other : preview().layers) if (other.source != selectedSource && other.visible) {
                        guides.push_back(horizontal ? other.rect.left() : other.rect.top());
                        guides.push_back(horizontal ? other.rect.right() : other.rect.bottom());
                    }
                    for (double guide : guides) if (std::abs(value-guide) < .008) return guide;
                    return value;
                };
                if (resizeCorner >= 0) {
                    QRectF rect = dragRect;
                    if (resizeCorner == 0 || resizeCorner == 2) rect.setLeft(std::clamp(snapCoordinate(point.x(), true), 0.0, rect.right()-.01));
                    else rect.setRight(std::clamp(snapCoordinate(point.x(), true), rect.left()+.01, 1.0));
                    if (resizeCorner < 2) rect.setTop(std::clamp(snapCoordinate(point.y(), false), 0.0, rect.bottom()-.01));
                    else rect.setBottom(std::clamp(snapCoordinate(point.y(), false), rect.top()+.01, 1.0));
                    layer->rect = rect;
                } else {
                    double left = snapCoordinate(dragRect.x()+delta.x(), true), top = snapCoordinate(dragRect.y()+delta.y(), false);
                    const double right = snapCoordinate(left+dragRect.width(), true), bottom = snapCoordinate(top+dragRect.height(), false);
                    layer->rect.moveTopLeft({std::clamp(right-dragRect.width(), 0.0, std::max(0.0, 1-dragRect.width())),
                        std::clamp(bottom-dragRect.height(), 0.0, std::max(0.0, 1-dragRect.height()))});
                }
                syncInspector(); changed();
            }
        };
        previewView->released = [this] { draggingLayer = false; remember(); };

        audioBox = new QGroupBox(studioText("Audio mixer"), panels); auto *audioLayout = new QVBoxLayout(audioBox);
        auto *scroll = new QScrollArea(audioBox); scroll->setObjectName("audioTracksScroll"); scroll->setWidgetResizable(true);
        scroll->setStyleSheet("QScrollArea { border:1px solid #50667b; background:#101b27; }");
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setMinimumHeight(90);
        auto *audioWidget = new QWidget(scroll); audioWidget->setObjectName("studioAudioTracks");
        audioWidget->setStyleSheet("QWidget#studioAudioTracks { background:#080f17; }");
        audioRows = new QVBoxLayout(audioWidget); scroll->setWidget(audioWidget);
        audioLayout->addWidget(scroll);
        auto *master = new QHBoxLayout; master->addWidget(new QLabel(studioText("Master"), q));
        auto *masterSlider = new QSlider(Qt::Horizontal, q); masterSlider->setRange(0, 150); masterSlider->setValue(100);
        masterSlider->setObjectName("masterGain"); master->addWidget(masterSlider);
        audioLayout->addLayout(master);
        auto *voice=button("Voice and music…","voiceTools",audioLayout,audioBox);
        QObject::connect(voice,&QPushButton::clicked,q,[this]{voiceTools();});
        masterMeter = new AudioLevelMeter(audioBox); masterMeter->setObjectName("masterAudioMeter");
        masterMeter->setAccessibleName(studioText("Master audio level (dBFS)")); audioLayout->addWidget(masterMeter);
        QObject::connect(masterSlider, &QSlider::valueChanged, q, [this](int value) { masterGain = value/100.0f; changed(); });
        monitorEnable = new QCheckBox(studioText("Headphones"), q);monitorEnable->setAccessibleName(studioText("Headphone monitor"));monitorEnable->setObjectName("monitorEnable");
        monitorDevice = new QComboBox(q); monitorDevice->setObjectName("monitorDevice");
        monitorDevice->setAccessibleName(studioText("Monitoring output device"));
        monitorDevice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);monitorDevice->setMinimumContentsLength(9);monitorDevice->setMinimumWidth(0);monitorDevice->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
        monitorDevice->setToolTip(studioText("Choose the headphones or speakers used for Listen. This does not change recording or streaming audio."));
        audioLayout->addWidget(monitorEnable);
        auto *monitorRow = new QHBoxLayout; monitorRow->addWidget(monitorDevice, 1);
        auto *refreshMonitor = button("Refresh", "refreshMonitorDevices", monitorRow, q);
        buttonIcon(refreshMonitor,StudioIcon::Redo,"#bed0e2",true);
        refreshMonitor->setToolTip(studioText("Refresh playback devices after connecting headphones or an audio interface."));
        audioLayout->addLayout(monitorRow);
        refreshMonitorDevices();
        auto *monitorVolume = new QSlider(Qt::Horizontal, q); monitorVolume->setRange(0, 100); monitorVolume->setValue(50);
        monitorVolume->setAccessibleName(studioText("Headphone volume")); monitorVolume->setObjectName("monitorVolume"); audioLayout->addWidget(monitorVolume);
        QObject::connect(monitorEnable, &QCheckBox::toggled, q, [this](bool value) { monitoring = value; });
        QObject::connect(monitorDevice, &QComboBox::currentIndexChanged, q, [this] {
            updateMonitorAvailability();
            monitorDeviceKey.store(std::make_shared<const QString>(monitorDevice->currentData(Qt::UserRole+1).toString()));
            if (qApp->property("studioShow").toString().isEmpty()) {
                QSettings settings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer");
                settings.setValue("mixer/monitorDevice", monitorDevice->currentData(Qt::UserRole+1));
                settings.setValue("mixer/monitorDeviceName", monitorDevice->currentData(Qt::UserRole+2));
            }
        });
        QObject::connect(refreshMonitor, &QPushButton::clicked, q, [this] { refreshMonitorDevices(); });
        QObject::connect(monitorVolume, &QSlider::valueChanged, q, [this](int value) { monitorGain = value/100.0f; });
        auto *monitorHelp = new QLabel(studioText("Listen is private. Use headphones."), q);
        monitorHelp->setToolTip(studioText("Scene follows Program. Listen also hears sources off air. Mics start with Listen off."));monitorHelp->setStyleSheet("color:#9fb4c8;font-size:11px;");
        monitorHelp->setWordWrap(true); audioLayout->addWidget(monitorHelp);
        // Keep source actions and inspector fields within a narrow column.
        // Four-button and four-coordinate rows otherwise force sideways scrolling.
        for(int row=0;row<sourceLayout->count();++row) {
            auto *line=qobject_cast<QHBoxLayout*>(sourceLayout->itemAt(row)->layout());
            if(!line || (line->count()<4 && line!=sourceButtons && line!=editButtons))continue;
            // Crop labels are longer than X/Y/W/H; keep each label/value pair
            // on its own row so it fits beside chat and the audio mixer.
            const int columns=line==cropRow?2:line->count()>4?4:2;
            sourceLayout->takeAt(row);
            auto *grid=new QGridLayout;int cell=0;
            while(auto *item=line->takeAt(0)){grid->addItem(item,cell/columns,cell%columns);++cell;}
            delete line;sourceLayout->insertLayout(row,grid);
        }
        // Each tool panel has its own bounded scroll surface. The canvas stays
        // in view on laptop displays while inspectors can scroll independently.
        for (auto *group : {sceneBox, sourceBox, audioBox}) {
            auto *scroll = new QScrollArea(q); scroll->setObjectName(group == sceneBox ? "scenesPanelScroll" : group == sourceBox ? "sourcesPanelScroll" : "audioPanelScroll");
            // Reserve the audio controls' width plus the enclosing scrollbar.
            scroll->setWidgetResizable(true);scroll->setMinimumSize(group==sceneBox?150:group==audioBox?220:180,95);
            scroll->setStyleSheet("QScrollArea { border:1px solid #50667b; background:#101b27; }");
            group->setObjectName(group == sceneBox ? "studioScenesPanel" : group == sourceBox ? "studioSourcesPanel" : "studioAudioPanel");
            const auto accent=group==sceneBox?"#96b8ef":group==sourceBox?"#83dac7":"#edc378";
            group->setStyleSheet(QString("QGroupBox#%1 { background:#0e1925; border:1px solid #2b4055; border-top:2px solid %2; border-radius:5px; margin-top:10px; } QGroupBox#%1::title { subcontrol-origin:margin; left:10px; padding:0 4px;color:%2;font-weight:600; }").arg(group->objectName(),accent));
            scroll->setWidget(group); panels->addWidget(scroll);
            // Font rounding and translated labels can exceed the nominal panel
            // minimum. Include the vertical scrollbar instead of clipping a
            // button or adding a second, horizontal scroll direction.
            group->ensurePolished();
            scroll->setMinimumWidth(std::max(scroll->minimumWidth(),group->minimumSizeHint().width()+scroll->verticalScrollBar()->sizeHint().width()+2*scroll->frameWidth()));
            auto *focusList=group==sourceBox?sourceList:group==sceneBox?sceneList:nullptr;
            QObject::connect(qApp,&QApplication::focusChanged,scroll,[scroll,focusList](QWidget *,QWidget *focused){
                if(!focused||focused==focusList||!scroll->isAncestorOf(focused))return;
                QTimer::singleShot(0,scroll,[target=QPointer<QWidget>(focused)]{
                    if(!target)return;
                    for(auto parent=target->parentWidget();parent;parent=parent->parentWidget())if(auto area=qobject_cast<QScrollArea*>(parent))area->ensureWidgetVisible(target,0,4);
                });
            });
            if(focusList) {
                // A focused row can be visible to its list but clipped by the outer
                // inspector. Reveal that row through every enclosing scroll area.
                auto reveal=[scroll,focusList]{QTimer::singleShot(0,scroll,[focusList]{
                    if(!focusList->hasFocus()||!focusList->currentItem())return;
                    focusList->scrollToItem(focusList->currentItem());
                    const auto row=focusList->visualItemRect(focusList->currentItem());
                    for(auto parent=focusList->parentWidget();parent;parent=parent->parentWidget())if(auto area=qobject_cast<QScrollArea*>(parent)) {
                        const auto point=focusList->viewport()->mapTo(area->widget(),QPoint(8,row.center().y()));
                        area->ensureVisible(point.x(),point.y(),12,row.height()/2+4);
                    }
                });};
                QObject::connect(qApp,&QApplication::focusChanged,scroll,[focusList,reveal](QWidget*,QWidget *now){if(now==focusList)reveal();});
                QObject::connect(focusList,&QListWidget::currentRowChanged,scroll,[reveal](int){reveal();});
            }
        }
        inspectorTabs=new QTabBar(q);inspectorTabs->setObjectName("inspectorTabs");
        inspectorTabs->setAccessibleName(studioText("Studio panels"));inspectorTabs->setExpanding(true);
        inspectorTabs->setStyleSheet("QTabBar::tab { background:#17293b; color:#d9e9f8; padding:5px 8px; border-bottom:2px solid #304358; } QTabBar::tab:selected { background:#1b4051; color:white; border-bottom:2px solid #71decd; }");
        for(const char *name:{"Scenes","Sources","Audio mixer"})inspectorTabs->addTab(studioText(name));
        inspectorTabs->setCurrentIndex(1);inspectorTabs->hide();
        root->addWidget(inspectorTabs);
        QObject::connect(inspectorTabs,&QTabBar::currentChanged,q,[this]{fitWorkspace();});
        panels->setChildrenCollapsible(false);
        panels->setSizes({170,360,260});root->addWidget(panels,4);
        status = new QLabel(studioText("Add cameras, windows, audio, or browser sources to get started."), q);
        status->setObjectName("mixerStatus"); status->setWordWrap(true); status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        status->setMaximumHeight(38);
        status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        root->addWidget(status);
        auto *layoutTimer=new QTimer(q);
        QObject::connect(layoutTimer,&QTimer::timeout,q,[this,last=QString()]()mutable{
            const auto host=q->parentWidget();
            const auto key=QString("%1-%2-%3-%4-%5-%6-%7-%8").arg(q->width()).arg(host?host->width():0)
                .arg(nativeChatDock->isHidden()).arg(replayArmed).arg(privateTalkback || heldTalkback)
                .arg(replayButton->sizeHint().width()).arg(startOutput->sizeHint().width()).arg(destinations->isHidden());
            if(key!=last){last=key;fitWorkspace();}
            updateThumbnails();
        });
        layoutTimer->start(175);
    }

    void fitWorkspace() {
        const auto layout=q->property("workspaceLayout").toString();
        const auto host=q->parentWidget();
        const int available=host?std::min(host->width(),q->width()):q->width();
        const bool simple=layout=="simple",advanced=layout=="advanced" || layout=="production";
        const bool compact=available<1080;
        const bool narrow=available<920;
        if (narrow!=narrowWorkspace) {
            // Fold chat only on entry. A manual reopen remains in effect.
            narrowWorkspace=narrow;
            if (narrow) autoFoldedChat=!nativeChatDock->isHidden();
            if (autoFoldedChat) chatToggle->setChecked(!narrow);
            if (!narrow) autoFoldedChat=false;
        }
        const int panelWidth=available-(nativeChatDock->isHidden()?0:325);
        for (auto *view:{previewView,programView})
            view->setMinimumSize(panelWidth<600?144:240,compact?64:135);
        for(int n=0;n<actions->count();++n) {
            if(auto *b=qobject_cast<QPushButton*>(actions->itemAt(n)->widget()); b && !b->icon().isNull())
                b->setIconSize(narrow ? QSize(0,0) : QSize(18,18));
        }
        const bool tabs=simple || panelWidth<800;
        for(auto *b:occasional)b->setVisible(!simple && !compact);
        for(auto *b:extras)b->setVisible(advanced && !compact);
        talkbackButton->setVisible(privateTalkback || heldTalkback || (advanced && !compact));
        healthButton->setVisible(!simple && !compact);
        replayButton->setVisible(replayArmed || (!simple && !compact));
        // Labels change with language, live status and replay. Fold infrequent
        // commands into Tools before sacrificing a whole row of canvas space.
        const int room=available-36;
        for(auto *button : extras + occasional) {
            if(actions->heightForWidth(room)<=36)break;
            if(button==talkbackButton && (privateTalkback || heldTalkback))continue;
            button->hide();
        }
        if(actions->heightForWidth(room)>36)healthButton->hide();
        if(!replayArmed && actions->heightForWidth(room)>36)replayButton->hide();
        inspectorTabs->setVisible(tabs);
        for(int n=0;n<panels->count();++n)panels->widget(n)->setVisible(!tabs || n==inspectorTabs->currentIndex());
        sceneList->setIconSize(compact?QSize(48,28):QSize(72,42));
        if(auto *mode=q->findChild<QCheckBox*>("studioMode"))mode->setText(studioText(compact?"Preview":"Preview && Take"));
        takeButton->setText(studioText(compact?"Take":"Take / Cut"));
        fadeButton->setText(studioText(compact?"Fade":"Fade (400 ms)"));
        if(auto *safe=q->findChild<QCheckBox*>("safeArea"))safe->setText(studioText(compact?"Guides":"Safe area"));
        for(auto *b:quickActions)b->setVisible((!simple && !compact) || b->objectName()=="quickGrid" || b->objectName()=="quickSidebyside" || b->objectName()=="quickPictureinpicture");
    }
    void updateThumbnails(bool snapshot = false) {
        if (snapshot ? !sceneList->isVisibleTo(q) : (!sceneList->isVisible() || q->window()->isMinimized())) return;
        if (!snapshot && thumbClock.isValid() && thumbClock.elapsed() < (reducedMonitors?1500:330)) return;
        thumbClock.restart();
        QSignalBlocker block(sceneList);
        int updated=0;
        for(int n=0;n<sceneList->count() && n<int(scenes.size()) && updated<10;++n) {
            auto *row=sceneList->item(n);
            if(!sceneList->viewport()->rect().intersects(sceneList->visualItemRect(row)))continue;
            row->setIcon(sceneDiagram(scenes[n],true));++updated;
        }
    }
    void rebuildSources() {
        rebuilding = true; sourceList->clear();
        for (const auto &item : sources) {
            auto *row = new QListWidgetItem(item->name + "  [" + item->kind + "]", sourceList);
            const auto kind=item->kind;row->setIcon(studioIcon(kind=="title"?StudioIcon::Title:kind=="image"?StudioIcon::Image:kind=="microphone"||kind=="desktop"?StudioIcon::Audio:kind=="camera"||kind=="wireless"?StudioIcon::Camera:StudioIcon::Video,QColor("#83dac7")));
            row->setData(Qt::UserRole, item->id); row->setFlags(row->flags() | Qt::ItemIsUserCheckable);
            const auto found = std::find_if(preview().layers.begin(), preview().layers.end(), [&](const auto &l) { return l.source == item->id && l.visible; });
            row->setCheckState(found == preview().layers.end() ? Qt::Unchecked : Qt::Checked);
            row->setToolTip(item->error.isEmpty() ? (studioMode ? "Toggle to include in Preview. Take to update Program." : "Toggle to show or hide this source in output immediately.") : item->error);
            if (item->id == selectedSource) sourceList->setCurrentItem(row);
        }
        auto *comments = new QListWidgetItem(studioText("Comments — stays on top in every scene"),sourceList);
        comments->setIcon(studioIcon(StudioIcon::Chat,QColor("#8bc7f1")));
        comments->setData(Qt::UserRole,"comments");comments->setFlags(comments->flags()|Qt::ItemIsUserCheckable);
        comments->setCheckState(chatPanel->layer.enabled?Qt::Checked:Qt::Unchecked);
        comments->setToolTip(studioText("Choose a comment in Chat. Change its position in Advanced."));
        rebuilding = false;
    }
    QIcon sceneDiagram(const Scene &scene,bool live=false) {
        QPixmap icon(QSize(Width,Height).scaled(144,84,Qt::KeepAspectRatio));
        icon.fill(scene.background);
        QPainter painter(&icon);
        painter.setPen(QPen(QColor("#0b1420"),2));
        for (const auto &layer : scene.layers) {
            if (!layer.visible || layer.opacity<=0) continue;
            const auto item = source(layer.source);
            if (!item || !item->hasVideo()) continue;
            const int hue = int(qHash(item->id,0)%360);
            painter.setBrush(item->kind=="color" || item->kind=="title" ? item->color.lighter(140) : QColor::fromHsv(hue,135,220));
            const auto &r = layer.rect;
            if(live && item->admitted && !privateBreak) {
                QImage image;
                {std::unique_lock lock(item->imageMutex,std::try_to_lock);if(lock)image=item->image;}
                if(!image.isNull()){
                    const QRectF bounds(r.x()*icon.width(),r.y()*icon.height(),r.width()*icon.width(),r.height()*icon.height());
                    const auto &c=layer.crop;
                    QRectF crop(c.x()*image.width(),c.y()*image.height(),c.width()*image.width(),c.height()*image.height());
                    QSizeF draw=crop.size();
                    if(layer.fit=="stretch")draw=bounds.size();
                    else draw.scale(bounds.size(),layer.fit=="fill"?Qt::KeepAspectRatioByExpanding:Qt::KeepAspectRatio);
                    painter.save();painter.setClipRect(bounds);painter.setOpacity(layer.opacity);
                    painter.drawImage(QRectF(bounds.center()-QPointF(draw.width()/2,draw.height()/2),draw),image,crop);
                    painter.restore();continue;
                }
            }
            painter.drawRect(QRectF(r.x()*icon.width(),r.y()*icon.height(),r.width()*icon.width(),r.height()*icon.height()));
        }
        painter.end();
        icon.setDevicePixelRatio(2);
        return QIcon(icon);
    }
    void duplicateScene(int index, const QString &name = {}) {
        Scene copy = scenes[index];
        copy.id = newId();
        copy.name = name.isEmpty() ? copy.name.left(251) + " copy" : name;
        scenes.push_back(std::move(copy));
        selectedScene = int(scenes.size()) - 1;
        rebuild();
        changed();
    }
    void rebuild() {
        rebuilding = true; sceneList->clear();
        for (const auto &scene : scenes) {
            auto *row = new QListWidgetItem(sceneDiagram(scene),scene.name,sceneList);
            row->setToolTip(scene.name.toHtmlEscaped());
        }
        sceneList->setCurrentRow(selectedScene); rebuilding = false;
        rebuildSources(); rebuildAudio(); syncInspector();
    }
    void syncInspector() {
        rebuilding = true; const auto *layer = selectedLayer();
        const auto selected = source(selectedSource);
        cameraSettingsButton->setEnabled(selected && selected->kind == "camera");
        for (auto *spin : {x, y, w, h}) spin->setEnabled(layer && !layer->locked);
        layerLock->setEnabled(layer); layerLock->setChecked(layer && layer->locked); fitMode->setEnabled(layer && !layer->locked);
        for (auto *spin : cropControls) spin->setEnabled(layer && !layer->locked);
        if (layer) {
            fitMode->setCurrentIndex(std::max(0, fitMode->findData(layer->fit)));
            cropControls[0]->setValue(layer->crop.left()*100); cropControls[1]->setValue(layer->crop.top()*100);
            cropControls[2]->setValue((1-layer->crop.right())*100); cropControls[3]->setValue((1-layer->crop.bottom())*100);
        }
        opacity->setEnabled(layer && !layer->locked);
        if (layer) {
            x->setValue(layer->rect.x()*100); y->setValue(layer->rect.y()*100);
            w->setValue(layer->rect.width()*100); h->setValue(layer->rect.height()*100); opacity->setValue(qRound(layer->opacity*100));
        }
        rebuilding = false;
    }
    void rebuildAudio() {
        meters.clear();
        while (auto *item = audioRows->takeAt(0)) { delete item->widget(); delete item; }
        for (const auto &item : sources) {
            if (!item->hasAudio()) continue;
            auto *row = new QWidget(q); row->setObjectName("audioTrack_"+item->id);
            auto *layout = new QVBoxLayout(row); layout->setContentsMargins(8, 8, 8, 10); layout->setSpacing(6);
            auto *name = new QLabel(item->name, row);name->setTextFormat(Qt::PlainText);name->setWordWrap(true);name->setMinimumWidth(0);name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);layout->addWidget(name);
            if (item->inputChannels==6) { auto *note=new QLabel(item->inputStatus(),row);note->setObjectName("inputStatus_"+item->id);note->setWordWrap(true);layout->addWidget(note); }
            auto *meter = new AudioLevelMeter(row); meter->setObjectName("audioMeter_"+item->id);
            meter->setAccessibleName(item->name+" audio level (dBFS)"); layout->addWidget(meter);
            meters.emplace_back(item, meter);
            auto *controls = new QGridLayout;
            auto *gain = new QSlider(Qt::Horizontal, row); gain->setRange(0, 200); gain->setValue(qRound(item->gain*100));
            gain->setObjectName("audio_gain_"+item->id);
            gain->setAccessibleName(item->name+" volume");controls->addWidget(gain,0,0,1,2);
            auto *mute = new QCheckBox(studioText("Mute"), row); mute->setChecked(item->muted);controls->addWidget(mute,1,0);
            auto *follow = new QCheckBox(studioText("Scene"), row); follow->setChecked(item->followsScene);controls->addWidget(follow,1,1);
            auto *listen = new QCheckBox(studioText("Listen"), row); listen->setChecked(item->monitored);controls->addWidget(listen,2,0);
            auto *onAir = new QCheckBox(studioText("On air"), row); onAir->setChecked(item->programAudio);controls->addWidget(onAir,2,1);
            onAir->setObjectName("audio_program_"+item->id); onAir->setAccessibleName(item->name+" - On air");
            onAir->setToolTip(studioText("Allow this track into recording and streaming, subject to Mute and Scene. Turning this off keeps admitted guest conversation and headphone Listen available."));
            QObject::connect(onAir, &QCheckBox::toggled, q, [this,item](bool value) { item->programAudio = value; changed(); });
            layout->addLayout(controls);
            auto *channels = new QComboBox(row); channels->addItems({"Stereo", "Mono (L + R)", "Left to both", "Right to both"}); channels->setCurrentIndex(item->channelMode);
            channels->setObjectName("audio_channels_"+item->id); channels->setAccessibleName(item->name+" audio channels");
            channels->setToolTip(studioText("Choose Left or Right to both for an interface microphone heard in only one ear. Mono averages both channels. Applies to Program, guest returns and Listen.")); layout->addWidget(channels);
            if (item->inputChannels==6) channels->setToolTip(studioText("Changes the stereo mix for Program and Listen. Individual input recording tracks stay separate; gain, mute, processing and privacy controls still apply."));
            QObject::connect(channels, &QComboBox::currentIndexChanged, q, [this,item](int mode) { item->channelMode = mode; changed(); });
            auto *effects = new QGridLayout;
            auto *noise = new QCheckBox(studioText("Noise filter"), row); noise->setChecked(item->noiseSuppression);effects->addWidget(noise,0,0,1,2);
            auto *gate = new QCheckBox(studioText("Gate"), row); gate->setChecked(item->noiseGate);effects->addWidget(gate,1,0);
            auto *compress = new QCheckBox(studioText("Compress"), row); compress->setChecked(item->compression);effects->addWidget(compress,1,1);
            for (auto *check : {mute, follow, listen, noise, gate, compress}) {
                check->setAccessibleName(item->name+" - "+(check==noise?studioText("Noise suppression"):check->text()));
                check->setObjectName(QString("audio_%1_%2").arg(check == mute ? "mute" : check == follow ? "follow" : check == listen ? "listen" : check == noise ? "noise" : check == gate ? "gate" : "compress", item->id));
            }
            follow->setToolTip(studioText("Follow the source's Program scene, including fades. Leave off for podcast voices that must stay audible when their video is off-screen. Mute and Backstage still silence them."));
            listen->setToolTip(studioText("Include this track in headphone monitoring when monitoring is enabled."));
            noise->setToolTip(studioText("RNNoise speech noise suppression. Leave off for music and game audio."));
            gate->setToolTip(studioText("Soft noise gate at -45 dBFS.")); compress->setToolTip(studioText("4:1 compression above -18 dBFS, without automatic makeup gain."));
            QObject::connect(noise, &QCheckBox::toggled, q, [this, item](bool value) { item->noiseSuppression = value; changed(); });
            QObject::connect(gate, &QCheckBox::toggled, q, [this, item](bool value) { item->noiseGate = value; changed(); });
            QObject::connect(compress, &QCheckBox::toggled, q, [this, item](bool value) { item->compression = value; changed(); });
            layout->addLayout(effects); audioRows->addWidget(row);
            QObject::connect(gain, &QSlider::valueChanged, q, [this, item](int value) { item->gain = value/100.0f; changed(); });
            QObject::connect(mute, &QCheckBox::toggled, q, [this, item](bool value) { item->muted = value; changed(); });
            QObject::connect(follow, &QCheckBox::toggled, q, [this, item](bool value) { item->followsScene = value; changed(); });
            QObject::connect(listen, &QCheckBox::toggled, q, [this, item](bool value) { item->monitored = value; changed(); });
        }
        if(meters.empty()){auto *empty=new QLabel(studioText("Add an audio source to start mixing."),q);empty->setWordWrap(true);empty->setMinimumWidth(0);empty->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);empty->setStyleSheet("color:#9fb4c8;");audioRows->addWidget(empty);}
        audioRows->addStretch();
    }

    void applyCameraControl(const std::shared_ptr<Source> &item, const QString &id, int value, bool automatic,
                            std::function<void(const video::CameraControlResult&)> done = {}, bool persist = true) {
        if (!item->camera) { if (done) done({false, {}, "Camera is not running."}); return; }
        const auto generation = item->cameraGeneration;
        auto future = std::make_shared<std::future<video::CameraControlResult>>(item->camera->setControl(id.toStdString(), value, automatic));
        auto *poll = new QTimer(q);
        std::weak_ptr<Source> weak = item;
        QObject::connect(poll, &QTimer::timeout, q, [this, weak, generation, id, future, poll, done, persist] {
            if (future->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            poll->stop(); poll->deleteLater();
            auto result = future->get();
            const auto item = weak.lock();
            if (!item || item->cameraGeneration != generation) result = {false, {}, "Camera changed before the setting completed."};
            if (result.success && persist) {
                item->cameraControls[id] = QJsonObject{{"value", result.control.value}, {"auto", result.control.automatic}};
                changed();
            } else if (!result.success && item) message(item->name+": "+QString::fromStdString(result.error));
            if (done) done(result);
        });
        poll->start(25);
    }

    void openCameraSettings() {
        const auto item = source(selectedSource);
        if (!item || item->kind != "camera") return;
        if (!item->camera || !item->camera->isCapturing()) {
            message(item->name+": Camera is not running. Use Reconnect or select another device in Edit source."); return;
        }
        QDialog dialog(q); dialog.setWindowTitle("Camera settings - "+item->name); dialog.resize(1100, 670);
        QPointer<QDialog> guard(&dialog);
        auto *root = new QVBoxLayout(&dialog);
        auto *modeRow = new QHBoxLayout;
        modeRow->addWidget(new QLabel(studioText("Capture mode"), &dialog));
        auto *mode = new QComboBox(&dialog); mode->setObjectName("cameraMode"); mode->setAccessibleName(studioText("Capture mode")); modeRow->addWidget(mode, 1);
        auto *applyMode = button("Apply capture mode", "cameraApplyMode", modeRow, &dialog);
        root->addLayout(modeRow);
        auto *active = new QLabel(&dialog); active->setObjectName("cameraActiveMode"); root->addWidget(active);
        auto *body = new QHBoxLayout;
        auto *left = new QVBoxLayout;
        auto *picture = new QLabel(&dialog); picture->setObjectName("cameraPreview"); picture->setFixedSize(400, 225);
        picture->setAlignment(Qt::AlignCenter); picture->setStyleSheet("background:#080d12"); left->addWidget(picture);
        auto *help = new QLabel("Settings change the physical camera immediately, including when it is on Program.\n\n"
            "Capture mode restarts this camera briefly. Program uses the canvas format selected in Studio.\n\n"
            "Only controls supported by this camera are shown. Turn Auto off for manual adjustments. "
            "Exposure can affect frame rate in low light.\n\n"
            "Changes are saved with this source and reapplied on reconnect. Other apps may share these camera settings.", &dialog);
        help->setWordWrap(true); help->setMaximumWidth(400); left->addWidget(help); left->addStretch(); body->addLayout(left);
        auto *scroll = new QScrollArea(&dialog); scroll->setObjectName("cameraControlsScroll"); scroll->setWidgetResizable(true); body->addWidget(scroll, 1); root->addLayout(body, 1);
        scroll->setStyleSheet("QScrollArea { border:1px solid #50667b; background:#101b27; }");
        auto *feedback = new QLabel(studioText("Adjust a setting to see the result in the live preview."), &dialog);
        feedback->setObjectName("cameraSettingsStatus"); feedback->setWordWrap(true); root->addWidget(feedback);
        QDialogButtonBox buttons(QDialogButtonBox::Close); root->addWidget(&buttons);
        QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        std::vector<video::CameraFormat> formats;
        auto formatText = [](const video::CameraFormat &format) {
            return QString("%1x%2 @ %3 fps").arg(format.width).arg(format.height).arg(format.fps, 0, 'g', 5);
        };
        auto refreshModes = [&] {
            if (!item->camera) return;
            const auto settings = item->camera->settings(); formats = settings.formats;
            mode->clear(); int selected = 0;
            for (size_t i = 0; i < formats.size(); ++i) {
                mode->addItem(formatText(formats[i]));
                if (formats[i].width == settings.activeFormat.width && formats[i].height == settings.activeFormat.height &&
                    std::abs(formats[i].fps-settings.activeFormat.fps) < .001) selected = static_cast<int>(i);
            }
            mode->setCurrentIndex(selected);
            active->setText("Active camera: "+formatText(settings.activeFormat));
        };
        auto rebuildControls = [&] {
            if (!item->camera) return;
            auto *panel = new QWidget;
            auto *rows = new QVBoxLayout(panel);
            const auto settings = item->camera->settings();
            for (const auto &control : settings.controls) {
                const auto id = QString::fromStdString(control.id);
                auto *label = new QLabel(QString::fromStdString(control.name), panel); rows->addWidget(label);
                auto *row = new QHBoxLayout;
                auto *slider = new QSlider(Qt::Horizontal, panel); slider->setObjectName("cameraSlider_"+id);
                slider->setAccessibleName(QString::fromStdString(control.name));
                const int steps = static_cast<int>(std::min<int64_t>((static_cast<int64_t>(control.maximum)-control.minimum)/control.step, INT_MAX));
                slider->setRange(0, steps); slider->setValue((control.value-control.minimum)/control.step);
                slider->setTracking(false); row->addWidget(slider, 1);
                auto *number = new QSpinBox(panel); number->setObjectName("cameraValue_"+id);
                number->setAccessibleName(QString::fromStdString(control.name)+studioText(" value"));
                number->setRange(control.minimum, control.maximum); number->setSingleStep(control.step);
                number->setValue(control.value); number->setKeyboardTracking(false); number->setMinimumWidth(78); row->addWidget(number);
                auto *automatic = new QCheckBox(studioText("Auto"), panel); automatic->setObjectName("cameraAuto_"+id);
                automatic->setAccessibleName(QString::fromStdString(control.name)+studioText(" automatic"));
                automatic->setChecked(control.automatic); automatic->setEnabled(control.supportsAuto && control.supportsManual); row->addWidget(automatic);
                auto *reset = button("Reset", "cameraReset_"+id, row, panel);
                reset->setAccessibleName(studioText("Reset ")+QString::fromStdString(control.name));
                reset->setToolTip(studioText("Use the driver's default value, with automatic mode when supported."));
                const auto range = QString("Range %1 to %2; step %3. Values are camera driver units.").arg(control.minimum).arg(control.maximum).arg(control.step);
                number->setToolTip(range); slider->setToolTip(range); label->setToolTip(range);
                if (id == "exposure") label->setToolTip(studioText("Exposure uses powers of two seconds: -7 is 1/128 second. Longer exposure can reduce frame rate."));
                number->setEnabled(control.supportsManual && !control.automatic); slider->setEnabled(number->isEnabled());
                rows->addLayout(row);
                auto submit = [&, control, id, panel, slider, number, automatic, guard](int value, bool autoMode) {
                    // Automatic values can fall between the driver's manual steps.
                    if (!autoMode) {
                        const auto offset = static_cast<int64_t>(std::clamp(value, control.minimum, control.maximum))-control.minimum;
                        value = static_cast<int>(control.minimum+(offset/control.step)*control.step);
                    }
                    panel->setEnabled(false); applyMode->setEnabled(false);
                    feedback->setText("Applying "+QString::fromStdString(control.name)+"...");
                    applyCameraControl(item, id, value, autoMode, [&, control, panel, panelGuard = QPointer<QWidget>(panel), slider, number, automatic, guard](const auto &result) {
                        if (!guard || !panelGuard) return;
                        panel->setEnabled(true); applyMode->setEnabled(true);
                        const auto current = result.control.id.empty() ? control : result.control;
                        const QSignalBlocker blockNumber(number), blockSlider(slider), blockAuto(automatic);
                        number->setValue(current.value); slider->setValue((current.value-current.minimum)/current.step);
                        automatic->setChecked(current.automatic);
                        automatic->setEnabled(current.supportsAuto && current.supportsManual);
                        number->setEnabled(current.supportsManual && !current.automatic); slider->setEnabled(number->isEnabled());
                        feedback->setText(result.success ? QString("%1: %2%3").arg(QString::fromStdString(current.name)).arg(current.value).arg(current.automatic ? " (Auto)" : "")
                            : QString::fromStdString(result.error));
                    });
                };
                QObject::connect(slider, &QSlider::valueChanged, &dialog, [submit, control](int index) { submit(control.minimum+index*control.step, false); });
                QObject::connect(number, &QSpinBox::valueChanged, &dialog, [submit](int value) { submit(value, false); });
                QObject::connect(automatic, &QCheckBox::toggled, &dialog, [submit, number](bool on) { submit(number->value(), on); });
                QObject::connect(reset, &QPushButton::clicked, &dialog, [submit, control] { submit(control.defaultValue, control.supportsAuto); });
            }
            if (settings.controls.empty()) rows->addWidget(new QLabel(studioText("This camera's driver exposes no adjustable image controls."), panel));
            rows->addStretch(); scroll->setWidget(panel);
        };
        bool wasStarting = false;
        QObject::connect(applyMode, &QPushButton::clicked, &dialog, [&] {
            const auto index = mode->currentIndex(); if (index < 0 || static_cast<size_t>(index) >= formats.size()) return;
            const auto requested = formats[index];
            item->cameraWidth = requested.width; item->cameraHeight = requested.height; item->cameraFps = requested.fps;
            stopSource(item); startSource(item);
            wasStarting = true; feedback->setText(studioText("Applying capture mode...")); applyMode->setEnabled(false); changed();
        });
        QTimer previewTimer;
        QObject::connect(&previewTimer, &QTimer::timeout, &dialog, [&] {
            QImage image; { std::lock_guard lock(item->imageMutex); image = item->image; }
            if (!image.isNull()) picture->setPixmap(QPixmap::fromImage(image).scaled(picture->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
            if (item->starting) { wasStarting = true; applyMode->setEnabled(false); }
            else if (wasStarting) { wasStarting = false; applyMode->setEnabled(true); refreshModes(); rebuildControls(); feedback->setText(item->error.isEmpty() ? "Capture mode applied." : item->error); }
            if (item->camera && !item->starting && !item->camera->isCapturing()) feedback->setText(QString::fromStdString(item->camera->lastError()));
        });
        refreshModes(); rebuildControls(); previewTimer.start(100); dialog.exec();
    }

    void addSourceDialog(bool editing = false, bool reconnect = false) {
        const auto existing = editing ? source(selectedSource) : std::shared_ptr<Source>{};
        if (editing && !existing) { message("Select a source to edit."); return; }
        QDialog dialog(q); dialog.setWindowTitle(editing ? "Edit source" : "Add source"); auto *form = new QFormLayout(&dialog);
        QComboBox type; type.setObjectName("sourceKind");
        const std::vector<std::pair<QString, QString>> kinds = {{"Game / window", "window"}, {"Camera / webcam", "camera"},
            {"Microphone / audio input", "microphone"}, {"Desktop audio", "desktop"}, {"Spout2 feed", "spout"},
            {"Browser / remote VDO.Ninja feed", "browser"}, {"Video / audio file", "media"}, {"Image", "image"}, {"Title / slate", "title"}, {"Color", "color"}};
        for (const auto &[label, value] : kinds) {
            if (existing && existing->layoutPlaceholder && (value=="desktop" || value=="microphone")) continue;
            type.addItem(label, value);
        }
        if (existing && type.findData(existing->kind) < 0) type.addItem(existing->kind, existing->kind);
        QLineEdit name; name.setObjectName("sourceName"); name.setPlaceholderText("Optional source name");
        QComboBox device; device.setObjectName("sourceDevice"); device.setMinimumWidth(400);
        QPushButton refreshDevices(studioText("Refresh devices"));refreshDevices.setObjectName("refreshSourceDevices");
        QLineEdit value; value.setObjectName("sourceValue");
        QPushButton browse("Choose file / color");
        QLabel help; help.setObjectName("sourceValidation"); help.setWordWrap(true);
        auto validationError = [&](const QString &text) { help.setText(text); announce(&help, text); };
        QCheckBox transparent("Transparent overlay background (up to 15 fps)"); transparent.setObjectName("browserTransparency");
        QCheckBox colorMetadata("Preserve original video color metadata"); colorMetadata.setObjectName("browserColorMetadata");
        colorMetadata.setToolTip(studioText("Enable if a WebRTC source's colors look wrong. On affected WebView2 versions this may use software decoding and more CPU."));
        QSpinBox audioDelay; audioDelay.setObjectName("sourceAudioDelay"); audioDelay.setRange(0, 500); audioDelay.setSuffix(" ms");
        QComboBox inputChannels;inputChannels.setObjectName("sourceInputChannels");inputChannels.addItem("Stereo (default)",2);inputChannels.addItem("Six separate inputs (experimental)",6);
        inputChannels.setCurrentIndex(existing && existing->inputChannels==6 ? 1 : 0);
        inputChannels.setToolTip(studioText("Requires a 6 to 8 channel format from an audio interface or file. Inputs 1-6 become separate choices in Recording tracks. Program and headphones receive a stereo mix of inputs 1-6."));
        QSpinBox browserWidth, browserHeight;
        browserWidth.setObjectName("browserWidth"); browserWidth.setRange(160,3840); browserWidth.setValue(existing ? existing->browserWidth : Width);
        browserHeight.setObjectName("browserHeight"); browserHeight.setRange(120,3840); browserHeight.setValue(existing ? existing->browserHeight : Height);
        browserWidth.setAccessibleName("Browser viewport width"); browserHeight.setAccessibleName("Browser viewport height");
        audioDelay.setToolTip(studioText("Delay this source's Program audio to match its picture. Headphone monitoring stays immediate."));
        form->addRow("Source type", &type); form->addRow("Name", &name); form->addRow("Device / window", &device);
        form->addRow(&refreshDevices);
        form->addRow("URL / file / text / color", &value); form->addRow(&browse); form->addRow(&transparent); form->addRow(&colorMetadata); form->addRow(&help);
        form->addRow("Audio delay", &audioDelay);
        form->addRow("Input channels", &inputChannels);
        form->addRow("Browser width", &browserWidth); form->addRow("Browser height", &browserHeight);
        if (editing) form->addRow(new QLabel(studioText("Source changes apply to every scene, including Program."), &dialog));
        auto populate = [&] {
            const auto kind = type.currentData().toString(); device.clear();
            form->setRowVisible(&inputChannels,kind=="microphone" || kind=="media");
            if (kind!="microphone" && kind!="media") inputChannels.setCurrentIndex(0);
            transparent.setVisible(kind == "browser" || kind == "guest" || kind == "wireless" || kind == "chat");
            colorMetadata.setVisible(!transparent.isHidden());
            form->setRowVisible(&browserWidth, !transparent.isHidden()); form->setRowVisible(&browserHeight, !transparent.isHidden());
            if (!existing) transparent.setChecked(kind == "chat");
            refreshDevices.setVisible(kind=="camera" || kind=="window" || kind=="spout" || kind=="microphone");
            audioDelay.setEnabled(kind == "browser" || kind == "guest" || kind == "wireless" || kind == "window" || kind == "microphone" || kind == "desktop" || kind == "media");
            audioDelay.setValue(kind == "browser" || kind == "guest" || kind == "wireless" ? 60 : 0);
            value.clear(); value.setVisible(true); device.setVisible(true); browse.setVisible(kind == "image" || kind == "color" || kind == "media");
            if (kind == "window" || kind == "camera" || kind == "spout") {
                const auto devices = kind == "camera" ? core->listCameras() : (kind == "spout" ? core->listSpoutSenders() : core->listWindows());
                for (const auto &info : devices) device.addItem(QString::fromStdString(info.name), QString::fromStdString(info.id));
                value.setVisible(false);
                help.setText(kind=="camera"
                    ? studioText(device.count()?"Select a camera. Connect another camera and use Refresh devices if needed.":"No camera found. Connect or enable a camera, then choose Refresh devices.")
                    : studioText(device.count()?"Select a source. Window audio is captured when supported by Windows.":"No source found. Open the source application, then choose Refresh devices."));
            } else if (kind == "microphone") {
                device.addItem(studioText("Default microphone"), "");
                for (const auto &info : core->listAudioInputDevices()) device.addItem(QString::fromStdString(info.name), QString::fromStdString(info.id));
                value.setVisible(false); help.setText(studioText("Microphones stay on across scenes by default. Use Mute or enable Scene in the audio mixer."));
            } else {
                device.setVisible(false);
                if (kind == "desktop") { value.setVisible(false); help.setText(studioText("Captures other applications, excluding Desktop Studio, its browsers and monitoring. Avoid adding the same game's individual audio twice.")); }
                if (!transparent.isHidden()) { value.setPlaceholderText("https://..."); help.setText(studioText("Browser video runs at up to 30 fps. For overlays, enable Transparent overlay background (up to 15 fps). Open / Invite allows interaction; Escape parks the browser.")); }
                if (kind == "media") help.setText(studioText("Local video or audio file. Playback uses Windows media decoders; H.264/AAC MP4 is recommended. Use Playback controls after adding it."));
                if (kind == "image") help.setText(studioText("PNG, JPEG and other Qt-supported images. Transparent PNGs remain transparent."));
                if (kind == "title") { value.setText(studioText("Your title")); help.setText(studioText("A full-frame title card. Resize and position it on the canvas.")); }
                if (kind == "color") { value.setText(studioText("#24466f")); help.setText(studioText("A solid color layer.")); }
            }
            form->setRowVisible(&device,!device.isHidden());
            form->setRowVisible(&value,!value.isHidden());
            form->setRowVisible(&audioDelay,audioDelay.isEnabled());
        };
        QObject::connect(&type, &QComboBox::currentIndexChanged, &dialog, populate);
        QObject::connect(&browse, &QPushButton::clicked, &dialog, [&] {
            if (type.currentData() == "image" || type.currentData() == "media") {
                const auto file = QFileDialog::getOpenFileName(&dialog, "Choose file", {}, type.currentData() == "image" ? "Images (*.png *.jpg *.jpeg *.webp *.bmp)" : "Media (*.mp4 *.m4v *.mov *.wmv *.avi *.mp3 *.wav *.m4a);;All files (*)");
                if (!file.isEmpty()) value.setText(file);
            } else {
                const auto color = QColorDialog::getColor(QColor(value.text()), &dialog);
                if (color.isValid()) value.setText(color.name());
            }
        });
        QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel); form->addRow(&buttons);
        QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        QObject::connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            const auto kind = type.currentData().toString();
            if (device.isVisible() && device.count() == 0) { validationError(studioText("No source found. Connect a device or open a window first.")); return; }
            if (transparent.isVisible() && !webUrl(value.text().trimmed())) { validationError(studioText("Enter a complete http:// or https:// source URL.")); return; }
            if (kind == "color" && !QColor(value.text()).isValid()) { validationError(studioText("Enter a valid color, for example #24466f.")); return; }
            if (kind == "media" && !QFileInfo(value.text()).isFile()) { validationError(studioText("Choose an existing local media file.")); return; }
            if (kind == "image" && !QFileInfo(value.text()).isFile()) { validationError(studioText("Choose an existing image file.")); return; }
            const bool replaceSlot = existing && existing->layoutPlaceholder && kind != "title";
            auto item = existing && !replaceSlot ? existing : std::make_shared<Source>();
            const int channels=inputChannels.currentData().toInt();
            if (existing && channels!=item->inputChannels && recordingBusy()) { validationError("Stop recording before changing input channels.");return; }
            const auto locator = device.isVisible() ? device.currentData().toString() : value.text().trimmed();
            // Labels and audio delay do not change the capture session. Keeping it
            // alive avoids dropping video/audio or rejoining a remote guest.
            const bool restart = existing && (reconnect || kind != item->kind ||
                locator != item->locator || transparent.isChecked() != item->transparent || colorMetadata.isChecked() != item->preserveColorMetadata ||
                browserWidth.value() != item->browserWidth || browserHeight.value() != item->browserHeight || channels!=item->inputChannels);
            if (restart && device.isVisible() && device.currentData(Qt::UserRole+1).toBool()) {
                validationError(studioText("The saved device is unavailable. Select an available device to reconnect.")); return;
            }
            if (replaceSlot) {
                // Keep every scene reference. A separate object leaves the old
                // title intact in the undo history and out of the audio thread.
                item->id = existing->id;
            } else if (restart) { item->browserRestarts.clear(); stopSource(item); }
            item->kind = kind; item->transparent = transparent.isChecked();
            item->inputChannels=channels;
            if (channels!=6) for (int n=0;n<6;++n) recordAudioSources.removeAll(item->channelKey(n));
            item->preserveColorMetadata = colorMetadata.isChecked();
            item->browserWidth = browserWidth.value(); item->browserHeight = browserHeight.value();
            item->audioDelayMs = audioDelay.value();
            if (kind == "camera" && locator != item->locator) {
                item->cameraControls = {}; item->cameraWidth = Width; item->cameraHeight = Height; item->cameraFps = 30;
            }
            if (kind == "window" && locator != item->locator) { item->windowTitle.clear(); item->windowExecutable.clear(); }
            item->locator = locator;
            item->name = name.text().trimmed();
            if (item->name.isEmpty()) item->name = device.isVisible() ? device.currentText() : type.currentText();
            if (kind == "color") item->color = QColor(item->locator);
            if (!existing && (kind == "microphone" || kind == "desktop")) item->followsScene = false;
            if (!existing && kind == "microphone") item->monitored = false;
            if (replaceSlot) {
                std::lock_guard lock(sourcesMutex);
                const auto it = std::find(sources.begin(),sources.end(),existing);
                if (it == sources.end()) { validationError(studioText("This slot no longer exists.")); return; }
                *it = item;
            }
            if (existing) { if (restart) startSource(item); rebuild(); changed(); if (replaceSlot) updateAudioRouting(); }
            else appendSource(item);
            dialog.accept();
        });
        QObject::connect(&refreshDevices,&QPushButton::clicked,&dialog,[&]{
            const auto previous=device.currentData();const auto label=device.currentText();
            const auto text=value.text();const int delay=audioDelay.value();const bool overlay=transparent.isChecked();
            populate();value.setText(text);audioDelay.setValue(delay);transparent.setChecked(overlay);
            const int index=device.findData(previous);
            if (index>=0) device.setCurrentIndex(index);
            else if (existing && previous.isValid()) {device.addItem(label,previous);device.setItemData(device.count()-1,true,Qt::UserRole+1);device.setCurrentIndex(device.count()-1);}
        });
        if (existing) { type.setCurrentIndex(type.findData(existing->kind)); type.setEnabled(existing->layoutPlaceholder && !reconnect); }
        populate();
        if (existing) {
            name.setText(existing->name); value.setText(existing->locator); transparent.setChecked(existing->transparent);
            colorMetadata.setChecked(existing->preserveColorMetadata);
            audioDelay.setValue(existing->audioDelayMs);
            const int selectedDevice = device.findData(existing->locator);
            if (selectedDevice >= 0) device.setCurrentIndex(selectedDevice);
            else if (!device.isHidden()) {
                // Never substitute the first camera/mic/window when the saved
                // device is disconnected. Renaming it must retain its identity.
                device.insertItem(0, "Unavailable device (saved selection)", existing->locator);
                device.setItemData(0, true, Qt::UserRole+1);
                device.setItemData(0, "Choose another device to reconnect this source.", Qt::ToolTipRole);
                device.setCurrentIndex(0);
            }
        }
        dialog.exec();
    }

    void appendSource(const std::shared_ptr<Source> &item, bool visible = true) {
        if (sources.size() >= 32) { message("This version supports up to 32 sources per show."); return; }
        { std::lock_guard lock(sourcesMutex); sources.push_back(item); }
        preview().layers.push_back({item->id,{0,0,1,1},visible}); selectedSource = item->id;
        startSource(item); rebuild(); changed();
    }

    void startSource(const std::shared_ptr<Source> &item) {
        item->error.clear(); item->lastFrame = 0; item->frames = 0;
        item->openedAt = now100ns(); item->lastSignal = 0;
        item->bufferedBrowser = !item->transparent && (item->kind == "browser" || item->kind == "guest" || item->kind == "wireless" || item->kind == "chat");
        item->captureValid = std::make_shared<std::atomic<bool>>(true);
        const auto valid = item->captureValid;
        item->audioActive = item->hasAudio();
        const std::weak_ptr<Source> weak = item;
        auto frame = [weak, valid](video::CapturedFrame captured) {
            const auto item = weak.lock();
            if (!item || !*valid) return;
            auto image = takeFrameImage(std::move(captured)); if (image.isNull()) return;
            std::lock_guard lock(item->imageMutex); item->image = std::move(image); item->imageStraightAlpha = true;
            item->lastFrame = now100ns(); ++item->frames;
        };
        auto imageFrame = [weak, valid](QImage image) {
            const auto item = weak.lock(); if (!item || !*valid || image.isNull()) return;
            std::lock_guard lock(item->imageMutex); item->image = std::move(image); item->imageStraightAlpha = true;
            item->lastFrame = now100ns(); ++item->frames;
        };
        auto audioChunk = [weak, valid](audio::StreamChunk &&chunk) {
            const auto item = weak.lock(); if (!item || !*valid) return;
            std::lock_guard lock(item->audioMutex);
            if (!*valid) return;
            item->receivedChannels=int(chunk.channels);
            if (item->inputChannels==6 && chunk.channels<6) {
                item->samples.clear();item->delayedSamples.clear();item->appliedDelayMs=-1;item->sixAudio.reset();item->resampler={};return;
            }
            auto normalized = audio::normalizeAudioForOpus(chunk, &item->resampler,uint32_t(item->inputChannels.load()));
            // File picture and PCM share a presentation delay. Anchor the PCM
            // queue to its first sample's time, not its early decode arrival.
            // Browser delay is applied persistently in the mixer below; native
            // device capture keeps its existing latency and bounded PCM queue.
            if (item->kind == "media" && !item->audioReadyAt && !normalized.empty())
                item->audioReadyAt = chunk.captureTime100ns+MediaPresentationDelay100ns;
            item->samples.insert(item->samples.end(), normalized.begin(), normalized.end());
            // Keep at most 200 ms. A stalled UI must not accumulate delayed audio.
            while (item->samples.size() > size_t(9600*item->inputChannels.load())) item->samples.pop_front();
        };
        if (item->kind == "window" || item->kind == "camera" || item->kind == "spout" || item->kind == "microphone" || item->kind == "desktop") {
            struct Captures {
                std::unique_ptr<IsolatedSource> window;
                std::unique_ptr<IsolatedSource> camera;
                std::unique_ptr<IsolatedSource> spout;
                std::unique_ptr<IsolatedSource> audio;
                QString error, locator, title, executable;
            };
            auto result = std::make_shared<Captures>();
            const auto kind = item->kind, locator = item->locator, title = item->windowTitle, executable = item->windowExecutable;
            const auto cleanup = item->cleanup; const auto completion = std::make_shared<std::promise<void>>();
            item->cleanup = completion->get_future().share();
            const int width = Width, height = Height, fps = canvasFps;
            const int cameraWidth = item->cameraWidth, cameraHeight = item->cameraHeight; const double cameraFps = item->cameraFps;
            const bool preserveInputChannels = item->inputChannels==6;
            item->starting = true; const auto guard = QPointer<MixerWidget>(q);
            QThreadPool::globalInstance()->start([this, guard, weak, valid, result, kind, locator, title, executable, cleanup, width, height, fps, cameraWidth, cameraHeight, cameraFps, preserveInputChannels, imageFrame, audioChunk, completion]() mutable {
                if (cleanup.valid()) cleanup.wait();
                if (!*valid) { completion->set_value(); return; }
                auto audioResult = [&](const audio::CaptureResult &value) { if (!value.success) result->error = "Audio unavailable: "+QString::fromStdString(value.error); };
                if (kind == "camera") {
                    result->camera = std::make_unique<IsolatedSource>("camera"); result->camera->setImageCallback(imageFrame);
                    if (!result->camera->startCapture(locator.toStdString(), cameraWidth, cameraHeight, cameraFps)) result->error = QString::fromStdString(result->camera->lastError());
                } else if (kind == "window") {
                    result->window = std::make_unique<IsolatedSource>("window"); result->window->setImageCallback(imageFrame);
                    const auto windows = result->window->getWindows(); const video::WindowInfo *match = nullptr;
                    for (const auto &info : windows) if (QString::fromStdString(info.id) == locator &&
                        (executable.isEmpty() || QString::fromStdString(info.executableName) == executable) &&
                        (title.isEmpty() || QString::fromStdString(info.name) == title)) match = &info;
                    if (!match && !title.isEmpty() && !executable.isEmpty()) {
                        int matches = 0;
                        for (const auto &info : windows) if (QString::fromStdString(info.name) == title && QString::fromStdString(info.executableName) == executable) { match = &info; ++matches; }
                        if (matches != 1) match = nullptr;
                    }
                    if (!match || !result->window->startCapture(match->id, width, height, fps, true)) result->error = "Window unavailable. Waiting for the saved window; use Reconnect to select another.";
                    else {
                        result->locator = QString::fromStdString(match->id); result->title = QString::fromStdString(match->name); result->executable = QString::fromStdString(match->executableName);
                        result->audio = std::make_unique<IsolatedSource>("audio"); audioResult(result->audio->StartStreamCapture(match->processId, audioChunk));
                    }
                } else if (kind == "spout") {
                    result->spout = std::make_unique<IsolatedSource>("spout"); result->spout->setImageCallback(imageFrame);
                    if (!result->spout->startCapture(locator.toStdString(), width, height, fps)) result->error = "Spout sender unavailable. Waiting for it to return.";
                } else {
                    result->audio = std::make_unique<IsolatedSource>("audio");
                    if (kind == "desktop") audioResult(result->audio->StartStreamCapture(static_cast<uint32_t>(QCoreApplication::applicationPid()), audioChunk, true));
                    else audioResult(result->audio->StartInputDeviceStreamCapture(locator.toStdString(), audioChunk, preserveInputChannels));
                }
                if (!*valid || !guard) { result.reset(); completion->set_value(); return; }
                QMetaObject::invokeMethod(guard, [this, weak, valid, result, completion]() mutable {
                    const auto item = weak.lock(); if (!item || !*valid || !running) {
                        QThreadPool::globalInstance()->start([result = std::move(result), completion]() mutable { result.reset(); completion->set_value(); }); return;
                    }
                    item->window = std::move(result->window); item->camera = std::move(result->camera); item->spout = std::move(result->spout); item->audio = std::move(result->audio);
                    item->starting = false; item->error = result->error;
                    if (!result->locator.isEmpty()) { item->locator = result->locator; item->windowTitle = result->title; item->windowExecutable = result->executable; }
                    if (item->error.isEmpty()) item->retryAttempts = 0;
                    else { item->retryAttempts = std::min(5, item->retryAttempts+1); message(item->name+": "+item->error); }
                    item->retryAt = now100ns()+int64_t(std::min(30, 1 << item->retryAttempts))*10000000;
                    if (item->camera && item->camera->isCapturing()) for (auto it = item->cameraControls.begin(); it != item->cameraControls.end(); ++it) {
                        const auto setting = it.value().toObject(); applyCameraControl(item, it.key(), setting["value"].toInt(), setting["auto"].toBool(), {}, false);
                    }
                    completion->set_value(); changed();
                }, Qt::QueuedConnection);
            });
        } else if (item->kind == "media") {
            item->mediaFrameInterval = 10000000/std::max(1,canvasFps);
            item->media = std::make_unique<IsolatedSource>("media"); item->media->setLoop(item->mediaLoop);
            item->media->onDiscontinuity([weak = std::weak_ptr<Source>(item)] {
                if (auto source = weak.lock()) {
                    { std::lock_guard lock(source->audioMutex); source->samples.clear(); source->delayedSamples.clear(); source->appliedDelayMs = -1; source->audioReadyAt = 0; source->sixAudio.reset();source->resampler={}; }
                    { std::lock_guard lock(source->imageMutex); source->mediaFrames.clear(); }
                }
            });
            item->media->setTimedImageCallback([weak, valid](QImage image, int64_t timestamp) {
                const auto source = weak.lock(); if (!source || !*valid || image.isNull()) return;
                std::lock_guard lock(source->imageMutex);
                // Keep one picture per output interval. A 120/240 fps file
                // must not evict every due picture from the short jitter
                // buffer before a 30/60 fps compositor gets to select it.
                const auto interval = source->mediaFrameInterval.load();
                if (!source->mediaFrames.empty() && source->mediaFrames.back().timestamp/interval == timestamp/interval)
                    source->mediaFrames.back() = {std::move(image), timestamp};
                else source->mediaFrames.push_back({std::move(image), timestamp});
                while (source->mediaFrames.size() > 6) source->mediaFrames.pop_front();
                source->imageStraightAlpha = true; source->lastFrame = now100ns(); ++source->frames;
            });
            item->media->setPaused(item->mediaPaused); item->media->start(item->locator, frame, audioChunk,item->inputChannels==6);
        } else if (item->kind == "browser" || item->kind == "guest" || item->kind == "wireless" || item->kind == "chat") {
            if (!webUrl(item->locator)) { item->error = "Invalid browser URL."; return; }
            item->browser = new BrowserSource(item->id, QUrl(item->locator), true, item->transparent, false, item->preserveColorMetadata, QSize(item->browserWidth, item->browserHeight));
            QObject::connect(item->browser, &BrowserSource::restartRequired, q, [this, weak, valid] {
                if (auto item = weak.lock(); item && *valid && running) {
                    const auto now = now100ns();
                    while (!item->browserRestarts.empty() && now-item->browserRestarts.front() > 600000000)
                        item->browserRestarts.pop_front();
                    stopSource(item);
                    if (item->browserRestarts.size() >= 3) {
                        item->error = "Browser repeatedly crashed or stalled. Automatic reconnect paused; use Reconnect to try again.";
                        message(item->name+": "+item->error);
                    } else { item->browserRestarts.push_back(now); startSource(item); }
                }
            }, Qt::QueuedConnection);
            QObject::connect(item->browser, &BrowserSource::recovered, q, [weak, valid] { if (auto item = weak.lock(); item && *valid) item->error.clear(); });
            QObject::connect(item->browser, &BrowserSource::frameReady, q, [this, weak, valid](const QImage &image) {
                if (auto item = weak.lock(); item && *valid) {
                    {
                        std::lock_guard lock(item->imageMutex);
                        const auto arrived = now100ns();
                        if (item->bufferedBrowser) {
                            if (!item->browserArrivals.empty() && arrived-item->browserArrivals.back() > 5000000) item->browserArrivals.clear();
                            item->browserArrivals.push_back(arrived);
                            while (item->browserArrivals.size() > 31) item->browserArrivals.pop_front();
                            const auto span = arrived-item->browserArrivals.front();
                            const double rate = span > 0 ? (item->browserArrivals.size()-1)*10000000.0/span : 0;
                            const bool regular = item->browserArrivals.size() == 31 && rate >= (item->browserRegular ? 27.5 : 28.5);
                            if (regular != item->browserRegular) { item->browserRegular = regular; item->browserPresentAt = 0; }
                            item->browserFrames.push_back({image, arrived});
                            while (item->browserFrames.size() > 3) item->browserFrames.pop_front();
                        } else item->image = image;
                        item->lastFrame = arrived; ++item->frames;
                    }
                    // A replacement proxy starts with no error, so it need not
                    // emit recovered(). Retire its previous warning when usable
                    // pictures return, without overwriting a later user message.
                    if (item->error.isEmpty() && !item->browserStatusMessage.isEmpty()) {
                        if (status->text() == item->browserStatusMessage) message(item->name+": Browser video resumed.");
                        item->browserStatusMessage.clear();
                    }
                }
            });
            QObject::connect(item->browser, &BrowserSource::errorOccurred, q, [this, weak, valid](const QString &message) {
                if (auto item = weak.lock(); item && *valid) {
                    item->error = message;
                    { std::lock_guard lock(item->imageMutex); item->image = {}; item->browserFrames.clear(); item->browserArrivals.clear(); item->browserRegular = false; item->browserPresentAt = 0; }
                    item->browserStatusMessage = item->name+": "+message;
                    this->message(item->browserStatusMessage);
                }
            });
            QObject::connect(item->browser, &BrowserSource::audioReady, q, [weak, audioChunk](const QByteArray &pcm, int rate) {
                const auto item = weak.lock(); if (!item || !item->hasAudio()) return;
                audio::StreamChunk chunk; chunk.sampleRate = rate; chunk.captureTime100ns = now100ns();
                chunk.samples.resize(pcm.size()/2);
                for (qsizetype i = 0; i < pcm.size()/2; ++i) chunk.samples[i] = qFromLittleEndian<qint16>(pcm.constData()+i*2)/32768.0f;
                audioChunk(std::move(chunk));
            }, Qt::DirectConnection); // audioChunk owns its lock and checks capture validity.
        } else if (item->kind == "image") {
            // Decode and transfer large stills away from the render thread.
            // Native image codecs run in a disposable, bounded worker process.
            using ImageResult = std::pair<QImage, QString>;
            item->starting = true;
            auto *watcher = new QFutureWatcher<ImageResult>(q);
            QObject::connect(watcher, &QFutureWatcher<ImageResult>::finished, q, [this, watcher, weak, valid] {
                auto result = watcher->result(); watcher->deleteLater();
                const auto item = weak.lock(); if (!item || !*valid || !running) return;
                item->starting = false; item->error = result.second;
                { std::lock_guard lock(item->imageMutex); item->image = std::move(result.first); item->imageStraightAlpha = false; }
                if (!item->error.isEmpty()) message(item->name+": "+item->error);
            });
            watcher->setFuture(QtConcurrent::run(&imageLoadPool(), [valid, locator = item->locator, size = QSize(Width*2, Height*2)]() -> ImageResult {
                if (!*valid) return {};
                ProcessWorker worker;
                if (!worker.start("image")) return {{}, "Image worker could not start: "+worker.error()};
                const auto reply = worker.call({{"op", "load"}, {"locator", locator}, {"width", size.width()}, {"height", size.height()}}, nullptr, 0, nullptr, 15000);
                if (!reply["ok"].toBool()) return {{}, reply["error"].toString("Image worker stopped before decoding completed.")};
                auto image = worker.image(true);
                for (int attempt = 0; image.isNull() && *valid && worker.alive() && attempt < 50; ++attempt) {
                    worker.waitForMedia(10); image = worker.image(true);
                }
                if (image.isNull()) return {{}, "Image worker returned no picture."};
                return {std::move(image), {}};
            }));
        } else {
            QImage image(Width, Height, QImage::Format_ARGB32_Premultiplied); image.fill(item->color);
            if (item->kind == "title") {
                QPainter painter(&image); painter.setRenderHint(QPainter::TextAntialiasing);
                painter.setPen(Qt::white); QFont font("Segoe UI", 48, QFont::DemiBold); painter.setFont(font);
                painter.drawText(image.rect().adjusted(60, 60, -60, -60), Qt::AlignCenter | Qt::TextWordWrap, item->locator);
            }
            std::lock_guard lock(item->imageMutex); item->image = image;
        }
        if (!item->error.isEmpty()) message(item->name+": "+item->error);
    }

    void stopSource(const std::shared_ptr<Source> &item) {
        if (chatDockSource == item->id) {
            delete chatDock.data();
            chatDockSource.clear();
        }
        item->audioActive = false;
        ++item->cameraGeneration;
        *item->captureValid = false; item->starting = false;
        struct Retired {
            std::unique_ptr<IsolatedSource> window;
            std::unique_ptr<IsolatedSource> camera;
            std::unique_ptr<IsolatedSource> spout;
            std::unique_ptr<IsolatedSource> audio;
            std::unique_ptr<IsolatedSource> media;
        };
        auto retired = std::make_shared<Retired>();
        retired->window = std::move(item->window); retired->camera = std::move(item->camera);
        retired->spout = std::move(item->spout); retired->audio = std::move(item->audio); retired->media = std::move(item->media);
        auto promise = std::make_shared<std::promise<void>>(); const auto prior = item->cleanup;
        item->cleanup = promise->get_future().share();
        QThreadPool::globalInstance()->start([retired, promise, prior]() mutable { if (prior.valid()) prior.wait(); retired.reset(); promise->set_value(); });
        delete item->browser.data();
        { std::lock_guard lock(item->audioMutex); item->samples.clear(); item->delayedSamples.clear(); item->appliedDelayMs = -1; item->audioReadyAt = 0; item->resampler = {};item->sixAudio.reset();item->receivedChannels=0; }
        { std::lock_guard lock(item->imageMutex); item->image = {}; item->mediaFrames.clear(); item->browserFrames.clear(); item->browserArrivals.clear(); item->browserRegular = false; item->browserPresentAt = 0; }
        item->error.clear(); item->peak = 0;
    }

    void removeSource(const QString &id) {
        auto item = source(id); if (!item) return;
        const bool usedOnProgram = std::any_of(program.layers.begin(), program.layers.end(), [&](const auto &layer) { return layer.source == item->id && layer.visible && item->admitted; });
        if (studioMode && (usedOnProgram || (fading && std::any_of(previous.layers.begin(), previous.layers.end(), [&](const auto &layer) { return layer.source == item->id && layer.visible && item->admitted; })))) {
            message("Take a scene without this source before removing it from the show."); return;
        }
        for (auto &scene : scenes) std::erase_if(scene.layers, [&](const auto &layer) { return layer.source == item->id; });
        { std::lock_guard lock(sourcesMutex); std::erase(sources, item); }
        recordAudioSources.removeAll(item->id); recordIsoSources.removeAll(item->id);
        for (int n=0;n<6;++n) recordAudioSources.removeAll(item->channelKey(n));
        // Destroy capture owners on the UI thread, including WebView2's apartment.
        item->onProgram = false;
        if (auto output = item->guestReturn.exchange({})) QThreadPool::globalInstance()->start([output] { output->stop(); });
        stopSource(item);
        if (selectedSource == item->id) selectedSource.clear();
        rebuild(); changed();
    }

    void populateMonitorDevices(const std::vector<MonitorDevice> &devices) {
        const QSettings settings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer");
        const auto key = monitorDevice->count() ? monitorDevice->currentData(Qt::UserRole+1).toString() : settings.value("mixer/monitorDevice", "default").toString();
        const auto name = monitorDevice->count() ? monitorDevice->currentData(Qt::UserRole+2).toString() : settings.value("mixer/monitorDeviceName", key).toString();
        const QSignalBlocker block(monitorDevice);
        monitorDevice->clear();
        for (const auto &device : devices) {
            monitorDevice->addItem(device.name, device.id);
            monitorDevice->setItemData(monitorDevice->count()-1, device.key, Qt::UserRole+1);
            monitorDevice->setItemData(monitorDevice->count()-1, device.name, Qt::UserRole+2);
            monitorDevice->setItemData(monitorDevice->count()-1, device.name, Qt::ToolTipRole);
        }
        int selected = monitorDevice->findData(key, Qt::UserRole+1);
        if (selected < 0) {
            monitorDevice->addItem(studioText("Unavailable: ")+name, -2); selected = monitorDevice->count()-1;
            monitorDevice->setItemData(selected, key, Qt::UserRole+1);
            monitorDevice->setItemData(selected, name, Qt::UserRole+2);
        }
        monitorDevice->setCurrentIndex(selected);
        updateMonitorAvailability();
        // The audio thread uses pointer identity to detect a route change.
        // Refreshing the list must not reopen a working named endpoint.
        if (key == "default" || *monitorDeviceKey.load() != key)
            monitorDeviceKey.store(std::make_shared<const QString>(key));
    }
    void updateMonitorAvailability() {
        const bool available = monitorDevice->currentIndex() >= 0 && monitorDevice->currentData().toInt() >= -1;
        if (!available) monitorEnable->setChecked(false);
        monitorEnable->setEnabled(available);
        monitorEnable->setToolTip(available ? QString() : studioText("Connect headphones or speakers and click Refresh, or select another output."));
    }
    void refreshMonitorDevices() {
        if (monitorDevicesRefreshing) return;
        if (!monitorDevice->count()) {
            monitorDevice->setPlaceholderText(studioText("Checking playback devices…"));
            updateMonitorAvailability();
        }
        monitorDevicesRefreshing = true;
        auto promise = std::make_shared<std::promise<std::vector<MonitorDevice>>>();
        auto future = std::make_shared<std::future<std::vector<MonitorDevice>>>(promise->get_future());
        QThreadPool::globalInstance()->start([promise] { promise->set_value(AudioMonitor::devices()); });
        auto *poll = new QTimer(q); poll->setInterval(50);
        QObject::connect(poll, &QTimer::timeout, q, [this, future, poll] {
            if (future->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            poll->stop(); poll->deleteLater(); monitorDevicesRefreshing = false;
            populateMonitorDevices(future->get());
        });
        poll->start();
    }
    void updateInviteReturn(const std::shared_ptr<Source> &item) {
        QUrl url(item->invite); QUrlQuery query(url);
        query.removeAllQueryItems("view"); query.removeAllQueryItems("novideo"); query.removeAllQueryItems("noaudio");
        // An explicitly empty view list prevents a send-only room member from
        // receiving all room peers. novideo controls incoming video, not capture.
        query.addQueryItem("view", item->returnMode == "none" ? QString() : item->returnId);
        if (item->returnMode != "video") query.addQueryItem("novideo", "");
        if (item->returnMode == "none") query.addQueryItem("noaudio", "");
        url.setQuery(query); item->invite = url.toString(QUrl::FullyEncoded);
    }
    void refreshGuestReturns() {
        for (const auto &item : sources) {
            const bool enable = guestReturnEnabled->isChecked() && !item->returnId.isEmpty() && item->returnMode != "none";
            if (enable && !item->guestReturn.load()) item->guestReturn.store(std::make_shared<GuestReturn>(item->returnId, roomPassword, room, Width, Height));
            if (!enable) if (auto previous = item->guestReturn.exchange({})) QThreadPool::globalInstance()->start([previous] { previous->stop(); });
        }
    }
    std::shared_ptr<Source> createInvite(bool cameraOnly, const QString &name) {
        if (sources.size() >= 32) { message("This version supports up to 32 sources."); return {}; }
        auto item = std::make_shared<Source>(); item->kind = cameraOnly ? "wireless" : "guest"; item->name = name.trimmed();
        item->followsScene = cameraOnly;
        item->returnMode = cameraOnly ? "none" : "video";
        item->audioDelayMs = 60; item->admitted = false; item->returnId = "return"+newId().remove('-').left(24);
        const auto stream = "mix" + newId().remove('-'); const auto password = roomPassword;
        QUrl view("https://vdo.ninja/"); QUrlQuery viewQuery;
        viewQuery.addQueryItem("view", stream); viewQuery.addQueryItem("password", password);
        viewQuery.addQueryItem("room", room);
        viewQuery.addQueryItem("solo", ""); viewQuery.addQueryItem("cleanoutput", ""); view.setQuery(viewQuery); item->locator = view.toString(QUrl::FullyEncoded);
        QUrl push("https://vdo.ninja/"); QUrlQuery pushQuery;
        pushQuery.addQueryItem("push", stream); pushQuery.addQueryItem("password", password); pushQuery.addQueryItem("label", item->name);
        pushQuery.addQueryItem("room", room); pushQuery.addQueryItem("view", item->returnId);
        if (cameraOnly) pushQuery.addQueryItem("rear", "");
        push.setQuery(pushQuery); item->invite = push.toString(QUrl::FullyEncoded);
        updateInviteReturn(item); return item;
    }
    void addInvite(bool cameraOnly) {
        bool ok; const auto name = QInputDialog::getText(q, cameraOnly ? "Wireless camera" : "Invite guest", "Source name", QLineEdit::Normal,
            cameraOnly ? "Wireless camera" : "Guest", &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        auto item = createInvite(cameraOnly, name); if (!item) return; appendSource(item);
        if (!cameraOnly) guestReturnEnabled->setChecked(true);
        refreshGuestReturns(); showInvite(item);
    }
    void openTalkback() {
        if (!talkback) {
            QUrl url("https://vdo.ninja/"); QUrlQuery query;
            query.addQueryItem("director", room); query.addQueryItem("password", roomPassword);
            query.addQueryItem("vd", "0"); query.addQueryItem("muted", ""); query.addQueryItem("deaf", "");
            query.addQueryItem("label", "Studio talkback"); url.setQuery(query);
            talkback = new BrowserSource("talkback-"+room, url, false, false, true);
            talkback->setWindowTitle("Desktop Studio - Guest talkback (use headphones)");
            QObject::connect(talkback, &BrowserSource::errorOccurred, q, [this](const QString &text) { message(text); });
        }
        talkback->interact();
        message("Talkback: join with your microphone, then use the room's talk controls. It starts muted and deaf; monitor guests in Studio to avoid doubling audio.");
    }
    void showInvite(const std::shared_ptr<Source> &item) {
        QDialog dialog(q); dialog.setWindowTitle(item->name+" - invite"); auto *layout = new QVBoxLayout(&dialog);
        auto *help = new QLabel(studioText("Send this private link to the guest or open it on your phone.\nThey choose their camera and microphone, then join. Use headphones.\nPrivate talkback sends your microphone inputs only to guests.\nGuests join backstage. Select their source and choose Admit / Backstage when ready. Program return sends the show with their own audio removed."), &dialog); layout->addWidget(help);
        auto *url = new QLineEdit(item->invite, &dialog); url->setReadOnly(true); url->setMinimumWidth(620); url->setObjectName("inviteUrl"); layout->addWidget(url);
        auto *returnChoice = new QComboBox(&dialog); returnChoice->setObjectName("inviteReturnMode");
        returnChoice->setAccessibleName(studioText("Return to invited source"));
        returnChoice->addItem(studioText("No return (send-only camera)"), "none");
        returnChoice->addItem(studioText("Audio return only (mix-minus)"), "audio");
        returnChoice->addItem(studioText("Program video and mix-minus audio"), "video");
        returnChoice->setCurrentIndex(returnChoice->findData(item->returnMode)); layout->addWidget(returnChoice);
        auto *returnHelp = new QLabel(studioText("Admitted guests stay audible on Program and hear one another even off-screen, without their own voice. Use Mute or Backstage to silence them, or enable Scene to follow their picture.\nChanging return mode updates the invite link; reopen the new link on the device. Wireless cameras default to no return."), &dialog);
        returnHelp->setWordWrap(true); layout->addWidget(returnHelp);
        QObject::connect(returnChoice, &QComboBox::currentIndexChanged, &dialog, [this, item, returnChoice, url] {
            item->returnMode = returnChoice->currentData().toString(); updateInviteReturn(item); url->setText(item->invite);
            if (item->returnMode != "none") guestReturnEnabled->setChecked(true);
            refreshGuestReturns(); changed();
        });
        auto *buttons = new QHBoxLayout;
        auto *copy = button("Copy invite link", "copyInvite", buttons, &dialog);
        auto *open = button("Open invite", "openInvite", buttons, &dialog);
        auto *inspect = button("Interact with receiver", "inspectReceiver", buttons, &dialog);
        auto *close = button("Done", "closeInvite", buttons, &dialog); layout->addLayout(buttons);
        QObject::connect(copy, &QPushButton::clicked, &dialog, [url, copy] { QApplication::clipboard()->setText(url->text()); copy->setText(studioText("Copied")); });
        QObject::connect(open, &QPushButton::clicked, &dialog, [item] { QDesktopServices::openUrl(QUrl(item->invite)); });
        QObject::connect(inspect, &QPushButton::clicked, &dialog, [item] { if (item->browser) item->browser->interact(); });
        QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept); dialog.exec();
    }
    void openChatSource(const std::shared_ptr<Source> &item) {
        const QUrl overlay(item->locator);
        const QUrlQuery params(overlay);
        if (overlay.host() != "socialstream.ninja" || params.queryItemValue("session").isEmpty()) {
            // A custom overlay owns its own controls and session.
            if (item->browser) item->browser->interact();
            return;
        }
        if (overlay.path() == "/dock.html" && params.hasQueryItem("litetest")) {
            if (liteDock) liteDock->interact();
            else setupSocialStream(true);
            return;
        }
        // Parked docks retain the operator's messages and scroll position.
        if (!chatDock || chatDockSource != item->id) {
            QUrl dock("https://socialstream.ninja/dock.html");
            QUrlQuery query;
            for (const auto &key : {"session", "password", "server", "server2", "server3", "localserver", "localserverport"})
                if (params.hasQueryItem(key)) query.addQueryItem(key, params.queryItemValue(key, QUrl::FullyEncoded));
            dock.setQuery(query);
            delete chatDock.data();
            chatDockSource = item->id;
            chatDock = new BrowserSource("chat-dock", dock, false);
            chatDock->setWindowTitle(studioText("Desktop Studio - Social Stream chat dock"));
            QObject::connect(chatDock,&BrowserSource::errorOccurred,q,[this](const QString &error){ message(error); });
            QObject::connect(chatDock,&BrowserSource::restartRequired,chatDock,&QObject::deleteLater);
        }
        chatDock->interact();
    }

    void setupSocialStream(bool lite) {
        QDialog dialog(q);
        dialog.setWindowTitle(lite ? studioText("Social Stream Lite") : studioText("Social Stream Ninja"));
        auto *layout = new QVBoxLayout(&dialog);
        auto *help = new QLabel(lite
            ? studioText("Open Lite and keep it running. Under Chat overlay, choose Copy link and paste it below.")
            : studioText("Enter your Social Stream session ID for featured messages, or paste an overlay URL."), &dialog);
        help->setWordWrap(true);
        layout->addWidget(help);
        if (lite) {
            auto *actions = new QHBoxLayout;
            layout->addLayout(actions);
            auto *open = button("Open Lite","openLite",actions,&dialog);
            auto *external = button("Open in browser","externalLite",actions,&dialog);
            external->setToolTip(studioText("Use your usual browser if a platform requires sign-in there."));
            auto *stop = button("Stop Lite","stopLite",actions,&dialog);
            stop->setEnabled(liteDock);
            QObject::connect(open,&QPushButton::clicked,&dialog,[this,stop] {
                if (!liteDock) {
                    // This is an operator window. Never feed setup or sign-in pages to Program.
                    liteDock = new BrowserSource("social-stream-lite",QUrl("https://socialstream.ninja/lite/?view=dock"),false);
                    liteDock->setWindowTitle(studioText("Desktop Studio - Social Stream Lite"));
                    QObject::connect(liteDock,&BrowserSource::errorOccurred,q,[this](const QString &error){ message(error); });
                    QObject::connect(liteDock,&BrowserSource::restartRequired,liteDock,&QObject::deleteLater);
                }
                stop->setEnabled(true);
                liteDock->interact();
            });
            QObject::connect(external,&QPushButton::clicked,&dialog,[] { QDesktopServices::openUrl(QUrl("https://socialstream.ninja/lite/")); });
            QObject::connect(stop,&QPushButton::clicked,&dialog,[this,stop] { delete liteDock.data(); stop->setEnabled(false); });
        }
        auto *link = new QLineEdit(&dialog);
        link->setObjectName(lite ? "liteOverlayLink" : "socialOverlayLink");
        link->setPlaceholderText(lite ? studioText("Chat overlay link") : studioText("Session ID or overlay URL"));
        link->setAccessibleName(link->placeholderText());
        link->setMaxLength(16384);
        layout->addWidget(link);
        if (!lite) {
            auto *next = new QLabel(studioText("After adding a session, choose Open / Invite to feature a message."), &dialog);
            next->setWordWrap(true);
            layout->addWidget(next);
        }
        auto *notice = new QLabel(studioText("Starts hidden. The show file saves this private link."), &dialog);
        notice->setWordWrap(true);
        layout->addWidget(notice);
        auto *feedback = new QLabel(&dialog);
        feedback->setWordWrap(true);
        feedback->hide();
        layout->addWidget(feedback);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close,&dialog);
        buttons->button(QDialogButtonBox::Close)->setText(studioText("Close"));
        auto *add = buttons->addButton(studioText("Add overlay"),QDialogButtonBox::AcceptRole);
        add->setObjectName(lite ? "addLiteOverlay" : "addSocialOverlay");
        add->setDefault(true);
        add->setEnabled(false);
        layout->addWidget(buttons);
        QObject::connect(link,&QLineEdit::textChanged,&dialog,[=](const QString &text) {
            feedback->hide();
            add->setEnabled(!text.trimmed().isEmpty());
        });
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        QObject::connect(add,&QPushButton::clicked,&dialog,[&] {
            const auto fail = [&](const QString &text) {
                feedback->setText(text);
                feedback->show();
                link->setFocus();
                link->selectAll();
            };
            const auto value = link->text().trimmed();
            QUrl url(value,QUrl::StrictMode);
            if (lite) {
                if (!url.isValid() || url.scheme()!="https" || url.host()!="socialstream.ninja" ||
                    !url.userInfo().isEmpty() || url.port(443)!=443 || url.path()!="/dock.html" ||
                    QUrlQuery(url).queryItemValue("session").trimmed().isEmpty()) {
                    return fail(studioText("Use Copy link under Chat overlay in Lite. The link must include a session."));
                }
            } else if (!webUrl(value)) {
                if (value.isEmpty() || value.size()>128 || value.contains('/') || value.contains('?') ||
                    value.contains('&') || value.contains('#') || value.contains(' ') || value.contains(':'))
                    return fail(studioText("Enter a session ID or a complete HTTP or HTTPS overlay URL."));
                url = QUrl("https://socialstream.ninja/featured.html");
                QUrlQuery query;
                query.addQueryItem("session",value);
                url.setQuery(query);
            } else if (url.host()=="socialstream.ninja" && (url.path().isEmpty() || url.path()=="/" ||
                       url.path()=="/lite" || url.path().startsWith("/lite/") ||
                       ((url.path()=="/featured.html" || url.path()=="/dock.html") && QUrlQuery(url).queryItemValue("session").trimmed().isEmpty()))) {
                return fail(studioText("Use an overlay link with a session, or enter your session ID."));
            }
            for (const auto &source : sources)
                if (source->kind=="chat" && QUrl(source->locator)==url)
                    return fail(studioText("This overlay is already in Sources. Check it in the scene where you want it."));
            if (sources.size()>=32) return fail(studioText("A show supports up to 32 sources."));
            auto item = std::make_shared<Source>();
            item->name = lite ? studioText("Lite chat") : studioText("Chat overlay");
            item->kind = "chat";
            item->transparent = true;
            item->browserWidth = Width;
            item->browserHeight = Height;
            item->locator = url.toString(QUrl::FullyEncoded);
            appendSource(item,false);
            message(studioMode
                ? studioText("Overlay hidden. Check it in Sources to preview, then Take to show it on Program.")
                : studioText("Overlay hidden. Check it in Sources to show it immediately."));
            dialog.accept();
        });
        dialog.resize(470,250);
        link->setFocus();
        dialog.exec();
    }

    bool setupBusy() const {
        return core->isLive() || q->property("outputBusy").toBool() || recordingBusy() || replayArmed ||
            virtualCamera->isChecked() || spoutOutput->isChecked() || guestReturnEnabled->isChecked();
    }
    void addTemplate(int type) {
        if(setupBusy()) { message(studioText("Stop outputs, recording and replay before adding a template."));return; }
        LayoutImport plan;
        ImportedLayout scene;
        QStringList labels;
        const auto add=[&](const char *name,QRectF bounds) {
            const int slot=labels.size();
            labels.append(studioText(name));
            plan.sources.insert(slot,QString());
            scene.boxes.append({slot,0,bounds,{0,0,1,1},true});
        };
        switch(type) {
        case 0: scene.name=studioText("Solo");add("Presenter",{0,0,1,1});break;
        case 1: scene.name=studioText("Game");add("Game window",{0,0,1,1});add("Camera",{.66,.64,.32,.32});break;
        case 2: scene.name=studioText("Interview");add("Host",{0,0,.5,1});add("Guest",{.5,0,.5,1});break;
        case 3: scene.name=studioText("Vertical");add("Phone camera",{0,0,1,1});break;
        default:return;
        }
        if(sources.size()+labels.size()>32 || scenes.size()>=64) {message(studioText("Make space for this scene and its placeholders first."));return;}
        if(type==3 && Width>Height) canvasFormat->setCurrentIndex(5);
        plan.scenes.append(scene);
        appendLayouts(std::move(plan),projectPath,labels);
    }
    QString startRehearsal(const QString &path, bool includeTracks) {
        if (setupBusy()) return studioText("Stop recording, replay, streaming, guest returns and local outputs to rehearse privately.");
        const auto error = includeTracks ? startRecording(path, recordAudioSources, recordIsoSources)
                                         : startRecording(path, {}, {});
        if (!error.isEmpty()) return error;
        rehearsalTake = true;
        // The show owns the timer. Closing Setup or disconnecting MCP must
        // not leave any writer running, or stop a subsequent recording.
        auto *watch = new QTimer(q);
        QObject::connect(watch, &QTimer::timeout, q, [this,watch,plan=recordingPlan.load()] {
            if (recordingPlan.load() != plan || !recordingBusy()) { watch->deleteLater(); return; }
            if (!recorder.active() || recorder.durationMs() >= 10000 || recordClock.elapsed() > 25000) {
                stopRecording();
                watch->deleteLater();
            }
        });
        watch->start(100);
        return {};
    }
    QString rehearsalStatus() {
        if (recordingBusy()) {
            if (!recorder.active()) return studioText("Finishing rehearsal…");
            if (recorder.durationMs() == 0) return studioText("Starting recording…");
            return studioText("Rehearsal · %1 of 10 seconds").arg(recorder.durationMs()/1000);
        }
        if (!recorder.saved()) return recorder.status();
        const auto plan = recordingPlan.load();
        QStringList failed;
        for (const auto &iso : plan->isos) {
            if (iso.recorder->saved()) continue;
            const auto item = source(iso.id);
            failed.append((item ? item->name : iso.id)+" · "+iso.recorder->status());
        }
        if (!failed.isEmpty()) return studioText("Program saved. Check separate videos.")+"\n"+failed.join("\n");
        QStringList summary{studioText("Saved %1").arg(durationLabel(recorder.durationMs()))};
        summary << (plan->audioIds.isEmpty() ? studioText("Program audio")
                                             : studioText("%1 audio tracks").arg(plan->audioIds.size()+1));
        if (!plan->isos.empty())
            summary << (plan->isos.size()==1 ? studioText("1 separate video") : studioText("%1 separate videos").arg(plan->isos.size()));
        return summary.join(" · ");
    }
    void showSetup(QImage *snapshot=nullptr, bool expandWarnings=false) {
        QDialog dialog(q);dialog.setWindowTitle(studioText("Studio setup"));
        auto *outer=new QVBoxLayout(&dialog);
        auto *scroll=new QScrollArea(&dialog);
        scroll->setFrameShape(QFrame::NoFrame);scroll->setWidgetResizable(true);
        scroll->setAccessibleName(studioText("Setup and rehearsal"));
        auto *contents=new QWidget;
        auto *box=new QVBoxLayout(contents);
        box->setContentsMargins(0,0,0,0);box->setSpacing(8);
        box->setSizeConstraint(QLayout::SetMinAndMaxSize);
        scroll->setWidget(contents);outer->addWidget(scroll);
        auto *heading=note(box,studioText("Start with a scene"));
        heading->setStyleSheet("font-size:18px;font-weight:600;");
        auto *templates=new QHBoxLayout; box->addLayout(templates);
        auto *choice=new QComboBox(&dialog);choice->setObjectName("templateChoice");choice->setAccessibleName(studioText("Show template"));
        choice->addItems({studioText("Solo · presenter"),studioText("Game · window and camera"),studioText("Interview · two people"),studioText("Vertical · phone")});
        templates->addWidget(choice,1);
        auto *add=button("Add scene","addTemplate",templates,&dialog);
        auto *open=button("Open show","setupOpen",templates,&dialog);
        auto *import=button("Import layouts","setupImport",templates,&dialog);
        auto *about=note(box,{});
        auto *picture=note(box,{});
        auto *warnings=new WarningList(box);
        auto *audio=new QHBoxLayout; box->addLayout(audio);
        auto *meter=new QProgressBar(&dialog);meter->setRange(0,100);meter->setTextVisible(false);
        meter->setAccessibleName(studioText("Program audio level"));meter->setMaximumHeight(14);audio->addWidget(meter,1);
        auto *sourceButton=button("Add source","setupSource",audio,&dialog);
        auto *checks=note(box,{});checks->setObjectName("setupChecks");
        auto *dest=new QHBoxLayout;box->addLayout(dest);
        auto *refreshAudio=button("Refresh headphones","setupRefreshAudio",dest,&dialog);
        refreshAudio->setToolTip(studioText("Check for headphones and playback devices without enabling Listen."));
        QObject::connect(refreshAudio,&QPushButton::clicked,&dialog,[this]{ refreshMonitorDevices(); });
        auto *settings=button("Output settings","setupOutput",dest,&dialog);
        auto *compare=button("Compare encoders","setupCompare",dest,&dialog);
        auto *title=note(box,studioText("Private rehearsal"));
        title->setStyleSheet("font-size:18px;font-weight:600;");
        QString directory=QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if(!QDir(directory).exists()) directory=QFileInfo(projectPath).absolutePath();
        auto *tracksRow=new QHBoxLayout;box->addLayout(tracksRow);
        auto *programOnly=new QLabel(studioText("Program only. Choose tracks to include other sources."),&dialog);
        programOnly->setWordWrap(true);
        tracksRow->addWidget(programOnly,1);
        auto *includeTracks=new QCheckBox(&dialog);
        includeTracks->setObjectName("setupIncludeTracks");
        includeTracks->setToolTip(studioText("Selected sources may record even when off-screen. Each separate video uses another encoder."));
        tracksRow->addWidget(includeTracks,1);
        auto *tracks=button("Recording tracks...","setupTracks",tracksRow,&dialog);
        QObject::connect(tracks,&QPushButton::clicked,&dialog,[&]{recordingOptions();});
        auto *trackWarning=note(box,studioText("Selected sources can be recorded off-screen. Each separate video uses another encoder."));
        auto *disk=note(box,{});
        auto *row=new QHBoxLayout;box->addLayout(row);
        auto *folder=button("Choose folder","setupFolder",row,&dialog);
        auto *record=button("Record 10 seconds","setupRehearse",row,&dialog);
        auto *stop=button("Stop rehearsal","setupStopRehearsal",row,&dialog);
        QObject::connect(stop,&QPushButton::clicked,&dialog,[this]{
            if (rehearsalTake && recordingActive()) stopRecording();
        });
        auto *review=button("Last recording","setupReview",row,&dialog);
        auto *progress=new QProgressBar(&dialog);
        progress->setRange(0,10000);
        progress->setTextVisible(false);
        progress->setAccessibleName(studioText("Rehearsal progress"));
        progress->setMaximumHeight(10);
        box->addWidget(progress);
        auto *feedback=note(box,{});feedback->setObjectName("setupFeedback");
        box->addStretch(1);
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close);outer->addWidget(close);
        close->button(QDialogButtonBox::Close)->setDefault(true);
        QObject::connect(close,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        QObject::connect(add,&QPushButton::clicked,&dialog,[&]{dialog.accept();addTemplate(choice->currentIndex());});
        QObject::connect(open,&QPushButton::clicked,&dialog,[&]{dialog.accept();q->findChild<QPushButton*>("importShow")->click();});
        QObject::connect(import,&QPushButton::clicked,&dialog,[&]{dialog.accept();importLayouts();});
        QObject::connect(sourceButton,&QPushButton::clicked,&dialog,[&]{dialog.accept();addSourceDialog();});
        QObject::connect(settings,&QPushButton::clicked,&dialog,[&]{dialog.accept();emit q->outputRequested();});
        QObject::connect(compare,&QPushButton::clicked,&dialog,[&]{compareEncoders();});
        QObject::connect(review,&QPushButton::clicked,&dialog,[&]{showRecordingSummary();});
        bool writable=false;
        const auto updateDisk=[&]{
            const QStorageInfo storage(directory);
            writable=QFileInfo(directory).isWritable() && storage.bytesAvailable()>256LL*1024*1024;
            disk->setText(studioText("Next rehearsal · %1 · %2 GB free").arg(QDir::toNativeSeparators(directory))
                .arg(std::max<qint64>(0,storage.bytesAvailable())/1073741824.0,0,'f',1)
                +(writable?QString():studioText("\nChoose a writable folder with at least 256 MB free.")));
        };
        updateDisk();
        QObject::connect(folder,&QPushButton::clicked,&dialog,[&]{
            const auto path=QFileDialog::getExistingDirectory(&dialog,studioText("Rehearsal folder"),directory);
            if(!path.isEmpty()) {directory=path;updateDisk();}
        });
        QString startError;
        QObject::connect(record,&QPushButton::clicked,&dialog,[&]{
            updateDisk();
            if(setupBusy() || !writable || !chatPanel->confirmPracticeOutput()) return;
            const auto name=QString("Studio rehearsal %1-%2.mkv").arg(QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss"),newId().left(6));
            startError=startRehearsal(QDir(directory).filePath(name),includeTracks->isChecked());
            feedback->setText(startError);
        });
        QTimer timer;
        const auto update=[&] {
            const bool busy=setupBusy();
            add->setEnabled(!busy);open->setEnabled(!busy);
            compare->setEnabled(!busy); record->setEnabled(!busy && writable);
            const bool configured=!recordAudioSources.isEmpty() || !recordIsoSources.isEmpty();
            const bool rehearsing=rehearsalTake && recordingBusy();
            programOnly->setVisible(!configured);
            includeTracks->setVisible(configured);
            if (!configured) includeTracks->setChecked(false);
            includeTracks->setEnabled(!busy && configured);
            QStringList extras;
            if (!recordAudioSources.isEmpty())
                extras << (recordAudioSources.size()==1 ? studioText("1 extra audio track") : studioText("%1 extra audio tracks").arg(recordAudioSources.size()));
            if (!recordIsoSources.isEmpty())
                extras << (recordIsoSources.size()==1 ? studioText("1 separate video") : studioText("%1 separate videos").arg(recordIsoSources.size()));
            includeTracks->setText(studioText("Include %1").arg(extras.join(" + ")));
            if (rehearsing) {
                const auto plan=recordingPlan.load();
                includeTracks->setChecked(!plan->isos.empty() || !plan->audioIds.isEmpty());
                progress->setValue(int(std::min<int64_t>(recorder.durationMs(),10000)));
            }
            trackWarning->setVisible(configured && includeTracks->isChecked());
            disk->setVisible(!rehearsing);
            progress->setVisible(rehearsing);
            stop->setVisible(rehearsing);
            stop->setEnabled(recordingActive());
            record->setVisible(!rehearsing);
            tracks->setEnabled(!busy);
            folder->setEnabled(!busy);
            review->setEnabled(!recordingBusy() && !recordingRecovery.lastPath().isEmpty());
            about->setText(choice->currentIndex()==3 ? studioText("Adds a placeholder and changes the whole show to portrait if needed. Existing scenes share the canvas.")
                : studioText("Adds editable placeholders. No devices open until you choose a source."));
            bool desktop=false, windowAudio=false;
            for(const auto &s:sources) {
                if(s->programAudio && !s->muted && s->admitted && (s->onProgram || !s->followsScene)) {
                    desktop|=s->kind=="desktop"; windowAudio|=s->kind=="window";
                }
            }
            QStringList lines;
            lines<<studioText("Program · ")+program.name+QString("    %1 × %2 at %3 fps").arg(Width).arg(Height).arg(canvasFps);
            warnings->setIssues(preflight()["issues"].toArray());
            if(!privateBreak && studioMode && preview().id!=program.id)
                lines<<studioText("Preview is different. Take it first if you want to record it.");
            picture->setText(lines.join("\n"));
            const auto peak=masterPeak.load()*masterGain.load();
            meter->setValue(int(std::clamp(peak,0.f,1.f)*100));
            QStringList details;
            details<<studioText("Sound · ")+(peak>.01 ? studioText("Program signal detected") : studioText("No signal right now. Check levels and mute."));
            if(desktop && windowAudio) details<<studioText("Desktop and window sound are both on. Check for doubled audio.");
            refreshAudio->setEnabled(!monitorDevicesRefreshing);
            QString listen=monitorDevice->currentText();
            if (monitorDevicesRefreshing) listen=studioText("Checking playback devices…");
            else if (!monitorEnable->isEnabled()) {
                listen=monitorDevice->count()>1 ? studioText("Saved device unavailable. Choose another in Audio mixer.")
                                              : studioText("No playback device. Connect headphones and refresh.");
            }
            details<<studioText("Listen · ")+listen;
            details<<studioText("Output · ")+q->property("destination").toString();
            if(!lastOutputError.isEmpty()) details<<studioText("Last output error · ")+lastOutputError.left(150);
            checks->setText(details.join("\n"));
            if (rehearsalTake && (rehearsing || (!busy && startError.isEmpty()))) {
                const auto path=QDir::toNativeSeparators(recorder.path());
                feedback->setText(rehearsalStatus()+"\n"+feedback->fontMetrics().elidedText(path,Qt::ElideMiddle,580));
                feedback->setToolTip(path);
            }
            else if (busy) feedback->setText(studioText("Stop recording, replay, streaming, guest returns and local outputs to rehearse privately."));
            else feedback->setText(startError);
        };
        QObject::connect(&timer,&QTimer::timeout,&dialog,update);timer.start(200);update();
        dialog.resize(660,540);
        if (snapshot) {
            if (expandWarnings) warnings->expand();
            // Render a fresh read-only view. Never enter a modal event loop
            // or activate a native window while the operator is elsewhere.
            dialog.grab(QRect(0,0,1,1));
            QCoreApplication::sendPostedEvents(scroll, QEvent::LayoutRequest);
            QCoreApplication::sendPostedEvents(scroll, QEvent::MetaCall);
            *snapshot=dialog.grab().toImage();
            return;
        }
        dialog.exec();
    }
    void showSlots(QImage *snapshot=nullptr) {
        QDialog dialog(q);dialog.setWindowTitle(studioText("Guests and slots"));
        auto *box=new QVBoxLayout(&dialog);
        const auto sceneId=preview().id;
        note(box,studioText("Arrange %1").arg(preview().name))->setStyleSheet("font-size:18px;font-weight:600;");
        note(box,studioMode ? studioText("Assignments affect Preview. Take when ready. Guest audio follows the mixer independently.")
                            : studioText("Assignments go straight to Program in single canvas mode. Guest audio follows the mixer independently."));
        auto *slot=new QComboBox;slot->setObjectName("sceneSlot");slot->setAccessibleName(studioText("Position to replace"));
        auto *pick=new QComboBox;pick->setObjectName("slotSource");pick->setAccessibleName(studioText("Source for this position"));
        auto *form=new QFormLayout;box->addLayout(form);
        form->addRow(studioText("Position"),slot);form->addRow(studioText("Picture"),pick);
        for (const auto &layer:preview().layers) {
            auto s=source(layer.source);
            if(s && s->hasVideo() && !layer.locked && layer.visible && s->kind!="chat")
                slot->addItem(QString("%1 · %2").arg(slot->count()+1).arg(s->name),s->id);
        }
        for(const auto &s:sources) if(s->hasVideo() && s->kind!="chat") pick->addItem(s->name+" ["+s->kind+"]",s->id);
        if(slot->findData(selectedSource)>=0) slot->setCurrentIndex(slot->findData(selectedSource));
        const auto setPick=[&]{pick->setCurrentIndex(pick->findData(slot->currentData()));};
        QObject::connect(slot,&QComboBox::currentIndexChanged,&dialog,setPick);setPick();
        auto *apply=button("Assign or swap in this scene","assignSlot",box,&dialog);
        apply->setEnabled(slot->count()>0);
        auto *feedback=note(box,slot->count()?QString():studioText("Show or unlock a picture to make a position available."));
        QObject::connect(apply,&QPushButton::clicked,&dialog,[&]{
            const auto id=pick->currentData().toString();
            if(preview().id!=sceneId || !source(id) || !source(id)->hasVideo()) {dialog.reject();return;}
            auto &layers=preview().layers;
            const auto find=[&](const QString &key){return std::find_if(layers.begin(),layers.end(),[&](const auto &l){return l.source==key;});};
            const auto a=find(slot->currentData().toString()), b=find(id);
            if(a==layers.end() || a->locked || (b!=layers.end() && b->locked)) {feedback->setText(studioText("This position changed or is locked."));return;}
            if(a==b) return;
            if(b!=layers.end()) std::swap(a->source,b->source);
            else a->source=id;
            selectedSource=id;
            rebuild();changed();dialog.accept();
            message(studioText("Scene updated. Backstage guests remain off air until admitted."));
        });
        note(box,studioText("Guest access"))->setStyleSheet("font-size:16px;font-weight:600;");
        auto *scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setMinimumHeight(140);
        auto *panel=new QWidget;auto *list=new QVBoxLayout(panel);
        scroll->setWidget(panel);box->addWidget(scroll,1);
        QTimer timer;
        int count=0;
        for(const auto &s:sources) {
            if(s->kind!="guest" && s->kind!="wireless") continue;
            ++count;
            auto *label=note(list,{});
            auto *row=new QHBoxLayout;list->addLayout(row);
            auto *access=button("Guest access","access_"+s->id,row,panel);
            auto *mute=button("Mute","muteGuest_"+s->id,row,panel);
            auto *onAir=button("On air","guestAudio_"+s->id,row,panel);
            auto *retry=button("Reconnect","retryGuest_"+s->id,row,panel);
            retry->setToolTip(studioText("Reload the receiver. The guest's picture and sound will pause."));
            const auto id=s->id;
            const auto refresh=[=,this] {
                auto item=source(id);
                if (!item || preview().id!=sceneId) {label->setText(studioText("Source or scene changed"));access->setEnabled(false);mute->setEnabled(false);onAir->setEnabled(false);retry->setEnabled(false);return;}
                const bool audio=item->programAudio && !item->muted && item->admitted && !privateBreak && (!item->followsScene || item->onProgram);
                const auto video=item->guestVideo();
                const auto state=video["state"].toString();
                auto quality=studioText(state=="receiving"?"Receiving video":state=="interrupted"?"Video interrupted":
                    state=="checking"?"Checking video":state=="waiting"?"Waiting for video":
                    state=="error"?"Receiver error":state=="reconnecting"?"Reconnecting":"Starting receiver");
                if (state=="receiving") {
                    quality+=QString(" · %1 × %2").arg(video["width"].toInt()).arg(video["height"].toInt());
                    if (video["fps"].toInt()) quality+=studioText(" · %1 fps").arg(video["fps"].toInt());
                    if (video["dropped"].toInt()) quality+=studioText(" · %1 dropped in last sample").arg(video["dropped"].toInt());
                }
                retry->setEnabled((state!="starting" && state!="reconnecting") || now100ns()-item->openedAt>100000000);
                label->setText(item->name+" · "+quality+"\n"+studioText(item->admitted?"Admitted":"Backstage")+" · "+
                    studioText(item->admitted && item->onProgram && !privateBreak?"Picture on":"Picture off")+" · "+studioText(audio?"Audio routed":"Audio off")+" · "+
                    studioText(item->monitored && monitoring?"Listen on":"Listen off"));
                access->setProperty("admit",!item->admitted);
                mute->setProperty("mute",!item->muted);
                onAir->setProperty("route",!item->programAudio);
                access->setText(studioText(item->admitted?"Send backstage":"Admit"));
                mute->setText(studioText(item->muted?"Unmute":"Mute"));
                onAir->setText(studioText(item->programAudio?"Keep audio private":"Allow on-air audio"));
            };
            QObject::connect(&timer,&QTimer::timeout,&dialog,refresh);
            QObject::connect(access,&QPushButton::clicked,&dialog,[=,this]{
                auto item=source(id); if(!item || preview().id!=sceneId)return;
                q->controlCommand({{"command","guest.set"},{"id",id},{"admitted",access->property("admit").toBool()}}); refresh();
            });
            QObject::connect(mute,&QPushButton::clicked,&dialog,[=,this]{
                auto item=source(id);if(!item || preview().id!=sceneId)return;item->muted=mute->property("mute").toBool();rebuildAudio();changed();refresh();
            });
            QObject::connect(onAir,&QPushButton::clicked,&dialog,[=,this]{
                auto item=source(id);if(!item || preview().id!=sceneId)return;item->programAudio=onAir->property("route").toBool();rebuildAudio();changed();refresh();
            });
            QObject::connect(retry,&QPushButton::clicked,&dialog,[=,this]{
                if(!source(id) || preview().id!=sceneId)return;
                q->controlCommand({{"command","source.reconnect"},{"id",id}});
                refresh();
            });
            refresh();
        }
        if(!count) note(list,studioText("Invite a guest or wireless camera. Invited sources start backstage."));
        list->addStretch();timer.start(300);
        auto *invite=button("Invite guest","slotsInvite",box,&dialog);
        QObject::connect(invite,&QPushButton::clicked,&dialog,[&]{dialog.accept();addInvite(false);});
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close);box->addWidget(close);
        QObject::connect(close,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        dialog.resize(600,540);
        if (snapshot) {
            dialog.grab(QRect(0,0,1,1));
            QCoreApplication::sendPostedEvents(scroll,QEvent::LayoutRequest);
            *snapshot=dialog.grab().toImage();
            return;
        }
        dialog.exec();
    }
    void importLayouts() {
        QVector<LayoutSource> choices;
        for (const auto &item : sources) {
            if (!item->hasVideo()) continue;
            choices.append({item->id, item->name+" ["+item->kind+"]",
                            item->kind!="title" && item->kind!="color" && item->kind!="chat"});
        }
        const auto path = projectPath;
        auto plan = chooseLayouts(q,{Width,Height},choices,64-int(scenes.size()),32-int(sources.size()));
        appendLayouts(std::move(plan),path,{});
    }
    QJsonObject importLayoutCommand(const QJsonObject &request) {
        const auto fail = [](const QString &reason) { return QJsonObject{{"error", reason}}; };
        if (request.contains("path") == request.contains("data"))
            return fail("Supply either an absolute layout file path or layout data.");
        QByteArray bytes = request["data"].toString().toUtf8();
        if (request.contains("path")) {
            QFile file(request["path"].toString());
            const QFileInfo info(file);
            if (!info.isAbsolute() || !info.isFile() || !file.open(QIODevice::ReadOnly))
                return fail("Choose an existing layout file.");
            bytes = file.read(2 * 1024 * 1024 + 1);
        }
        auto plan = parseLayouts(bytes, {Width, Height});
        if (!plan.error.isEmpty()) return fail(plan.error);
        QJsonArray names, slotNumbers;
        for (const auto &layout : plan.scenes) {
            names.append(layout.name);
            for (const auto &box : layout.boxes) plan.sources.insert(box.slot, QString());
        }
        const auto mapping = request["sourceIds"].toArray();
        if (mapping.size() > plan.sources.size()) return fail("Too many source IDs for this layout.");
        int placeholders = 0;
        for (auto it = plan.sources.begin(); it != plan.sources.end(); ++it) {
            it.value() = mapping.at(slotNumbers.size()).toString();
            slotNumbers.append(it.key() + 1);
            if (it.value().isEmpty()) {
                ++placeholders;
            } else {
                const auto item = source(it.value());
                if (!item || !item->hasVideo()) return fail("Choose a video source for each assigned slot.");
            }
        }
        for (const auto &layout : plan.scenes) {
            QSet<QString> used;
            for (const auto &box : layout.boxes) {
                const auto id = plan.sources.value(box.slot);
                if (!id.isEmpty() && used.contains(id)) return fail("A scene cannot use the same source twice.");
                used.insert(id);
            }
        }
        const bool fits = scenes.size() + plan.scenes.size() <= 64 && sources.size() + placeholders <= 32;
        QJsonObject result{{"ok",true},{"names",names},{"slots",slotNumbers},{"placeholders",placeholders},
                           {"skipped",plan.skippedEmpty},{"fits",fits},{"imported",false}};
        if (request["previewOnly"].toBool()) return result;
        if (!fits) return fail("Import exceeds 64 scenes or 32 sources. Assign existing sources or use fewer scenes.");
        const auto first = scenes.size();
        appendLayouts(std::move(plan), projectPath, {});
        if (scenes.size() == first) return fail("Could not import the layouts.");
        QJsonArray added;
        for (auto index = first; index < scenes.size(); ++index)
            added.append(QJsonObject{{"id",scenes[index].id},{"name",scenes[index].name}});
        result["scenes"] = added;
        result["imported"] = true;
        return result;
    }

    void appendLayouts(LayoutImport plan,const QString &path,const QStringList &labels) {
        if (plan.scenes.isEmpty()) return;
        // Local automation can still change the show while a dialog is open.
        std::vector<std::shared_ptr<Source>> created;
        for (auto it=plan.sources.begin(); it!=plan.sources.end(); ++it) {
            if (!it.value().isEmpty()) {
                auto item = source(it.value());
                if (!item || !item->hasVideo()) { message("A mapped source changed. Import the layouts again."); return; }
                continue;
            }
            auto item = std::make_shared<Source>();
            item->name = item->locator = labels.value(it.key(),studioText("Slot %1").arg(it.key()+1));
            item->kind = "title";
            item->layoutPlaceholder = true;
            item->color = QColor::fromHsv((192+it.key()*67)%360,166,124);
            it.value() = item->id;
            created.push_back(item);
        }
        if (projectPath!=path || created.size()+sources.size()>32 || scenes.size()+plan.scenes.size()>64) {
            message("The show changed. Import the layouts again."); return;
        }
        for (const auto &item : created) startSource(item);
        {
            std::lock_guard lock(sourcesMutex);
            sources.insert(sources.end(),created.begin(),created.end());
        }
        QSet<QString> names;
        for (const auto &scene : scenes) names.insert(scene.name);
        for (const auto &layout : plan.scenes) {
            Scene scene;
            scene.name = layout.name;
            for (int i=2; names.contains(scene.name); ++i) scene.name = layout.name+QString(" (%1)").arg(i);
            names.insert(scene.name);
            scene.background = Qt::black;
            for (const auto &box : layout.boxes) {
                scene.layers.push_back({plan.sources.value(box.slot),box.rect,true,1,false,box.crop,box.fill ? "fill" : "fit"});
            }
            scenes.push_back(std::move(scene));
        }
        // Imports stay off air. Setup templates are selected while offline.
        if (!labels.isEmpty()) {
            selectedScene=int(scenes.size())-1;
            selectedSource=preview().layers.front().source;
        }
        rebuild();
        changed();
        sceneList->scrollToItem(sceneList->item(int(scenes.size()-plan.scenes.size())));
        message(labels.isEmpty() ? studioText("Layouts imported. Select a scene to use it. Edit source replaces a placeholder across scenes.")
            : studioMode ? studioText("Template added to Preview. Use Edit source, then Take to rehearse Program.")
                         : studioText("Template added. Use Edit source to replace each labeled placeholder."));
    }

    void applyLayout(const QString &name,bool quick=false) {
        std::vector<Layer*> layers;
        for (auto &layer : preview().layers) {
            auto item = source(layer.source);
            if (layer.visible && item && item->hasVideo() && !layer.locked &&
                (!quick || (item->kind!="chat" && !item->transparent && (item->kind!="title" || item->layoutPlaceholder)))) layers.push_back(&layer);
        }
        if (layers.empty()) {message(studioText("Add or unlock a visible picture first."));return;}
        if (name=="Solo" || name=="Spotlight") {
            auto it=std::find(layers.begin(),layers.end(),selectedLayer());
            if (it==layers.end()) {message(studioText("Select a visible, unlocked picture first."));return;}
            std::iter_swap(it,layers.begin());
        }
        if (name=="Solo") {
            layers[0]->rect={0,0,1,1};
            for (size_t i=1;i<layers.size();++i) layers[i]->visible=false;
            rebuildSources();
        } else if (name=="Grid") {
            const int columns=int(std::ceil(std::sqrt(double(layers.size()))));
            const int rows=(int(layers.size())+columns-1)/columns;
            for(int i=0;i<int(layers.size());++i) {
                layers[i]->rect={double(i%columns)/columns,double(i/columns)/rows,1.0/columns,1.0/rows};
                layers[i]->fit="fill";
            }
        } else if (name=="Spotlight") {
            const bool portrait=Height>Width;
            const double split=layers.size()==1 ? 1.0 : .72;
            layers[0]->rect=portrait ? QRectF(0,0,1,split) : QRectF(0,0,split,1);
            layers[0]->fit="fill";
            for(size_t i=1;i<layers.size();++i) {
                const double step=1.0/(layers.size()-1);
                layers[i]->rect=portrait ? QRectF((i-1)*step,split,step,1-split) : QRectF(split,(i-1)*step,1-split,step);
                layers[i]->fit="fill";
            }
        } else if (name == "Full") { if (auto *layer = selectedLayer(); layer && !layer->locked) layer->rect = {0, 0, 1, 1}; }
        else if (name == "Side by side") {
            for (size_t i = 0; i < layers.size(); ++i) layers[i]->rect = {static_cast<double>(i)/layers.size(), 0, 1.0/layers.size(), 1};
        } else if (name == "Stacked") {
            for (size_t i = 0; i < layers.size(); ++i) {
                layers[i]->rect = {0, static_cast<double>(i)/layers.size(), 1, 1.0/layers.size()};
                layers[i]->fit = "fill";
            }
        } else {
            layers[0]->rect = {0, 0, 1, 1};
            const int rows=std::min(4,int(layers.size())-1);
            const double h=std::min(.30,.90/std::max(1,rows));
            const double w=std::min(.30,.9/std::max(1,int(layers.size()+2)/4));
            for (int i=1;i<int(layers.size());++i) layers[i]->rect={.98-w*(1+(i-1)/rows),.96-h*(1+(i-1)%rows),w,h};
        }
        syncInspector(); changed();
    }
    void moveLayer(int delta) {
        auto &layers = preview().layers;
        for (int i = 0; i < static_cast<int>(layers.size()); ++i) if (layers[i].source == selectedSource && !layers[i].locked) {
            const int other = i+delta;
            if (other >= 0 && other < static_cast<int>(layers.size())) std::swap(layers[i], layers[other]);
            changed(); break;
        }
    }
    QSet<QString> sceneIds() const {
        QSet<QString> ids;
        for (const auto &scene:scenes) ids.insert(scene.id);
        return ids;
    }
    void replaceCues(const QJsonArray &replacement) {
        cues=replacement;
        stagedCue=currentCue=-1;
        cueClock.invalidate();
        if (!cueBar) return;
        cueChoice->clear();
        for (const auto &entry:cues)
            cueChoice->addItem(QString::number(cueChoice->count()+1)+" · "+entry.toObject()["title"].toString());
        cueBar->setVisible(!cues.isEmpty());
        updateCueBar();
    }
    void forgetScene(const QString &id) {
        QJsonArray retained;
        for (const auto &entry:cues) if (entry.toObject()["scene"].toString()!=id) retained.append(entry);
        if (retained.size()!=cues.size()) replaceCues(retained);
    }
    void showRundown(QImage *snapshot=nullptr) {
        QList<QPair<QString,QString>> choices;
        for (const auto &scene:scenes) choices.append({scene.id,scene.name});
        const auto original=cues;
        const auto path=projectPath;
        auto draft=original;
        if (!rundown::edit(q,choices,draft,snapshot) || draft==original) return;
        if (original!=cues || path!=projectPath || !rundown::valid(draft,sceneIds())) {
            message(studioText("Show changed. Reopen the rundown to edit it."));return;
        }
        replaceCues(draft);changed();
    }
    QJsonObject rundownState() const {
        const auto elapsed=currentCue>=0 ? int(cueClock.elapsed()/1000) : 0;
        const int planned=currentCue>=0 ? cues[currentCue].toObject()["seconds"].toInt() : 0;
        return {{"items",cues},{"current",currentCue},{"staged",stagedCue},
                {"elapsed_seconds",elapsed},{"remaining_seconds",planned-elapsed}};
    }
    void updateCueBar() {
        if (cues.isEmpty() || !cueBar) return;
        QString text;
        if (!studioMode) text=studioText("Enable Preview & Take to stage a segment.");
        else if (currentCue>=0) {
            const int remaining=cues[currentCue].toObject()["seconds"].toInt()-int(cueClock.elapsed()/1000);
            text=studioText("Now · ")+cues[currentCue].toObject()["title"].toString()+"   "+
                (remaining<0?studioText("Over "):QString())+rundown::timeLabel(std::abs(remaining));
        } else text=studioText("Rundown");
        if (stagedCue>=0) text+="     "+studioText("Preview · ")+cues[stagedCue].toObject()["title"].toString();
        cueLabel->setCaption(text);
        stageButton->setEnabled(studioMode && !fading && cueChoice->currentIndex()>=0);
    }
    QString stageCue(int index) {
        if (!studioMode) return "Enable Preview & Take before staging a segment.";
        if (fading) return "Wait for the current transition to finish.";
        if (index<0 || index>=cues.size()) return "Segment not found.";
        const auto id=cues[index].toObject()["scene"].toString();
        for (int n=0;n<int(scenes.size());++n) if (scenes[n].id==id) {
            selectedScene=n;selectedSource.clear();stagedCue=index;
            cueChoice->setCurrentIndex(index);
            rebuild();changed();updateCueBar();
            return {};
        }
        return "Scene not found.";
    }
    void takeScene(bool fade) {
        if (stagedCue>=0 && cues[stagedCue].toObject()["scene"].toString()==preview().id) {
            currentCue=stagedCue;stagedCue=-1;cueClock.restart();
            cueChoice->setCurrentIndex(currentCue+1<cues.size() ? currentCue+1 : -1);
        } else if (preview().id!=program.id) currentCue=-1;
        updateCueBar();
        previous = program; program = preview(); fading = fade;
        if (fade) transition.restart();
        updateAudioRouting(fade); changed(); message("Program: " + program.name);
    }
    void updateAudioRouting(bool fade = false) {
        const auto tick = now100ns();
        for (auto &item : sources) {
            const bool active = std::any_of(program.layers.begin(), program.layers.end(),
                [&](const auto &layer) { return layer.source == item->id && layer.visible && item->admitted; });
            if (active && !item->onProgram && item->mediaRestartOnTake && item->media) {
                item->mediaPaused = false; item->media->restart();
                std::lock_guard lock(item->audioMutex); item->samples.clear(); item->delayedSamples.clear(); item->appliedDelayMs = -1;
            }
            item->onProgram = active;
            const auto old = item->audioRoute.load();
            item->audioRoute.store(std::make_shared<const SceneAudioRoute>(SceneAudioRoute{
                fade ? old->at(tick) : float(active), float(active), fade ? tick : 0}));
        }
    }
    QImage compose(const Scene &scene, size_t slot) {
        Profile::Scope profile(Profile::Compose);
        std::vector<CompositionKey> keys;
        std::vector<QImage> frames;
        keys.reserve(scene.layers.size()); frames.reserve(scene.layers.size());
        for (const auto &layer : scene.layers) {
            if (!layer.visible || layer.opacity <= 0) continue;
            auto item = source(layer.source); if (!item || !item->hasVideo() || (!item->admitted && !(studioMode && slot == 0))) continue;
            QImage frame; bool straightAlpha;
            { std::lock_guard lock(item->imageMutex); frame = item->image; straightAlpha = item->imageStraightAlpha; }
            if (frame.isNull()) continue;
            const QRectF bounds(layer.rect.x()*Width, layer.rect.y()*Height, layer.rect.width()*Width, layer.rect.height()*Height);
            QRectF crop(layer.crop.x()*frame.width(), layer.crop.y()*frame.height(), layer.crop.width()*frame.width(), layer.crop.height()*frame.height());
            crop = crop.intersected(frame.rect());
            QSizeF fitted(crop.size());
            if (layer.fit == "fill") {
                const double ratio = bounds.width()/bounds.height();
                if (crop.width()/crop.height() > ratio) { const auto width = crop.height()*ratio; crop.setX(crop.x()+(crop.width()-width)/2); crop.setWidth(width); }
                else { const auto height = crop.width()/ratio; crop.setY(crop.y()+(crop.height()-height)/2); crop.setHeight(height); }
                fitted = bounds.size();
            } else if (layer.fit == "stretch") fitted = bounds.size();
            else fitted.scale(bounds.size(), Qt::KeepAspectRatio);
            const QRectF target(bounds.center().x()-fitted.width()/2, bounds.center().y()-fitted.height()/2, fitted.width(), fitted.height());
            keys.push_back({frame.cacheKey(), target, layer.opacity, straightAlpha, crop}); frames.push_back(std::move(frame));
        }
        auto &cached = compositions[slot];
        for (const auto &candidate : compositions) {
            if (!candidate.image.isNull() && candidate.image.size() == QSize(Width, Height) && candidate.background == scene.background && candidate.layers == keys) {
                if (&cached != &candidate) cached = candidate;
                return cached.image;
            }
        }
        // An unscaled, opaque source already is the complete scene. Its const
        // capture buffer remains shared until the last image reference is gone.
        if (keys.size() == 1 && keys[0].opacity == 1.0 &&
            keys[0].target == QRectF(0, 0, Width, Height) &&
            keys[0].crop == QRectF(0,0,Width,Height) && frames[0].size() == QSize(Width, Height) && frames[0].format() == QImage::Format_RGB32) {
            cached = {scene.background, std::move(keys), frames[0], "passthrough", {}};
            return cached.image;
        }
        if (renderer->currentIndex() == 0) {
            std::vector<GpuLayer> layers; layers.reserve(keys.size());
            for (size_t i = 0; i < keys.size(); ++i) {
                // Retain both opacity metadata and the cache key. Captured
                // RGB32 is opaque; wrapping it as ARGB32 needlessly converts
                // every frame and invalidates the GPU bitmap cache.
                layers.push_back({frames[i], keys[i].target, keys[i].crop, float(keys[i].opacity)});
            }
            auto image = gpu[slot].compose({Width, Height}, scene.background, layers);
            if (!image.isNull()) {
                cached = {scene.background, std::move(keys), std::move(image), "gpu", {}};
                return cached.image;
            }
            if (!gpu[slot].error().isEmpty()) message(gpu[slot].error());
        }
        QImage image(Width, Height, scene.background.alpha() == 255 ? QImage::Format_RGB32 : QImage::Format_ARGB32_Premultiplied);
        image.fill(scene.background);
        QPainter painter(&image); painter.setRenderHint(QPainter::SmoothPixmapTransform);
        for (size_t i = 0; i < keys.size(); ++i) {
            painter.setOpacity(keys[i].opacity);
            // Preserve Qt's original straight-alpha rounding for captured BGRA
            // under transforms/opacity. frames keeps this const view alive.
            const auto &source = frames[i];
            const QImage pixels = keys[i].straightAlpha && source.format() == QImage::Format_RGB32
                ? QImage(source.constBits(), source.width(), source.height(), source.bytesPerLine(), QImage::Format_ARGB32)
                : source;
            painter.drawImage(keys[i].target, pixels, keys[i].crop);
        }
        painter.end();
        cached = {scene.background, std::move(keys), std::move(image), "cpu",
                  renderer->currentIndex() == 0 ? gpu[slot].error() : QString()};
        return cached.image;
    }
    QImage composeProgram() {
        chatPanel->setPrivateBreak(privateBreak);
        if (privateBreak) {
            if (breakSlate.size() != QSize(Width, Height)) {
                breakSlate = QImage(Width, Height, QImage::Format_RGB32); breakSlate.fill(QColor("#101722"));
                QPainter painter(&breakSlate); painter.setPen(Qt::white); QFont font; font.setPixelSize(std::min(Width,Height)/12); painter.setFont(font);
                painter.drawText(breakSlate.rect(), Qt::AlignCenter, studioText("Be right back"));
            }
            return breakSlate;
        }
        QImage frame = compose(program, 1);
        if (fading) {
            const double fraction = std::min(1.0, transition.elapsed()/400.0);
            QImage old = compose(previous, 2); QPainter painter(&old); painter.setOpacity(fraction); painter.drawImage(0, 0, frame); painter.end(); frame = old;
            if (fraction >= 1) fading = false;
        }
        chatPanel->compose(frame, false);
        return frame;
    }
    void render() {
        finishRecordingRecovery();
        const auto talkText = studioText(privateTalkback || heldTalkback ? "Talking privately" : "Private talkback");
        if (talkbackButton->text() != talkText) { talkbackButton->setText(talkText); talkbackButton->setAccessibleName(talkText); }
        const auto renderTime = std::chrono::steady_clock::now();
        const auto interval = app::outputFrameInterval(canvasFps);
        const auto presentationTime = nextRender == std::chrono::steady_clock::time_point{} || renderTime-nextRender > 2*interval ? renderTime : nextRender;
        const int64_t tick = app::outputFrameTimestamp100ns(presentationTime);
        nextRender = app::nextRenderFrameDeadline(nextRender, renderTime, app::outputFrameInterval(canvasFps));
        videoTimer.setInterval(int(std::max(int64_t(1),
            std::chrono::ceil<std::chrono::milliseconds>(nextRender-renderTime).count())));
        recordOutput->setText(recordingActive() ? studioText("Stop recording") : studioText("Record..."));
        recordOutput->setAccessibleName(recordOutput->text());
        activeButton(recordOutput,recordingActive());
        const auto remaining = recordingSecondsLeft();
        auto recordingState = recorder.status();
        const auto plan = recordingPlan.load();
        for (const auto &iso : plan->isos) recordingState += " | "+iso.recorder->status();
        const auto recordingText = (recorder.active() ? durationLabel(recorder.durationMs())+"  " : QString()) + recordingState + (recorder.active() && remaining >= 0 ? QString(" / ~%1 min disk remaining").arg(remaining/60) : QString());
        if (recordingStatus->text() != recordingText) {
            recordingStatus->setText(recordingText); recordingStatus->setVisible(!recordingText.isEmpty());
            // Disk estimates remain readable without repeatedly interrupting
            // a screen reader during an otherwise unchanged recording.
            if (announcedRecordingStatus != recordingState) {
                announcedRecordingStatus = recordingState; announce(recordingStatus, recordingText);
            }
        }
        refreshReplay();
        canvasFormat->setEnabled(!core->isLive() && !recordingBusy() && !replayArmed && !guestReturnEnabled->isChecked() && !virtualCamera->isChecked() && !spoutOutput->isChecked());
        recordOutput->setEnabled(!recordingBusy() || recordingActive());
        // Use the nominal render slot, not the GUI timer's variable wake time.
        // Buffered file frames are selected by media PTS. Native device sources
        // use their newest capture. Never retain more than six file pictures.
        for (const auto &item : sources) if (item->kind == "media") {
            item->mediaFrameInterval = 10000000/std::max(1,canvasFps);
            std::lock_guard lock(item->imageMutex);
            while (!item->mediaFrames.empty() && item->mediaFrames.front().timestamp <= tick-MediaPresentationDelay100ns) {
                item->image = std::move(item->mediaFrames.front().image); item->mediaFrames.pop_front();
            }
        }
        // WGC/WebRTC frames can arrive in short bursts around a render slot.
        // A latest-only snapshot repeats one picture and skips the next even
        // when both arrived. Hold a bounded 50 ms cushion, then consume the
        // opaque capture's near-30-fps sequence. A 60 fps canvas holds each
        // picture for two slots. Slow/static pages retain their arrival timing
        // instead of being rushed through a 30 fps queue and repeatedly primed.
        for (const auto &item : sources) if (item->bufferedBrowser) {
            std::lock_guard lock(item->imageMutex);
            if (!item->browserRegular) {
                while (!item->browserFrames.empty() && item->browserFrames.front().timestamp <= tick-BrowserPresentationDelay100ns) {
                    item->image = std::move(item->browserFrames.front().image); item->browserFrames.pop_front();
                }
                continue;
            }
            if (item->browserFrames.empty()) {
                if (tick >= item->browserPresentAt) item->browserPresentAt = 0;
                continue;
            }
            if (!item->browserPresentAt) {
                if (tick-item->browserFrames.front().timestamp < BrowserPresentationDelay100ns) continue;
                item->browserPresentAt = tick;
            }
            if (tick >= item->browserPresentAt) {
                item->image = std::move(item->browserFrames.front().image); item->browserFrames.pop_front();
                item->browserPresentAt += BrowserFrameInterval100ns;
                if (item->browserPresentAt < tick) item->browserPresentAt = tick+BrowserFrameInterval100ns;
            }
        }
        // Qt considers minimized children visible and can still repaint both
        // monitors every tick. Only the in-window monitors can sleep here.
        ++renderTicks;
        const bool monitors = q->isVisible() && !q->window()->isMinimized() &&
            (!reducedMonitors || tick>=nextMonitorTick);
        if (monitors && reducedMonitors) nextMonitorTick=tick+10000000/15;
        if (monitors && studioMode && previewView->isVisible())
            previewView->present(compose(preview(), 0), canvasSelection());
        const QImage frame = composeProgram();
        if (monitors) {
            if (studioMode) programView->present(frame);
            else if (previewView->isVisible()) previewView->present(frame, canvasSelection());
        }
        if (outputView) outputView->present(frame);
        recorder.submit(frame, tick);
        if(memoryRecorder.active())memoryRecorder.submit(frame,tick);
        for (const auto &iso : recordingPlan.load()->isos) if (iso.recorder->active()) {
            QImage picture; auto item = source(iso.id);
            if (item && item->admitted && !privateBreak) { std::lock_guard lock(item->imageMutex); picture = item->image; }
            if (picture.isNull()) { picture = QImage(iso.size,QImage::Format_RGB32); picture.fill(Qt::black); }
            else if (picture.size() != iso.size) picture = picture.scaled(iso.size,Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
            iso.recorder->submit(picture,tick);
        }
        localOutputs.submit(frame, tick);
        for (const auto &item : sources) if (item->returnMode == "video") if (auto output = item->guestReturn.load()) output->video(frame, tick);
        const bool publishingProgram = core->isLive() && core->getSourceHealth().mode == app::VideoSourceMode::Mixer;
        const auto outputPrefix = publishingProgram ? "LIVE OUTPUT  /  " : "PROGRAM  /  ";
        const auto outputCaption = privateBreak ? QStringLiteral("PRIVATE BREAK / Program silent")
            : QString(!studioMode && !publishingProgram ? "OUTPUT  /  " : outputPrefix) + program.name;
        previewTitle->setCaption(studioMode ? QStringLiteral("PREVIEW  /  ") + preview().name : outputCaption);
        programTitle->setCaption(outputCaption);
        if (publishingProgram) {
            Profile::Scope profile(Profile::MixerSubmit);
            video::CapturedFrame captured;
            captured.width = Width; captured.height = Height; captured.stride = frame.bytesPerLine(); captured.timestamp = now100ns();
            captured.opaque = !frame.hasAlphaChannel();
            captured.data.assign(frame.constBits(), frame.constBits()+frame.sizeInBytes()); core->submitMixerVideo(std::move(captured));
        }
        for (const auto &[weak, meter] : meters) if (auto item = weak.lock()) {
            meter->setLevel(item->peak);
            if (item->inputChannels==6) if (auto *label=q->findChild<QLabel*>("inputStatus_"+item->id)) label->setText(item->inputStatus());
        }
        masterMeter->setLevel(masterPeak);
        Profile::instance().flush();
        if (healthClock.elapsed() >= 1000) {
            const auto elapsed = healthClock.restart();
            sampleMonitorLoad(elapsed);
            const auto localError = localOutputs.status();
            if (!localError.isEmpty()) message(localError);
            for (const auto &candidate : sources) {
                if (candidate->starting || now100ns() < candidate->retryAt) continue;
                const bool failed = (candidate->camera && !candidate->camera->isCapturing()) ||
                    (candidate->audio && !candidate->audio->IsCapturing()) ||
                    (candidate->window && !candidate->window->isCapturing()) ||
                    (candidate->spout && !candidate->spout->isCapturing()) ||
                    (candidate->media && candidate->media->workerFailed());
                if (failed) { stopSource(candidate); startSource(candidate); }
            }
            if (auto item = source(selectedSource)) {
                const auto count = item->frames.load();
                const double fps = healthSource == item->id && count >= lastFrameCount ? (count-lastFrameCount)*1000.0/elapsed : 0;
                healthSource = item->id; lastFrameCount = count;
                QString text = item->starting ? "Connecting..." : item->error;
                if (text.isEmpty()) {
                    if (item->kind == "microphone" || item->kind == "desktop") text = "Audio capture active";
                    else if (item->kind == "image" || item->kind == "title" || item->kind == "color") text = "Ready";
                    else text = QString("%1 fps received").arg(fps, 0, 'f', 1);
                    if (item->camera) {
                        if (!item->camera->isCapturing()) text = QString::fromStdString(item->camera->lastError());
                        else {
                            const auto format = item->camera->settings().activeFormat;
                            text += QString(" / %1x%2 @ %3 fps").arg(format.width).arg(format.height).arg(format.fps, 0, 'g', 5);
                        }
                    }
                    if (item->media) text = !item->media->error().isEmpty() ? item->media->error() : item->media->ended() ? "Playback finished" : item->mediaPaused ? "Paused" : text;
                    if (item->browser) text += " / " + item->browser->captureDescription();
                }
                if (auto output = item->guestReturn.load()) text += " / "+output->status();
                if (!item->admitted) text += " / BACKSTAGE";
                sourceHealth->setText(item->name+": "+text);
            } else sourceHealth->setText(studioText("Select a source to inspect its status."));
        }
    }
    void voiceTools() {
        QDialog dialog(q);dialog.setWindowTitle(studioText("Voice and music"));
        auto *box=new QVBoxLayout(&dialog);
        note(box,studioText("Program mix"))->setStyleSheet("font-size:18px;font-weight:600");
        auto *level=new QCheckBox(studioText("Even out voice volume"),&dialog);
        level->setChecked(levelVoices);level->setObjectName("levelVoices");box->addWidget(level);
        auto *duck=new QCheckBox(studioText("Lower background audio by up to 12 dB during speech"),&dialog);
        duck->setChecked(duckBed);duck->setObjectName("duckMusic");box->addWidget(duck);
        note(box,studioText("Auto treats microphones, guests and wireless cameras as voices. Only voices audible on Program lower background sound. Headphones, guest returns and separate tracks keep their own mix."));
        auto *scroll=new QScrollArea;scroll->setWidgetResizable(true);auto *panel=new QWidget;
        auto *rows=new QFormLayout(panel);scroll->setWidget(panel);box->addWidget(scroll,1);
        QMap<QString,QComboBox*> roles;
        for(const auto &s:sources)if(s->hasAudio()){
            auto *role=new QComboBox;
            role->setAccessibleName(s->name);role->setObjectName("voiceRole_"+s->id);
            role->addItems({studioText("Auto"),studioText("Voice"),studioText("Background")});
            role->setCurrentIndex(s->voiceRole);roles.insert(s->id,role);
            auto *name=new QLabel(s->name);name->setTextFormat(Qt::PlainText);
            rows->addRow(name,role);
        }
        if(roles.isEmpty())rows->addRow(new QLabel(studioText("Add an audio source to assign roles.")));
        note(box,studioText("Use Noise suppression, Gate and Compress on individual tracks in the Audio mixer."));
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Apply|QDialogButtonBox::Cancel);
        box->addWidget(buttons);
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        QObject::connect(buttons->button(QDialogButtonBox::Apply),&QPushButton::clicked,&dialog,[&]{
            for(auto it=roles.begin();it!=roles.end();++it)if(auto item=source(it.key()))item->voiceRole=it.value()->currentIndex();
            levelVoices=level->isChecked();duckBed=duck->isChecked();changed();dialog.accept();
        });
        dialog.resize(470,380);dialog.exec();
    }
    void mixAudio() {
        auto next = std::chrono::steady_clock::now();
        float attenuation=1.f;
        int hold=0;
        IsolatedAudioMonitor monitor;
        std::shared_ptr<const QString> openedDevice;
        while (running) {
            const auto audioTime = next;
            next += std::chrono::milliseconds(10);
            audio::StreamChunk chunk; chunk.samples.assign(960, 0);
            const auto recording = recordingPlan.load();
            const bool separateAudio = recordingActive() && (!recording->audioIds.empty() || !recording->isos.empty());
            std::vector<std::vector<float>> audioTracks,isoAudio;
            if (separateAudio) { audioTracks.assign(recording->audioIds.size(),std::vector<float>(960,0)); isoAudio.assign(recording->isos.size(),std::vector<float>(960,0)); }
            // Each chunk contains exactly 10 ms of samples. After a scheduling
            // stall we can produce several catch-up chunks in one millisecond;
            // wall-clock stamping would overlap them and corrupt AAC timing.
            chunk.captureTime100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(audioTime.time_since_epoch()).count()/100;
            std::vector<float> headphones(960, 0), hostTalk(960, 0), conversationExtra(960, 0);
            std::array<float,960> voices{};
            std::array<float,960> rideDelta{};
            const bool duck=duckBed.load(), level=levelVoices.load();
            const bool mixVoices=duck || level || attenuation<.99999f;
            struct ReturnMix { std::shared_ptr<GuestReturn> output; std::vector<float> own; };
            std::vector<ReturnMix> returns;
            {
            std::lock_guard sourcesLock(sourcesMutex);
            for (const auto &item : sources) {
                if (!item->audioActive) continue;
                float peak = 0; const bool microphone = item->kind == "microphone";
                const float sourceGain = item->muted || (microphonesMuted && microphone) ? 0 : item->gain.load();
                const bool talking = (privateTalkback || heldTalkback || privateBreak || !item->programAudio) && microphone;
                const auto route = item->audioRoute.load();
                const float routeStart = route->at(chunk.captureTime100ns);
                const float routeStep = (route->at(chunk.captureTime100ns+100000)-routeStart)/480.f;
                const float audibleGain = !talking && item->admitted ? sourceGain : 0;
                const bool followsScene = item->followsScene.load();
                const bool programAllowed = item->programAudio;
                // Admitted callers keep talking when their picture is off air.
                // Program follows each track's Scene option; backstage stays private.
                const bool conversationGuest = item->kind == "guest" && item->admitted;
                const auto output = item->guestReturn.load();
                if (output) returns.push_back({output, std::vector<float>(960, 0)});
                const bool listen = item->monitored;
                std::lock_guard lock(item->audioMutex);
                if (item->audioReadyAt > chunk.captureTime100ns) continue;
                if (item->inputChannels==6 && item->receivedChannels<6) { item->peak=0;continue; }
                // Browser audio can stop delivering while its page navigates or
                // pauses. A persistent delay survives those gaps; priming only
                // the first PCM block would silently lose sync after an underrun.
                const int delay = item->audioDelayMs.load() + (item->bufferedBrowser ? int(BrowserPresentationDelay100ns/10000) : 0);
                if (item->appliedDelayMs != delay) {
                    item->delayedSamples.assign(static_cast<size_t>(delay)*96, 0);
                    item->appliedDelayMs = delay;
                }
                std::array<float,960> processed{};
                std::optional<SixChannelAudio::Block> six;
                if (item->inputChannels==6) {
                    six=item->sixAudio.process(item->samples,delay,item->noiseSuppression,item->noiseGate,item->compression);
                    processed=six->stereo;
                    for (const auto &input:six->input) for (float sample:input) peak=std::max(peak,std::abs(sample*sourceGain));
                } else {
                    const auto count = std::min(item->samples.size(), chunk.samples.size());
                    for (size_t i = 0; i < count; ++i) { processed[i] = item->samples.front(); item->samples.pop_front(); }
                }
                const int channelMode = item->channelMode;
                if (channelMode) for (size_t n=0; n<processed.size(); n+=2) {
                    const float mono = channelMode == 2 ? processed[n] : channelMode == 3 ? processed[n+1] : (processed[n]+processed[n+1])*.5f;
                    processed[n] = processed[n+1] = mono;
                }
                if (!six) item->processor.process(processed, item->noiseSuppression, item->noiseGate, item->compression);
                const auto role=item->voiceRole.load();
                const bool speech=mixVoices && (role==1 || (role==0 && (microphone || item->kind=="guest" || item->kind=="wireless")));
                const float oldRide=item->ride;
                if(speech && level) {
                    double energy=0;
                    for(float v:processed)energy+=v*v;
                    const float rms=float(std::sqrt(energy/processed.size()));
                    const float target=rms>.008f ? std::clamp(.10f/rms,.35f,2.f) : 1.f;
                    item->ride+=(target-item->ride)*(target<item->ride?.20f:.022f);
                } else item->ride=1;
                std::vector<float> isolated;
                if (separateAudio) isolated.resize(960);
                for (size_t i = 0; i < chunk.samples.size(); ++i) {
                    const float gain = programAllowed ? audibleGain*(followsScene ? routeStart+routeStep*float(i/2) : 1.f) : 0;
                    const float conversationGain = conversationGuest ? sourceGain : gain;
                    const float sample = processed[i];
                    float delayed = sample;
                    if (delay) {
                        item->delayedSamples.push_back(sample);
                        delayed = item->delayedSamples.front(); item->delayedSamples.pop_front();
                    }
                    if (separateAudio) isolated[i] = !privateBreak && item->admitted && programAllowed && !talking ? delayed*sourceGain : 0.f;
                    const float programSample=delayed*gain;
                    chunk.samples[i]+=programSample;
                    if(speech){
                        voices[i]+=programSample;
                        if(level)rideDelta[i]+=programSample*(std::lerp(oldRide,item->ride,float(i/2+1)/480)-1.f);
                    }
                    conversationExtra[i] += delayed*(conversationGain-gain);
                    if (output) returns.back().own[i] = delayed*conversationGain;
                    if (talking) hostTalk[i] += delayed*sourceGain;
                    peak = std::max(peak, std::abs(sample*sourceGain));
                    if (listen) headphones[i] += sample*sourceGain;
                }
                if (microphone && peak > .003f) item->lastSignal = chunk.captureTime100ns;
                item->peak = std::max(peak, item->peak.load()*0.92f);
                if (separateAudio) {
                    float isolatedPeak = 0; for (float sample : isolated) isolatedPeak = std::max(isolatedPeak,std::abs(sample));
                    if (isolatedPeak > .98f) for (float &sample : isolated) sample *= .98f/isolatedPeak;
                    for (size_t index=0;index<recording->audioRoutes.size();++index) {
                        const auto &selected=recording->audioRoutes[index];if (selected.source!=item->id) continue;
                        if (selected.channel<0) audioTracks[index]=isolated;
                        else if (six && !privateBreak && item->admitted && programAllowed && !talking) {
                            const auto &input=six->delayed[size_t(selected.channel)];
                            float inputPeak=0;for (float sample:input) inputPeak=std::max(inputPeak,std::abs(sample*sourceGain));
                            const float gain=sourceGain*(inputPeak>.98f ? .98f/inputPeak : 1.f);
                            for (size_t frame=0;frame<480;++frame) audioTracks[index][frame*2]=audioTracks[index][frame*2+1]=input[frame]*gain;
                        }
                    }
                    for (size_t n=0; n<recording->isos.size(); ++n) if (recording->isos[n].id == item->id) isoAudio[n] = isolated;
                }
            }
            }
            for (auto &bus : returns) {
                float peak = 0;
                for (size_t i = 0; i < bus.own.size(); ++i) { bus.own[i] = (chunk.samples[i]+conversationExtra[i]-bus.own[i])*masterGain+hostTalk[i]; peak = std::max(peak, std::abs(bus.own[i])); }
                if (peak > .98f) for (auto &sample : bus.own) sample *= .98f/peak;
                bus.output->audio(std::move(bus.own), chunk.captureTime100ns);
            }
            // Only public speech can duck the Program bed. Preserve guest
            // mix-minus, private talkback, headphones and isolated tracks.
            double energy=0;
            if(duck)for(size_t n=0;n<voices.size();++n) {
                const float audible=voices[n]+rideDelta[n];
                energy+=audible*audible;
            }
            if(duck && !privateBreak && energy>voices.size()*.0004)hold=24;
            else if(hold>0)--hold;
            if(!duck || privateBreak)hold=0;
            const float target=hold ? .25f:1.f;
            const float end=attenuation+(target-attenuation)*(hold?.36f:.025f);
            if(mixVoices)for(size_t n=0;n<voices.size();++n){
                const auto bed=chunk.samples[n]-voices[n];
                chunk.samples[n]+=rideDelta[n]-bed*(1.f-std::lerp(attenuation,end,float(n/2+1)/480));
            }
            attenuation=end;bedGain=end;
            float peak = 0;
            if (privateBreak) std::fill(chunk.samples.begin(), chunk.samples.end(), 0.f);
            for (auto &value : chunk.samples) { value *= masterGain; peak = std::max(peak, std::abs(value)); }
            if (peak > 0.98f) for (auto &value : chunk.samples) value *= 0.98f/peak;
            masterPeak = std::min(0.98f, peak);
            if (monitoring) {
                const auto device = monitorDeviceKey.load();
                if (openedDevice != device) {
                    monitor.open(*device); openedDevice = device;
                }
                const auto error = monitor.error();
                if (!error.isEmpty()) {
                        monitoring = false;
                        QMetaObject::invokeMethod(q, [this, error] {
                            monitorEnable->setChecked(false);
                            refreshMonitorDevices();
                            message(error);
                        }, Qt::QueuedConnection);
                }
                const float level = masterGain.load()*monitorGain.load();
                for (auto &sample : headphones) sample = std::clamp(sample*level, -0.98f, 0.98f);
                if (monitoring) monitor.write(headphones);
            } else if (openedDevice) { monitor.close(); openedDevice.reset(); }
            recorder.audio(chunk.samples, chunk.captureTime100ns);
            if(memoryRecorder.active())memoryRecorder.audio(chunk.samples,chunk.captureTime100ns);
            for (size_t n=0; n<audioTracks.size(); ++n) recorder.audio(audioTracks[n],chunk.captureTime100ns,int(n)+1);
            for (size_t n=0; n<isoAudio.size(); ++n) recording->isos[n].recorder->audio(isoAudio[n],chunk.captureTime100ns);
            if (core->isLive()) core->submitMixerAudio(std::move(chunk));
            if (next < std::chrono::steady_clock::now()-std::chrono::milliseconds(100)) next = std::chrono::steady_clock::now();
            std::this_thread::sleep_until(next);
        }
    }

    QJsonObject showDocument(const QString &path, bool absoluteAssets = false) {
        QJsonArray jsonSources, jsonScenes;
        for (const auto &item : sources) {
            QString locator = item->locator;
            if (!absoluteAssets && (item->kind == "image" || item->kind == "media") && QDir::isAbsolutePath(locator)) {
                const auto relative = QFileInfo(path).absoluteDir().relativeFilePath(locator);
                if (relative != ".." && !relative.startsWith("../") && !QDir::isAbsolutePath(relative)) locator = relative;
            }
            jsonSources.append(QJsonObject{{"id", item->id}, {"name", item->name}, {"kind", item->kind},
            {"layoutPlaceholder",item->layoutPlaceholder},
            {"voiceRole",item->voiceRole.load()},
            {"locator", locator}, {"invite", item->invite}, {"color", item->color.name(QColor::HexArgb)}, {"gain", item->gain.load()},
            {"noiseSuppression", item->noiseSuppression.load()}, {"noiseGate", item->noiseGate.load()}, {"compression", item->compression.load()}, {"muted", item->muted.load()}, {"followsScene", item->followsScene.load()}, {"monitored", item->monitored.load()}, {"transparent", item->transparent}, {"audioDelayMs", item->audioDelayMs.load()},
            {"preserveColorMetadata", item->preserveColorMetadata},
            {"programAudio", item->programAudio.load()}, {"channelMode", item->channelMode.load()},
            {"inputChannels", item->inputChannels.load()},
            {"browserWidth", item->browserWidth}, {"browserHeight", item->browserHeight},
            {"mediaRestartOnTake", item->mediaRestartOnTake},
            {"returnId", item->returnId}, {"returnMode", item->returnMode}, {"admitted", item->admitted.load()}, {"windowTitle", item->windowTitle}, {"windowExecutable", item->windowExecutable}, {"mediaLoop", item->mediaLoop}, {"mediaPaused", item->mediaPaused}, {"cameraWidth", item->cameraWidth}, {"cameraHeight", item->cameraHeight}, {"cameraFps", item->cameraFps}, {"cameraControls", item->cameraControls}});
        }
        for (const auto &scene : scenes) {
            QJsonArray layers;
            for (const auto &layer : scene.layers) layers.append(QJsonObject{{"source", layer.source}, {"x", layer.rect.x()}, {"y", layer.rect.y()},
                {"w", layer.rect.width()}, {"h", layer.rect.height()}, {"visible", layer.visible}, {"opacity", layer.opacity}, {"locked", layer.locked}, {"fit", layer.fit},
                {"cropX", layer.crop.x()}, {"cropY", layer.crop.y()}, {"cropW", layer.crop.width()}, {"cropH", layer.crop.height()}});
            jsonScenes.append(QJsonObject{{"id", scene.id}, {"name", scene.name}, {"background", scene.background.name(QColor::HexArgb)}, {"layers", layers}});
        }
        return {{"version", 1}, {"sources", jsonSources}, {"scenes", jsonScenes}, {"rundown",cues}, {"comments",chatPanel->layer.json()},
            {"levelVoices",levelVoices.load()},{"duckBed",duckBed.load()},
            {"recordAudioSources",QJsonArray::fromStringList(recordAudioSources)}, {"recordIsoSources",QJsonArray::fromStringList(recordIsoSources)},
            {"room", room}, {"roomPassword", roomPassword}, {"guestReturns", guestReturnEnabled->isChecked()}, {"masterGain", masterGain.load()}, {"canvasFormat", canvasFormat->currentIndex()}, {"renderer", renderer->currentIndex()}};
    }
    bool save(const QString &path) {
        auto lease = showFileAccess().reserve(path);
        if (!lease.allowed) { message("This show is open in another instance, or its folder cannot be locked."); return false; }
        return saveDocument(path);
    }
    bool saveDocument(const QString &path) {
        const auto bytes = QJsonDocument(showDocument(path)).toJson();
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile previous(path);
        if (previous.exists() && previous.open(QIODevice::ReadOnly) && previous.size() <= 2*1024*1024) {
            const auto old = previous.readAll(); previous.close();
            if (old == bytes) return true;
            const auto now = QDateTime::currentSecsSinceEpoch();
            if (now-backupTimes.value(path) >= 60 && QJsonDocument::fromJson(old).object()["version"].toInt() == 1) {
                const auto error = writeShowFile(path+".backup.mixer.json",old);
                if (!error.isEmpty()) { message("Could not back up show: "+error); return false; }
                backupTimes[path] = now;
            }
        }
        const auto error = writeShowFile(path,bytes);
        if (!error.isEmpty()) { message("Could not save show: "+error); return false; }
        return true;
    }
    bool saveAs(const QString &path) {
        if (recordingBusy() || replayArmed) { message("Stop recording and replay before changing the active show. Use Save a copy while recording."); return false; }
        if (!QFileInfo(path).isAbsolute() || !path.endsWith(".mixer.json",Qt::CaseInsensitive)) { message("Use an absolute .mixer.json path."); return false; }
        auto lease = showFileAccess().reserve(path);
        if (!lease.allowed) { message("This show is open in another instance, or its folder cannot be locked."); return false; }
        if (!save(projectPath) || !saveDocument(path)) return false;
        activateProject(std::move(lease));
        message("Active show: "+projectPath+". Later edits autosave here."); return true;
    }
    void activateProject(ShowFileAccess::Lease lease) {
        // The writer can finish between render ticks. Settle the old show's
        // journal before changing which show owns subsequent recordings.
        finishRecordingRecovery();
        if (lease.path.compare(projectPath, Qt::CaseInsensitive) != 0) {
            recorder.clearResult();
            lastAudioNames.clear();
            rehearsalTake = false;
            recordingPlan.store(std::make_shared<const RecordingPlan>());
            if (!exportProcess) {
                exportState = "idle";
                exportStatus.clear();
                exportPath.clear();
            }
        }
        showFileAccess().activate(std::move(lease));
        projectPath = showFileAccess().path();
        recordingRecovery.load(projectPath);updateRecoveryUi();
        if (qApp->property("studioShow").toString().isEmpty()) QSettings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer").setValue("mixer/activeProject",projectPath);
    }
    QString collect(const QString &path) {
        if (collectionBusy) return "A show collection is already running.";
        if (!QFileInfo(path).isAbsolute() || QFileInfo::exists(path) || !QFileInfo(path).dir().exists()) return "Choose a new absolute folder inside an existing directory.";
        collectionBusy = true; collectionStatus = "Collecting show and local assets..."; message(collectionStatus);
        const auto document = showDocument(projectPath,true);
        auto *watcher = new QFutureWatcher<QString>(q);
        QObject::connect(watcher,&QFutureWatcher<QString>::finished,q,[this,watcher,path] {
            const auto error = watcher->result(); watcher->deleteLater(); collectionBusy = false;
            collectionStatus = error.isEmpty() ? "Collected show: "+QDir(path).filePath("show.mixer.json") : error;
            message(collectionStatus);
        });
        // Future delivery is disconnected with the widget. The copy worker
        // never dereferences a UI object racing application shutdown.
        watcher->setFuture(QtConcurrent::run([document,path,cancelled=collectionCancelled] {
            try { return collectShow(document,path,*cancelled); } catch (...) { return QString("Could not collect the show."); }
        }));
        return {};
    }
    int relink(const QString &folder) {
        int count = 0;
        for (auto &item : sources) {
            if ((item->kind != "image" && item->kind != "media") || QFileInfo::exists(item->locator)) continue;
            const auto replacement = QDir(folder).absoluteFilePath(QFileInfo(item->locator).fileName());
            if (!QFileInfo(replacement).isFile()) continue;
            stopSource(item); item->locator = replacement; startSource(item); ++count;
        }
        if (count) { rebuildSources(); changed(); }
        return count;
    }
    bool load(const QString &path) {
        QFile file(path); if (!file.exists()) return false;
        if (!file.open(QIODevice::ReadOnly) || file.size() > 2*1024*1024) { message("Cannot open this show file."); return false; }
        QJsonParseError error; const auto document = QJsonDocument::fromJson(file.readAll(), &error); const auto data = document.object();
        const auto sourceData = data["sources"].toArray(), sceneData = data["scenes"].toArray();
        // toArray() silently converts null/objects/scalars to empty arrays.
        // Reject damaged structure before replacing the user's current show.
        if (error.error != QJsonParseError::NoError || !document.isObject() || data["version"].toInt() != 1 ||
            !data["sources"].isArray() || !data["scenes"].isArray() || sourceData.size() > 32 || sceneData.isEmpty() || sceneData.size() > 64) {
            message("Invalid show file or unsupported version."); return false;
        }
        std::vector<std::shared_ptr<Source>> incoming;
        std::vector<Scene> incomingScenes;
        QSet<QString> sourceIds, sceneIds;
        const QStringList kinds{"window", "camera", "microphone", "desktop", "spout", "browser", "guest", "wireless", "chat", "image", "title", "color", "media"};
        for (const auto &value : sourceData) {
            const auto obj = value.toObject(); auto item = std::make_shared<Source>();
            item->id = obj["id"].toString(); item->name = obj["name"].toString().left(256); item->kind = obj["kind"].toString();
            item->layoutPlaceholder = item->kind=="title" && obj["layoutPlaceholder"].toBool();
            item->voiceRole=std::clamp(obj["voiceRole"].toInt(),0,2);
            if (QUuid(item->id).isNull() || sourceIds.contains(item->id) || !kinds.contains(item->kind)) { message("Invalid or duplicate source in show."); return false; }
            sourceIds.insert(item->id);
            item->locator = obj["locator"].toString().left(16384); item->invite = obj["invite"].toString().left(16384);
            if ((item->kind == "image" || item->kind == "media") && !item->locator.isEmpty() &&
                !QDir::isAbsolutePath(item->locator) && QUrl(item->locator).scheme().isEmpty())
                item->locator = QFileInfo(path).absoluteDir().absoluteFilePath(item->locator);
            if (!item->invite.isEmpty() && !webUrl(item->invite)) { message("Invalid invite URL in show."); return false; }
            item->color = QColor(obj["color"].toString()); if (!item->color.isValid()) item->color = QColor("#183657");
            item->gain = static_cast<float>(std::clamp(obj["gain"].toDouble(1), 0.0, 2.0)); item->muted = obj["muted"].toBool(); item->followsScene = obj["followsScene"].toBool(true);
            item->noiseSuppression = obj["noiseSuppression"].toBool(); item->noiseGate = obj["noiseGate"].toBool(); item->compression = obj["compression"].toBool();
            item->monitored = obj["monitored"].toBool(item->kind != "microphone"); item->transparent = obj["transparent"].toBool(item->kind == "chat");
            item->preserveColorMetadata = obj["preserveColorMetadata"].toBool();
            item->programAudio = obj["programAudio"].toBool(true); item->channelMode = std::clamp(obj["channelMode"].toInt(), 0, 3);
            const auto channels=obj["inputChannels"];
            if (!channels.isUndefined() && (!channels.isDouble() || (channels.toDouble()!=2 && channels.toDouble()!=6))) { message("Invalid input channel mode in show.");return false; }
            item->inputChannels=channels.toInt(2);
            if (item->inputChannels==6 && !item->supportsSixChannels()) { message("Six-channel input is supported for microphones and media files.");return false; }
            item->browserWidth = std::clamp(obj["browserWidth"].toInt(1280), 160, 3840); item->browserHeight = std::clamp(obj["browserHeight"].toInt(720), 120, 3840);
            const bool browserAudio = item->kind == "browser" || item->kind == "guest" || item->kind == "wireless";
            item->audioDelayMs = std::clamp(obj["audioDelayMs"].toInt(browserAudio ? 60 : 0), 0, 500);
            item->cameraWidth = std::clamp(obj["cameraWidth"].toInt(Width), 160, 7680);
            item->cameraHeight = std::clamp(obj["cameraHeight"].toInt(Height), 120, 4320);
            item->cameraFps = std::clamp(obj["cameraFps"].toDouble(30), 1.0, 240.0);
            item->cameraControls = obj["cameraControls"].toObject();
            item->returnId = obj["returnId"].toString().left(64); item->admitted = obj["admitted"].toBool(true);
            item->returnMode = obj["returnMode"].toString("video");
            if (item->returnMode != "none" && item->returnMode != "audio" && item->returnMode != "video") { message("Invalid guest return mode."); return false; }
            item->windowTitle = obj["windowTitle"].toString().left(512); item->windowExecutable = obj["windowExecutable"].toString().left(1024);
            item->mediaLoop = obj["mediaLoop"].toBool(true); item->mediaPaused = obj["mediaPaused"].toBool();
            item->mediaRestartOnTake = obj["mediaRestartOnTake"].toBool();
            if (item->cameraControls.size() > 32) { message("Too many saved camera controls."); return false; }
            incoming.push_back(item);
        }
        for (const auto &value : sceneData) {
            const auto obj = value.toObject(); Scene scene; scene.id = obj["id"].toString(); scene.name = obj["name"].toString().left(256);
            if (QUuid(scene.id).isNull() || sceneIds.contains(scene.id) ||
                (obj.contains("layers") && !obj["layers"].isArray()) || obj["layers"].toArray().size() > 32) { message("Invalid scene in show."); return false; }
            sceneIds.insert(scene.id); scene.background = QColor(obj["background"].toString()); if (!scene.background.isValid()) scene.background = Qt::black;
            QSet<QString> layerIds;
            for (const auto &entry : obj["layers"].toArray()) {
                const auto layer = entry.toObject(); const auto id = layer["source"].toString();
                if (!sourceIds.contains(id) || layerIds.contains(id)) { message("Invalid source reference in scene."); return false; }
                layerIds.insert(id);
                scene.layers.push_back({id, {std::clamp(layer["x"].toDouble(), 0.0, 1.0), std::clamp(layer["y"].toDouble(), 0.0, 1.0),
                    std::clamp(layer["w"].toDouble(1), 0.01, 1.0), std::clamp(layer["h"].toDouble(1), 0.01, 1.0)}, layer["visible"].toBool(true), std::clamp(layer["opacity"].toDouble(1), 0.0, 1.0), layer["locked"].toBool(),
                    {std::clamp(layer["cropX"].toDouble(), 0.0, .95), std::clamp(layer["cropY"].toDouble(), 0.0, .95),
                     std::clamp(layer["cropW"].toDouble(1), .01, 1.0), std::clamp(layer["cropH"].toDouble(1), .01, 1.0)},
                    layer["fit"].toString("fit")});
            }
            incomingScenes.push_back(scene);
        }
        if (data.contains("rundown") && (!data["rundown"].isArray() || !rundown::valid(data["rundown"].toArray(),sceneIds))) {
            message("Invalid show rundown. Check the scene references and planned lengths."); return false;
        }
        CommentsLayer comments;
        if (!CommentsLayer::read(data["comments"],comments)) { message("Invalid Comments layer in show."); return false; }
        chatPanel->hideComment();chatPanel->layer=comments;chatPanel->refresh();
        loading = true;
        recordAudioSources.clear(); recordIsoSources.clear();
        auto audioKeys=sourceIds;
        for (const auto &item:incoming) if (item->inputChannels==6) for (int n=0;n<6;++n) audioKeys.insert(item->channelKey(n));
        for (const auto &id : data["recordAudioSources"].toArray()) if (audioKeys.contains(id.toString()) && !recordAudioSources.contains(id.toString()) && recordAudioSources.size()<16) recordAudioSources.append(id.toString());
        for (const auto &id : data["recordIsoSources"].toArray()) if (sourceIds.contains(id.toString()) && !recordIsoSources.contains(id.toString()) && recordIsoSources.size()<4) recordIsoSources.append(id.toString());
        const int format = std::clamp(data["canvasFormat"].toInt(), 0, int(CanvasFormats.size())-1);
        canvasFormat->setCurrentIndex(format);
        renderer->setCurrentIndex(std::clamp(data["renderer"].toInt(1), 0, 1));
        Width = CanvasFormats[format].width; Height = CanvasFormats[format].height; canvasFps = CanvasFormats[format].fps;
        compositions = {}; nextRender = {};
        delete talkback.data();
        room = data["room"].toString(); roomPassword = data["roomPassword"].toString();
        if (room.size() < 16 || room.size() > 128 || roomPassword.size() < 16 || roomPassword.size() > 128) {
            room = "mix"+newId().remove('-').left(24); roomPassword = newId().remove('-');
        }
        // VDO.Ninja limits room names to 30 characters. Migrate older local shows.
        room = room.left(30);
        for (auto &item : incoming) for (auto *link : {&item->locator, &item->invite}) {
            if (!webUrl(*link)) continue;
            QUrl url(*link); QUrlQuery query(url); const auto name = query.queryItemValue("room");
            if (url.host() == "vdo.ninja" && name.size() > 30) {
                query.removeAllQueryItems("room"); query.addQueryItem("room", name.left(30)); url.setQuery(query); *link = url.toString(QUrl::FullyEncoded);
            }
        }
        levelVoices=data["levelVoices"].toBool();duckBed=data["duckBed"].toBool();
        if (auto *slider = q->findChild<QSlider*>("masterGain")) slider->setValue(qRound(std::clamp(data["masterGain"].toDouble(1), 0.0, 1.5)*100));
        std::vector<std::shared_ptr<Source>> old;
        { std::lock_guard lock(sourcesMutex); old.swap(sources); sources = std::move(incoming); }
        for (auto &item : old) { if (auto output = item->guestReturn.exchange({})) QThreadPool::globalInstance()->start([output] { output->stop(); }); stopSource(item); }
        scenes = std::move(incomingScenes);
        replaceCues(data["rundown"].toArray());
        for (auto &item : sources) {
            if (item->kind == "window") item->locator.clear(); // Match stable executable/title, never a recycled HWND.
            startSource(item);
        }
        guestReturnEnabled->setChecked(data["guestReturns"].toBool());
        loading = false; refreshGuestReturns(); return true;
    }
};

MixerWidget::MixerWidget(app::VersusApp *core, QWidget *parent) : QWidget(parent), impl_(std::make_unique<Impl>(this, core)) {
    setWorkspaceLayout(QSettings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer").value("ui/workspaceLayout", "balanced").toString());
}
MixerWidget::~MixerWidget() = default;
bool MixerWidget::confirmPracticeOutput() { return impl_->chatPanel->confirmPracticeOutput(); }
bool MixerWidget::practiceMode() const { return impl_->chatPanel->engine.settings.practice; }
void MixerWidget::shutdown() { impl_->shutdown(); }
QSize MixerWidget::canvasSize() const { return {impl_->Width, impl_->Height}; }
int MixerWidget::canvasFrameRate() const { return impl_->canvasFps; }
QString MixerWidget::chooseEncoder(int bitrate, QString &recording) {
    return impl_->encoderCheck.dialog(window(),canvasSize(),canvasFrameRate(),bitrate,recording);
}
QImage MixerWidget::captureCanvas(const QString &target, bool expandWarnings) {
    auto &i = *impl_;
    if (target == "encoders") {
        QString recording;
        QImage image;
        i.encoderCheck.dialog(window(),canvasSize(),canvasFrameRate(),i.streamBitrate(),recording,&image);
        return image;
    }
    if (target == "guests") {
        QImage image;
        i.showSlots(&image);
        return image;
    }
    if (target == "rundown") {
        QImage image;
        i.showRundown(&image);
        return image;
    }
    if (target == "health") {
        QImage image;
        i.showHealth(&image,expandWarnings);
        return image;
    }
    if (target == "setup") {
        QImage image;
        i.showSetup(&image,expandWarnings);
        return image;
    }
    if (target == "preview") return i.compose(i.preview(), 0);
    // Commands may change scene/format before the next output timer fires.
    // Compose current state without advancing that timer or submitting an extra
    // recording/stream frame just because an automation client took a picture.
    const auto frame = i.composeProgram();
    if (target == "window") {
        // Hidden canvases skip normal repaint work. Populate them on demand so
        // a windowless app screenshot still shows current Program/Preview.
        if (!isVisible()) i.fitWorkspace();
        i.updateThumbnails(true);
        i.previewView->present(i.studioMode ? i.compose(i.preview(), 0) : frame, i.canvasSelection());
        i.programView->present(frame);
    }
    return frame;
}
void MixerWidget::setWorkspaceLayout(const QString &layout) {
    auto &i = *impl_;
    if (layout == "podcast") i.panels->setSizes({180, 420, 700});
    else if (layout == "production") i.panels->setSizes({240, 740, 360});
    else if (layout == "simple") i.panels->setSizes({180, 580, 340});
    else i.panels->setSizes({220, 680, 380});
    auto *root = i.studioLayout;
    root->setStretch(root->indexOf(i.panels), layout == "simple" ? 2 : 4);
    setProperty("workspaceLayout", layout);
    i.workspaceChoice->setCurrentIndex(std::max(0,i.workspaceChoice->findData(layout)));
    i.fitWorkspace();
    if (qApp->property("studioShow").toString().isEmpty())
        QSettings(QSettings::defaultFormat(),QSettings::UserScope,"VDO.Ninja","Video Mixer").setValue("ui/workspaceLayout", layout);
}
static const QStringList voiceRoles{"auto", "voice", "background"};

QJsonObject MixerWidget::controlState(const QString &resource) const {
    // A resource poll must not serialize unrelated scenes, take every source
    // lock or enumerate recovery files. Full status uses the same fields.
    auto &i = *impl_;
    QJsonObject state;
    const bool full = resource.isEmpty();
    if (full || resource == "encoders")
        state["encoders"] = i.encoderCheck.state(canvasSize(),canvasFrameRate(),i.streamBitrate());
    if (full || resource == "rundown") state["rundown"] = i.rundownState();
    if (full || resource == "preflight") state["preflight"] = i.preflight();
    if (full || resource == "health") state["health"] = i.streamHealth();
    if (full || resource == "chat") state["chat"] = i.chatPanel->state();
    if (full || resource == "scenes") {
        QJsonArray scenes;
        auto layers = [](const Scene &scene) {
            QJsonArray result;
            for (const auto &l : scene.layers) result.append(QJsonObject{{"source", l.source},
                {"x", l.rect.x()}, {"y", l.rect.y()}, {"w", l.rect.width()}, {"h", l.rect.height()},
                {"visible", l.visible}, {"opacity", l.opacity}, {"locked", l.locked}, {"fit", l.fit},
                {"cropX", l.crop.x()}, {"cropY", l.crop.y()}, {"cropW", l.crop.width()}, {"cropH", l.crop.height()}});
            return result;
        };
        for (const auto &s : i.scenes) scenes.append(QJsonObject{{"id", s.id}, {"name", s.name},
            {"background", s.background.name(QColor::HexArgb)}, {"layers", layers(s)}});
        state["scenes"] = scenes;
        state["preview"] = i.preview().id;
        state["program"] = i.program.id;
        state["program_name"] = i.program.name;
        state["program_background"] = i.program.background.name(QColor::HexArgb);
        state["program_layers"] = layers(i.program);
        state["transitioning"] = i.fading;
    }
    if (full || resource == "sources") {
        QJsonArray sources;
        for (const auto &s : i.sources) {
            // Static images don't increment the capture counter. Media can also
            // have decoded frames queued before its first picture is presented.
            bool hasFrame;
            { std::lock_guard lock(s->imageMutex); hasFrame = !s->image.isNull(); }
            sources.append(QJsonObject{{"id", s->id}, {"name", s->name}, {"kind", s->kind},
            {"has_frame", hasFrame},
            {"has_audio", s->hasAudio()}, {"gain", s->gain.load()}, {"muted", s->muted.load()},
            {"voiceRole", voiceRoles.at(s->voiceRole.load())},
            {"followsScene", s->followsScene.load()}, {"monitored", s->monitored.load()},
            {"programAudio", s->programAudio.load()}, {"channelMode", s->channelMode.load()},
            {"inputChannels", s->inputChannels.load()}, {"receivedChannels", s->receivedChannels.load()}, {"inputStatus",s->inputStatus()},
            {"browserWidth", s->browserWidth}, {"browserHeight", s->browserHeight},
            {"noiseSuppression", s->noiseSuppression.load()}, {"noiseGate", s->noiseGate.load()}, {"compression", s->compression.load()},
            {"audioDelayMs", s->audioDelayMs.load()}, {"peak", s->peak.load()}, {"on_program", s->onProgram.load()},
            {"frames", int(s->frames.load())}, {"starting", s->starting},
            {"error", s->media && !s->media->error().isEmpty() ? s->media->error() : s->error},
            {"ended", s->media && s->media->ended()},
            {"transparent", s->transparent}, {"preserveColorMetadata", s->preserveColorMetadata},
            {"returnMode", s->returnMode}, {"admitted", s->admitted.load()}, {"guest_video",s->guestVideo()},
            {"paused", s->mediaPaused}, {"loop", s->mediaLoop}, {"restartOnTake",s->mediaRestartOnTake},
            {"positionMs",s->media ? qint64(s->media->positionMs()) : 0}, {"durationMs",s->media ? qint64(s->media->durationMs()) : 0}});
        }
        state["sources"] = sources;
        state["selected_source"] = i.selectedSource;
    }
    if (full || resource == "replay") {
        state["replay"] = QJsonObject{{"enabled",i.replayArmed},{"seconds",i.replay ? i.replay->seconds():0},{"length",i.replayLength},
            {"shared",bool(i.replay && i.replayShared)},{"saving",i.clipPending},{"status",i.clipStatus},
            {"encoder",i.replayArmed?(i.replayShared?i.recorder.encoder():i.memoryRecorder.encoder()):QString()}};
    }
    if (full || resource == "recording") {
        const bool programIdle = !i.recorder.busy();
        const auto programStatus = i.recorder.status();
        QJsonArray isoRecordings;
        QJsonArray audioChoices;
        for (const auto &s:i.sources) if (s->hasAudio()) {
            audioChoices.append(QJsonObject{{"id",s->id},{"name",s->name},{"source",s->id},{"input",0}});
            if (s->inputChannels==6) for (int n=0;n<6;++n) audioChoices.append(QJsonObject{{"id",s->channelKey(n)},{"name",s->name+QString(" - Input %1").arg(n+1)},{"source",s->id},{"input",n+1}});
        }
        for (const auto &iso : i.recordingPlan.load()->isos) isoRecordings.append(QJsonObject{{"source",iso.id},{"saved",iso.recorder->saved()},{"active",iso.recorder->active()},{"busy",iso.recorder->busy()},{"status",iso.recorder->status()},{"path",iso.recorder->path()}});
        state["recording"] = QJsonObject{{"active", i.recordingActive()}, {"busy", i.recordingBusy()}, {"program_active",i.recorder.active()},
            {"mode",i.recordMode},{"encoder",i.recorder.encoder()},
            {"program_failed",programIdle && !i.recorder.saved() && !programStatus.isEmpty()},
            {"last_path",i.recordingRecovery.lastPath()}, {"recovery_pending",QJsonArray::fromStringList(i.pendingRecovery())},
            {"export_state",i.exportState}, {"export_path",i.exportPath},
            {"duration_ms",qint64(i.recorder.durationMs())},{"startup_replaced_frames",qint64(i.recorder.startupReplaced())},
            {"rehearsal",i.rehearsalTake}, {"configured_audio_sources",QJsonArray::fromStringList(i.recordAudioSources)},
            {"configured_iso_sources",QJsonArray::fromStringList(i.recordIsoSources)},
            {"audio_sources",QJsonArray::fromStringList(i.recordingPlan.load()->audioIds)}, {"audio_choices",audioChoices}, {"separate_videos",isoRecordings},
            {"status", programStatus}, {"dropped_frames", qint64(i.recorder.dropped())}, {"repeated_frames", qint64(i.recorder.repeated())}, {"remaining_seconds_estimate",qint64(i.recordingSecondsLeft())},{"estimated_kbps",i.recordingPlan.load()->diskKbps},{"available_bytes",qint64(i.recorder.availableBytes())}, {"exporting",bool(i.exportProcess)}, {"export_status",i.exportStatus}};
    }
    if (!full) return state;
    QJsonArray monitorDevices;
    for (int n = 0; n < i.monitorDevice->count(); ++n) monitorDevices.append(QJsonObject{
        {"id", i.monitorDevice->itemData(n, Qt::UserRole+1).toString()}, {"name", i.monitorDevice->itemText(n)}, {"available", i.monitorDevice->itemData(n).toInt() >= -1}});
    const QJsonObject other{{"guest_returns", i.guestReturnEnabled->isChecked()},
        {"mode", i.studioMode ? "studio" : "single"}, {"layout", property("workspaceLayout").toString()},
        {"canvas", QJsonObject{{"width", i.Width}, {"height", i.Height}, {"fps", i.canvasFps},
            {"format", i.canvasFormat->currentIndex()}, {"renderer", i.renderer->currentIndex() == 0 ? "gpu" : "cpu"},
            {"active_renderer", i.compositions[1].renderer}, {"renderer_error", i.compositions[1].error}}},
        {"monitor", QJsonObject{{"enabled", i.monitorEnable->isChecked()}, {"device", i.monitorDevice->currentData(Qt::UserRole+1).toString()}, {"gain", i.monitorGain.load()}, {"refreshing", i.monitorDevicesRefreshing}, {"devices", monitorDevices}}},
        {"private_break", i.privateBreak.load()}, {"microphones_muted", i.microphonesMuted.load()}, {"private_talkback", bool(i.privateTalkback || i.heldTalkback)},
        {"project_path", i.projectPath}, {"show_collection",QJsonObject{{"busy",i.collectionBusy},{"status",i.collectionStatus}}},
        {"browser_resource_budget",ProcessWorker::browserBudgetState()},
        {"local_outputs",QJsonObject{{"spout",i.spoutOutput->isChecked()},{"virtual_camera",i.virtualCamera->isChecked()},
            {"configuring",!i.virtualCamera->isEnabled()},{"status",i.localOutputs.status()}}},
        {"voice",QJsonObject{{"level",i.levelVoices.load()},{"duck",i.duckBed.load()},{"bed_gain",i.bedGain.load()}}},
        {"master_gain", i.masterGain.load()}, {"master_peak", i.masterPeak.load()}};
    for (auto it = other.begin(); it != other.end(); ++it) state.insert(it.key(),it.value());
    return state;
}
QJsonObject MixerWidget::controlCommand(const QJsonObject &c) {
    auto &i = *impl_;
    const auto command = c["command"].toString();
    const auto fail = [](const QString &why) { return QJsonObject{{"error", why}}; };
    if (!i.running) return fail("Mixer is shutting down");
    if (command == "layout.import") return i.importLayoutCommand(c);
    if (command == "chat.layer.set") {
        if (c.size() == 1) return fail("Supply an enabled state or a layer position");
        auto data = i.chatPanel->layer.json();
        for (auto it = c.begin(); it != c.end(); ++it)
            if (it.key() != "command") data[it.key()] = it.value();
        CommentsLayer layer;
        if (!CommentsLayer::read(data, layer)) return fail("Keep the Comments layer inside the video.");
        i.chatPanel->layer = layer;
        i.chatPanel->refresh();
        i.rebuildSources();
        i.changed();
        return {{"ok", true}, {"layer", layer.json()}};
    }
    if (command.startsWith("chat.")) return i.chatPanel->command(c);
    const auto sceneIndex = [&](const QString &id) {
        for (int n = 0; n < int(i.scenes.size()); ++n) if (i.scenes[n].id == id) return n;
        return -1;
    };
    const auto outputsBusy = [&] { return i.core->isLive() || i.recordingBusy() || i.replayArmed || i.spoutOutput->isChecked() ||
        i.virtualCamera->isChecked() || i.guestReturnEnabled->isChecked(); };
    QJsonObject result{{"ok", true}, {"command", command}};
    if (command == "encoder.compare") {
        if (i.setupBusy()) return fail("Stop outputs, recording and replay before comparing encoders.");
        if (!i.encoderCheck.start(canvasSize(),canvasFrameRate(),i.streamBitrate())) return fail("An encoder comparison is already running.");
    } else if (command == "encoder.cancel") {
        i.encoderCheck.cancel();
    } else if (command == "rundown.set") {
        const auto items=c["items"].toArray();
        if (!rundown::valid(items,i.sceneIds())) return fail("Check each segment title, duration and scene ID.");
        if (items!=i.cues) { i.replaceCues(items);i.changed(); }
    } else if (command == "rundown.stage") {
        const auto error=i.stageCue(c["index"].toInt(-1));
        if (!error.isEmpty()) return fail(error);
    } else if (command == "scene.add") {
        if (i.scenes.size() >= 64) return fail("A show supports at most 64 scenes");
        Scene s; s.name = c["name"].toString().trimmed();
        if (c.contains("background")) { s.background = QColor(c["background"].toString()); if (!s.background.isValid()) return fail("Invalid color"); }
        result["id"] = s.id; i.scenes.push_back(s); i.selectedScene = int(i.scenes.size())-1;
        i.rebuild(); i.changed();
    } else if (command == "scene.take") {
        i.takeScene(c["transition"] == "fade");
    } else if (command.startsWith("scene.")) {
        const int n = sceneIndex(c["id"].toString()); if (n < 0) return fail("Scene not found");
        if (command == "scene.duplicate") {
            if (i.scenes.size() >= 64) return fail("A show supports at most 64 scenes");
            i.duplicateScene(n, c["name"].toString().trimmed());
            result["id"] = i.preview().id;
            return result;
        }
        if (command == "scene.select") { i.selectedScene = n; }
        else if (command == "scene.rename") i.scenes[n].name = c["name"].toString().trimmed();
        else if (command == "scene.background") {
            QColor color(c["color"].toString()); if (!color.isValid()) return fail("Invalid color"); i.scenes[n].background = color;
        } else if (command == "scene.remove") {
            if (i.scenes.size() == 1) return fail("Keep at least one scene");
            i.forgetScene(i.scenes[n].id);
            i.scenes.erase(i.scenes.begin()+n);
            // Removing an earlier row must not switch Preview (or live Program in single mode).
            if (n < i.selectedScene) --i.selectedScene;
            else if (n == i.selectedScene) i.selectedScene = std::min(n, int(i.scenes.size())-1);
        } else return fail("Unknown scene command");
        i.rebuild(); i.changed();
    } else if (command == "guest.invite") {
        auto s = i.createInvite(c["kind"] == "wireless", c["name"].toString()); if (!s) return fail("A show supports at most 32 sources");
        if (c.contains("returnMode")) s->returnMode = c["returnMode"].toString();
        if (c.contains("programAudio")) s->programAudio = c["programAudio"].toBool();
        i.updateInviteReturn(s); i.appendSource(s);
        if (s->returnMode != "none") i.guestReturnEnabled->setChecked(true);
        i.refreshGuestReturns(); result["id"] = s->id; result["invite"] = s->invite;
    } else if (command == "guest.set") {
        auto s = i.source(c["id"].toString()); if (!s || (s->kind != "guest" && s->kind != "wireless")) return fail("Invited source not found");
        if (c.contains("returnMode")) {
            s->returnMode = c["returnMode"].toString(); i.updateInviteReturn(s);
            if (s->returnMode != "none") i.guestReturnEnabled->setChecked(true);
        }
        if (c.contains("admitted") && s->admitted != c["admitted"].toBool()) {
            s->admitted = c["admitted"].toBool();
            if (i.studioMode || !s->admitted) for (auto *scene : {&i.program, &i.previous}) for (auto &layer : scene->layers) if (layer.source == s->id) layer.visible = false;
            if (s->admitted) {
                auto &layers = i.preview().layers; auto found = std::find_if(layers.begin(),layers.end(),[&](const auto &l) { return l.source == s->id; });
                if (found == layers.end()) layers.push_back({s->id}); else found->visible = true;
            }
        }
        i.refreshGuestReturns(); i.updateAudioRouting(); i.rebuildSources(); i.changed();
        result["invite"] = s->invite;
    } else if (command == "source.add" || command == "source.update") {
        const bool add = command == "source.add";
        auto s = add ? std::make_shared<Source>() : i.source(c["id"].toString());
        if (!s) return fail("Source not found");
        if (add && i.sources.size() >= 32) return fail("A show supports at most 32 sources");
        const auto kind = add ? c["kind"].toString() : s->kind;
        const auto locator = c.contains("locator") ? c["locator"].toString() : s->locator;
        if ((kind == "browser" || kind == "chat" || kind == "guest" || kind == "wireless") && !webUrl(locator)) return fail("Browser sources require an HTTP or HTTPS URL");
        if ((kind == "image" || kind == "media") && (!QFileInfo(locator).isAbsolute() || !QFileInfo(locator).isFile())) return fail("Select an existing absolute file path");
        if (kind == "color" && !QColor(locator).isValid()) return fail("Invalid color");
        if ((kind == "camera" || kind == "window" || kind == "spout") && locator.isEmpty()) return fail("Select a device ID from /sources");
        const bool transparent = c.contains("transparent") ? c["transparent"].toBool() : add ? (kind == "browser" || kind == "chat") : s->transparent;
        const bool metadata = c.contains("preserveColorMetadata") ? c["preserveColorMetadata"].toBool() : s->preserveColorMetadata;
        const int browserWidth = c.contains("browserWidth") ? c["browserWidth"].toInt() : s->browserWidth;
        const int browserHeight = c.contains("browserHeight") ? c["browserHeight"].toInt() : s->browserHeight;
        const int inputChannels=c.contains("inputChannels") ? c["inputChannels"].toInt() : s->inputChannels.load();
        if ((inputChannels!=2 && inputChannels!=6) || (inputChannels==6 && kind!="microphone" && kind!="media")) return fail("Six-channel input is supported for microphones and media files; use 2 or 6 channels.");
        if (!add && inputChannels!=s->inputChannels && i.recordingBusy()) return fail("Stop recording before changing input channels");
        const bool restart = !add && (locator != s->locator || transparent != s->transparent || metadata != s->preserveColorMetadata || browserWidth != s->browserWidth || browserHeight != s->browserHeight || inputChannels!=s->inputChannels);
        if (restart) { s->browserRestarts.clear(); i.stopSource(s); }
        if (add) s->kind = kind;
        if (locator != s->locator && kind == "window") { s->windowTitle.clear(); s->windowExecutable.clear(); }
        if (locator != s->locator && kind == "camera") s->cameraControls = {};
        s->locator = locator; s->transparent = transparent; s->preserveColorMetadata = metadata;
        s->browserWidth = browserWidth; s->browserHeight = browserHeight;
        s->inputChannels=inputChannels;
        if (inputChannels!=6) for (int n=0;n<6;++n) i.recordAudioSources.removeAll(s->channelKey(n));
        if (c.contains("name")) s->name = c["name"].toString().trimmed();
        if (kind == "color") s->color = QColor(locator);
        if (add) {
            if (kind == "browser") s->audioDelayMs = 60;
            if (kind == "microphone" || kind == "desktop" || kind == "guest") s->followsScene = false;
            if (kind == "microphone") s->monitored = false;
            i.appendSource(s);
        } else { if (restart) i.startSource(s); i.rebuild(); i.changed(); }
        result["id"] = s->id;
    } else if (command == "source.remove" || command == "source.reconnect") {
        auto s = i.source(c["id"].toString()); if (!s) return fail("Source not found");
        if (command == "source.remove") {
            i.removeSource(s->id);
            if (i.source(s->id)) return fail("Take the source off Program before removing it");
        } else { s->browserRestarts.clear(); i.stopSource(s); i.startSource(s); }
    } else if (command.startsWith("layer.")) {
        auto s = i.source(c["source"].toString()); if (!s) return fail("Source not found");
        const int n = c.contains("scene") ? sceneIndex(c["scene"].toString()) : i.selectedScene;
        if (n < 0) return fail("Scene not found");
        auto &layers = i.scenes[n].layers;
        auto found = std::find_if(layers.begin(), layers.end(), [&](const auto &l) { return l.source == s->id; });
        if (command == "layer.remove") {
            if (found == layers.end()) return fail("Layer not found");
            if (found->locked) return fail("Unlock the layer before removing it");
            layers.erase(found);
        } else if (command == "layer.order") {
            if (found == layers.end() || c["index"].toInt() >= int(layers.size())) return fail("Layer or index not found");
            if (found->locked) return fail("Unlock the layer before moving it");
            const auto copy = *found; layers.erase(found); layers.insert(layers.begin()+c["index"].toInt(), copy);
        } else {
            Layer l = found == layers.end() ? Layer{s->id} : *found;
            if (l.locked && (!c.contains("locked") || c["locked"].toBool())) return fail("Unlock the layer before editing it");
            auto number = [&](const char *key, double old) { return c.contains(key) ? c[key].toDouble() : old; };
            l.rect = {number("x",l.rect.x()), number("y",l.rect.y()), number("w",l.rect.width()), number("h",l.rect.height())};
            l.crop = {number("cropX",l.crop.x()), number("cropY",l.crop.y()), number("cropW",l.crop.width()), number("cropH",l.crop.height())};
            if (l.crop.right() > 1.00001 || l.crop.bottom() > 1.00001) return fail("Crop extends beyond the source");
            l.opacity = number("opacity", l.opacity);
            if (c.contains("visible")) l.visible = c["visible"].toBool();
            if (c.contains("locked")) l.locked = c["locked"].toBool();
            if (c.contains("fit")) l.fit = c["fit"].toString();
            if (found == layers.end()) layers.push_back(l); else *found = l;
        }
        i.rebuildSources(); i.syncInspector(); i.changed();
    } else if (command == "production.set") {
        if (c.contains("privateBreak")) i.breakButton->setChecked(c["privateBreak"].toBool());
        if (c.contains("microphonesMuted")) i.microphonesButton->setChecked(c["microphonesMuted"].toBool());
        if (c.contains("privateTalkback")) findChild<QPushButton*>("guestTalkback")->setChecked(c["privateTalkback"].toBool());
        if (c.contains("guestReturns")) i.guestReturnEnabled->setChecked(c["guestReturns"].toBool());
    } else if (command == "local.set") {
        if ((c.contains("virtualCamera") || c["unregisterCamera"].toBool()) && !i.virtualCamera->isEnabled()) return fail("Virtual-camera registration is still running");
        if (c["virtualCamera"].toBool() && c["unregisterCamera"].toBool()) return fail("Cannot enable and unregister the virtual camera together");
        if (c.contains("spout")) i.spoutOutput->setChecked(c["spout"].toBool());
        if (c.contains("virtualCamera")) i.virtualCamera->setChecked(c["virtualCamera"].toBool());
        if (c["unregisterCamera"].toBool()) findChild<QPushButton*>("unregisterCamera")->click();
    } else if (command == "monitor.set") {
        if (c["refresh"].toBool()) i.refreshMonitorDevices();
        if (c.contains("device")) {
            const int index = i.monitorDevice->findData(c["device"].toString(), Qt::UserRole+1);
            if (index < 0 || i.monitorDevice->itemData(index).toInt() < -1) return fail("Monitoring output device is unavailable");
            i.monitorDevice->setCurrentIndex(index);
        }
        if (c["enabled"].toBool() && !i.monitorEnable->isEnabled()) return fail("Monitoring output device is unavailable");
        if (c.contains("gain")) findChild<QSlider*>("monitorVolume")->setValue(qRound(c["gain"].toDouble()*100));
        if (c.contains("enabled")) i.monitorEnable->setChecked(c["enabled"].toBool());
    } else if (command == "voice.set") {
        if (c.contains("source") != c.contains("role")) return fail("Supply both source and role.");
        if (!c.contains("source") && !c.contains("level") && !c.contains("duck")) return fail("Choose a voice setting.");
        if (c.contains("source")) {
            const auto item = i.source(c["source"].toString());
            if (!item || !item->hasAudio()) return fail("Audio source not found");
            const int role = voiceRoles.indexOf(c["role"].toString());
            if (role < 0) return fail("Unknown voice role");
            item->voiceRole = role;
        }
        if (c.contains("level")) i.levelVoices = c["level"].toBool();
        if (c.contains("duck")) i.duckBed = c["duck"].toBool();
        i.changed();
    } else if (command == "audio.set") {
        if (c["source"] == "master") {
            if (c.size() != 3 || !c.contains("gain") || c["gain"].toDouble() > 1.5) return fail("Master accepts only gain from 0 to 1.5");
            findChild<QSlider*>("masterGain")->setValue(qRound(c["gain"].toDouble()*100));
        } else {
            auto s = i.source(c["source"].toString()); if (!s || !s->hasAudio()) return fail("Audio source not found");
            if (c.contains("gain")) s->gain = float(c["gain"].toDouble());
            if (c.contains("muted")) s->muted = c["muted"].toBool();
            if (c.contains("followsScene")) s->followsScene = c["followsScene"].toBool();
            if (c.contains("monitored")) s->monitored = c["monitored"].toBool();
            if (c.contains("noiseSuppression")) s->noiseSuppression = c["noiseSuppression"].toBool();
            if (c.contains("noiseGate")) s->noiseGate = c["noiseGate"].toBool();
            if (c.contains("compression")) s->compression = c["compression"].toBool();
            if (c.contains("audioDelayMs")) s->audioDelayMs = c["audioDelayMs"].toInt();
            if (c.contains("programAudio")) s->programAudio = c["programAudio"].toBool();
            if (c.contains("channelMode")) s->channelMode = c["channelMode"].toInt();
            i.rebuildAudio(); i.changed();
        }
    } else if (command == "media.set") {
        auto s = i.source(c["id"].toString()); if (!s || !s->media) return fail("Active media source not found");
        if (c["restart"].toBool()) { s->mediaPaused = false; s->media->restart(); }
        if (c.contains("paused")) { s->mediaPaused = c["paused"].toBool(); s->media->setPaused(s->mediaPaused); }
        if (c.contains("loop")) { s->mediaLoop = c["loop"].toBool(); s->media->setLoop(s->mediaLoop); }
        if (c.contains("restartOnTake")) s->mediaRestartOnTake = c["restartOnTake"].toBool();
        if (c.contains("seekMs")) s->media->seek(c["seekMs"].toInteger());
        i.changed();
    } else if (command == "record.export") {
        const auto error = i.exportRecording(c["input"].toString(),c["path"].toString()); if (!error.isEmpty()) return fail(error);
    } else if (command=="replay.set") {
        const bool enabled=c["enabled"].toBool();
        if(enabled && i.chatPanel->engine.settings.practice && !c["acknowledgePractice"].toBool())return fail("Acknowledge practice chat first.");
        const int seconds=c["seconds"].toInt(i.replayLength);
        if(!QList<int>{15,30,60}.contains(seconds))return fail("Choose 15, 30 or 60 seconds.");
        if(seconds!=i.replayLength || enabled!=i.replayArmed){i.replayLength=seconds;i.armReplay(enabled);}
    } else if(command=="replay.save"){
        if(c["path"].toString().isEmpty())return fail("Provide a new MKV path.");
        const auto why=i.saveClip(c["path"].toString());if(!why.isEmpty())return fail(why);
    } else if(command=="record.encoder"){
        const auto index=i.recordEncoder->findData(c["mode"].toString());
        if(index<0 || i.recordingBusy() || i.replayArmed)return fail("Stop recording and replay first. Choose a supported encoder.");
        i.recordEncoder->setCurrentIndex(index);
    } else if (command == "record.tracks") {
        if (i.recordingBusy()) return fail("Stop recording before changing its tracks.");
        const auto audio = c["audioSources"].toVariant().toStringList();
        const auto video = c["isoSources"].toVariant().toStringList();
        Impl::RecordingPlan plan;
        QStringList names;
        const auto error = i.prepareTracks(audio, video, plan, names);
        if (!error.isEmpty()) return fail(error);
        i.recordAudioSources=audio;
        i.recordIsoSources=video;
        i.changed();
    } else if (command == "record.start" || command == "record.rehearse") {
        if (i.chatPanel->engine.settings.practice && !c["acknowledgePractice"].toBool()) return fail("Pretend comments will be recorded. Set acknowledgePractice to true to continue.");
        const QString path = c["path"].toString();
        if (i.recordingBusy()) return fail("Recording is already active or finalizing");
        if (!QFileInfo(path).isAbsolute() || !path.endsWith(".mkv", Qt::CaseInsensitive) || QFileInfo::exists(path)) return fail("Use a new absolute .mkv path");
        const auto error = command == "record.rehearse"
            ? i.startRehearsal(path, c["includeShowTracks"].toBool())
            : i.startRecording(path, c.contains("audioSources") ? c["audioSources"].toVariant().toStringList() : i.recordAudioSources,
                               c.contains("isoSources") ? c["isoSources"].toVariant().toStringList() : i.recordIsoSources);
        if (!error.isEmpty()) return fail(error);
    } else if (command == "record.stop") {
        i.stopRecording();
    } else if (command == "show.collect") {
        const auto error = i.collect(c["path"].toString()); if (!error.isEmpty()) return fail(error);
    } else if (command == "show.relink") {
        const auto folder = c["path"].toString();
        if (!QFileInfo(folder).isAbsolute() || !QFileInfo(folder).isDir()) return fail("Choose an existing absolute folder");
        result["relinked"] = i.relink(folder);
    } else if (command == "show.save" || command == "show.saveAs" || command == "show.open") {
        const QString path = c["path"].toString();
        if (!QFileInfo(path).isAbsolute() || !path.endsWith(".mixer.json", Qt::CaseInsensitive)) return fail("Use an absolute .mixer.json path");
        if (command == "show.save") { if (!i.save(path)) return fail(i.status->text()); }
        else if (command == "show.saveAs") { if (!i.saveAs(path)) return fail(i.status->text()); }
        else {
            if (outputsBusy()) return fail("Stop all outputs before opening a show");
            auto lease = c["activate"].toBool() ? showFileAccess().reserve(path) : ShowFileAccess::Lease{};
            if (c["activate"].toBool() && !lease.allowed) return fail("This show is open in another instance, or its folder cannot be locked");
            if (c["activate"].toBool() && !i.save(i.projectPath)) return fail(i.status->text());
            if (!i.load(path)) return fail("Could not load show");
            if (c["activate"].toBool()) i.activateProject(std::move(lease));
            i.selectedScene = 0; i.selectedSource.clear(); i.program = i.scenes[0]; i.fading = false;
            i.history.clear(); i.historyIndex = 0; i.rebuild(); i.updateAudioRouting(); i.changed();
        }
    } else if (command == "workspace.set") {
        if (c.contains("mode")) findChild<QCheckBox*>("studioMode")->setChecked(c["mode"] == "studio");
        if (c.contains("layout")) setWorkspaceLayout(c["layout"].toString());
        if (c.contains("monitorRate")) i.monitorRate->setCurrentIndex(i.monitorRate->findData(c["monitorRate"].toString()));
    } else if (command == "canvas.set") {
        if (outputsBusy()) return fail("Stop all outputs before changing the canvas");
        if (c.contains("format")) {
            const int format = c["format"].toInt(-1);
            if (format < 0 || format >= int(CanvasFormats.size())) return fail("Unknown canvas format");
            i.canvasFormat->setCurrentIndex(format);
        }
        if (c.contains("renderer")) i.renderer->setCurrentIndex(c["renderer"] == "gpu" ? 0 : 1);
    } else return fail("Unknown mixer command");
    return result;
}
void MixerWidget::setOutputState(const QString &label, const QString &status, bool enabled, bool active, const QString &statusClass) {
    if (active || impl_->recordingBusy() || impl_->replayArmed) impl_->encoderCheck.cancel();
    impl_->updateCueBar();
    impl_->startOutput->setText(label); impl_->startOutput->setAccessibleName(label);
    impl_->startOutput->setEnabled(enabled); impl_->recordOutput->setEnabled(!impl_->recordingBusy() || impl_->recordingActive());
    activeButton(impl_->startOutput,active);
    if(statusClass=="error") impl_->lastOutputError=status;
    if(active && statusClass=="live" && !impl_->liveClock.isValid()) impl_->liveClock.start();
    if(!active) impl_->liveClock.invalidate();
    impl_->destinations->setVisible(active && impl_->core->getOutputStatus().destinations.size()==2);
    auto detail=active?(impl_->liveClock.isValid()?impl_->elapsedLabel(impl_->liveClock)+"  ":QString())+status:QString(status).replace("Select a window to capture", "Mixer ready");
    const auto warnings=active ? impl_->streamHealth()["alerts"].toArray() : QJsonArray();
    if (!warnings.isEmpty()) detail+="  ·  "+warnings.first().toObject()["message"].toString();
    impl_->startOutput->setToolTip(detail);impl_->startOutput->setAccessibleDescription(detail);
    impl_->outputStatus->setText(detail);impl_->outputStatus->setAccessibleName(detail);
    const bool routine=statusClass=="idle"||status.endsWith("/ Mixer ready")||status.endsWith("/ Select a window to capture");
    impl_->outputStatus->setVisible(active||(!routine&&!detail.isEmpty()));
    const auto color=statusClass=="error"?"#ff8a9c":(statusClass=="connecting" || !warnings.isEmpty())?"#edc378":"#9fb4c8";
    const auto css=QString("color:%1;font-size:11px;").arg(color);
    if(impl_->outputStatus->styleSheet()!=css)impl_->outputStatus->setStyleSheet(css);
}
} // namespace versus::mixer
