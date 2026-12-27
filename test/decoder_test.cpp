// Decodifica clips con la misma clase que usa el plugin, paquete a paquete.
#include <cstdio>
#include <string>
#include <vector>
#include "../src/decoder.hpp"
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}
int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		AVFormatContext *f = nullptr;
		if (avformat_open_input(&f, argv[i], nullptr, nullptr) < 0) { printf("%s: no abre\n", argv[i]); continue; }
		std::string n = argv[i];
		uint32_t codec = n.find("av1") != std::string::npos ? ML_CODEC_AV1 : ML_CODEC_H265;
		for (bool hw : {false, true}) {
			av_seek_frame(f, -1, 0, AVSEEK_FLAG_BYTE);
			VideoDecoder d;
			bool ok = d.open(codec, hw);
			int in = 0, out = 0, bad = 0, w = 0, h = 0; const char *fmt = "-", *trc = "-", *cs = "-";
			AVPacket *p = av_packet_alloc();
			while (ok && av_read_frame(f, p) == 0) {
				in++;
				if (d.decode(p->data, p->size, in, [&](const AVFrame &fr) {
					out++; w = fr.width; h = fr.height;
					fmt = av_get_pix_fmt_name((AVPixelFormat)fr.format);
					trc = av_color_transfer_name(fr.color_trc); cs = av_color_space_name(fr.colorspace);
				}) != DecodeResult::Ok) bad++;
				av_packet_unref(p);
			}
			printf("%s hw=%d(%d) abre=%d paquetes=%d imagenes=%d errores=%d %dx%d %s trc=%s cs=%s\n", argv[i], hw, d.isOpen() && d.hardwareActive(), ok, in, out, bad, w, h, fmt, trc ? trc : "-", cs ? cs : "-");
			av_packet_free(&p);
		}
		avformat_close_input(&f);
	}
}
