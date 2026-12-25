# Third-party notices

The [MIT License](LICENSE) covers the obs-smartcam source code. It does **not** cover the pretrained
models and libraries below, which keep their own terms.

> **Not cleared for commercial use.** The default face model is limited by its authors to
> non-commercial research, and every release binary embeds it, even if you select another model.

## Pretrained models (`models/`, embedded in release binaries)

| Files | Source | Terms |
|---|---|---|
| `scrfd_10g_kps`, `scrfd_2.5g_kps` | [InsightFace SCRFD](https://github.com/deepinsight/insightface/tree/master/detection/scrfd), via [ncnn-android-scrfd](https://github.com/nihui/ncnn-android-scrfd) | InsightFace's code is MIT, but its [model zoo](https://github.com/deepinsight/insightface/blob/master/model_zoo/README.md) makes **all models available for non-commercial research purposes only** |
| `RetinaFace_mobile320` | [Pytorch_Retinaface](https://github.com/biubug6/Pytorch_Retinaface) | Code is MIT. Terms of this converted weight file: **not confirmed** |
| `palm_full`, `hand_full` | [MediaPipe Hands](https://ai.google.dev/edge/mediapipe/solutions/vision/hand_landmarker), via [ncnn-Android-mediapipe_hand](https://github.com/FeiGeChuanShu/ncnn-Android-mediapipe_hand) | MediaPipe is Apache-2.0. Terms of these converted files: **not confirmed** |
| `enet_b0_8_best_vgaf`, `mbf_va_mtl` | [EmotiEffLib](https://github.com/sb-ai-lab/EmotiEffLib) | Library is Apache-2.0. Trained on AffectNet, whose terms may also apply to the weights: **not confirmed** |
| `pphumanseg` | [PP-HumanSeg](https://github.com/PaddlePaddle/PaddleSeg/tree/release/2.9/contrib/PP-HumanSeg), via [OpenCV Zoo](https://github.com/opencv/opencv_zoo/tree/main/models/human_segmentation_pphumanseg), converted to ncnn | Apache-2.0 |

### Optional, not included

`scripts/fetch-rvm.sh` downloads [Robust Video Matting](https://github.com/PeterL1n/RobustVideoMatting) for
`--remove-background`, [converted to ncnn](https://github.com/JiPaix/webcam-blur/releases/tag/ncnn-models-1). It is **GPL-3.0**
and therefore not part of the source code or the release binaries. Those terms apply if you pass it on.

## Libraries

| Library | Use | License |
|---|---|---|
| [ncnn](https://github.com/Tencent/ncnn) and its bundled glslang | Inference | BSD-3-Clause and others, see its `LICENSE.txt` |
| [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo) | JPEG | IJG, BSD-3-Clause and zlib |
| [AMD FidelityFX FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) | The `--enhance` sharpening filter is adapted from its RCAS pass | MIT, © Advanced Micro Devices, Inc. |
