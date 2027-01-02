# Changelog

What changed for the person using OTARU, the newest version first. [한국어](#한국어)

## 0.7.1 — 2027-01-02

**New**

- OTARU for the Mac (Apple silicon, macOS 26 or later), with the same catalogs, films and features. Keys that use Ctrl on Windows use Command.
- Compare has a reference. The left side is Reference: drag a photo there from the filmstrip and it stays. The right side is the photo you have open, and changes when you choose another one. You can also drop an image file from outside OTARU on the left side: it is imported into the catalog and becomes the reference. Compare no longer shows the two selected photos side by side; for those there is Image Wipe.
- Image Wipe, as in DaVinci Resolve: select two photos and press Ctrl+W, or one of the four icons under the viewer. The first one you opened is A, the other B. Drag anywhere on the photo and the line moves over it: Horizontal, Vertical, Diagonal or Mix. The drag goes on outside the viewer: past the edge the line comes in again with the two photos changed over. Both are developed at full size, so you can compare grain and sharpness at any zoom, and adjusting A shows at once.
- Image Wipe with one photo: turn on Without Film (the button in the top bar) and the four wipe icons appear. Choose one and drag over the photo: its film on one side, the same photo without film on the other.
- The RGB values of the photo under the cursor stand in the middle of the top bar.
- Fill, and zooms from 6% to 1600%: in the menu of the arrow beside the Navigator's buttons, and in View › Zoom. The next photo opens at the same zoom and place instead of in Fit.
- Folders at a network address (`\\server\folder`) can be opened, imported from, relinked and exported to. A catalog that names a network location not used on this PC before is opened only after you agree.
- An AI program connected through `otaru-mcp` can move between every catalog you have opened in OTARU; `--catalog` still limits it to one. A warning says that what it looks at goes to its maker's servers (for Claude, Anthropic): before Allow AI Control goes on, and in the guide.
- Settings › Catalogs AI Can See: choose for each catalog, or all catalogs, what an AI program connected through `otaru-mcp` may see. The window says that the photos go to the servers of the connected AI company (for Claude, Anthropic). Nothing is allowed at first, also for a program you registered before: choose once after the update. A change applies at once, without registering again.
- A [user manual](docs/manual.md) in English and Korean.
- Settings › Ask Before Removing from Catalog brings the question back after "Don't show again".
- "Cancel Export" in the question about a file with the same name, when many photos are exported.

**Changed**

- Date Stamp › Corner has the two places a real camera can print: On Camera (held the right way up) and Flip Camera (held upside down). A landscape photo has the date at the lower right, or upside down at the upper left; a portrait one at the upper right reading upwards, or at the lower left reading downwards. Photos and presets saved with Top left become Flip Camera, the other corners On Camera.
- The camera mist and the lens blur no longer touch the date stamp and the light leak: in a real camera neither went through the filter or the lens. Halation, grain and the print's mist still do. Photos that use them together look a little different.
- Fujifilm X-Trans RAW files open faster, with the same pixels to the bit: X-T5 1.7 s → 0.76 s, or 0.53 s when opened one after another.
- Stored previews are read and written faster, and the installed program is smaller.
- Mist needs much less graphics memory and is faster, with the same picture to the bit. On a card with about 6 GB, simulated on a larger one, a 45 MP photo with both mists now opens.
- With Mist on, dragging a halation slider at 100 % is about twice as fast, with the same picture to the bit: 222 ms → 106 ms a frame for a 33 MP photo on an RTX 3080 Ti.
- Dragging a slider with dehaze, noise reduction and sharpening all on is about a tenth faster, with the same picture to the bit: 34 ms → 31 ms a frame on an RTX 3080 Ti.
- Japanese text is drawn with Pretendard JP.
- Photos with a film are rendered about a tenth faster, with the same picture to the bit: 24.6 ms → 22.0 ms on an RTX 3080 Ti.
- The version number goes up with every build: the last number for corrections, the middle one for something new.

**Fixed**

- With two OTARU windows open, what one of them took away from AI programs (a catalog, or the control of OTARU) cannot come back when the other saves its settings. If the choice cannot be saved, OTARU says so.
- Batch export on a graphics card with little memory: a smaller photo after a large one no longer fails for lack of memory when it fits on its own.
- Switching catalogs could leave a thumbnail of the old catalog's photo in the new catalog's preview folder.
- An export that takes long to stop, as on a lost network drive, can be sent to the background, so that the app is not blocked.
- The same photo with the same settings now gives the same picture to the last bit every time. Now and then it differed by a few ten-millionths, too little to see. Saved previews and film thumbnails are made again once after the update.
- Thumbnails and preset cards of portrait photos showed the light leak on another side than the photo. They now match it, and show the date stamp too.
- The date stamp no longer gets brighter with the photo's exposure. On a photo raised by several stops the digits ran together, and the Contax T2's unlit segments showed. Photos with a date and a changed exposure look different from before.
- Scene Curve: the histogram behind the plot is there without pressing in it first, and a click anywhere in a curve's plot makes a point there and bends the curve to it, not only a click near the line.
- A photo that finished loading in Grid before Develop showed it could be left without a saved preview, and so open more slowly the next time.
- Two messages about a catalog that cannot be opened named the file `libraryphotos.json` instead of `library\photos.json`.

## 0.1.2 — 2026-12-30

**New**

- Masonry layout for the Library grid: uncropped photos in columns that fill the window.

**Changed**

- Thumbnails of portrait photos are larger and stay sharp.
- RAW files decode faster, with the same pixels to the bit.
- The installer is 47 MB instead of 53 MB, and is built by GitHub Actions.

## 0.1.1 — 2026-12-29

**Changed**

- Dragging a slider at 100 % is faster, with the same picture to the bit: only the part of the photo in the window is computed from the enlarger on. The histogram is brought up to date when you let go.

## 0.1.0 — 2026-12-29

The first release.

- 95 film, paper and print-film profiles; edits before and after the film; masks; crop, Upright and lens corrections; an undo history for each photo.
- A library with collections, keywords, search, import with a byte check, virtual copies and relinking.
- Batch export to JPEG, TIFF and PNG; Instagram canvases; `.cube` LUTs.
- Film borders, date stamps of four film cameras, and light leaks.

---

# 한국어

OTARU를 쓰는 분에게 달라진 것을 새 버전부터 적습니다.

## 0.7.1 — 2027-01-02

**새로 생긴 것**

- 맥용 OTARU가 나왔습니다(Apple 칩, macOS 26 이상). 카탈로그, 필름, 기능이 윈도우판과 같습니다. 윈도우에서 Ctrl을 쓰는 단축키는 Command를 씁니다.
- 비교 화면에 레퍼런스가 생겼습니다. 왼쪽이 Reference입니다. 필름스트립에서 사진을 끌어다 놓으면 그 사진이 고정됩니다. 오른쪽은 지금 연 사진이고, 다른 사진을 고르면 바뀝니다. OTARU 바깥의 이미지 파일을 왼쪽에 놓아도 됩니다. 카탈로그로 가져온 뒤 레퍼런스로 고정합니다. 고른 두 장을 나란히 보여 주던 방식은 없어졌습니다. 두 장을 겹쳐 비교할 때는 이미지 와이프를 씁니다.
- 이미지 와이프(다빈치 리졸브 방식): 사진 두 장을 고르고 Ctrl+W나 뷰어 아래 네 아이콘 가운데 하나를 누릅니다. 먼저 연 사진이 A, 다른 사진이 B입니다. 사진 위 아무 곳이나 끌면 경계가 움직입니다. 가로, 세로, 대각선, 믹스가 있습니다. 뷰어 바깥으로 나가도 계속 이어지고, 끝을 넘으면 두 사진의 자리가 바뀌어 다시 들어옵니다. 두 장 모두 전체 크기로 현상하므로 어느 배율에서나 그레인과 선명도를 비교할 수 있고, A를 보정하면 바로 보입니다.
- 사진 한 장으로 하는 이미지 와이프: 위 막대의 "필름 없이 보기"를 켜면 와이프 아이콘 네 개가 나옵니다. 하나를 누르고 사진 위를 끌면, 경계 한쪽에는 필름을 적용한 그림이, 다른 쪽에는 같은 사진의 필름 없는 그림이 보입니다.
- 커서 아래 사진의 RGB 값이 위 막대 가운데에 보입니다.
- 채움 보기와 6%부터 1600%까지의 배율이 생겼습니다. 내비게이터 단추 옆 화살표나 보기 › 배율에서 고릅니다. 다음 사진은 맞춤으로 돌아가지 않고 같은 배율, 같은 자리로 열립니다.
- 네트워크 주소(`\\서버\폴더`)의 폴더를 열고, 가져오고, 다시 연결하고, 그곳으로 내보낼 수 있습니다. 이 PC에서 쓴 적 없는 네트워크 위치가 카탈로그에 있으면, 동의하신 뒤에만 엽니다.
- `otaru-mcp`로 연결한 AI 프로그램이 OTARU에서 연 모든 카탈로그를 오갈 수 있습니다. `--catalog`로 하나만 허용할 수도 있습니다. AI가 본 것은 그 회사의 서버(Claude는 Anthropic)로 간다는 경고가 "AI가 조종하게 허용"을 켜기 전과 안내 문서에 나옵니다.
- 설정 › AI가 볼 수 있는 카탈로그: `otaru-mcp`로 연결한 AI 프로그램에 보여 줄 카탈로그를 하나씩 고르거나 모두 허용합니다. 허용한 카탈로그의 사진이 연결된 AI 회사의 서버(Claude는 Anthropic)로 간다는 내용이 그 창에 나옵니다. 처음에는 아무것도 허용되어 있지 않습니다. 전에 등록하신 프로그램도 업데이트 뒤에 한 번 골라 주셔야 합니다. 바꾸면 다시 등록하지 않아도 바로 적용됩니다.
- [사용 설명서](docs/manual.ko.md)가 한국어와 영어로 생겼습니다.
- "다시 보지 않기"를 고른 뒤에도 설정 › 카탈로그에서 제거하기 전에 묻기로 확인 창을 되살립니다.
- 여러 장을 내보낼 때 같은 이름의 파일을 묻는 창에 "내보내기 취소"가 생겼습니다.

**달라진 것**

- 날짜 각인 › 모서리가 실제 카메라가 찍을 수 있는 두 자리로 줄었습니다: 정방향과 역방향. 가로 사진은 오른쪽 아래에, 역방향이면 왼쪽 위에 거꾸로 찍힙니다. 세로 사진은 오른쪽 위에 아래에서 위로, 역방향이면 왼쪽 아래에 위에서 아래로 찍힙니다. 왼쪽 위로 저장한 사진과 프리셋은 역방향으로, 나머지 모서리는 정방향으로 바뀝니다.
- 카메라 미스트와 렌즈 흐림이 날짜 각인과 누광에 더는 닿지 않습니다. 실제 카메라에서 둘 다 필터와 렌즈를 지나지 않은 빛이기 때문입니다. 할레이션과 그레인, 인화 쪽 미스트는 그대로 받습니다. 함께 쓴 사진은 모습이 조금 달라집니다.
- 후지필름 X-Trans RAW가 더 빨리 열립니다. 픽셀은 비트까지 같습니다. X-T5 1.7초 → 0.76초, 이어서 열 때는 0.53초입니다.
- 저장된 미리보기를 더 빨리 읽고 쓰며, 설치된 프로그램이 작아졌습니다.
- 미스트가 그래픽 메모리를 훨씬 적게 쓰고 더 빠릅니다. 그림은 비트까지 같습니다. 큰 카드에서 6GB급을 흉내 낸 시험에서 45MP 사진에 미스트 둘을 켜도 열립니다.
- 미스트를 켠 채 100 %에서 할레이션 슬라이더를 끌 때 두 배쯤 빨라졌습니다. 그림은 비트까지 같습니다. RTX 3080 Ti에서 33MP 사진 한 프레임이 222ms → 106ms입니다.
- 안개 제거, 노이즈 줄이기, 선명도를 모두 켠 채 슬라이더를 끌 때 10 %쯤 빨라졌습니다. 그림은 비트까지 같습니다. RTX 3080 Ti에서 한 프레임이 34ms → 31ms입니다.
- 일본어를 Pretendard JP로 그립니다.
- 필름을 켠 사진을 10 %쯤 더 빨리 그립니다. 그림은 비트까지 같습니다. RTX 3080 Ti에서 24.6ms → 22.0ms입니다.
- 버전 숫자가 빌드마다 올라갑니다. 고치기만 했으면 끝 숫자, 새 기능이 들어가면 가운데 숫자입니다.

**고친 것**

- OTARU 창을 두 개 켰을 때, 한쪽에서 AI에게 허용하지 않기로 한 것(카탈로그, OTARU 조종)이 다른 쪽이 설정을 저장하면서 되살아나지 않습니다. 고른 것을 저장하지 못하면 알려 줍니다.
- 메모리가 적은 그래픽카드로 여러 장을 내보낼 때, 큰 사진 다음의 작은 사진이 혼자서는 들어가는데도 메모리 부족으로 실패하던 것을 고쳤습니다.
- 카탈로그를 바꿀 때 이전 카탈로그 사진의 썸네일이 새 카탈로그의 미리보기 폴더에 남을 수 있던 것을 고쳤습니다.
- 끊긴 네트워크 드라이브처럼 멈추는 데 오래 걸리는 내보내기를 백그라운드로 보내, 앱이 막히지 않게 할 수 있습니다.
- 같은 사진을 같은 설정으로 렌더하면 이제 늘 마지막 비트까지 같은 그림이 나옵니다. 전에는 가끔 천만분의 몇만큼 달랐습니다. 눈에 보이는 차이는 아니었습니다. 업데이트한 뒤 저장된 미리보기와 필름 썸네일을 한 번 다시 만듭니다.
- 세로 사진의 썸네일과 프리셋 카드에서 누광이 사진과 다른 쪽에 보이던 것을 고쳤습니다. 이제 사진과 같은 모양이고, 날짜 각인도 보입니다.
- 날짜 각인이 사진의 노출을 따라 밝아지지 않습니다. 전에는 노출을 몇 스톱 올린 사진에서 숫자가 뭉치고, Contax T2의 꺼진 획까지 드러났습니다. 날짜를 켜고 노출을 바꾼 사진은 전과 다르게 보입니다.
- 장면 곡선: 그래프를 먼저 누르지 않아도 뒤에 히스토그램이 보입니다. 곡선 그래프는 선 근처뿐 아니라 어디를 눌러도 누른 자리에 점이 생기고 선이 그리로 휩니다.
- Grid에서 고른 사진이 Develop에 나오기 전에 다 읽히면, 미리보기가 저장되지 않아 다음에 느리게 열릴 수 있던 것을 고쳤습니다.
- 카탈로그를 열 수 없다는 글 두 곳에서 `library\photos.json`이 `libraryphotos.json`으로 보이던 것을 고쳤습니다.

## 0.1.2 — 2026-12-30

**새로 생긴 것**

- 라이브러리 그리드의 메이슨리 배치: 자르지 않은 사진이 창 너비를 채우는 열에 놓입니다.

**달라진 것**

- 세로 사진의 썸네일이 커져서 선명합니다.
- RAW 파일을 더 빨리 읽습니다. 픽셀은 비트까지 같습니다.
- 설치 파일이 53MB에서 47MB로 줄었고, GitHub Actions가 빌드합니다.

## 0.1.1 — 2026-12-29

**달라진 것**

- 100 % 보기에서 슬라이더를 끌 때 더 빠릅니다. 그림은 비트까지 같습니다. 확대기부터의 단계는 창에 보이는 부분만 계산하고, 히스토그램은 손을 놓으면 바뀝니다.

## 0.1.0 — 2026-12-29

첫 배포판입니다.

- 필름·인화지·프린트 필름 프로필 95개, 필름 앞뒤의 편집, 마스크, 자르기·Upright·렌즈 보정, 사진마다 남는 실행 취소 기록.
- 콜렉션, 키워드, 찾기, 바이트까지 견주는 가져오기, 가상 사본, 다시 연결을 갖춘 라이브러리.
- JPEG, TIFF, PNG로 여러 장 내보내기, 인스타그램 크기, `.cube` LUT.
- 필름 테두리, 필름카메라 네 대의 날짜 각인, 누광.
