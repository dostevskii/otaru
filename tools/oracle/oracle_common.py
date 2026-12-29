"""Oracle test cases (cases.json) and the mapping of OTARU RenderSettings onto spektrafilm params."""
import json
from dataclasses import replace
from pathlib import Path

NEGS_DIR = Path(__file__).resolve().parents[2] / "data" / "negs"   # plan 15d (P15d-R13)
_negs_used = False


def _negs_stems():
    return {f.stem for f in (NEGS_DIR / "profiles").glob("*.json")}


def use_negs_data():
    """Once per process: spektrafilm 28bf883 with data/negs laid UNDER it - upstream always wins.
    profiles_loader._profile_resources: the package's resources, then data/negs/profiles/<stem>.json for stems it lacks.
    params_builder._get_neutral_print_filters: upstream's database, then negs's pairs it lacks (print -> illuminant -> film).
    params_builder.GRAIN_PRESETS / COUPLER_PRESETS: negs's sections for stocks upstream lacks, through presets_loader's
    own _to_grain_values / _to_tuples (tomllib). The negs files are read as data only."""
    global _negs_used
    if _negs_used:
        return
    import tomllib
    import spektrafilm.data.presets_loader as PRL
    import spektrafilm.data.profiles_loader as PL
    import spektrafilm.runtime.params_builder as PB

    upstream_resources = PL._profile_resources

    def profile_resources(package=PL.DEFAULT_PROFILES_PACKAGE):
        resources = upstream_resources(package)
        if package == PL.DEFAULT_PROFILES_PACKAGE:
            for f in (NEGS_DIR / "profiles").glob("*.json"):
                resources.setdefault(f.stem, f)
        return dict(sorted(resources.items()))
    PL._profile_resources = profile_resources   # load_profile looks it up at call time

    filters = json.loads(json.dumps(PB._get_neutral_print_filters()))   # a deep copy of upstream's database
    negs = json.loads((NEGS_DIR / "filters" / "neutral_print_filters.json").read_text(encoding="utf-8"))
    for prn, by_illuminant in negs.items():
        for illuminant, by_film in by_illuminant.items():
            for film, cmy in by_film.items():
                filters.setdefault(prn, {}).setdefault(illuminant, {}).setdefault(film, cmy)
    PB._get_neutral_print_filters = lambda: filters

    for name, table, transform in (("grain.toml", PB.GRAIN_PRESETS, PRL._to_grain_values),
                                   ("couplers.toml", PB.COUPLER_PRESETS, PRL._to_tuples)):
        with open(NEGS_DIR / "presets" / name, "rb") as f:
            for stock, section in transform(tomllib.load(f)).items():
                table.setdefault(stock, section)
    _negs_used = True


