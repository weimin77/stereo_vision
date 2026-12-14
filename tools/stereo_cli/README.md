# Stereo CLI：RV1106 离线处理

本目录是可跟踪的 `stereo_vision` 命令行消费者。它读取左右图像、标定文件和 JSON 配置，通过库的公共接口生成视差图、深度图及可选点云，不负责采集相机图像。

## RV1106 交叉构建

需要 Conan 2、CMake、宿主机构建工具，以及 Luckfox SDK 的 `arm-rockchip830-linux-uclibcgnueabihf` 工具链。以下命令在仓库根目录执行，`RV1106_TOOLCHAIN_ROOT` 必须指向工具链根目录：

```bash
export RV1106_TOOLCHAIN_ROOT=/home/min/projects/luckfox-pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf

# 建立独立的目标库及 OpenCV 依赖；首次可能需要下载和编译依赖。
conan create . -pr:b=default -pr:h=profiles/rv1106.jinja \
  -c:h user.het:run_tests=False -c:a tools.build:jobs=4 \
  --build=missing -tf=""

# 使用相同 profile 和选项构建 CLI。
conan build tools/stereo_cli -pr:b=default -pr:h=profiles/rv1106.jinja \
  -c:h user.het:run_tests=False --build=never
```

目标程序为 `tools/stereo_cli/build/armv7hf/Release/stereo_cli`。启用 `BUILD_TESTING` 时还生成 `stereo_cli_synthetic_test`、`stereo_cli_rectify_test` 和 `stereo_cli_d405_test`，用于板端验证，不随 `cmake --install` 安装。

[profile](../../profiles/rv1106.jinja) 使用 ARMv7、Cortex-A7、NEON、硬浮点和 GCC 8；保留 OpenCV `core`、`imgproc`、`imgcodecs`、`calib3d` 及必要依赖，并保留 JPEG、PNG 和 TIFF 支持。编译器和 sysroot 路径参与 Conan 包身份，避免复用其他工具链的包。如果在同一路径替换工具链内容，应使用新的隔离 Conan 缓存或路径重新构建，不应假设旧缓存仍兼容。

本次验证的程序静态链接 OpenCV 和编解码依赖，但动态依赖板端的 uClibc、`libstdc++` 和 `libgcc`。其他固件即使架构相同，也需先核对动态加载器和运行库。

## 部署和运行

以下示例先创建一个**不存在**的板端目录；如该目录已有内容，`mkdir` 会失败，不会覆盖现有文件。将 `<board-address>` 替换为开发板地址，并通过 SSH 的正常交互方式认证。

```bash
BOARD='root@<board-address>'
ssh "$BOARD" 'umask 077; mkdir /workspace/stereo-vision-run'
tar -cf - \
  -C "$PWD/tools/stereo_cli/build/armv7hf/Release" stereo_cli \
  -C "$PWD/test_package" resources \
  | ssh "$BOARD" 'tar -xf - -C /workspace/stereo-vision-run'

ssh "$BOARD" '/workspace/stereo-vision-run/stereo_cli --demo \
  --resources /workspace/stereo-vision-run/resources \
  --out-dir /workspace/stereo-vision-run/output'
```

板端 BusyBox `tar` 在本次固件中不支持 `-z`；示例使用普通 tar 流。确认空间充足再部署，尤其不要把大数据默认放在占用内存的 `/tmp`。

处理自己的离线数据：

```bash
stereo_cli <left.png> <right.png> <config.json> --out-dir <output-directory>
```

配置中的标定相对路径优先相对于配置文件目录解析；图像路径由命令行显式指定。`--no-cloud` 可跳过点云。示例默认产生视差、深度的 16 位测量 PNG 和伪彩色 PNG，以及 PCD/PLY 点云。已有输出文件可能被同名结果替换，运行前应选择新的输出目录或前缀。

### D405 离线评测

进入含有 `stereo_cli`、`stereo_cli_d405_test` 和 D405 样例文件的目录。将 `stereo_config.json` 复制为 `full.json`，仅将副本顶层的 `profile` 改为 `full`。原文件使用 `accuracy`。

```sh
./stereo_cli ir_left_20261208-161449.png ir_right_20261208-161449.png stereo_config.json --out-dir accuracy
./stereo_cli_d405_test . full.json
```

评测程序先分别运行两套配置，随后读取同帧的 16 位参考深度。主机端可直接执行 `ctest -R stereo_cli_d405 -V`。详见[评测口径和板端数据](../../test_package/resources/D405/PERFORMANCE.md)。

### 局部匹配过滤

将 JSON 顶层的 `match_filter_window` 设为不超过校正图像宽高的奇数（至少为 3），可在左右一致性检查后启用过滤。默认值为 `0`。过滤使用未经 CLAHE 增强的校正灰度图。

- `match_min_texture` 设定左右局部灰度标准差的下限，单位为 8 位灰度级，默认 `1.0`。
- `match_min_correlation` 设定左右局部零均值归一化相关性的下限，取值范围为 `[-1, 1]`，默认 `0.1`。

提高阈值会去掉更多视差点，也可能使低纹理表面出现空洞。被拒绝的视差随后产生无效深度，默认点云导出会省略这些点。

