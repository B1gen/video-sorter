#include "library.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QTransform>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/samplefmt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <memory>
#include <type_traits>
#include <vector>

namespace {
using Decoder = std::unique_ptr<AVCodecContext, void (*)(AVCodecContext *)>;
using Packet = std::unique_ptr<AVPacket, void (*)(AVPacket *)>;
using Frame = std::unique_ptr<AVFrame, void (*)(AVFrame *)>;
using Input = std::unique_ptr<AVFormatContext, void (*)(AVFormatContext *)>;

Decoder decoder(AVStream *stream) {
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    Decoder context(codec ? avcodec_alloc_context3(codec) : nullptr,
                    [](AVCodecContext *ptr) { avcodec_free_context(&ptr); });
    if (context && (avcodec_parameters_to_context(context.get(), stream->codecpar) < 0 ||
                    avcodec_open2(context.get(), codec, nullptr) < 0))
        context.reset();
    return context;
}

template<class Fn>
void receive(AVCodecContext *context, AVPacket *packet, AVFrame *frame, Fn callback) {
    if (avcodec_send_packet(context, packet) < 0)
        return;
    while (avcodec_receive_frame(context, frame) == 0) {
        if (callback(frame))
            return;
    }
}

QImage thumbnail(AVFormatContext *input, int streamIndex, int rotation, const Cancellation &cancel) {
    auto context = decoder(input->streams[streamIndex]);
    if (!context)
        return {};
    Packet packet(av_packet_alloc(), [](AVPacket *ptr) { av_packet_free(&ptr); });
    Frame frame(av_frame_alloc(), [](AVFrame *ptr) { av_frame_free(&ptr); });
    if (!packet || !frame)
        return {};
    QImage image;
    auto convert = [&](const AVFrame *decoded) {
        if (decoded->width <= 0 || decoded->height <= 0)
            return false;
        QSize target(decoded->width, decoded->height);
        target.scale(rotation % 180 ? QSize(198, 352) : QSize(352, 198), Qt::KeepAspectRatio);
        if (target.isEmpty())
            return false;
        QImage output(target, QImage::Format_RGB888);
        if (output.isNull())
            return false;
        std::unique_ptr<SwsContext, decltype(&sws_freeContext)> scale(
            sws_getContext(decoded->width, decoded->height, AVPixelFormat(decoded->format),
                           target.width(), target.height(), AV_PIX_FMT_RGB24,
                           SWS_FAST_BILINEAR, nullptr, nullptr, nullptr), sws_freeContext);
        if (!scale)
            return false;
        uint8_t *dest[] = {output.bits()};
        int stride[] = {int(output.bytesPerLine())};
        if (sws_scale(scale.get(), decoded->data, decoded->linesize, 0, decoded->height, dest, stride) <= 0)
            return false;
        image = rotation ? output.transformed(QTransform().rotate(rotation)) : std::move(output);
        return true;
    };
    while (!cancel && image.isNull() && av_read_frame(input, packet.get()) >= 0) {
        if (packet->stream_index == streamIndex)
            receive(context.get(), packet.get(), frame.get(), convert);
        av_packet_unref(packet.get());
    }
    if (!cancel && image.isNull())
        receive(context.get(), nullptr, frame.get(), convert);
    return image;
}

template<class Sample>
bool audible(const AVFrame *frame, bool planar, double scale) {
    const int channels = frame->ch_layout.nb_channels;
    const int window = std::max(1, frame->sample_rate / 40);
    constexpr double rmsSquared = 0.0000316227766; // -45 dB
    for (int channel = 0; channel < channels; ++channel) {
        const auto *samples = reinterpret_cast<const Sample *>(frame->extended_data[planar ? channel : 0]);
        const int stride = planar ? 1 : channels;
        const int offset = planar ? 0 : channel;
        if (!samples)
            continue;
        for (int start = 0; start < frame->nb_samples; start += window) {
            const int end = std::min(start + window, frame->nb_samples);
            double energy = 0;
            for (int i = start; i < end; ++i) {
                double value = double(samples[i * stride + offset]);
                if constexpr (std::is_same_v<Sample, uint8_t>)
                    value -= 128;
                energy += value * value;
            }
            if (energy > (end - start) * rmsSquared * scale * scale)
                return true;
        }
    }
    return false;
}

Video::Audio sound(AVFormatContext *input, double duration, const Cancellation &cancel) {
    std::vector<Decoder> tracks;
    int audioCount = 0;
    for (unsigned i = 0; i < input->nb_streams; ++i) {
        AVStream *stream = input->streams[i];
        tracks.emplace_back(nullptr, [](AVCodecContext *ptr) { avcodec_free_context(&ptr); });
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            ++audioCount;
            tracks.back() = decoder(stream);
        }
    }
    if (!audioCount)
        return Video::None;
    if (std::none_of(tracks.begin(), tracks.end(), [](const auto &track) { return bool(track); }))
        return Video::Untested;