# Mirrors otaru::RenderSettings (engine/settings.hpp): field -> default.
RENDER_SETTINGS_DEFAULTS = {
    "film": "kodak_portra_400",
    "print": "kodak_portra_endura",
    "scan_film": False,
    "auto_exposure": True,
    "exposure_ev": 0.0,
    "film_exposure_ev": 0.0,
    "film_development_time": None,    # minutes; None = the profile's default column (BW development-time families, P13-R3)
    "print_development_time": None,
    "camera_filter": "none",          # camera.color_filter (P13-R4)
    # film_render.dir_couplers (P11-R23): the 22 DirCouplersParams values; a gamma None is the film's preset
    "dir_couplers_active": True,
    "dir_couplers_amount": 1.0,
    "dir_inhibition_samelayer": 1.0,
    "dir_inhibition_interlayer": 1.0,
    **{k: None for k in ("dir_gamma_samelayer_r", "dir_gamma_samelayer_g", "dir_gamma_samelayer_b",
                         "dir_gamma_r_to_g", "dir_gamma_r_to_b", "dir_gamma_g_to_r", "dir_gamma_g_to_b",
                         "dir_gamma_b_to_r", "dir_gamma_b_to_g")},
    **{f"dir_langmuir_{side}_k_{c}": 1.0 for side in ("donor", "receiver") for c in "rgb"},
    "dir_diffusion_size_um": 20.0,
    "dir_diffusion_tail_um": 200.0,
    "dir_diffusion_tail_weight": 0.03,
    "print_exposure": 1.0,
    "y_filter_shift": 0.0,
    "m_filter_shift": 0.0,
    "output_space": "sRGB",
    "spatial_effects": True,
    "film_format_mm": 35.0,
    "halation_active": True,
    "halation_amount": 1.0,
    "halation_spatial_scale": 1.0,
    "boost_ev": 0.0,
    "boost_range": 0.3,
    "protect_ev": 4.0,
    "lens_blur_um": 0.0,
    "mist_active": False,
    "mist_family": "black_pro_mist",
    "mist_strength": 0.5,
    "mist_spatial_scale": 1.0,
    "mist_halo_warmth": 0.0,
    "enlarger_mist_active": False,
    "enlarger_mist_family": "black_pro_mist",
    "enlarger_mist_strength": 0.5,
    "enlarger_mist_spatial_scale": 1.0,
    "enlarger_mist_halo_warmth": 0.0,
    "scanner_lens_blur": 0.0,
    "unsharp_sigma": 0.7,
    "unsharp_amount": 0.7,
    "stochastic_effects": True,
    "grain_seed": 0,   # engine only: not a spektrafilm parameter
    "grain_active": True,
    "grain_rms_scale": 1.0,           # x the film preset's rms_granularity (P10-R3)
    "grain_uniformity_offset": 0.0,   # + the film preset's uniformity, clipped to [0, 1]
    "grain_blur": 0.89,
    "grain_blur_dye_clouds_um": 2.0,
    "glare_active": True,
    "glare_percent": 0.03,
    "glare_roughness": 0.7,
    "glare_blur": 0.5,
}


def load_cases():
    """Case name -> full RenderSettings dict (defaults overlaid with the case's keys)."""
    cases = json.loads(Path(__file__).with_name("cases.json").read_text(encoding="utf-8"))
    for name, keys in cases.items():
        unknown = set(keys) - set(RENDER_SETTINGS_DEFAULTS)
        if unknown:
            raise ValueError(f"case {name}: unknown settings {sorted(unknown)}")
    return {name: {**RENDER_SETTINGS_DEFAULTS, **keys} for name, keys in cases.items()}


def engine_settings(s):
    """The settings.json of a case folder: s without camera_filter while it is "none" (its default), so a folder reads
    in an engine that does not know the key yet (P13-R4 adds it in plan 13 task 4)."""
    return {k: v for k, v in s.items() if not (k == "camera_filter" and v == "none")}


