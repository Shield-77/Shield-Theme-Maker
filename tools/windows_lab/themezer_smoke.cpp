#include "core/io.hpp"
#include "domain/library.hpp"
#include "domain/package.hpp"
#include "domain/splashes.hpp"
#include "memory_fs.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
int main(int argc, char **argv) {
    for (int i=1; i<argc; ++i) {
        std::ifstream in(argv[i], std::ios::binary);
        tz::Bytes data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        test::MemoryFs filesystem;
        if (data.empty() || !filesystem.createDirectory("/Splashes")) return 1;
        filesystem.put("/Splashes/shield.zip", std::move(data));
        auto sources=tz::library::scan(filesystem, "/Splashes");
        if (!sources || sources->size() != 1) return 2;
        auto info=tz::library::readInfo(filesystem, sources->front(), tz::library::Kind::Splash, 1);
        if (!info || !info->hasPreview || !info->hasSmdh || info->author!="Shield-77" ||
            info->top.size!=288000 || info->bottom.size!=230400) return 3;
        auto package=tz::Package::open(filesystem, "/Splashes/shield.zip", true);
        if (!package) return 4;
        auto top=package->read("splash.bin", 288000);
        auto bottom=package->read("splashbottom.bin", 230400);
        if (!top || !bottom || !tz::splashes::toImage(*top,true) ||
            !tz::splashes::toImage(*bottom,false) ||
            !tz::splashes::install(filesystem,*top,*bottom,tz::splashes::Screens::Both)) return 5;
        if (filesystem.data("/luma/splash.bin") != *top ||
            filesystem.data("/luma/splashbottom.bin") != *bottom) return 6;
        std::cout << argv[i] << ": listed, preview available, both screens installed in memory\n";
    }
}
