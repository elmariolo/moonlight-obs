#pragma once

#include <cstdint>
#include <functional>
#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include "moonlight_core.h"

template<auto Free> struct AvDeleter {
	template<typename T> void operator()(T *ptr) const { Free(&ptr); }
};
using CodecContextPtr = std::unique_ptr<AVCodecContext, AvDeleter<avcodec_free_context>>;
using FramePtr = std::unique_ptr<AVFrame, AvDeleter<av_frame_free>>;
using PacketPtr = std::unique_ptr<AVPacket, AvDeleter<av_packet_free>>;

enum class DecodeResult { Ok, Error };

class VideoDecoder {
public:
	using Output = std::function<void(const AVFrame &frame)>;

	bool open(uint32_t codec, bool hardware);
	void close() { ctx.reset(); }
	bool isOpen() const { return ctx != nullptr; }
	// Si lo que está en uso es la decodificación por hardware.
	bool hardwareActive() const { return hwActive; }
	DecodeResult decode(const uint8_t *data, size_t size, int64_t pts, const Output &output);

private:
	bool tryOpen(const AVCodec *decoder, bool hardware);
	static AVPixelFormat chooseFormat(AVCodecContext *ctx, const AVPixelFormat *formats);

	CodecContextPtr ctx;
	FramePtr frame, transfer;
	PacketPtr packet;
	AVPixelFormat hwFormat = AV_PIX_FMT_NONE;
	bool hwActive = false;
};

class AudioDecoder {
public:
	using Output = std::function<void(const AVFrame &frame)>;

	bool open(const ml_audio_setup &setup);
	void decode(const uint8_t *data, size_t size, int64_t pts, const Output &output);

private:
	CodecContextPtr ctx;
	FramePtr frame;
	PacketPtr packet;
};