    Packet packet(av_packet_alloc(), [](AVPacket *ptr) { av_packet_free(&ptr); });
    Frame frame(av_frame_alloc(), [](AVFrame *ptr) { av_frame_free(&ptr); });
    if (!packet || !frame)
        return Video::Untested;
    std::vector<bool> measured(tracks.size(), false);
    const int segments = duration > 600 ? 60 : 1;
    auto inspect = [&](size_t track, const AVFrame *decoded) {
        const auto format = AVSampleFormat(decoded->format);
        const bool planar = av_sample_fmt_is_planar(format);
        switch (av_get_packed_sample_fmt(format)) {
        case AV_SAMPLE_FMT_U8: measured[track] = true; return audible<uint8_t>(decoded, planar, 128);
        case AV_SAMPLE_FMT_S16: measured[track] = true; return audible<int16_t>(decoded, planar, 32768);
        case AV_SAMPLE_FMT_S32: measured[track] = true; return audible<int32_t>(decoded, planar, 2147483648.0);
        case AV_SAMPLE_FMT_S64: measured[track] = true; return audible<int64_t>(decoded, planar, 9223372036854775808.0);
        case AV_SAMPLE_FMT_FLT: measured[track] = true; return audible<float>(decoded, planar, 1);
        case AV_SAMPLE_FMT_DBL: measured[track] = true; return audible<double>(decoded, planar, 1);
        default: return false;
        }
    };
    for (int segment = 0; segment < segments && !cancel; ++segment) {
        const double begin = segments == 1 ? 0 : segment * (duration - 10) / (segments - 1);
        if (av_seek_frame(input, -1, qint64(begin * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD) < 0)
            return Video::Untested;
        for (auto &track : tracks)
            if (track)
                avcodec_flush_buffers(track.get());
        while (!cancel && av_read_frame(input, packet.get()) >= 0) {
            const size_t i = packet->stream_index;
            if (tracks[i]) {
                const qint64 pts = packet->pts;
                const double seconds = pts * av_q2d(input->streams[i]->time_base);
                if (segments > 1 && pts != AV_NOPTS_VALUE && seconds >= begin + 10) {
                    av_packet_unref(packet.get());
                    break;
                }
                if (segments == 1 || pts == AV_NOPTS_VALUE || seconds >= begin) {
                    bool hasSound = false;
                    receive(tracks[i].get(), packet.get(), frame.get(), [&](const AVFrame *decoded) {
                        return hasSound = inspect(i, decoded);
                    });
                    if (hasSound)
                        return Video::Audible;
                }
            }
            av_packet_unref(packet.get());
        }
        for (size_t i = 0; i < tracks.size(); ++i) {
            if (!tracks[i] || cancel)
                continue;
            bool hasSound = false;
            receive(tracks[i].get(), nullptr, frame.get(), [&](const AVFrame *decoded) {
                return hasSound = inspect(i, decoded);
            });
            if (hasSound)
                return Video::Audible;
        }
    }
    return std::count(measured.begin(), measured.end(), true) == audioCount ? Video::Silent : Video::Untested;
}

int interrupt(void *opaque) {
    return *static_cast<const Cancellation *>(opaque) ? 1 : 0;
}
}

Video probeVideo(Video video, const QString &cacheDir, const Cancellation &cancel) {
    AVFormatContext *raw = avformat_alloc_context();
    if (!raw) {
        video.error = "无法分配解码器";
        return video;
    }
    raw->interrupt_callback = {interrupt, const_cast<Cancellation *>(&cancel)};
    const QByteArray filename = video.path.toUtf8();
    if (avformat_open_input(&raw, filename.constData(), nullptr, nullptr) < 0) {
        video.error = "无法读取视频";
        return video;
    }
    Input input(raw, [](AVFormatContext *ptr) { avformat_close_input(&ptr); });
    if (avformat_find_stream_info(input.get(), nullptr) < 0) {
        video.error = "无法识别视频信息";
        return video;
    }
    const int streamIndex = av_find_best_stream(input.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (streamIndex < 0) {
        video.error = "没有可识别的视频轨";
        return video;
    }
    AVStream *stream = input->streams[streamIndex];
    video.width = stream->codecpar->width;
    video.height = stream->codecpar->height;
    video.codec = QString::fromLatin1(avcodec_get_name(stream->codecpar->codec_id));
    const auto frameRate = av_guess_frame_rate(input.get(), stream, nullptr);
    if (frameRate.num > 0 && frameRate.den > 0)
        video.fps = av_q2d(frameRate);
    if (input->duration > 0)
        video.duration = double(input->duration) / AV_TIME_BASE;
    else if (stream->duration > 0)
        video.duration = stream->duration * av_q2d(stream->time_base);

    int rotation = 0;
    const auto *matrix = av_packet_side_data_get(stream->codecpar->coded_side_data,
        stream->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    if (matrix && matrix->size >= 9 * sizeof(int32_t)) {
        const double angle = av_display_rotation_get(reinterpret_cast<const int32_t *>(matrix->data));
        if (std::isfinite(angle))
            rotation = -90 * int(std::round(angle / 90));
    }
    if (rotation % 180)
        std::swap(video.width, video.height);

    if (!cancel) {
        const QImage image = thumbnail(input.get(), streamIndex, rotation, cancel);
        if (!image.isNull()) {
            const auto key = QString::fromLatin1(QCryptographicHash::hash(
                (pathKey(video.path) + ':' + QString::number(video.stamp) + ':' +
                 QString::number(video.bytes)).toUtf8(), QCryptographicHash::Sha256).toHex());
            const QString target = QDir(cacheDir).filePath("thumbs/" + key + ".jpg");
            QSaveFile file(target);
            if (file.open(QIODevice::WriteOnly) && image.save(&file, "JPEG", 84) && file.commit())
                video.thumbnail = target;
        }
    }
    if (!cancel)
        video.audio = sound(input.get(), video.duration, cancel);
    return video;
}
