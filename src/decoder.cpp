#include "decoder.hpp"

#include <cstring>

#include <obs-module.h>

extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
}

#ifdef _WIN32
static constexpr AVHWDeviceType kHwDevice = AV_HWDEVICE_TYPE_D3D11VA;
#else
static constexpr AVHWDeviceType kHwDevice = AV_HWDEVICE_TYPE_VAAPI;
#endif

static bool setPacket(AVPacket *packet, const uint8_t *data, size_t size, int64_t pts)
{
	// av_new_packet añade el relleno que exigen los decodificadores.
	if (av_new_packet(packet, (int)size) < 0)
		return false;
	memcpy(packet->data, data, size);
	packet->pts = pts;
	return true;
}

AVPixelFormat VideoDecoder::chooseFormat(AVCodecContext *ctx, const AVPixelFormat *formats)
{
	auto *self = static_cast<VideoDecoder *>(ctx->opaque);

	for (const AVPixelFormat *f = formats; *f != AV_PIX_FMT_NONE; f++) {
		if (*f == self->hwFormat)
			return *f;
	}
	// La GPU no admite este formato: seguir por software si el decodificador sabe hacerlo.
	for (const AVPixelFormat *f = formats; *f != AV_PIX_FMT_NONE; f++) {
		const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(*f);
		if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL))
			return *f;
	}
	return AV_PIX_FMT_NONE;
}

bool VideoDecoder::tryOpen(const AVCodec *decoder, bool hardware)
{
	if (!decoder)
		return false;

	hwFormat = AV_PIX_FMT_NONE;
	hwActive = false;

	CodecContextPtr next{avcodec_alloc_context3(decoder)};
	if (!next)
		return false;
	next->opaque = this;
	next->flags |= AV_CODEC_FLAG_LOW_DELAY;

	if (hardware) {
		for (int i = 0;; i++) {
			const AVCodecHWConfig *config = avcodec_get_hw_config(decoder, i);
			if (!config)
				return false;
			if (config->device_type == kHwDevice &&
			    (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) {
				hwFormat = config->pix_fmt;
				break;
			}
		}
		if (av_hwdevice_ctx_create(&next->hw_device_ctx, kHwDevice, nullptr, nullptr, 0) < 0)
			return false;
		next->get_format = chooseFormat;
		next->thread_count = 1;
	} else {
		// Por porciones y no por fotogramas, que añadiría latencia.
		next->thread_type = FF_THREAD_SLICE;
		next->thread_count = 0;
	}

	if (avcodec_open2(next.get(), decoder, nullptr) < 0)
		return false;

	ctx = std::move(next);
	hwActive = hardware;
	return true;
}

bool VideoDecoder::open(uint32_t codec, bool hardware)
{
	ctx.reset();
	if (!frame)
		frame.reset(av_frame_alloc());
	if (!transfer)
		transfer.reset(av_frame_alloc());
	if (!packet)
		packet.reset(av_packet_alloc());
	if (!frame || !transfer || !packet)
		return false;

	AVCodecID id = AV_CODEC_ID_H264;
	if (codec == ML_CODEC_H265)
		id = AV_CODEC_ID_HEVC;
	else if (codec == ML_CODEC_AV1)
		id = AV_CODEC_ID_AV1;

	if (id == AV_CODEC_ID_AV1) {
		// El decodificador "av1" de FFmpeg solo funciona con hardware.
		if (hardware && tryOpen(avcodec_find_decoder_by_name("av1"), true))
			return true;
		return tryOpen(avcodec_find_decoder_by_name("libdav1d"), false) ||
		       tryOpen(avcodec_find_decoder_by_name("libaom-av1"), false);
	}

	const AVCodec *decoder = avcodec_find_decoder(id);
	return (hardware && tryOpen(decoder, true)) || tryOpen(decoder, false);
}

DecodeResult VideoDecoder::decode(const uint8_t *data, size_t size, int64_t pts, const Output &output)
{
	if (!setPacket(packet.get(), data, size, pts))
		return DecodeResult::Error;
	int ret = avcodec_send_packet(ctx.get(), packet.get());
	av_packet_unref(packet.get());
	if (ret < 0)
		return DecodeResult::Error;

	while ((ret = avcodec_receive_frame(ctx.get(), frame.get())) == 0) {
		const AVFrame *result = frame.get();
		hwActive = hwFormat != AV_PIX_FMT_NONE && frame->format == hwFormat;

		if (hwActive) {
			av_frame_unref(transfer.get());
			if (av_hwframe_transfer_data(transfer.get(), frame.get(), 0) < 0 ||
			    av_frame_copy_props(transfer.get(), frame.get()) < 0) {
				av_frame_unref(frame.get());
				return DecodeResult::Error;
			}
			result = transfer.get();
		}
		output(*result);
		av_frame_unref(frame.get());
	}
	return ret == AVERROR(EAGAIN) || ret == AVERROR_EOF ? DecodeResult::Ok : DecodeResult::Error;
}

bool AudioDecoder::open(const ml_audio_setup &setup)
{
	ctx.reset();
	if (!frame)
		frame.reset(av_frame_alloc());
	if (!packet)
		packet.reset(av_packet_alloc());

	const AVCodec *decoder = avcodec_find_decoder(AV_CODEC_ID_OPUS);
	CodecContextPtr next{decoder ? avcodec_alloc_context3(decoder) : nullptr};
	if (!frame || !packet || !next || setup.channels == 0 || setup.channels > 8)
		return false;

	// Cabecera "OpusHead" (RFC 7845): describe los flujos y el orden de canales.
	const bool surround = setup.channels > 2;
	const int headSize = surround ? 21 + (int)setup.channels : 19;
	auto *head = static_cast<uint8_t *>(av_mallocz(headSize + AV_INPUT_BUFFER_PADDING_SIZE));
	if (!head)
		return false;
	memcpy(head, "OpusHead", 8);
	head[8] = 1;
	head[9] = (uint8_t)setup.channels;
	for (int i = 0; i < 4; i++)
		head[12 + i] = (uint8_t)(setup.sample_rate >> (8 * i));
	if (surround) {
		head[18] = 255;
		head[19] = (uint8_t)setup.streams;
		head[20] = (uint8_t)setup.coupled_streams;
		memcpy(head + 21, setup.mapping, setup.channels);
	}
	next->extradata = head;
	next->extradata_size = headSize;
	next->sample_rate = (int)setup.sample_rate;
	av_channel_layout_default(&next->ch_layout, (int)setup.channels);

	if (avcodec_open2(next.get(), decoder, nullptr) < 0)
		return false;
	ctx = std::move(next);
	return true;
}

void AudioDecoder::decode(const uint8_t *data, size_t size, int64_t pts, const Output &output)
{
	if (!ctx || !setPacket(packet.get(), data, size, pts))
		return;
	int ret = avcodec_send_packet(ctx.get(), packet.get());
	av_packet_unref(packet.get());
	if (ret < 0)
		return;
	while (avcodec_receive_frame(ctx.get(), frame.get()) == 0) {
		output(*frame);
		av_frame_unref(frame.get());
	}
}
