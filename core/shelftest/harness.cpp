#include "../shelf_draw.h"
#include <cstdio>
int main(int argc, char** argv)
{
	const char* dir = argv[1];
	std::string d(dir);
	if (!shelf::load_font((d + "/Roboto-Regular.ttf").c_str())) { printf("no font\n"); return 1; }
	if (!shelf::load_bg((d + "/bg.rgba").c_str())) printf("no bg\n");
	std::vector<shelf::Game> gs(2);
	gs[0].title = "Ratchet & Clank - Up Your Arsenal"; gs[0].region = "USA"; gs[0].serial = "SCUS-97353"; gs[0].path = "/g/rac3.iso";
	gs[1].title = "Shadow of the Colossus"; gs[1].region = "USA"; gs[1].serial = "SCUS-97472"; gs[1].path = "/g/sotc.iso";
	shelf::prepare(gs[0], d + "/SCUS-97353.jpg");
	shelf::prepare(gs[1], d + "/SCUS-97472.jpg");
	std::vector<uint32_t> c(shelf::W * shelf::H);
	struct { int sel; bool ran; int starting; const char* name; } v[] = {{0, true, -1, "a-rac3-paused"}, {1, true, -1, "b-sotc"}, {1, false, -1, "c-sotc-new"}, {0, true, 0, "d-resuming"}};
	for (auto& s : v)
	{
		shelf::View vw; vw.games = &gs; vw.sel = s.sel; vw.disc = "/g/rac3.iso"; vw.vm_ran = s.ran; vw.starting = s.starting;
		shelf::render(c.data(), vw);
		FILE* f = fopen((d + "/" + s.name + ".rgba").c_str(), "wb"); fwrite(c.data(), 4, c.size(), f); fclose(f);
	}
	printf("ok\n");
	return 0;
}