JSON 的 `depth.min_component_pixels` 可在深度范围裁剪后删除小块孤立区域，默认 `0` 表示关闭。
`depth.component_max_disparity_delta_px` 指定相邻像素归为同一区域时允许的最大视差差值，默认 `0.25` px。

## RV1106 的 320×240 快速配置

[`sgbm_rv1106_320.json`](../../test_package/resources/sgbm_rv1106_320.json) 是随烤箱样例提供的可选配置，不改变库的默认配置。它将 640×480 输入校正为 320×240，保持左右双向 SGBM 及一致性检查，并关闭 padding。示例仍使用原始 640×480 图像对应的标定，由校正步骤生成缩小后的投影几何：

```bash
stereo_cli resources/left_on.png resources/right_on.png \
  resources/sgbm_rv1106_320.json --out-dir output320 --no-cloud
```

配置中的标定路径与工作距离是烤箱样例专用的；处理其他图像时须使用其自身的标定和实际工作距离。320×240 输出的细节少于 640×480；关闭 padding 会减少边缘有效匹配。要求更高覆盖时，可将 `padding` 设回 `true`，但运行时间会增加。深度测量仍为米，16 位深度 PNG 仍为毫米。

### 2026-11-23 优化后板端测量

在同一 Luckfox Pico Pro Max 上，输入为 640×480 烤箱样例，输出为 320×240，`3way` 模式、视差窗口 `16 + 48`、`padding=false`。以下是 20 次独立进程运行，`run` 从校正开始到深度及运行报告统计结束，不包括图像读取、写文件和点云生成；P95 采用最近秩法。测试前后板端 1 分钟系统负载约为 10，结果并非空闲系统下的性能保证。

| 指标 | 结果 |
|---|---:|
| 算法 `run` 中位数 / P95 / 最大值 | 541.5 / 1027.0 / 1037.7 ms |
| 算法 `run` 不超过 1 秒 | 16 / 20 次 |
| 校正中位数 | 92.3 ms |
| 匹配中位数 | 424.4 ms |
| 深度换算中位数 | 3.6 ms |
| 进程峰值常驻内存 | 12.0 MiB |
| 有效视差比例 / 深度中位数 | 64.3% / 0.116 m |

该样例关闭 padding 后的有效率为 64.3%；同样的 320×240 双向匹配、开启 padding 时为 79.3%。以前的 640×480 默认配置有效率为 74.8%。在 320×240 无 padding 结果与旧 640×480 结果的共同有效区域，按原图 `(2x, 2y)` 最近像素对齐比较了 46774 个深度值：绝对差中位数 0 mm、P95 2 mm，约 0.48% 超过 5 mm。此比较使用毫米 PNG，且旧结果不是逐像素真值，不能代替真实场景精度验收。

板端和宿主机运行该 320×240 配置得到的四张图及两个点云文件逐字节一致。未指定实际深度精度目标，因此以上结果仅作为速度和质量基线；不能保证每次运行都在 1 秒以内。

经用户授权，优化版已部署到板端 `/workspace/stereo-vision-320`，保留了 `resources/`、`output/` 和 `run.log`；原 `/workspace/stereo-vision` 未被覆盖。

## 宿主机测试

```bash
conan create . -pr:b=default -pr:h=default \
  -c:h user.het:run_tests=False --build=missing -tf=""
conan build tools/stereo_cli -pr:b=default -pr:h=default \
  -c:h user.het:run_tests=False --build=never
ctest --test-dir tools/stereo_cli/build/host/Release --output-on-failure
```

测试覆盖离线场景、16 位输出和点云数量及长度、已知平移合成场景、校正和无效配置。交叉构建不会在宿主机上自动执行 ARM 程序。

## 2026-11-23 板端验证

在 Luckfox Pico Pro Max、Buildroot/uClibc、640×480 烤箱样例和 `3way` 模式下，视差窗口为 `32 + 96`：

| 指标 | 两次独立进程运行 |
|---|---|
| 有效视差比例 | 74.8% |
| 视差 / 深度中位数 | 74.44 px / 0.113 m |
| 点云数量 | 229653 点 |
| 校正 | 561.4 / 328.7 ms |
| SGBM 匹配 | 9039.1 / 8937.8 ms |
| 深度换算 | 16.6 / 16.5 ms |
| 单次点云构建 | 32.5 / 32.6 ms |
| 总耗时（含加载和写出） | 10.60 / 10.16 s |
| 进程峰值常驻内存 | 23.2 / 23.2 MiB |

`write` 阶段包括测量图、伪彩色图及 PCD/PLY 写出；两个点云文件各自会重新构建点云，上表的单次构建时间是另一次缓存点云的构建测量。两次是独立进程运行，并非同一流水线实例的重复帧测试。

板端合成场景得到 20 px 视差、2.5 m 深度，符合测试容差。板端和宿主机的校正图及有效掩膜校验值一致；六个样例输出文件逐字节一致。这仅验证上述场景和固件，不代表所有真实图像或其他固件的精度、性能已达标。

临时测试目录已清理；随后经用户授权，已将程序及样例部署到板端 `/workspace/stereo-vision`。该目录下的 `run.log` 和 `output/` 保留了部署后的样例运行结果；板端系统配置未修改。
