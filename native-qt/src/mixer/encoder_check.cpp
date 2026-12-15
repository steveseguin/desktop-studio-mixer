#include "encoder_check.h"
#include "versus/output/output_session.h"
#include "versus/video/video_encoder.h"
#include "versus/video/window_capture.h"
#include "versus/ui/studio_preferences.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QTimer>
#include <QLabel>
#include <QThreadPool>
#include <mutex>
#include <QHeaderView>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QStorageInfo>
#include <QSet>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>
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
    int startupMs = -1;
    double score = -1, meanCall = 0;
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
    const auto startup=Clock::now();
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
            result.lastFrame=Clock::now();
            if (!delivered) {
                result.firstFrame=result.lastFrame;
                result.startupMs=int(std::chrono::duration_cast<std::chrono::milliseconds>(result.firstFrame-startup).count());
            }
            ++delivered;
        }
        while (audio*fps<(n+1)*100) {
            if (!mux.sendPcm(tone,epoch+audio*100000LL)) return fail("Audio queue full");
            ++audio;
        }
    }
    const double elapsed=std::chrono::duration<double>(Clock::now()-start).count()+1.0/fps;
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
    result.meanCall=cost/total;
    result.score=cost/total + (total-count)*.25 + std::max(0.0,gap/1000.0-1000.0/fps)*.15;
    return result;
}
} // namespace

struct EncoderCheck::Run {
    std::atomic_bool cancelled{false};
    std::mutex mutex;
    QJsonObject report;

    void publish(const QJsonObject &value) {
        std::lock_guard lock(mutex);
        report=value;
    }

    void compare(QSize size, int fps, int bitrate) {
        auto data=report;
        QJsonArray rows, pairs;
        std::vector<std::pair<double,int>> hardware;
        int best=-1;
        double bestScore=0;
        auto finish=[&](const QString &state){
            data["state"]=state;
            data["busy"]=false;
            data.remove("checking");
            publish(data);
        };
        try {
            for (int index=0;index<int(std::size(candidates));++index) {
                const auto candidate=candidates[index];
                if (cancelled) return finish("cancelled");
                data["checking"]=candidate.label;
                publish(data);
                const auto first=measure(candidate,size,fps,bitrate,cancelled);
                if (cancelled) return finish("cancelled");
                const auto second=measure(candidate,size,fps,bitrate,cancelled);
                if (cancelled) return finish("cancelled");
                const bool steady=first.score>=0 && second.score>=0 && second.encoder==first.encoder;
                const int passes=(first.score>=0)+(second.score>=0);
                const auto &worse=first.score>second.score?first:second;
                const auto note=steady ? worse.note : first.score<0 ? first.note :
                    second.score<0 ? second.note : QString("Encoder changed between runs");
                rows.append(QJsonObject{{"mode",candidate.mode},{"label",candidate.label},{"passed",steady},
                    {"encoder",first.encoder.isEmpty()?second.encoder:first.encoder},{"detail",note},
                    {"passes",passes},{"startup_ms",QJsonArray{first.startupMs,second.startupMs}},
                    {"max_call_ms",std::max(first.meanCall,second.meanCall)},{"hardware",first.hardware && second.hardware}});
                data["results"]=rows;
                if (!steady) continue;
                // Rank the slower trial. A second of cold startup adds the
                // same penalty as one extra millisecond per encoder call.
                const double score=worse.score+std::max(first.startupMs,second.startupMs)/1000.;
                if (best<0 || score<bestScore) { best=index; bestScore=score; }
                if (index>0 && index<4 && first.hardware && second.hardware)
                    hardware.emplace_back(score,index);
            }
            if (best<0) return finish("unavailable");
            std::sort(hardware.begin(),hardware.end());
            const int localRate=size.width()*size.height()>=1920*1080 && fps>30 ? 24000 : 12000;
            double bestPair=-1;
            QJsonObject pair;
            for (size_t i=0;i<hardware.size();++i) for (size_t j=i+1;j<hardware.size();++j) {
                if (cancelled) return finish("cancelled");
                const auto stream=candidates[hardware[i].second], local=candidates[hardware[j].second];
                data["checking"]=QString(stream.label)+" + "+local.label;
                publish(data);
                auto other=std::async(std::launch::async,[this,local,size,fps,localRate]{
                    return measure(local,size,fps,localRate,cancelled);
                });
                const auto a=measure(stream,size,fps,bitrate,cancelled);
                const auto b=other.get();
                if (cancelled) return finish("cancelled");
                const auto overlap=std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::min(a.lastFrame,b.lastFrame)-std::max(a.firstFrame,b.firstFrame)).count();
                const bool ok=a.score>=0 && b.score>=0 && a.hardware && b.hardware && a.encoder!=b.encoder && overlap>=2000;
                QJsonObject row{{"stream",stream.mode},{"recording",local.mode},{"passed",ok},
                    {"overlap_ms",qint64(std::max<int64_t>(0,overlap))},{"recording_kbps",localRate},
                    {"stream_detail",a.note},{"recording_detail",b.note}};
                pairs.append(row);
                data["pairs"]=pairs;
                const auto score=a.score+b.score+(hardware[i].first+hardware[j].first)*.5;
                if (ok && (bestPair<0 || score<bestPair)) {
                    bestPair=score;
                    pair={{"stream",stream.mode},{"recording",local.mode},
                          {"stream_label",stream.label},{"recording_label",local.label}};
                }
            }
            data["recommended"]=candidates[best].mode;
            data["recommended_label"]=candidates[best].label;
            if (!pair.isEmpty()) data["pair"]=pair;
            finish("complete");
        } catch (...) {
            finish(cancelled?"cancelled":"failed");
        }
    }
};

