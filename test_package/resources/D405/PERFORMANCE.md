# stereo stereo performance
The default profile is `full`, with a 0..31 disparity search window for the D405 fixture.
All four profiles use a single stereo matcher implementation.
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
Full disparity, depth and confidence were byte-identical to the pre-optimization baseline on this fixture.
The core introduces no new C++ dependencies.
