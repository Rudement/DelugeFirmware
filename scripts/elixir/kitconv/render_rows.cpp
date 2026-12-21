// Renders converted kit rows through the Elixir voice: reads lines of
//   <label> <hexbytes> <decay> <tone> <transpose>
// and prints peak, RMS, length until silent, and NaN/stuck checks. Optional WAV dump (DUMPDIR).
#include "dsp/elixir/elixir_voice.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
using namespace deluge::dsp::elixir;
static void writeWav(const char* path, const std::vector<int16_t>& s) {
	FILE* f = fopen(path, "wb"); if (!f) return;
	uint32_t n = s.size() * 2, sr = 44100, br = sr * 2;
	fwrite("RIFF", 1, 4, f); uint32_t x = 36 + n; fwrite(&x, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
	x = 16; fwrite(&x, 4, 1, f); uint16_t pcm = 1, ch = 1, ba = 2, bits = 16; fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f);
	fwrite(&sr, 4, 1, f); fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f);
	fwrite("data", 1, 4, f); fwrite(&n, 4, 1, f); fwrite(s.data(), 2, s.size(), f); fclose(f);
}
int main() {
	char label[256], hex[1024]; float decay, tone; int transpose;
	const char* dump = getenv("DUMPDIR");
	while (scanf("%255s %1023s %f %f %d", label, hex, &decay, &tone, &transpose) == 5) {
		uint8_t bytes[200]; int n = strlen(hex) / 2;
		for (int i = 0; i < n; i++) { unsigned v; sscanf(hex + 2 * i, "%2x", &v); bytes[i] = v; }
		Patch p; patchFromBytes(p, bytes + 1, n - 1);
		Controls c; c.decay = decay; c.tone = tone; c.bpm = 120;
		const double f = 440.0 * std::pow(2.0, ((60 + transpose) - 69) / 12.0);
		const auto inc = static_cast<uint32_t>(std::llround(f * 4294967296.0 / 44100.0));
		auto* v = new Voice(); v->trigger(p, c, 100);
		std::vector<int16_t> out; int32_t buf[128]; bool active = true; int nan = 0; double sum = 0; int peak = 0;
		const int maxLen = 44100 * 8;
		while (active && (int)out.size() < maxLen) {
			c.clock = out.size();
			active = v->render(buf, 128, inc, p, c);
			for (int i = 0; i < 128; i++) { int s = buf[i]; if (s > 32767 || s < -32768) nan++; out.push_back(s); sum += (double)s * s; peak = std::max(peak, std::abs(s)); }
		}
		int last = out.size() - 1; while (last > 0 && std::abs(out[last]) < 33) last--;
		int last3 = out.size() - 1; while (last3 > 0 && std::abs(out[last3]) < 4) last3--;
		printf("rendered %6.3fs above3 %6.3fs ", out.size() / 44100.0, last3 / 44100.0);
		printf("%-40s peak %5d rms %7.1f  sounding %6.3fs %s%s\n", label, peak, std::sqrt(sum / out.size()), last / 44100.0,
		       active ? "(still on after 8 s) " : "", nan ? "OUT OF RANGE" : "");
		if (dump) { std::string pth = std::string(dump) + "/" + label + ".wav"; for (auto& ch : pth) if (ch == ':') ch = '_'; writeWav(pth.c_str(), out); }
		delete v;
	}
}
