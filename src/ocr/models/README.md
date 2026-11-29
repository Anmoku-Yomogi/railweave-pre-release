# 模型目录说明

本目录已经放入了 **PP-OCRv6_medium** 的文本检测与文本识别推理模型：

```
models/
├── det/
│   ├── inference.json          # Paddle 3.x PIR 模型结构
│   ├── inference.pdiparams     # 权重
│   └── inference.yml           # 预处理/后处理参数（含字符表）
└── rec/
    ├── inference.json
    ├── inference.pdiparams
    └── inference.yml           # PostProcess.character_dict 就是识别字符表
```

`models/det` 和 `models/rec` 由 `D:\CODE\DSH\PaddleOcr` 中已安装的模块整理而来；
`tools/nimby_ocr.py` 通过 PaddleOCR 3.x 的本地模型参数加载它们：

```python
PaddleOCR(
    text_detection_model_name="PP-OCRv6_medium_det",
    text_recognition_model_name="PP-OCRv6_medium_rec",
    text_detection_model_dir="models/det",
    text_recognition_model_dir="models/rec",
    ...
)
```

## 为什么没有单独的字典 txt

PP-OCRv6 的识别字典直接写在 `rec/inference.yml` 的
`PostProcess.character_dict` 里，PaddleOCR 3.x 会自动读取，不需要
`ppocr_keys_v1.txt`。

## 替换模型

替换时保持同样的目录结构（`inference.json` / `inference.pdiparams` /
`inference.yml` 三件套），并把 `tools/nimby_ocr.py` 里的模型名改成新模型名，
或者启动时用：

```bat
NimbyRailsOcr.bat --image shot.png ^
  --det-model-name 新检测模型名 --det-model-dir models\det ^
  --rec-model-name 新识别模型名 --rec-model-dir models\rec
```

模型名必须与 `inference.yml` 第一行的 `Global.model_name` 一致，否则 PaddleOCR
会尝试联网下载同名模型。

## 许可证

模型来自 [PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR)，遵循其
Apache-2.0 许可；商用前请自行确认模型来源与许可条款。
