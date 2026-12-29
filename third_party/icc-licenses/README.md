# ICC profile licences (P10-R24, plan 10 task 7c)

OTARU embeds these ICC profiles, unmodified, in exported files. The profiles themselves are read from
`data/spektrafilm/icc/` (spektrafilm's vendored copies at commit `28bf883`, byte for byte); this folder holds their
licence texts, which the build also copies beside the exe as `licenses\icc\`.

| Export space | Profile | Source | Licence | SHA-256 of the profile |
| --- | --- | --- | --- | --- |
| Display P3 | `saucecontrol/DisplayP3-v2-micro.icc` | https://github.com/saucecontrol/Compact-ICC-Profiles | CC0 1.0 | `CDB9ED06DF5CC3BE0C24F097407A490DAEE8FFCE764FA8FF1DD66C8B5A591EB7` |
| Adobe RGB (1998) | `ellelstone/ClayRGB-elle-V2-g22.icc` | https://github.com/ellelstone/elles_icc_profiles | CC BY-SA 3.0 | `471415EA7BA97274F34782701F0C0AE8864FFAA045CAF937AAA2B0B8935AF7AD` |
| ProPhoto RGB | `saucecontrol/ProPhoto-v2-micro.icc` | https://github.com/saucecontrol/Compact-ICC-Profiles | CC0 1.0 | `00B0AC58F99189B071BFCA63B5434FD9F48AD08C92B17E6CE525E54B9D1A8319` |

sRGB exports embed OTARU's own generated profile (`export/icc.cpp`, `icc_srgb_v2`), no file.

ProPhoto RGB differs from spektrafilm, which embeds `ellelstone/LargeRGB-elle-V2-g18.icc`: that profile's curve is a
pure gamma 1.80078 and mis-decodes the ROMM encoding's linear toe below 1/512 (at 0.005 it gives 0.000072 where ROMM
gives 0.000313); saucecontrol's 62-entry curve follows ROMM to 6.9e-5 (controller ruling 2026-11-20).

## Files

- `saucecontrol-LICENSE.txt`: the licence file of Compact-ICC-Profiles, unmodified.
  - Fetched from https://raw.githubusercontent.com/saucecontrol/Compact-ICC-Profiles/master/license (branch `master`)
    on 2026-11-20 03:21 UTC with a plain `curl`.
  - Commit: `f1d849cd0077de70dba3842722c5d5b782715d21` (2018-04-26, "initial commit"), the only commit that touches
    `license`, per https://api.github.com/repos/saucecontrol/Compact-ICC-Profiles/commits?path=license&per_page=1
    (plain `curl`, 2026-11-20 04:56 UTC). The file at that commit,
    https://raw.githubusercontent.com/saucecontrol/Compact-ICC-Profiles/f1d849cd0077de70dba3842722c5d5b782715d21/license,
    has the same SHA-256 as the copy here.
  - 6,552 bytes, LF line ends, SHA-256 `469D87B5FA48F8AAF69E25F4FCAC3A309C97DBB7D561B917638ABDB640E004D9`.
  - It is CC0 1.0 Universal, as is each profile's own copyright tag (`cprt` = "CC0"). Upstream spektrafilm's
    `data/icc/README.md` calls the set MIT, while this licence file says CC0 1.0; OTARU follows the licence file
    (controller ruling 2026-11-20: CC0 1.0, more permissive than MIT and compatible with GPL-3.0-only).
- `ellelstone-NOTICE.txt`: the attribution for Elle Stone's profile (source, CC BY-SA 3.0 and its address, the file
  used). Written for OTARU; the profile's own copyright tag is quoted in it. spektrafilm's `icc/` has no licence text
  of its own (only `README.md`).
