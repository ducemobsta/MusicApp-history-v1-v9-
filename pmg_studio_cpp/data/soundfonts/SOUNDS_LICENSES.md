# Sounds supplied by the user, and what PMGLayer.sf2 is made of

The studio renders music with FluidSynth on a stack of SoundFonts:

1. **the main GM/GS SoundFont**: `Merged_GM_Soundbank.sf2` (489 presets), the user's own build, with the user's
   `Producer_GM_Drums.sf2` (the producer kits, 808 basses, brass shots and one-sample-per-key pads) riding on it as
   a layer. You add them yourself: on the phone, put them in Termux's `~/PMGStudio/soundfonts/` (in the Files
   app: Termux > PMGStudio > soundfonts, or the app's Music > Add SoundFont). They are not in the repository or
   the APK. `sf2_registry.json` names the merged bank as the studio's pack; their preset catalogs (from the user's
   `preset_manifest.csv` and `README_preset_map.txt`) are `studio/data/soundbanks/*.json`, built by
   `tools/build_soundbank_catalogs.py`. The sources of the samples inside them are the user's (AliceGM, FluidR3
   GPP, the Proteus 2 and module2 libraries, the producer packs); keep builds that contain them private, as below.
   **Backups**, in order, used only when the merged bank is missing (and reported as a substitute):
   `ColomboGMGS2_Vanilla.sf2` (Colombo GM/GS **Vanilla** V17.14, 895 presets, ~275 MB; copyright
   @Duwindu_Tharinda_Perera, licensed CC BY-SA 4.0; its preset list is indexed in
   `colombo_vanilla_sf2_manifest.json` by `build_colombo_manifest.py`), then the base Colombo v16.9
   (`ColomboGMGS2.sf2`, 891 presets, `colombo_sf2_manifest.json`).
2. **PMGLayer.sf2**: the studio's own layer, built from the files below by
   `python3 -m studio.sf2io build-layer --pmg native/pmg/PMG_DataCenter` (recipe: `studio/data/pmg_layer.json`).
   It rides in the studio kit, and so in the APK.

| In PMGLayer.sf2 | Source file / pack | Terms stated by the source |
|---|---|---|
| bank 50 program 0 "Nice Piano" | `RolandNicePiano.sf2` (SBAWE32, "Vienna Master", 2001) | none stated ("Copyright Information Not Present") |
| bank 50 program 2 "U20 E Grand" (transposed +12: the source sounds an octave low) | `U20_Electric_Grand.sf2` (SBAWE32, 1999) | none stated |
| bank 50 program 4 "Piano Rhodes" | `Rhodes3.sf2` (Air Jazz Music / Fabryz77, 2001) | "This sf2 must be distributed in your original zip archive" |
| bank 128 program 100 "Crunk Kit" | `samples/drums/crunk_drum_kit` (beatproduction.net) | royalty-free one-shots for productions |
| bank 128 program 101 "Toomp Kit" | `samples/drums/dj_toomp_drum_it` (producersbuzz.com) kicks and claps; hats, cymbals and percussion from the Crunk kit | "royalty free as stated and shared by our music production community" |
| bank 128 program 102 "Pharrell Kit" | `samples/drums/pharrell_sample_pack`; cymbals, rim, cowbell and clave from the Crunk kit | none stated in the pack |

**Use:** music the studio renders with these sounds is yours to use in your games, as with any instrument.

**Distribution:** PMGLayer.sf2 holds copies of the samples, so a studio APK or kit that contains it is
a redistribution of them. Keep such builds private. Before you publish an APK, build it without the layer
(remove `"layers"` from `sf2_registry.json`) or swap in sounds you are allowed to share. Rhodes3's author
allows distribution only in the original zip archive. Sample packs like these are normally licensed for
use in productions, not for passing on as samples.
