Licence texts of the libraries that travel with OTARU as DLLs, or are built into it, and have no folder of their own here.
tools/make-installer.ps1 puts them into the installed program's licenses/ folder. None of the files is modified.

| Folder | What | Where the text comes from |
|---|---|---|
| qt | Qt 6.11.3 (Qt6Core, Gui, Widgets, Network, Sql, the qwindows and qsqlite plugins), used under LGPL-3.0-only, built unmodified from qtbase-everywhere-src-6.11.3; the other texts are of the code inside Qt | LICENSES/ of that source, without the commercial licence |
| gcc | libstdc++-6, libgcc_s_seh-1, libgomp-1 of GCC 15.2.0 (winlibs), GPL-3.0 with the GCC Runtime Library Exception 3.1 | GCC's COPYING3 and COPYING.RUNTIME |
| mingw-w64 | libwinpthread-1 of mingw-w64 14.0.0 | the head of its pthread.h |
| dlfcn-win32 | libdl.dll | its COPYING |
| nlohmann-json | JSON for Modern C++ 3.12.0, built in | its MIT licence, named in json.hpp |
| OFL-BarlowCondensed.txt | Barlow Condensed SemiBold: the letter outlines in app/edge_font.inc (the 35 mm film border) | the font's OFL.txt |