EncoderCheck::~EncoderCheck() { cancel(); }
void EncoderCheck::cancel() {
    if (run_) run_->cancelled=true;
}
bool EncoderCheck::start(QSize size, int fps, int bitrate) {
    if (state(size,fps,bitrate)["busy"].toBool()) return false;
    run_=std::make_shared<Run>();
    run_->report={{"busy",true},{"state","running"},{"width",size.width()},{"height",size.height()},
                  {"fps",fps},{"bitrate_kbps",bitrate},{"results",QJsonArray()},{"pairs",QJsonArray()}};
    QThreadPool::globalInstance()->start([run=run_,size,fps,bitrate]{run->compare(size,fps,bitrate);});
    return true;
}
QJsonObject EncoderCheck::state(QSize size, int fps, int bitrate) const {
    if (!run_) return {{"busy",false},{"state","idle"}};
    std::lock_guard lock(run_->mutex);
    auto report=run_->report;
    const bool current=report["width"].toInt()==size.width() && report["height"].toInt()==size.height() &&
        report["fps"].toInt()==fps && report["bitrate_kbps"].toInt()==bitrate;
    report["current"]=current;
    if (!current) { report.remove("recommended");report.remove("recommended_label");report.remove("pair"); }
    return report;
}

QString EncoderCheck::dialog(QWidget *parent,QSize size,int fps,int bitrate,QString &recording,QImage *snapshot) {
    recording.clear();
    using ui::studioText;
    QDialog dialog(parent);
    dialog.setWindowTitle(studioText("Compare encoders"));
    auto *layout=new QVBoxLayout(&dialog);
    auto *info=new QLabel(studioText("%1 × %2 at %3 fps   /   H.264 at %4 kbps\nEach option records and decodes two short samples with motion and sound. Startup measures time to the first encoded picture.").arg(size.width()).arg(size.height()).arg(fps).arg(bitrate));
    info->setWordWrap(true);layout->addWidget(info);
    auto *table=new QTableWidget(int(std::size(candidates)),5);
    table->setObjectName("encoderResults");
    table->setHorizontalHeaderLabels({studioText("Choice"),studioText("Encoder"),studioText("Passed"),
                                      studioText("Startup (ms)"),studioText("Recording and playback")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    for (int i=0;i<4;++i) table->horizontalHeader()->setSectionResizeMode(i,QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    for(int i=0;i<table->rowCount();++i) table->setItem(i,0,new QTableWidgetItem(candidates[i].label));
    layout->addWidget(table);
    auto *summary=new QLabel;
    summary->setTextFormat(Qt::PlainText);
    summary->setObjectName("encoderSummary");summary->setWordWrap(true);layout->addWidget(summary);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);
    auto *run=buttons->addButton(studioText("Run comparison"),QDialogButtonBox::ActionRole);
    run->setObjectName("runEncoderCheck");
    auto *apply=buttons->addButton(studioText("Use recommendation"),QDialogButtonBox::AcceptRole);
    apply->setObjectName("applyEncoderCheck");layout->addWidget(buttons);
    auto *pair=buttons->addButton(studioText("Use both GPUs"),QDialogButtonBox::AcceptRole);
    pair->setObjectName("applyPair");
    bool both=false,startedHere=false;
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(apply,&QPushButton::clicked,&dialog,&QDialog::accept);
    QObject::connect(pair,&QPushButton::clicked,&dialog,[&]{both=true;dialog.accept();});
    QJsonObject last;
    auto update=[&] {
        const auto result=state(size,fps,bitrate);
        if (last==result) return;
        last=result;
        const bool busy=result["busy"].toBool();
        const auto choice=result["pair"].toObject();
        run->setEnabled(!busy);
        apply->setEnabled(result.contains("recommended") && !busy);
        pair->setEnabled(!choice.isEmpty() && !busy);
        const auto rows=result["results"].toArray();
        auto ms=[](const QJsonValue &v){return v.toInt()<0 ? QString("—") : QString::number(v.toInt());};
        for (int i=0;i<table->rowCount();++i) {
            const auto row=rows.at(i).toObject();
            const auto times=row["startup_ms"].toArray();
            QStringList values{row["encoder"].toString(),row.isEmpty()?QString():QString("%1/2").arg(row["passes"].toInt()),
                times.isEmpty()?QString():ms(times.at(0))+" / "+ms(times.at(1)),row["detail"].toString()};
            if (result["checking"].toString()==candidates[i].label) values[3]=studioText("Recording…");
            for (int col=1;col<=4;++col) {
                auto *cell=new QTableWidgetItem(values[col-1]);cell->setToolTip(cell->text());table->setItem(i,col,cell);
            }
            if (result["recommended"].toString()==candidates[i].mode) table->selectRow(i);
        }
        if (busy) summary->setText(studioText("Checking %1 · %2 of %3 options complete").arg(result["checking"].toString()).arg(rows.size()).arg(table->rowCount()));
        else if (result["state"]=="idle") summary->setText(studioText("Run this private check under normal show load. Encoder call time measures how long the app waits per frame."));
        else if (!result["current"].toBool()) summary->setText(studioText("Settings changed. Run the comparison again for this format."));
        else if (result.contains("recommended")) {
            auto text=studioText("Recommended for streaming · %1.").arg(result["recommended_label"].toString());
            if (!choice.isEmpty()) text+="\n"+studioText("Both GPUs passed together · %1 for stream, %2 for recording and replay.").arg(choice["stream_label"].toString(),choice["recording_label"].toString());
            else text+=" "+studioText("No verified GPU pair. Keep the current recording encoder.");
            summary->setText(text);
        } else summary->setText(result["state"]=="cancelled"?studioText("Comparison cancelled."):
            studioText("No verified recommendation. Keep current settings or try a smaller canvas."));
    };
    QObject::connect(run,&QPushButton::clicked,&dialog,[&]{startedHere=start(size,fps,bitrate);update();});
    QTimer timer;
    QObject::connect(&timer,&QTimer::timeout,&dialog,update);
    update();dialog.resize(890,385);
    if (snapshot) { *snapshot=dialog.grab().toImage();return {}; }
    timer.start(200);
    const bool accepted=dialog.exec()==QDialog::Accepted;
    if (startedHere && last["busy"].toBool()) cancel();
    if (!accepted || last!=state(size,fps,bitrate)) return {};
    if (both) {
        const auto choice=last["pair"].toObject();
        recording=choice["recording"].toString();
        return choice["stream"].toString();
    }
    return last["recommended"].toString();
}
} // namespace versus::mixer
