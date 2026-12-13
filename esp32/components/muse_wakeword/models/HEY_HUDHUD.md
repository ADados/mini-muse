# Hey Hudhud wake word model

`hey_hudhud.pte` is the wake word model the firmware embeds when Kconfig
`MUSE_WAKEWORD_MODEL_HEY_HUDHUD` is set (the Waveshare ESP32-S3 AI Smart
Speaker overlay, `devices/sdkconfig.muse-waveshare-s3-audio`, sets it).
`hey_hudhud.json` records its contract, evaluation and cutoffs.
`training/hey_hudhud/` at the repository root rebuilds it.

## The model

- **Wake phrase:** "Hey Hudhud", said "hey hood-hood" (Arabic هدهد).
- **Architecture:** identical to `hey_muse.pte`: microWakeWord's streaming
  MixedNet (24-filter first convolution, kernel 5, stride 3; MixConv blocks
  with kernels 5; 7 and 11; 9 and 15; 23; 32 pointwise filters each; 17
  final frames into one sigmoid unit), 11,089 parameters. Trained in
  PyTorch (`training/hey_hudhud/model.py`).
- **Contract:** the same as `ww_model.h`: int8 input `[1, 40, 3, 1]` at
  scale 26/255 and zero point -128, six int8 streaming states with the same
  shapes (2,160 bytes) whose outputs keep their inputs' quantization, and a
  probability at scale 1/256 and zero point -128. So the runner, front end
  and detector are unchanged; only the file and the cutoffs differ.
- **Export:** PT2E int8 with ExecuTorch's `EspNNQuantizer` and graph I/O
  quantized before partitioning: one ESP-NN delegate call, no CPU
  operators, graph inputs and outputs not memory planned. ExecuTorch
  1.6.0.dev20261112, the firmware's `pytorch/executorch` component.
  40,916 bytes.
- **Checked against the firmware's runner:** the host build of
  `ww_runner_espnn.cpp` (ExecuTorch + ESP-NN C kernels + microfrontend, from
  the pinned registry components) gives the same probabilities as the
  PyTorch int8 model to within 1/32 (87 to 93% of inferences identical,
  `training/hey_hudhud/parity.py`); detections agreed on all 80 held-out
  clips checked.

## Measured accuracy

Positives are **synthetic speech only**: 1,280 clips from Piper voices that
were held out of training (`en_US-ryan-high`, `en_GB-semaine-medium`,
`ar_JO-kareem-low`), with room reverb, noise, babble and speech levels from
-55 to -18 dBFS. A hit is a detection between 150 ms before and 600 ms after
the phrase ends. False wakes are counted on 15.0 hours of real far-field
dinner-party recordings (DiPCo and the CHiME-6 dev set) never used in
training. Real voices haven't been measured yet.

| Sensitivity | Cutoff | Wake words caught | False wakes per hour | Near misses accepted |
| --- | --- | --- | --- | --- |
| Low | 0.78 | 62.7% | 0.20 | 4.1% |
| Default | 0.73 | 65.5% | 0.47 | 4.9% |
| High | 0.50 | 76.1% | 1.47 | 7.7% |

Near misses are held-out voices saying phrases such as "hey hood", "hey
good good", "hey who would", "hey Hudson", "hey Huda" (and Arabic ones such
as هادي and هدى). For comparison, `hey_muse.pte` reports 73.9% at 0.38 false
wakes an hour on its own (different) test set.

The detector's 5-step mean (150 ms) and 2 s refractory are unchanged.

## Training data and tools

Everything ran locally on an Apple M4 Mac, with no accounts or API keys.
The model contains no recordings; these were used to train it.

- **Wake phrase, near misses and babble:** synthesized with
  [Piper](https://github.com/OHF-Voice/piper1-gpl) (GPL-3.0, tool only;
  nothing of it ships) and voices from
  [rhasspy/piper-voices](https://huggingface.co/rhasspy/piper-voices) (MIT):
  `en_US-libritts_r-medium` (LibriTTS-R, CC BY 4.0; 904 speakers),
  `en_GB-vctk-medium` (VCTK, CC BY 4.0), `en_US-arctic-medium` (CMU ARCTIC),
  `en_US-l2arctic-medium` (L2-ARCTIC, CC BY-NC 4.0, including
  Arabic-accented English speakers), `ar_JO-kareem-medium/low`,
  `fa_IR-amir-medium`, `fa_IR-gyro-medium`, `en_US-amy-medium`,
  `en_US-ryan-high`, `en_US-lessac-high`, `en_US-hfc_female-medium`,
  `en_US-hfc_male-medium`, `en_GB-alan-medium`,
  `en_GB-northern_english_male-medium` and `en_GB-semaine-medium`.
  English voices read the phrase from IPA (`heɪ hˈʊdhʊd` and variants);
  Arabic and Persian voices read هَايْ هُدْهُد and variants.
- **Non-wake audio:** [microWakeWord](https://github.com/kahrendt/microWakeWord)'s
  precomputed negative feature sets
  ([kahrendt/microwakeword](https://huggingface.co/datasets/kahrendt/microwakeword)):
  CHiME-6 dinner parties, VOiCES read speech, FMA music, FSD50K sounds and
  WHAM! noise; DiPCo and CHiME-6 dev held out for evaluation.
- **Augmentation:** MIT environmental impulse responses
  ([davidscripka/MIT_environmental_impulse_responses](https://huggingface.co/datasets/davidscripka/MIT_environmental_impulse_responses)),
  [ESC-50](https://github.com/karolpiczak/ESC-50) environmental sounds
  (CC BY-NC 3.0), Piper babble and colored noise.
- **Features:** [pymicro-features](https://github.com/rhasspy/pymicro-features),
  the same TensorFlow Lite Micro microfrontend the firmware runs.

Some sources (L2-ARCTIC, ESC-50) are non-commercial: this model is for
personal use on the owner's device.
