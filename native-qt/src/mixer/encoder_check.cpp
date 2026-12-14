#include "encoder_check.h"
#include "versus/output/output_session.h"
#include "versus/video/video_encoder.h"
#include "versus/video/window_capture.h"
#include "versus/ui/studio_preferences.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QStorageInfo>
#include <QSet>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <future>
#ifdef _WIN32
#include <windows.h>
#endif

namespace versus::mixer {
namespace {
using Hardware = video::HardwareEncoder;
using Clock = std::chrono::steady_clock;
struct Candidate { const char *mode, *label; Hardware hardware; };
constexpr Candidate candidates[] = {
    {"auto","Auto",Hardware::NVENC}, {"nvenc","NVENC",Hardware::NVENC},
    {"qsv","Quick Sync",Hardware::QuickSync}, {"amf","AMF",Hardware::AMF},
    {"software","Software",Hardware::None}
};
struct Result {
    QString encoder, note;
    double score = -1;
    bool hardware=false;
    Clock::time_point firstFrame{}, lastFrame{};
};
QByteArray decode(const QString &ffmpeg, const QString &path, const QStringList &args) {
    QProcess process;
#ifdef _WIN32
    process.setCreateProcessArgumentsModifier([](auto *args){args->flags |= CREATE_NO_WINDOW;});
#endif
    process.start(ffmpeg,QStringList{"-v","error","-nostdin","-i",path}+args);
    if (!process.waitForFinished(12000)) { process.kill(); process.waitForFinished(); return {}; }
    if (process.exitStatus()!=QProcess::NormalExit || process.exitCode() || !process.readAllStandardError().isEmpty()) return {};
    return process.readAllStandardOutput();
}
Result measure(Candidate candidate, QSize size, int fps, int kbps, const std::atomic_bool &cancel) {
    Result result;
    auto fail=[&](const QString &why) { result.note=why; return result; };
    QTemporaryDir dir;
    if (!dir.isValid() || QStorageInfo(dir.path()).bytesAvailable()<256LL*1024*1024)
        return fail("Need 256 MB in the temporary folder");
    video::EncoderConfig cfg;
    cfg.width=size.width(); cfg.height=size.height(); cfg.frameRate=fps; cfg.gopSize=fps;
    cfg.bitrate=cfg.minBitrate=cfg.maxBitrate=kbps;
    cfg.explicitEncoderSelection=QString(candidate.mode)!="auto";
    cfg.preferredHardware=candidate.hardware;
    video::VideoEncoder encoder;
    if (!encoder.initialize(cfg)) return fail("Unavailable or initialization failed");
    result.encoder=QString::fromStdString(encoder.activeEncoderName());
    result.hardware=encoder.isHardwareEncoderActive();
    const auto reason=QString::fromStdString(encoder.encoderFallbackReason());
    output::MediaConfig media;
    media.width=cfg.width; media.height=cfg.height; media.fps=fps; media.videoBitrateKbps=kbps;
    media.ffmpegPath=video::VideoEncoder::resolveFfmpegPath();
    const auto path=dir.filePath("sample.mkv");
    output::Config config; config.protocol=output::Protocol::Recording; config.url=path.toStdString();
    output::Session mux(config,media,[]{});
    if (!mux.start()) return fail("Recorder unavailable");
    encoder.requestKeyframe();
    QImage pattern(size,QImage::Format_RGB32);
    QLinearGradient colors(0,0,size.width(),size.height());
    colors.setColorAt(0,QColor("#123966")); colors.setColorAt(1,QColor("#30edc0"));
    { QPainter p(&pattern); p.fillRect(pattern.rect(),colors); }
    std::vector<float> tone(960);
    for (int i=0; i<480; ++i) tone[2*i]=tone[2*i+1]=float(.2*std::sin(2*3.141592653589793*700*i/48000));
    const auto start=Clock::now();
    result.firstFrame=start;
    const auto epoch=std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count()/100;
    const int total=fps*3;
    int audio=0, delivered=0;
    double cost=0;
    for (int n=0;n<total;++n) {
        if (cancel) return fail("Cancelled");
        std::this_thread::sleep_until(start+std::chrono::nanoseconds(n*1000000000LL/fps));
        if (Clock::now()-start>std::chrono::seconds(5)) return fail("Encoder fell behind");
        QImage image=pattern;
        { QPainter painter(&image);
          for(int j=0;j<16;++j) {
              int x=((n*13+j*149)*(j%3+1))%(size.width()+210)-210;
              painter.fillRect(x,j*size.height()/16,210,size.height()/16,QColor::fromHsv(j*22,195,245));
          } }
        video::CapturedFrame frame;
        frame.width=cfg.width; frame.height=cfg.height; frame.stride=image.bytesPerLine();
        frame.timestamp=epoch+n*10000000LL/fps; frame.opaque=true;
        video::EncodedPacket packet;
        const auto before=Clock::now();
        const bool ok=encoder.encodeView(frame,{image.constBits(),size_t(image.sizeInBytes())},packet);
        cost+=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
        if (ok) {
            webrtc::EncodedVideoPacket out;
            out.data=std::move(packet.data); out.pts=packet.sourceTimestamp; out.isKeyframe=packet.isKeyframe;
            if (!mux.sendVideo(out,cfg.width,cfg.height)) return fail("Recorder queue full");
            ++delivered;
        }
        while (audio*fps<(n+1)*100) {
            if (!mux.sendPcm(tone,epoch+audio*100000LL)) return fail("Audio queue full");
            ++audio;
        }
    }
    result.lastFrame=Clock::now();
    const double elapsed=std::chrono::duration<double>(result.lastFrame-start).count()+1.0/fps;
    // Give the asynchronous recording worker a chance to consume its tail.
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    mux.stop(); encoder.shutdown();
    if (!delivered || mux.status().state==output::State::Error) return fail("Recording failed");
    const auto ffmpeg=QString::fromStdString(media.ffmpegPath);
    const auto frames=decode(ffmpeg,path,{"-an","-vf","scale=48:28","-fps_mode","passthrough","-enc_time_base","1:1000000","-f","framemd5","-"});
    qint64 last=-1, gap=0;
    int count=0;
    QSet<QByteArray> distinct;
    for (const auto &line : frames.split('\n')) if (line.startsWith("0,")) {
        const auto fields=line.split(',');
        if (fields.size()<6) return fail("Invalid frame data");
        const auto pts=fields[2].trimmed().toLongLong();
        if (last>=0) { if (pts<=last) return fail("Repeated timestamps"); gap=std::max(gap,pts-last); }
        last=pts; ++count; distinct.insert(fields.last().trimmed());
    }
    if (count<total*.9 || distinct.size()<total*.85 || gap>2500000/fps || count/elapsed<fps*.90)
        return fail(QString("%1/%2 frames decoded, %3 sent · check motion and timing").arg(count).arg(total).arg(delivered));
    const auto pcm=decode(ffmpeg,path,{"-vn","-ac","1","-ar","8000","-f","s16le","-"});
    if (pcm.size()<40000) return fail("Missing or short audio");
    for (int i=3200;i+3200<pcm.size();i+=1600) {
        bool signal=false;
        for (int j=i+1;j<i+1600;j+=2) if (std::abs(int(qint8(pcm[j])))>3) {signal=true;break;}
        if (!signal) return fail("Audio gap");
    }
    result.note=QString("%1 fps · %2 ms/call · %3 ms max gap").arg(count/elapsed,0,'f',1).arg(cost/total,0,'f',2).arg(gap/1000.0,0,'f',1);
    if (!reason.isEmpty()) result.note+=" · "+reason;
    // Prefer a steady recording, then the lowest synchronous encoder cost.
    result.score=cost/total + (total-count)*.25 + std::max(0.0,gap/1000.0-1000.0/fps)*.15;
    return result;
}
} // namespace

QString checkEncoders(QWidget *parent,QSize size,int fps,int bitrate,QString &recording) {
    recording.clear();
    using ui::studioText;
    QDialog dialog(parent);
    dialog.setWindowTitle(studioText("Compare encoders"));
    auto *layout=new QVBoxLayout(&dialog);
    auto *info=new QLabel(studioText("%1 × %2 at %3 fps   /   H.264 at %4 kbps\nEach option records a short moving pattern and tone to a temporary file, then checks playback. Your sources stay private.").arg(size.width()).arg(size.height()).arg(fps).arg(bitrate));
    info->setWordWrap(true); layout->addWidget(info);
    auto *table=new QTableWidget(int(std::size(candidates)),3);
    table->setObjectName("encoderResults");
    table->setHorizontalHeaderLabels({studioText("Choice"),studioText("Encoder"),studioText("Recording and playback")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    for(int n=0;n<table->rowCount();++n) table->setItem(n,0,new QTableWidgetItem(candidates[n].label));
    layout->addWidget(table);
    auto *summary=new QLabel(studioText("A short check estimates encoder cost. Recheck under your normal game or show load."));
    summary->setObjectName("encoderSummary"); summary->setWordWrap(true); layout->addWidget(summary);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);
    auto *run=buttons->addButton(studioText("Run comparison"),QDialogButtonBox::ActionRole);
    run->setObjectName("runEncoderCheck");
    auto *apply=buttons->addButton(studioText("Use recommendation"),QDialogButtonBox::AcceptRole);
    apply->setObjectName("applyEncoderCheck"); apply->setEnabled(false); layout->addWidget(buttons);
    auto *pair=buttons->addButton(studioText("Use both GPUs"),QDialogButtonBox::AcceptRole);
    pair->setObjectName("applyPair");pair->setEnabled(false);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(apply,&QPushButton::clicked,&dialog,&QDialog::accept);
    auto cancelled=std::make_shared<std::atomic_bool>(false);
    int index=0,best=-1;
    std::vector<std::pair<double,int>> hardware;
    int stream=-1,local=-1;
    bool both=false;
    QObject::connect(pair,&QPushButton::clicked,&dialog,[&]{both=true;dialog.accept();});
    double score=0;
    QFutureWatcher<Result> watcher;
    QFutureWatcher<QString> pairing;
    QObject::connect(&pairing,&QFutureWatcher<QString>::finished,&dialog,[&]{
        const auto text=pairing.result();
        pair->setEnabled(!text.isEmpty());
        summary->setText(studioText("Recommended for streaming · %1. ").arg(candidates[best].label)+
            (text.isEmpty()?studioText("Concurrent recording could not be verified. Keep recording on its current encoder."):text));
        apply->setEnabled(true);
    });
    const auto next=[&] {
        const auto candidate=candidates[index];
        table->setItem(index,2,new QTableWidgetItem(studioText("Recording…")));
        summary->setText(studioText("Checking %1 of %2").arg(index+1).arg(table->rowCount()));
        watcher.setFuture(QtConcurrent::run([=]{return measure(candidate,size,fps,bitrate,*cancelled);}));
    };
    QObject::connect(&watcher,&QFutureWatcher<Result>::finished,&dialog,[&]{
        const auto result=watcher.result();
        if(index>0 && index<4 && result.hardware && result.score>=0)hardware.emplace_back(result.score,index);
        table->setItem(index,1,new QTableWidgetItem(result.encoder));
        auto *detail=new QTableWidgetItem(result.note);detail->setToolTip(result.note);table->setItem(index,2,detail);
        if(result.score>=0 && (best<0 || result.score<score)) { best=index; score=result.score; }
        if(++index<table->rowCount()) { next(); return; }
        if(best>=0) {
            table->selectRow(best);
            if(hardware.size()>=2){
                std::sort(hardware.begin(),hardware.end());
                stream=hardware[0].second;local=hardware[1].second;
                summary->setText(studioText("Checking simultaneous stream and recording · %1 + %2").arg(candidates[stream].label,candidates[local].label));
                pairing.setFuture(QtConcurrent::run([=]()->QString {
                    const int localRate=size.width()*size.height()>=1920*1080 && fps>30?24000:12000;
                    try {
                        auto other=std::async(std::launch::async,[=]{return measure(candidates[local],size,fps,localRate,*cancelled);});
                        const auto a=measure(candidates[stream],size,fps,bitrate,*cancelled);
                        const auto b=other.get();
                        if(a.score<0 || b.score<0 || !a.hardware || !b.hardware || a.encoder==b.encoder)return {};
                        // Driver initialization can serialize even when both workers
                        // are running. Require actual overlap of the three-second samples.
                        if(std::min(a.lastFrame,b.lastFrame)-std::max(a.firstFrame,b.firstFrame)<std::chrono::seconds(2))return {};
                        return studioText("Both GPUs passed together · %1 for stream, %2 for recording and replay.").arg(candidates[stream].label,candidates[local].label);
                    } catch(...) {return {};}
                }));
                return;
            }
            summary->setText(studioText("Recommended for this format · %1. Based on decoded motion, gaps and encoder call time. Applies to stream output only.").arg(candidates[best].label));
            apply->setEnabled(true);
        } else summary->setText(studioText("No usable recordings. Keep your current setting and try a smaller canvas."));
    });
    QObject::connect(run,&QPushButton::clicked,&dialog,[&]{run->setEnabled(false);next();});
    dialog.resize(760,390);
    const bool accepted=dialog.exec()==QDialog::Accepted;
    *cancelled=true;
    if(accepted && both && stream>0 && local>0){recording=candidates[local].mode;return candidates[stream].mode;}
    return accepted && best>=0 ? QString(candidates[best].mode) : QString();
}
} // namespace versus::mixer
