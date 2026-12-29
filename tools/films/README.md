# 필름 만들기

제조사 데이터시트(PDF)의 그래프를 읽어 OTARU 필름 프로필을 만드는 도구입니다. 세 단계이고, 필름마다 입력 파일은 하나입니다.

| 단계 | 파일 | 하는 일 |
|---|---|---|
| 1 | `read_sheet.py` | PDF의 그래프에서 곡선을 읽어 `input/<필름>.json`에 숫자로 적습니다 |
| 2 | `make_film.py` | 그 숫자로 프로필과 인화 중립 필터를 만듭니다 |
| 3 | `check_film.py` | 만든 필름을 데이터시트, 회색 계단, 이웃 필름과 견주고 비교 그림을 만듭니다 |

- `input/`: 필름마다 한 파일입니다. 곡선의 숫자와 출처(데이터 / 맞춤 / 빌림)가 들어 있어, PDF가 없어도 2단계부터 다시 만들 수 있습니다.
- `validation/`: OTARU에 이미 있는 필름 셋의 원본 숫자입니다. 도구가 맞는지 확인할 때 씁니다.
- `factory/`: spektrafilm의 프로필 제작 코드(GPL-3.0, 9428440)입니다. 고치지 않습니다.

## Python

오라클의 Python을 그대로 씁니다. 새로 설치할 것은 없습니다. 다른 Python으로 실행하면 무엇이 없는지 알려 주고 멈춥니다.
아래 명령은 Git Bash에서 저장소 맨 위 폴더 기준입니다.

```bash
PY=$HOME/devtools/spektrafilm-oracle-28bf883/.venv/Scripts/python.exe
```

## 새 필름에 필요한 것

- **특성 곡선**(노광 대 농도, R·G·B), **분광 감도**(세 층), **분광 염료 농도** 그래프가 있는 데이터시트. 셋 중 하나라도 없으면 다른 필름에서 빌려야 합니다.
- 네거티브의 염료 그래프에 중간 회색과 최소 농도만 있고 세 염료가 따로 없으면 세 염료를 빌립니다. Fujifilm 네거티브가 보통 그렇습니다.
- 알갱이: "Diffuse RMS granularity" 숫자.
- 데이터시트의 이름, 번호, 날짜, 회사, 현상 방식, 기준 광원(주광 D55, 텅스텐 T).

PDF와 PDF 화면을 찍은 그림은 저작권이 있으니 커밋하지 않습니다. 읽어 낸 숫자만 커밋합니다.

## 순서

`FILM`은 필름 이름(소문자와 밑줄, 예: `kodak_vision2_500t`), `SHEET`는 PDF의 전체 경로입니다.
1단계는 받은 파일을 다루므로 다른 폴더에서 `-I`를 붙여 실행합니다.

```bash
FILM=kodak_vision2_500t; SHEET=/c/tmp/sheet/sheet.pdf; ROOT=$PWD; mkdir -p build/films
```

**1. 그래프 읽기**

```bash
cd /c/tmp
$PY -I "$ROOT/tools/films/read_sheet.py" view "$SHEET" 4 "$ROOT/build/films/page.png" --dpi 200   # 쪽을 그림으로
$PY -I "$ROOT/tools/films/read_sheet.py" list "$SHEET" 4 "$ROOT/build/films/lines.png"             # 선의 번호와 좌표
```

`input/`의 비슷한 필름을 복사해 `input/$FILM.json`을 만들고 `info`, `sheet`, `figures`, `created`, `notes`를 고칩니다. `curves`는 비우고 `couplers`는 지웁니다.

- `figures`의 `x`, `y`: 눈금의 `[쪽 좌표, 값]`입니다. 그래프의 눈금선도 `list`에 나옵니다. 스캔이 기울었으면 `[쪽 x, 쪽 y, 값]`으로 적습니다.
- 선으로 그려진 그래프는 `{"path": 번호}`, 스캔 그림이면 `{"trace": [[x, y], ...]}`에 눈으로 읽은 점 몇 개를 적습니다. 정확한 자리는 도구가 찾습니다.
- 곡선 이름: `density_r/g/b`, `log_sensitivity_r/g/b`, `dye_c/m/y`, `dye_mid`(중간 회색), `dye_min`(최소 농도).

```bash
$PY -I "$ROOT/tools/films/read_sheet.py" read "$ROOT/tools/films/input/$FILM.json" "$SHEET" --check "$ROOT/build/films"
cd "$ROOT"
```

`build/films`의 확인 그림에서 찍힌 점이 인쇄된 선 위에 있는지 **반드시 눈으로 봅니다**.
빌리는 곡선은 `curves`에 직접 넣고 `from`에 어디서 왜 빌렸는지 적습니다. Fujifilm 네거티브의 염료는 `input/fujifilm_superia_100.json`의 `dye_c`, `dye_m`, `dye_y`를 복사하면 됩니다.

**2. 만들기** (필름 하나에 약 20초)

```bash
$PY tools/films/make_film.py tools/films/input/$FILM.json --out build/films
```

**3. 확인**

```bash
$PY -X utf8 tools/films/check_film.py film tools/films/input/$FILM.json build/films --beside kodak_vision3_500t kodak_vision3_200t
```

숫자가 나오고 `build/films/${FILM}_check.png`에 회색 계단과 색 견본이 이웃 필름과 나란히 그려집니다. `couplers` 줄을 제안하면 입력 파일에 넣고 2단계부터 다시 합니다.

**4. 앱에 넣기**

