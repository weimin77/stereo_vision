# D405 stereo matching on RV1106

The fixture selects `accuracy` by default. Both `accuracy` and `full` match the same
640×360 rectified Y8 pair over disparities 0..31 px and filter depth to 0.25–6.5 m.
The calibration, two five-path passes and left-right consistency check are unchanged.
The new profile measures horizontal and two diagonal intensity differences separately,
clips each gradient and sums the three Birchfield–Tomasi distances. It fits two lines
of equal and opposite slope around each cost minimum to reduce integer-disparity bias.
The two additional gradient channels for both views cost 12 bytes per pixel (2.64 MiB here).
The original `full` profile remains available for comparison.

## Paired measurement on the board

Results for the synchronized frame `20261208-161449` use floating-point pipeline depth
before PNG rounding. The test loads the D405 Z16 image only after both runs. Each unit
is 0.1 mm. Values 0 and 65535 are excluded. Of 160,367 valid reference pixels, 149,903
lie in the 70–500 mm evaluation band. The closest point is about 296 mm. The other
10,464 pixels are beyond 500 mm. These measurements describe agreement on the same
frame used for tuning. Physical accuracy and performance on other scenes remain unverified.

| Metric | full | accuracy |
|---|---:|---:|
| Near mean absolute error (mm) | 3.9061 | 3.4803 |
| Near RMSE (mm) | 5.9794 | 5.2881 |
| Near absolute error, 95th percentile (mm) | 11.6018 | 10.6613 |
| Near coverage | 86.52% | 86.81% |
| Within 5 mm / all near reference pixels | 63.49% | 66.84% |
| Near MAE over the same 127,818 pixels (mm) | 3.8199 | 3.4083 |
| Reference >500 mm, predicted ≤500 mm (pixels) | 925 | 208 |
| All-range MAE (mm) | 15.4339 | 10.3601 |
| Valid predictions on valid reference pixels | 135,018 | 137,383 |
| Valid predictions where reference is invalid | 7,264 | 7,057 |

Error statistics include finite predictions on valid reference pixels. Near coverage
counts any finite prediction at a near reference pixel. The 5 mm success rate counts
missing predictions as misses. The common-pixel row uses the intersection of both
prediction masks. The remaining all-range errors include distant background where
small disparity errors have a large depth impact.

Three alternating CLI runs per profile on the same ARMv7 NEON board, including the first run.
The match column excludes decoding, depth conversion and file output. Total time includes
the depth and disparity images and XYZ PCD/PLY files. Peak RSS covers the CLI process.

| Profile | Match times (ms) | Mean match (ms) | Mean total (ms) | Peak RSS (MiB) |
|---|---|---:|---:|---:|
| full | 4790.8, 4137.8, 4063.0 | 4330.5 | 5005.2 | 11.6 |
| accuracy | 4919.2, 4235.0, 4235.5 | 4463.2 | 5005.3 | 13.8 |

Each profile produced identical depth PNG hashes across its three board runs. Host
and board validity masks matched. Five `accuracy` pixels differed by 1 mm after PNG
rounding. See the [CLI instructions](../../../tools/stereo_cli/README.md) to reproduce
the floating-point comparison with `stereo_cli_d405_test` or `ctest -R stereo_cli_d405 -V`.

## Earlier standalone core measurements

`near`, `fast` and `ultra` restrict the search to 10..25 px, corresponding to approximately
0.233–0.582 m for this calibration before depth filtering. They may map out-of-range
objects to plausible near disparities; use only with validated scene/ROI constraints.
Fast and ultra use two horizontal right-view paths. Ultra also reduces smoothing and recovery
windows and disables plane refinement.

RV1106 standalone core benchmark (640x360, three repeats, mean):
| Profile | Match (ms) | MAE (mm) | Near coverage (%) | Peak RSS (MiB) |
|---|---:|---:|---:|---:|
| full | 4051.001 | 3.906 | 86.52 | 6.891 |
| near | 2997.919 | 3.928 | 86.80 | 6.898 |
| fast | 2555.304 | 3.959 | 85.24 | 6.891 |
| ultra | 1891.384 | 4.155 | 84.60 | 6.895 |

Timing excludes image decoding, file outputs and point-cloud generation. MAE and coverage
refer to reference depth in 70–500 mm on a single tuned frame; actual nearest reference depth
is about 296 mm. D405 output is a reference, not metrological ground truth.
The core introduces no new C++ dependencies.
