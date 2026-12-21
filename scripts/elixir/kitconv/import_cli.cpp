// Host-side driver for dsp/elixir/lxr_kit_import.cpp: kit XML for each .SND given, written to OUTDIR/<n>.XML.
// Used by check_import.sh to compare the on-device converter with convert.py.
#include "dsp/elixir/lxr_kit_import.h"
#include <cstdio>
#include <vector>
using namespace deluge::dsp::elixir::lxrkit;
int main(int argc, char** argv) {
	std::vector<char> xml(kMaxKitXml);
	for (int a = 2; a < argc; a++) {
		FILE* f = fopen(argv[a], "rb");
		if (!f) return 1;
		uint8_t buf[512];
		int n = fread(buf, 1, sizeof buf, f);
		fclose(f);
		int len = kitXml(buf, n, xml.data(), kMaxKitXml);
		char name[9];
		kitFileName(buf, n, name);
		char path[1024];
		snprintf(path, sizeof path, "%s/%d.XML", argv[1], a - 2);
		FILE* o = fopen(path, "wb");
		fwrite(xml.data(), 1, len, o);
		fclose(o);
		printf("%d\t%s\t%d\t%s\n", a - 2, name, isInitKit(buf, n) ? 1 : 0, argv[a]);
	}
}
