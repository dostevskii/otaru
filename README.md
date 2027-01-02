<div align="center">

# OTARU

**a spectral film darkroom for windows and mac**

Develops RAW photographs through a physical simulation of film, enlarger and paper,<br>
with a photo library and an editor around it.

**[▶ Download for Windows and Mac — Releases](https://github.com/frwks-studio/otaru/releases)**

</div>

---

![OTARU — Develop, a RAW file on film and paper](docs/screenshots/develop.png)

> **The interface you see now is a development version.** It was made to build and test the features first, and is not the
> finished design. A newly designed interface comes with version 1.0.0.

## What is OTARU?

OTARU is a photo app for Windows and the Mac that takes a camera RAW file through the chain a colour
darkroom does: light exposes a virtual negative, the negative is developed, an enlarger
projects it onto paper, and the print is scanned. The physical model and much of the film
data come from Andrea Volpato's [spektrafilm](https://github.com/andreavolpato/spektrafilm),
which stays the reference OTARU's results are tested against.

It is written in C++ and Vulkan compute, so grain, halation and mist can stay on while you
drag a slider. Around the film model there is a library for whole folders of photographs:
catalogs, ratings, keywords, collections, presets and batch export. Your original files are
only read; every edit lives in the catalog and can be undone.

## Screenshots

| Library — grid and filmstrip | Develop — crop and straighten |
| --- | --- |
| ![Library grid](docs/screenshots/library.png) | ![Crop](docs/screenshots/crop.png) |

## Features

- **Film, enlarger, paper** — 95 profiles: 79 camera films and 16 print papers and print films.
  Exposure, development, DIR couplers, halation, grain, camera mist, printing and scanning are
  computed from spectral data, not from a LUT
- **Edits before and after the film** — Basic, tone curves, HSL, Point Color, Color Grading, Calibration,
  Dehaze, noise reduction and sharpening, plus a view of the photo without film
- **Masks** — brush, eraser, linear and radial gradients; add, subtract and intersect
- **Geometry** — crop and straighten, Upright (Auto, Level, Vertical, Full, Guided), lens corrections
  from the camera's own values
- **Undo everything** — a History list for each photo, saved with the catalog
- **Library** — folders, collections, smart collections, stars, flags, colour labels, keywords, captions,
  search and filters, virtual copies; photos that moved can be relinked. The grid is square cells, or a masonry of
  uncropped photos for looking at them
- **Import** — copies from a card and compares every byte with the source
- **Export** — one photo or a whole selection to JPEG, TIFF or PNG (8 or 16 bit), with name rules,
  resizing, an Instagram canvas, sRGB, Display P3, Adobe RGB, ProPhoto RGB or Rec.709 (Gamma 2.4), watermark, metadata choices and presets; film looks also as `.cube` LUTs
- **Film borders** — a 35 mm strip with its perforations or a 120 (medium format) frame, with each film's own edge
  print, a worn white slide mount, a rough film edge on paper, or plain black and white; laid around the photo
- **Date stamp** — the glowing digits of four real cameras (Contax T2, Konica BiGmini F, Nikon AF600 QD, Fujifilm
  NATURA CLASSICA), fitted to scans: letter shape, size, place and light, added to the film before development.
- **Light leaks** — eight kinds, random or chosen, modelled on 101 scans of real leaks. The light falls on the film
  from the front or through its back, so the colour follows from the film.
- **Input** — RAW files through LibRaw, and JPEG, PNG, TIFF and HEIC, whose camera tone is
  undone before they meet the film
- **English and Korean**, dark and light gray themes

Two more programs are installed with it:

- **OTARU Catalog Converter** — makes a new OTARU catalog from a Lightroom Classic catalog or a folder
  with XMP files. It only reads the original
- **`otaru-mcp.exe`** — lets an AI program (an MCP client) search your catalogs, render previews and export to one
  folder you name. Changing the open photo is off until you switch it on ([how to register it](docs/otaru-mcp.md), Korean)

## Controls

The keys follow Lightroom Classic where OTARU has the same command. On a Mac, Command stands for `Ctrl` and Option for `Alt`:

| Input | Result |
| --- | --- |
| `G` / `E` / `C` / `D` | Grid / Loupe / Compare / Develop |
| `←` / `→` | Previous / next photo |
| `0`–`5`, `P` / `X` / `U`, `6`–`9` | Stars, flag / reject / unflag, colour label |
| `R` | Crop (`X` turns the box, `A` locks the ratio, `Enter` keeps, `Esc` cancels) |
| `Shift+W`, `K`, `M`, `Shift+M` | Masking, brush, linear, radial gradient |
| `W` | White balance selector |
| `Y`, hold `\` | Before / after, without film |
| `J`, `N`, `I` | Clipping, negative view, info |
| `Ctrl+C` / `Ctrl+V` | Copy / paste settings to the selected photos |
| `Ctrl+Z` / `Ctrl+Y` | Undo / redo |
| `Ctrl+E` | Export |
| `Tab`, `F6`–`F8` | Hide panels |

## How a photo becomes a print

| Step | What is computed |
| --- | --- |
| 1. Scene | The RAW is decoded to linear light; white balance, exposure and the pre-film edits apply here |
| 2. Exposure | Scene light through the film's spectral sensitivities, with mist and halation spreading it |
| 3. Development | Characteristic curves, DIR couplers and grain give dye densities |
| 4. Enlarger | Light through the negative's dyes exposes the paper |
| 5. Print and scan | The paper's dyes under the viewing light become colour again; the finishing edits apply here |

- **The reference** — spektrafilm (Python, commit `28bf883`) is run beside OTARU in the tests, stage by stage
- **Dragging** — at 100 % a moving slider shows the full-size render, computed only where the window shows the photo when
  the edit allows it; the histogram waits until you let go. Fitted, the photo is computed at screen size. Letting go computes it at full size
- **Exporting** — a batch uses the settings the photos had when Export was pressed, and skips a photo that fails

## Tech stack

- C++20 with [MinGW-w64 GCC 15.2](https://winlibs.com/) on Windows and Apple clang 21 on the Mac, [CMake](https://cmake.org/) and [Ninja](https://ninja-build.org/)
- [Vulkan](https://www.vulkan.org/) 1.3 compute for the film model; on the Mac through [KosmicKrisp](https://docs.mesa3d.org/drivers/kosmickrisp.html), Mesa's Vulkan on Metal
- [Qt 6.11](https://www.qt.io/) Widgets (LGPL-3.0, shared libraries)
- [LibRaw](https://www.libraw.org/) 0.23.0-Snapshot202611 (commit a8f6488f) for RAW decoding
- [Inno Setup](https://jrsoftware.org/isinfo.php) 7 for the installer

## Project structure

```
engine/       # the film model: Vulkan compute, profiles, geometry, lens tables
raw/          # RAW and picture decoding, embedded previews, camera metadata
export/       # JPEG, TIFF, PNG, LUT, ICC, metadata
display/      # the canvas that shows a photo, scopes
app/          # otaru.exe: library, Develop, catalog, history
convert/      # otaru-convert.exe: Lightroom and XMP to an OTARU catalog
mcp/          # otaru-mcp.exe: the MCP server
data/         # film and paper profiles, spectral tables, with their licences
installer/    # the Inno Setup script
tests/        # unit, reference and window tests
docs/         # screenshots, how to register the MCP server (Korean)
```

## Getting started

How to use it: [user manual](docs/manual.md).

**Windows.** Download `OTARU-0.7.1-setup.exe` from [Releases](https://github.com/frwks-studio/otaru/releases) and run it. OTARU needs
64-bit Windows 10 (1809) or later and a graphics card whose driver has Vulkan 1.3. The installer is not signed yet, so Windows may
show "Windows protected your PC": choose **More info**, then **Run anyway**. The `.sha256` file beside it lets you check the download. Uninstalling leaves your
catalogs, presets and settings in place.

**Mac.** Download `OTARU-0.7.1-arm64.dmg`, open it and drag OTARU (and OTARU Catalog Converter, if you want it) onto Applications. OTARU
needs a Mac with Apple silicon and macOS 26 or later. It is not signed with an Apple Developer ID or notarized, so macOS stops the first start:
press **Done**, open **System Settings › Privacy & Security**, scroll down and choose **Open Anyway** beside the message about OTARU. Once for each app.

To build it on Windows, Qt 6.11.3 (qtbase only) must be built from source with the same MinGW-w64 GCC 15.2 UCRT; the official
Qt MinGW packages use another runtime. The presets look for the tools in the folder
named by the environment variable `OTARU_TOOLS`: `mingw64`, `ninja` and `Qt/6.11.3-gcc15`.

```powershell
<qtbase-everywhere-src-6.11.3>\configure.bat -prefix <Qt folder> -release -opensource -confirm-license -nomake examples -nomake tests -platform win32-g++ -feature-vulkan
cmake --build . --parallel
cmake --install .
```

```powershell
pwsh tools/fetch-deps.ps1       # downloads LibRaw and nlohmann json, checks their SHA-256
cmake --preset release
cmake --build --preset release
ctest --preset release
pwsh tools/make-installer.ps1   # build/release/installer/OTARU-0.7.1-setup.exe
```

On a Mac with Apple silicon, macOS 26, Xcode 27 and PowerShell 7, the scripts fetch and build everything, Qt included:

```bash
bash tools/mac/fetch-tools.sh ~/otaru-mac   # CMake, Ninja, the Vulkan SDK, OpenMP and Qt, checked by their SHA-256
pwsh tools/fetch-deps.ps1
bash tools/mac/build.sh ~/otaru-mac         # build/release/dmg/OTARU-0.7.1-arm64.dmg
```

## Known limitations

- Tested on one PC and one Mac only: Windows 11 with an NVIDIA RTX 3080 Ti (12 GB), and a MacBook Pro with M3 Pro (36 GB) and macOS 26.7.
  Smaller, AMD and Intel graphics cards and other Macs are untested
- On the Mac a slider follows the hand more slowly than on that PC: an exposure drag on that MacBook Pro takes about 70 ms a frame in Fit
- The Windows installer, the Mac apps and the programs are not code-signed
- The converter has been tested with catalogs made for the tests, not yet with a real Lightroom catalog; crop, rotation and orientation
  are not carried over
- The Lightroom converter and `otaru-mcp.exe` do not take folders at a network address (`\\server\folder`); use a mapped drive letter there
- HEIC can be opened but not exported

## Code signing policy

The installers are not signed yet. When signing starts, only an installer that GitHub Actions built from this repository's source
([build.yml](.github/workflows/build.yml)) will be signed, and each release will be approved by hand.

- Committer, reviewer and approver: [frwks-studio](https://github.com/frwks-studio)
- Changes by anyone else are reviewed by the committer before they are merged

**Privacy.** This program will not transfer any information to other networked systems unless specifically requested by the user or the
person installing or operating it. OTARU itself opens no network connection. If you register `otaru-mcp.exe` with an AI assistant, that
assistant can search only the catalogs you allow in Settings › Catalogs AI Can See (none at first), and what it asks for, small pictures of your photos
included, goes to its maker's servers (for Claude, Anthropic), whose privacy policy applies ([what is sent and what is not](docs/otaru-mcp.md)).

## Support

OTARU is free and open source. If a photo you developed with it made you happy, you can buy its maker a coffee.

**[♡ Sponsor on GitHub](https://github.com/sponsors/frwks-studio)** · **[☕ Buy Me a Coffee](https://buymeacoffee.com/frwks.studio)**

## License

OTARU is licensed under the GNU General Public License v3.0 only (GPL-3.0-only); see [LICENSE](LICENSE). Code ported from
SpektraLab (GPL-3.0-or-later) and negs (GPL-3.0-only) keeps its copyright and notice ([NOTICE](NOTICE)). Film data under
CC BY-SA 4.0 keeps its attribution and share-alike terms.

## Credits

The film simulation is spektrafilm's, by Andrea Volpato (GPL-3.0). Its film and paper
profiles and LUTs are under CC BY-SA 4.0 and the spektrafilm data licence. OTARU is not
affiliated with or endorsed by the spektrafilm project.

- Screen design and its colour and size values from SpektraLab by Hanze Qiu (GPL-3.0-or-later), modified (see NOTICE). OTARU is not affiliated with SpektraLab either.
- Film and paper profiles in `data/negs/` (54, unmodified) from [negs](https://github.com/noahhaasis/negs) by Noah Haasis, commit `91bf26d`, CC BY-SA 4.0: Fotufilm ports (MUAStudio Inc., https://fotufilm.com), datasheet profiles made with the method of spektrafilm by Andrea Volpato from the manufacturers' datasheets (measurement data (c) FUJIFILM Corporation, Eastman Kodak Company, Agfa-Gevaert and Konica Minolta Photo Imaging, Inc.; the slides and print films use the makers' own dye spectra, the negatives spektrafilm's generic dye spectra by Andrea Volpato; see `data/negs/license/CHANGELOG.txt`), and a black-and-white expansion by spektrafilm-rs contributors (licences in `data/negs/license/`)
- Qt 6.11.3 (qtbase), LGPL-3.0, used as shared libraries; source: https://download.qt.io/official_releases/qt/6.11/6.11.3/submodules/
- LibRaw, development version a8f6488f (LGPL-2.1 or CDDL-1.0)
- nlohmann/json (MIT)
- Pretendard 1.3.9 by Kil Hyung-jin (SIL Open Font License 1.1), the interface font (Regular, Medium, SemiBold and Light, the release's TrueType builds; Light for the menu bar, P9-R25), unmodified in `third_party/pretendard/` and built into `otaru.exe` (its licence in `fonts\pretendard\`); Pretendard JP 1.3.9 of the same release for Japanese and hanja (unmodified in `third_party/pretendard-jp/`); should Pretendard fail, Inter 4.1 by The Inter Project Authors (SIL Open Font License 1.1, unmodified in `third_party/inter/`) and Pretendard JP
- Martian Mono 1.000 by Evil Martians (SIL Open Font License 1.1), the I info overlay's font and, Regular and Light, the English right panel's and Library | Develop's (P9-R25), unmodified in `third_party/martian-mono/` and built into `otaru.exe` (its licence in `fonts\martian-mono\`)
- ICC profiles embedded, unmodified, in exports (P10-R24): Adobe RGB (1998) as Elle Stone's `ClayRGB-elle-V2-g22.icc` (CC BY-SA 3.0, https://github.com/ellelstone/elles_icc_profiles); Display P3 and ProPhoto RGB as saucecontrol's `DisplayP3-v2-micro.icc` and `ProPhoto-v2-micro.icc` (CC0 1.0, https://github.com/saucecontrol/Compact-ICC-Profiles); the Rec.709 (Gamma 2.4) and sRGB profiles are made by OTARU; their licences in `third_party/icc-licenses/` and beside the exe in `licenses\icc\`
- On Windows: GCC runtime libraries (GPL-3.0 with the GCC Runtime Library Exception) and winpthreads (MIT)
- On the Mac: KosmicKrisp, a part of Mesa (MIT), the Vulkan loader (Apache-2.0) and LLVM's libomp (Apache-2.0 with LLVM Exceptions)

---

# 한국어

## OTARU는?

OTARU는 카메라 RAW 파일을 컬러 암실과 같은 순서로 처리하는 Windows와 맥용 사진 앱입니다.
빛이 가상의 네거티브를 노광하고, 네거티브를 현상하고, 확대기로 인화지에 옮기고,
인화한 사진을 스캔합니다. 물리 모델과 필름 데이터의 많은 부분은 Andrea Volpato의
[spektrafilm](https://github.com/andreavolpato/spektrafilm)에서 가져왔고, 앱의 결과는 spektrafilm을
기준으로 삼아 시험합니다.

C++와 Vulkan compute로 만들어서, 슬라이더를 끄는 동안에도 그레인·할레이션·미스트를 켜 둘 수
있습니다. 필름 모델 둘레에는 폴더 단위로 사진을 다루는 라이브러리가 있습니다. 카탈로그, 별점,
키워드, 콜렉션, 프리셋, 여러 장 내보내기를 갖췄습니다. 원본 파일은 읽기만 합니다. 편집은 모두
카탈로그에 남고 되돌릴 수 있습니다.

## 화면

> **지금의 화면은 개발 버전 UI입니다.** 기능을 먼저 만들고 시험하려고 짠 화면이며, 완성된 디자인이 아닙니다. 새로 디자인한
> UI는 1.0.0에 들어갑니다.

| Library — 그리드와 필름스트립 | Develop — 자르기와 각도 |
| --- | --- |
| ![Library 그리드](docs/screenshots/library.png) | ![자르기](docs/screenshots/crop.png) |

## 기능

- **필름, 확대기, 인화지** — 프로필 95개: 촬영용 필름 79개, 인화지와 프린트 필름 16개.
  노광, 현상, DIR 커플러, 할레이션, 그레인, 카메라 미스트, 인화, 스캔을 LUT이 아니라 분광 데이터로 계산합니다
- **필름 앞뒤의 편집** — Basic, 톤 커브, HSL, Point Color, Color Grading, Calibration, Dehaze, 노이즈 감소, 샤프닝.
  필름을 뺀 모습도 볼 수 있습니다
- **마스크** — 브러시, 지우개, 선형·방사형 그라데이션. 더하기, 빼기, 교차
- **기하 보정** — 자르기와 각도, Upright(Auto, Level, Vertical, Full, Guided), 카메라가 기록한 값으로 하는 렌즈 보정
- **모두 실행 취소** — 사진마다 History 목록이 있고 카탈로그에 함께 저장됩니다
- **라이브러리** — 폴더, 콜렉션, 스마트 콜렉션, 별점, 플래그, 색 라벨, 키워드, 설명, 찾기와 필터링, 가상 사본.
  위치가 바뀐 사진은 다시 연결합니다. 그리드는 정사각형 칸이나, 자르지 않은 사진을 감상하는 메이슨리 배치입니다
- **가져오기** — 메모리 카드에서 복사하고 원본과 모든 바이트를 견줍니다
- **내보내기** — 한 장이나 고른 사진 전부를 JPEG, TIFF, PNG(8·16비트)로. 이름 규칙, 크기 조절, 인스타그램 캔버스, 색공간(sRGB, Display P3, Adobe RGB, ProPhoto RGB, Rec.709 Gamma 2.4), 워터마크,
  메타데이터 선택, 프리셋. 필름 룩은 `.cube` LUT로도 내보냅니다
- **필름 테두리** — 구멍이 있는 35 mm 띠나 120(중형) 필름에 필름마다 다른 가장자리 글자까지. 낡은 흰색
  슬라이드 마운트, 거친 필름 가장자리와 인화지 여백, 검은색, 흰색도 있습니다. 사진 둘레에 두릅니다
- **날짜 각인** — 실제 카메라 네 대(Contax T2, Konica BiGmini F, Nikon AF600 QD, Fujifilm NATURA CLASSICA)의
  빛나는 숫자. 글자 모양, 크기, 자리, 빛을 스캔에 맞췄고, 현상하기 전의 필름에 빛으로 더합니다.
- **누광** — 실제 누광 스캔 101장을 재서 만든 여덟 가지. 무작위로 나오거나 직접 고릅니다. 빛이 필름의 앞이나 뒤에서
  들어오므로 색은 필름에 따라 정해집니다.
- **입력** — LibRaw로 여는 RAW와 JPEG, PNG, TIFF, HEIC. 그림 파일은 카메라의 톤 보정을 푼 다음 필름에 넣습니다
- **영어와 한국어**, 다크 그레이와 라이트 그레이 테마

함께 설치되는 프로그램이 둘 있습니다.

- **OTARU 카탈로그 변환** — Lightroom Classic 카탈로그나 XMP가 있는 폴더로 새 OTARU 카탈로그를 만듭니다. 원본은 읽기만 합니다
- **`otaru-mcp.exe`** — AI 프로그램(MCP 클라이언트)이 카탈로그들에서 사진을 찾고, 미리보기를 렌더하고, 지정한 한 폴더로 내보내게
  합니다. 열린 사진을 바꾸는 기능은 켜기 전까지 꺼져 있습니다([등록하는 법](docs/otaru-mcp.md))

## 조작

같은 명령이 있으면 Lightroom Classic의 키를 따릅니다. 맥에서는 `Ctrl` 대신 Command, `Alt` 대신 Option을 씁니다.

| 입력 | 결과 |
| --- | --- |
| `G` / `E` / `C` / `D` | 그리드 / 한 장 보기 / 비교 / Develop |
| `←` / `→` | 앞 / 다음 사진 |
| `0`–`5`, `P` / `X` / `U`, `6`–`9` | 별점, 채택 / 제외 / 플래그 없음, 색 라벨 |
| `R` | 자르기(`X` 가로·세로 바꿈, `A` 비율 잠금, `Enter` 적용, `Esc` 취소) |
| `Shift+W`, `K`, `M`, `Shift+M` | 마스크, 브러시, 선형, 방사형 그라데이션 |
| `W` | 화이트밸런스 스포이드 |
| `Y`, `\` 누르고 있기 | 전후 비교, 필름 없이 보기 |
| `J`, `N`, `I` | 클리핑, 음화 보기, 정보 |
| `Ctrl+C` / `Ctrl+V` | 설정 복사 / 고른 사진에 붙여넣기 |
| `Ctrl+Z` / `Ctrl+Y` | 실행 취소 / 다시 실행 |
| `Ctrl+E` | 내보내기 |
| `Tab`, `F6`–`F8` | 패널 숨기기 |

## 사진이 인화가 되기까지

| 단계 | 계산하는 것 |
| --- | --- |
| 1. 장면 | RAW를 선형 빛으로 디코드합니다. 화이트밸런스, 노출, 필름 앞 편집이 여기에 들어갑니다 |
| 2. 노광 | 장면의 빛이 필름의 분광 감도를 지납니다. 미스트와 할레이션이 빛을 퍼뜨립니다 |
| 3. 현상 | 특성 곡선, DIR 커플러, 그레인이 염료 농도를 만듭니다 |
| 4. 확대기 | 네거티브의 염료를 지난 빛이 인화지를 노광합니다 |
| 5. 인화와 스캔 | 관찰 광원 아래 인화지의 염료가 다시 색이 됩니다. 마무리 편집이 여기에 들어갑니다 |

- **기준** — 시험에서 spektrafilm(Python, 커밋 `28bf883`)을 나란히 돌려 단계마다 견줍니다
- **끄는 동안** — 100 % 보기에서는 끄는 동안에도 원본 크기로 계산합니다. 편집이 허락하면 창에 보이는 부분만 계산하고,
  히스토그램은 손을 놓을 때 바뀝니다. 전체 보기에서는 화면 크기로 계산하고, 손을 놓으면
  원본 크기로 다시 계산합니다
- **내보내기** — 여러 장 내보내기는 Export를 누른 순간의 설정을 쓰고, 실패한 사진은 건너뜁니다

## 기술 스택

- C++20, 윈도우는 [MinGW-w64 GCC 15.2](https://winlibs.com/), 맥은 Apple clang 21, [CMake](https://cmake.org/), [Ninja](https://ninja-build.org/)
- 필름 모델 계산: [Vulkan](https://www.vulkan.org/) 1.3 compute. 맥에서는 Mesa의 [KosmicKrisp](https://docs.mesa3d.org/drivers/kosmickrisp.html)가 Metal로 옮깁니다
- 화면: [Qt 6.11](https://www.qt.io/) Widgets (LGPL-3.0, 공유 라이브러리)
- RAW 디코드: [LibRaw](https://www.libraw.org/) 0.23.0-Snapshot202611 (commit a8f6488f)
- 설치 프로그램: [Inno Setup](https://jrsoftware.org/isinfo.php) 7

## 프로젝트 구조

```
engine/       # 필름 모델: Vulkan compute, 프로필, 기하 보정, 렌즈 표
raw/          # RAW와 그림 디코드, 내장 미리보기, 카메라 메타데이터
export/       # JPEG, TIFF, PNG, LUT, ICC, 메타데이터
display/      # 사진을 보이는 캔버스, 스코프
app/          # otaru.exe: 라이브러리, Develop, 카탈로그, 기록
convert/      # otaru-convert.exe: Lightroom과 XMP를 OTARU 카탈로그로
mcp/          # otaru-mcp.exe: MCP 서버
data/         # 필름·인화지 프로필, 분광 표와 그 라이선스
installer/    # Inno Setup 스크립트
tests/        # 단위, 기준 비교, 창 시험
docs/         # 화면 그림, MCP 서버 등록하는 법
```

## 시작하기

쓰는 법은 [사용 설명서](docs/manual.ko.md)에 있습니다.

**윈도우.** [Releases](https://github.com/frwks-studio/otaru/releases)에서 `OTARU-0.7.1-setup.exe`를 받아 실행합니다. 64비트 Windows 10(1809) 이상과,
드라이버가 Vulkan 1.3을 지원하는 그래픽카드가 필요합니다. 설치 파일에 아직 서명이 없어서 "Windows의 PC 보호" 창이 뜰 수
있습니다. **추가 정보**를 누른 뒤 **실행**을 누르십시오. 옆에 있는 `.sha256` 파일로 받은 파일을 확인할 수 있습니다. 제거해도 카탈로그, 프리셋, 설정은 그대로 남습니다.

**맥.** `OTARU-0.7.1-arm64.dmg`를 받아 열고, OTARU를 Applications로 끌어다 놓습니다. OTARU 카탈로그 변환(OTARU Catalog Converter)도 쓰시려면 함께
옮깁니다. Apple 칩이 든 맥과 macOS 26 이상이 필요합니다. Apple 개발자 서명과 공증이 없어서 macOS가 첫 실행을 막습니다. **완료**를 누른 다음
**시스템 설정 › 개인정보 보호 및 보안**을 열고 아래로 내려가, OTARU에 관한 글 옆의 **그래도 열기**를 누르십시오. 앱마다 한 번만 하면 됩니다.

윈도우에서 직접 빌드하려면 Qt 6.11.3(qtbase만)을 같은 MinGW-w64 GCC 15.2 UCRT로 소스에서 빌드해야 합니다. Qt 공식 MinGW 패키지는 다른
런타임을 씁니다. 프리셋은 환경 변수 `OTARU_TOOLS`가 가리키는 폴더에서 `mingw64`, `ninja`, `Qt/6.11.3-gcc15`를 찾습니다.

```powershell
<qtbase-everywhere-src-6.11.3>\configure.bat -prefix <Qt 폴더> -release -opensource -confirm-license -nomake examples -nomake tests -platform win32-g++ -feature-vulkan
cmake --build . --parallel
cmake --install .
```

```powershell
pwsh tools/fetch-deps.ps1       # LibRaw와 nlohmann json을 받고 SHA-256을 확인합니다
cmake --preset release
cmake --build --preset release
ctest --preset release
pwsh tools/make-installer.ps1   # build/release/installer/OTARU-0.7.1-setup.exe
```

Apple 칩이 든 맥에서는 macOS 26, Xcode 27, PowerShell 7이 있으면 스크립트가 Qt까지 모두 받아서 빌드합니다.

```bash
bash tools/mac/fetch-tools.sh ~/otaru-mac   # CMake, Ninja, Vulkan SDK, OpenMP, Qt. SHA-256을 확인합니다
pwsh tools/fetch-deps.ps1
bash tools/mac/build.sh ~/otaru-mac         # build/release/dmg/OTARU-0.7.1-arm64.dmg
```

## 알려진 제한

- PC 한 대와 맥 한 대에서만 시험했습니다: Windows 11과 NVIDIA RTX 3080 Ti(12 GB), MacBook Pro M3 Pro(36 GB)와 macOS 26.7.
  메모리가 더 작은 그래픽카드와 AMD, Intel, 다른 맥은 시험하지 않았습니다
- 맥에서는 슬라이더가 위의 PC보다 느리게 따라옵니다. 그 MacBook Pro의 맞춤 보기에서 노출을 끌 때 한 프레임에 약 70ms가 걸립니다
- 윈도우 설치 파일과 맥 앱, 프로그램에 코드 서명이 없습니다
- 변환 도구는 시험용으로 만든 카탈로그로만 확인했고, 진짜 Lightroom 카탈로그로는 아직 확인하지 못했습니다. 자르기, 회전, 방향은
  옮기지 않습니다
- Lightroom 변환 도구와 `otaru-mcp.exe`는 네트워크 주소(`\\서버\폴더`)로 된 폴더를 받지 않습니다. 그때는 드라이브 문자로 연결해 쓰십시오
- HEIC는 열 수 있지만 HEIC로 내보내지는 못합니다

## 코드 서명 정책

설치 파일에는 아직 서명이 없습니다. 서명을 시작하면 GitHub Actions가 이 저장소의 소스로 빌드한 설치 파일
([build.yml](.github/workflows/build.yml))에만 서명하고, 배포할 때마다 사람이 직접 승인합니다.

- 커밋, 검토, 승인 담당: [frwks-studio](https://github.com/frwks-studio)
- 다른 사람이 보낸 변경은 담당자가 검토한 뒤에 합칩니다

**개인정보.** 이 프로그램은 사용자나 설치·운영하는 사람이 직접 요청하지 않는 한 어떤 정보도 네트워크의 다른 시스템으로 보내지
않습니다. OTARU 자체는 네트워크에 연결하지 않습니다. `otaru-mcp.exe`를 AI 도우미에 등록하면, 설정 › AI가 볼 수 있는 카탈로그에서
허용한 카탈로그만 찾을 수 있습니다(처음에는 없음). 도우미가 요청한 내용은 사진의 작은 그림까지 그 회사의 서버로 가며(Claude는 Anthropic),
그 회사의 개인정보 정책이 적용됩니다([보내는 것과 보내지 않는 것](docs/otaru-mcp.md)).

## 후원

OTARU는 무료 오픈소스입니다. OTARU로 현상한 사진이 마음에 드셨다면 만든 사람에게 커피 한 잔을 후원해 주세요.

**[♡ GitHub에서 후원하기](https://github.com/sponsors/frwks-studio)** · **[☕ Buy Me a Coffee에서 후원하기](https://buymeacoffee.com/frwks.studio)**

## 라이선스

OTARU는 GNU General Public License v3.0 only(GPL-3.0-only)를 따릅니다. [LICENSE](LICENSE)를 보세요. SpektraLab(GPL-3.0-or-later)과
negs(GPL-3.0-only)에서 옮긴 코드는 그 저작권과 알림을 그대로 남깁니다([NOTICE](NOTICE)). CC BY-SA 4.0 필름 데이터는 출처 표시와
같은 조건 변경 허락 조건을 지킵니다.

## 출처

필름 시뮬레이션은 Andrea Volpato의 spektrafilm(GPL-3.0)입니다. 필름·인화지 프로필과
LUT는 CC BY-SA 4.0과 spektrafilm 데이터 라이선스를 따릅니다. OTARU는 spektrafilm
프로젝트와 제휴하거나 보증받은 관계가 아닙니다.

- 화면 설계와 그 색·크기 값은 Hanze Qiu의 SpektraLab(GPL-3.0-or-later)에서 가져와 고쳤습니다(NOTICE 참고). OTARU는 SpektraLab과도 제휴 관계가 아닙니다.
- `data/negs/`의 필름·인화지 프로필 54개(고치지 않음)는 Noah Haasis의 [negs](https://github.com/noahhaasis/negs)(커밋 `91bf26d`, CC BY-SA 4.0)에서 가져왔습니다: Fotufilm 변환(MUAStudio Inc., https://fotufilm.com), Andrea Volpato의 spektrafilm 방법으로 제조사 데이터시트에서 만든 데이터시트 프로필(측정 데이터 (c) FUJIFILM Corporation, Eastman Kodak Company, Agfa-Gevaert, Konica Minolta Photo Imaging, Inc. 슬라이드와 프린트 필름은 제조사 자신의 염료 분광을, 네거티브는 Andrea Volpato의 spektrafilm 일반 염료 분광을 씁니다. `data/negs/license/CHANGELOG.txt` 참고), spektrafilm-rs 기여자의 흑백 확장(라이선스는 `data/negs/license/`)
- Qt 6.11.3 (qtbase), LGPL-3.0, 공유 라이브러리로 사용합니다. 소스: https://download.qt.io/official_releases/qt/6.11/6.11.3/submodules/
- LibRaw, development version a8f6488f (LGPL-2.1 또는 CDDL-1.0)
- nlohmann/json (MIT)
- 길형진의 Pretendard 1.3.9 (SIL Open Font License 1.1): 화면 글꼴(Regular, Medium, SemiBold, Light. 넷 다 릴리스의 TrueType 파일, Light는 메뉴 막대에, P9-R25), `third_party/pretendard/`에 고치지 않고 두고 `otaru.exe` 안에 넣음(라이선스는 `fonts\pretendard\`). 일본어와 한자는 같은 릴리스의 Pretendard JP 1.3.9로 그림(`third_party/pretendard-jp/`에 고치지 않고 둠). Pretendard를 쓰지 못하면 영문은 The Inter Project Authors의 Inter 4.1(SIL Open Font License 1.1, `third_party/inter/`에 고치지 않고 둠), 한글은 Pretendard JP로 그림
- Evil Martians의 Martian Mono 1.000 (SIL Open Font License 1.1): I 정보 표시 글꼴, 그리고 Regular와 Light로 영어 오른쪽 패널과 Library | Develop의 글꼴(P9-R25), `third_party/martian-mono/`에 고치지 않고 두고 `otaru.exe` 안에 넣음(라이선스는 `fonts\martian-mono\`)
- 내보낸 파일에 고치지 않고 넣는 ICC 프로필(P10-R24): Adobe RGB (1998)은 Elle Stone의 `ClayRGB-elle-V2-g22.icc`(CC BY-SA 3.0, https://github.com/ellelstone/elles_icc_profiles), Display P3와 ProPhoto RGB는 saucecontrol의 `DisplayP3-v2-micro.icc`와 `ProPhoto-v2-micro.icc`(CC0 1.0, https://github.com/saucecontrol/Compact-ICC-Profiles). Rec.709 (Gamma 2.4)와 sRGB 프로필은 OTARU가 만듭니다. 라이선스는 `third_party/icc-licenses/`와 exe 옆 `licenses\icc\`
- 윈도우: GCC 런타임 라이브러리(GPL-3.0, GCC Runtime Library Exception 포함)와 winpthreads (MIT)
- 맥: Mesa의 일부인 KosmicKrisp(MIT), Vulkan 로더(Apache-2.0), LLVM의 libomp(Apache-2.0, LLVM Exceptions 포함)

---

<div align="center">

© 2026 FRAMEWORKS · producer@frwks.studio · All rights reserved.

</div>