def oracle_params(s):
    """Digested spektrafilm params (28bf883) for the RenderSettings dict `s`: the oracle settings of research B,
    then the settings mapping (P10-R8). Two settings are not spektrafilm params and stay with the caller:
    exposure_ev (multiply the input by 2**exposure_ev -> rgb_pre) and auto_exposure (the oracle always
    runs with camera.auto_exposure=False; AE is measured separately). grain_rms_scale and grain_uniformity_offset go on
    the film's grain preset after digest_params, which sets the preset (_apply_grain_preset): the RMS times the scale,
    the uniformity plus the offset clipped to [0, 1] (P10-R3, P10-R8).
    use_fast_stats is False in every case (the 28bf883 default is True; P10-R8).
    A film or print of data/negs/profiles first lays the negs data under spektrafilm (use_negs_data, P15d-R13)."""
    from spektrafilm import init_params
    from spektrafilm.runtime.params_builder import digest_params

    if {s["film"], s["print"]} & _negs_stems():
        use_negs_data()
    p = init_params(s["film"], s["print"])
    p.debug.deactivate_spatial_effects = not s["spatial_effects"]
    p.debug.deactivate_stochastic_effects = not s["stochastic_effects"]
    p.settings.use_fast_stats = False   # library path (P4-R2), every case (P10-R8)
    p.camera.auto_exposure = False
    p.camera.exposure_compensation_ev = s["film_exposure_ev"]
    p.camera.color_filter = s["camera_filter"]
    # the chemistry params are frozen dataclasses (utils/morph_curves.py:69-109@28bf883)
    p.film_render.chemistry = replace(p.film_render.chemistry, development_time=s["film_development_time"])
    p.print_render.chemistry = replace(p.print_render.chemistry, development_time=s["print_development_time"])
    # DIR couplers (P11-R23) before digest_params: _apply_couplers_preset sets only the gammas, and with
    # deactivate_spatial_effects it zeroes diffusion_size_um. A set gamma goes on the preset after it.
    dc = p.film_render.dir_couplers
    dc.active = s["dir_couplers_active"]
    dc.amount = s["dir_couplers_amount"]
    dc.inhibition_samelayer = s["dir_inhibition_samelayer"]
    dc.inhibition_interlayer = s["dir_inhibition_interlayer"]
    dc.langmuir_donor_k_rgb = tuple(s[f"dir_langmuir_donor_k_{c}"] for c in "rgb")
    dc.langmuir_receiver_k_rgb = tuple(s[f"dir_langmuir_receiver_k_{c}"] for c in "rgb")
    dc.diffusion_size_um = s["dir_diffusion_size_um"]
    dc.diffusion_tail_um = s["dir_diffusion_tail_um"]
    dc.diffusion_tail_weight = s["dir_diffusion_tail_weight"]
    p.enlarger.print_exposure = s["print_exposure"]
    p.enlarger.y_filter_shift = s["y_filter_shift"]
    p.enlarger.m_filter_shift = s["m_filter_shift"]
    p.workflow.route = "input > film > scan" if s["scan_film"] else "input > film > print > scan"
    p.io.output_color_space = s["output_space"]
    # Spatial settings go in before digest_params: it applies the halation preset and, with
    # deactivate_spatial_effects, zeroes the sigmas and switches halation and the mists off.
    p.camera.film_format_mm = s["film_format_mm"]
    p.camera.lens_blur_um = s["lens_blur_um"]
    h = p.film_render.halation
    h.active = s["halation_active"]
    h.halation_amount = s["halation_amount"]
    h.halation_spatial_scale = s["halation_spatial_scale"]
    h.boost_ev, h.boost_range, h.protect_ev = s["boost_ev"], s["boost_range"], s["protect_ev"]
    for d, prefix in ((p.camera.diffusion_filter, "mist_"), (p.enlarger.diffusion_filter, "enlarger_mist_")):
        d.active = s[prefix + "active"]
        d.filter_family = s[prefix + "family"]
        d.strength = s[prefix + "strength"]
        d.spatial_scale = s[prefix + "spatial_scale"]
        d.halo_warmth = s[prefix + "halo_warmth"]
    p.scanner.lens_blur = s["scanner_lens_blur"]
    p.scanner.unsharp_mask = (s["unsharp_sigma"], s["unsharp_amount"])
    # Stochastic settings; digest_params applies the debug switches (grain and glare off, blurs zeroed).
    g = p.film_render.grain
    g.active = s["grain_active"]
    g.blur = s["grain_blur"]
    g.blur_dye_clouds_um = s["grain_blur_dye_clouds_um"]
    gl = p.print_render.glare
    gl.active = s["glare_active"]
    gl.percent, gl.roughness, gl.blur = s["glare_percent"], s["glare_roughness"], s["glare_blur"]
    p = digest_params(p)
    dc = p.film_render.dir_couplers
    for field, keys in (("gamma_samelayer_rgb", ("samelayer_r", "samelayer_g", "samelayer_b")),
                        ("gamma_interlayer_r_to_gb", ("r_to_g", "r_to_b")),
                        ("gamma_interlayer_g_to_rb", ("g_to_r", "g_to_b")),
                        ("gamma_interlayer_b_to_rg", ("b_to_r", "b_to_g"))):
        preset = getattr(dc, field)
        setattr(dc, field, tuple(v if s["dir_gamma_" + k] is None else s["dir_gamma_" + k] for v, k in zip(preset, keys)))
    g = p.film_render.grain
    # a BW preset pads its one value with None (data/presets_loader.py:62-70@28bf883); the None stays
    g.rms_granularity = tuple(None if v is None else float(v) * s["grain_rms_scale"] for v in g.rms_granularity)
    g.uniformity = tuple(None if u is None else min(max(float(u) + s["grain_uniformity_offset"], 0.0), 1.0)
                         for u in g.uniformity)
    assert p.settings.use_fast_stats is False
    return p