```bash
$PY tools/films/make_film.py tools/films/input/$FILM.json --out data/otaru
(cd data/otaru && sha256sum -t profiles/* filters/*)      # SOURCE.txt 끝의 줄을 이것으로 바꿉니다
```

그다음 손으로 줄을 더합니다.

| 어디 | 무엇 | 없으면 |
|---|---|---|
| `data/otaru/SOURCE.txt` | 데이터시트, 읽은 것, 맞춘 것, 빌린 것, SHA-256 | 시험 `negs_data` 실패 |
| `engine/settings.cpp` `kGrainStock` | 알갱이 RMS | 종류별 기본값 |
| `engine/settings.cpp` `kCouplersStock` | 입력 파일에 `couplers`가 있으면 같은 숫자 | 만들 때와 다른 색이 됩니다 |
| `app/info.cpp` `kShortNames` | 짧은 이름(19자 이하) | 시험 `app_info` 실패 |
| `app/film_border.cpp` `kStocks` | 35 mm 테두리 글자, 영화 필름은 번호와 코드 | 시험 `app_film_border` 실패 |
| `app/film_border.cpp` `kStocks120` | 120으로 나온 필름만 | 120 테두리가 없습니다 |
| `app/strings.cpp` 정보(About) 글, 영어와 한국어 | 필름 이름과 데이터 저작권자 | 표시 누락 |
| `NOTICE` | 필름 이름과 데이터 저작권자 | 표시 누락 |
| `tests/test_otaru_films.cpp` `kFilms` | 필름 이름 | 새 필름을 시험하지 않습니다 |
| `tests/`의 `test_bw_data`, `test_negs_data`, `test_app_info`, `test_cli`, `test_app_bw_controls` | 프로필 개수 | 시험 실패 |

목록, 검색, 분류, 추천 인화지, 설치 파일에는 따로 넣을 것이 없습니다. 프로필의 `info`를 보고 저절로 됩니다.
빌드하면 `data/`가 프로그램 옆으로 복사되고 필름 목록에 "OTARU" 표시와 함께 나옵니다.

**5. 사진으로 확인**

같은 RAW를 같은 설정으로 새 필름과 이웃 필름에 렌더링해 나란히 놓습니다. GPU를 쓰므로 한 번에 하나씩 실행합니다.

```bash
build/release/bin/otaru-cli.exe render photo.ARW build/films/a.png --film $FILM --print kodak_2383
build/release/bin/otaru-cli.exe render photo.ARW build/films/b.png --film kodak_vision3_500t --print kodak_2383
$PY tools/films/check_film.py sheet test-renders/films/photo.jpg --columns 2 "새 필름=build/films/a.png" "Vision3 500T=build/films/b.png"
```

슬라이드는 `--print`를 빼면 됩니다. 인화하지 않고 그대로 봅니다.

## 결과 판단

- **염료 맞춤 잔차**: 0.03 D 안팎이면 좋습니다. 0.07 D면 빌린 염료가 실제와 다르다는 뜻입니다.
- **데이터시트와의 차이**: 이미 있는 필름도 0.05~0.2 D쯤 다릅니다. 회색을 중립으로 맞추느라 움직인 양입니다.
- **회색 계단**: 0 EV에서 무채색이어야 하고, 어두운 쪽과 밝은 쪽의 색은 이웃 필름보다 심하지 않아야 합니다.
- **인화 필터**: 이웃 필름의 범위(대략 M 40~90, Y 40~110) 안이어야 합니다. 크게 벗어나면 읽은 축이나 광원을 의심합니다.
- **사진**: 피부, 회색, 나뭇잎, 하늘을 봅니다. 마음에 들지 않는다고 숫자를 손으로 고치지 않습니다. 원인을 찾아 입력을 고치고 `notes`에 적습니다.

도구를 고쳤다면 이미 있는 필름을 다시 만들어 봅니다.

```bash
$PY tools/films/make_film.py tools/films/validation/kodak_vision3_500t.json --out build/films-check
$PY -X utf8 tools/films/check_film.py reproduce tools/films/validation/kodak_vision3_500t.json build/films-check
```

2026-12-28의 값(색 견본 24개의 색차 dE2000): Vision3 500T 평균 1.7 최대 3.7, C200 평균 1.7 최대 4.6, Ektachrome 100 평균 0.9 최대 2.2.

## 알려진 약점

- **DIR 커플러**(채도와 선명함을 만드는 층 사이 작용)는 어떤 데이터시트에도 없습니다. 종류별 기본값을 쓰므로, 채도가 특징인 필름은 실제보다 얌전할 수 있습니다. E100VS만 자료 사진을 참고해 눈으로 맞췄습니다(기본값의 1.22배). 같은 층의 값을 0으로 하고 다른 층으로 옮기면 회색은 그대로이고 색만 진해집니다. 음수는 넣지 않습니다(앱의 조절 범위 밖). 그래서 `check_film.py`가 이 필름에 `couplers` 줄을 다시 제안해도 바꾸지 않습니다.
- **빌린 염료**: Fujifilm 네거티브의 색조는 실제 염료가 아니라 일반 염료에서 나옵니다.
- **네 번째 감광층**(Fujifilm의 시안 감광층)은 계산하지 않습니다.
- **스캔된 그래프**는 약 0.01 D, 1 nm까지만 읽힙니다.
- **데이터시트의 잘못 인쇄된 눈금**이 있습니다. 축마다 눈금을 여럿 적고 간격이 고른지 봅니다.
- 흑백 필름은 만들지 못합니다. 컬러 네거티브와 슬라이드만 됩니다.
- 흑백 인화지(`kodak_2302`)의 필터는 만들지 않습니다. 앱이 기본값을 씁니다.
