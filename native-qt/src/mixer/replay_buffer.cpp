#include "replay_buffer.h"
#include "../output/matroska_stream.h"
#include "versus/video/video_encoder.h"
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryFile>
#include <algorithm>
#include <windows.h>

namespace versus::mixer {
void ReplayBuffer::append(Sample s) {
    std::lock_guard lock(mutex_);
    if(s.video) latest_=s.pts;
    bytes_+=s.data.size();
    samples_.push_back(std::move(s));
    // Keep a preceding GOP for a clean cut. The byte and item caps also
    // protect against broken or stalled timestamps.
    const auto oldest=latest_-qint64(seconds_+3)*10000000;
    while(!samples_.empty() && (samples_.front().pts<oldest || bytes_>192*1024*1024 || samples_.size()>12000)) {
        bytes_-=samples_.front().data.size();
        samples_.pop_front();
    }
}
void ReplayBuffer::picture(const std::vector<uint8_t>& data,qint64 pts,bool key) {
    append({pts,true,key,QByteArray(reinterpret_cast<const char*>(data.data()),qsizetype(data.size()))});
}
void ReplayBuffer::sound(const std::vector<float>& pcm,qint64 pts) {
    append({pts,false,false,QByteArray(reinterpret_cast<const char*>(pcm.data()),qsizetype(pcm.size()*sizeof(float)))});
}
qint64 ReplayBuffer::endTime() const { std::lock_guard lock(mutex_);return latest_; }
int ReplayBuffer::seconds() const {
    std::lock_guard lock(mutex_);
    for(const auto &s:samples_) if(s.key) return std::clamp(int((latest_-s.pts)/10000000),0,seconds_);
    return 0;
}
QString ReplayBuffer::save(const QString &path,qint64 end) const {
    if(QFileInfo::exists(path))return "Choose a new file name.";
    std::vector<Sample> clip;
    {
        std::lock_guard lock(mutex_);
        clip.assign(samples_.begin(),samples_.end());
    }
    std::stable_sort(clip.begin(),clip.end(),[](const Sample &a,const Sample &b){return a.pts<b.pts;});
    const auto target=end-qint64(seconds_)*10000000;
    auto first=clip.end();
    for(auto it=clip.begin();it!=clip.end() && it->pts<=end;++it) {
        if(it->key && (first==clip.end() || it->pts<=target))first=it;
    }
    if(first==clip.end() || end-first->pts<5000000)return "Wait for a keyframe and at least one second of video.";
    using Mux=output::detail::MatroskaStream;
    QTemporaryFile raw(QFileInfo(path).absolutePath()+"/.studio-XXXXXX.mkv");
    if(!raw.open())return "Choose a writable replay folder.";
    const auto write=[&](const QByteArray &data){return raw.write(data)==data.size();};
    try {
        Mux mux;
        const auto start=first->pts;
        bool audio=false;
        for(auto it=first;it!=clip.end() && it->pts<=end;++it) {
            const auto &s=*it;
            if(s.video) {
                auto p=reinterpret_cast<const uint8_t*>(s.data.constData());
                const auto units=Mux::nals(std::vector<uint8_t>(p,p+s.data.size()));
                if(it==first) {
                    const auto codec=Mux::codecPrivate(units);
                    if(codec.isEmpty())return "Missing replay keyframe headers. Please retry.";
                    if(!write(mux.header(codec,size_.width(),size_.height(),fps_,2,true)))return "Replay storage full.";
                }
                if(!write(mux.video(units,s.pts-start,s.key)))return "Replay storage full.";
            } else {
                audio=true;
                if(!write(mux.audio(s.data,s.pts-start)))return "Replay storage full.";
            }
        }
        if(!audio || !raw.flush())return "Replay audio or storage unavailable.";
    } catch(const std::exception &) {return "Could not read the buffered video.";}
    raw.close();
    // Publish only a complete file. A second writer cannot replace a clip.
    QTemporaryFile result(QFileInfo(path).absolutePath()+"/.clip-XXXXXX.mkv");
    if(!result.open())return "Cannot create clip in this folder.";
    result.close();
    QProcess ffmpeg;
    ffmpeg.setCreateProcessArgumentsModifier([](auto *args){args->flags|=CREATE_NO_WINDOW;});
    ffmpeg.start(QString::fromStdString(video::VideoEncoder::resolveFfmpegPath()),
        {"-nostdin","-v","error","-y","-i",raw.fileName(),"-map","0:v:0","-map","0:a:0","-c:v","copy","-c:a","aac","-b:a","160k",result.fileName()});
    if(!ffmpeg.waitForFinished(45000)) {ffmpeg.kill();ffmpeg.waitForFinished(2000);return "Replay export timed out.";}
    if(ffmpeg.exitStatus()!=QProcess::NormalExit || ffmpeg.exitCode()!=0 || !ffmpeg.readAllStandardError().isEmpty() ||
       result.size()<1024 || !result.rename(path)) return "Could not finish clip. Check free space and choose a new name.";
    result.setAutoRemove(false);
    return {};
}
}
