#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""NimbyRails 时刻表 OCR 底层识别服务 —— PaddleOCR 3.x 官方 OCR 产线

这是从 NimbyRailsOcr GUI 工程中剥离出来的独立 OCR 后端。它只负责：
  - 读取截图/游戏窗口；
  - 调用 PaddleOCR；
  - 多次识别、按行投票；
  - 通过 JSON Lines 协议返回原始文本、坐标、置信度和行序。

它不包含 Qt、车站匹配、线路拓扑或 .oud2 写入逻辑。GUI 通过：
    python nimby_ocr.py --serve --device cpu --models <models>
的 stdin/stdout JSON 协议使用它。

示例：
    python nimby_ocr.py --image timetable.png
    python nimby_ocr.py --serve --device gpu:0 --models D:/CODE/DSH/NimbyRailsOcr/models

模型目录结构：
    models/
      det/inference.json, inference.pdiparams, inference.yml
      rec/inference.json, inference.pdiparams, inference.yml

默认依次查找：
    1. 环境变量 NIMBY_OCR_MODELS
    2. <OCR根目录>/models
    3. <OCR根目录>/../NimbyRailsOcr/models
"""

from __future__ import annotations

import argparse
import contextlib
import ctypes
import json
import os
import re
import statistics
import sys
import time
from collections import Counter
from difflib import SequenceMatcher
from pathlib import Path

OCR_ROOT = Path(__file__).resolve().parent


def default_models_dir() -> Path:
    """按优先级找模型根目录，允许 OCR 目录独立部署。"""
    env_models = os.environ.get("NIMBY_OCR_MODELS", "").strip()
    if env_models:
        return Path(env_models)
    local = OCR_ROOT / "models"
    if (local / "det").exists() or (local / "rec").exists():
        return local
    sibling = OCR_ROOT.parent / "NimbyRailsOcr" / "models"
    if (sibling / "det").exists() or (sibling / "rec").exists():
        return sibling
    return local


# Paddle 在导入时会往 ~/.cache/paddle 写东西。统一把 HOME 指到 OCR 目录内。
CACHE_HOME = OCR_ROOT / ".cache-home"
CACHE_HOME.mkdir(parents=True, exist_ok=True)
os.environ["USERPROFILE"] = str(CACHE_HOME)
os.environ["HOME"] = str(CACHE_HOME)
# Paddle 的 oneDNN 后端在部分 PP-OCRv6 模型上会报 PIR 属性错误，默认关闭。
os.environ.setdefault("FLAGS_use_mkldnn", "0")


# ---------------------------------------------------------------------------
# 文本还原
# ---------------------------------------------------------------------------

def normalize_line(text: str) -> str:
    """把一行 OCR 文本规范成游戏界面上的排版。

    PP-OCRv6 的识别结果经常把空格吞掉，例如：
        06:29:00▶ 06:30:00 [1] 国東/Kunisaki 4S
        07:10:3407:29:00 [12] 大分/Oita 1W
    这里按界面规律补回空格；只改空白，不改字。
    """
    s = text.replace("：", ":").replace("　", " ")

    # 箭头/方块与时间之间
    s = re.sub(r"(?<=[0-9])(?=[▶►■])", " ", s)
    s = re.sub(r"(?<=[▶►■])(?=[0-9])", " ", s)

    # “周六 06:27:10: 开始路径”这种冒号后接中文
    s = re.sub(r":(?=[\u4e00-\u9fff])", ": ", s)

    # 两个时间粘在一起（最后一个停站前的 ■ 没识别出来时会出现）
    s = re.sub(r"(\d{2}:\d{2}:\d{2})(?=\d{2}:\d{2}:\d{2})", r"\1 ", s)

    # 中文/日文后紧跟时间
    s = re.sub(r"(?<=[\u4e00-\u9fff])(?=\d{2}:)", " ", s)

    # “Kunisaki4S”“4S”这类字母与数字相邻
    s = re.sub(r"(?<=[A-Za-z])(?=\d)", " ", s)

    # 顶部列车信息行（不含时间）：补 “大分エクスプレス 1 / 223V / 运行 82”
    if not re.search(r"\d{2}:\d{2}", s):
        s = re.sub(r"(?<=[\u30a0-\u30ff])(?=\d)", " ", s)
        s = re.sub(r"(?<=[\u30a0-\u30ff])(?=[\u4e00-\u9fff])", " ", s)
        s = re.sub(r"(?<=[0-9A-Za-z])(?=/)", " ", s)
        s = re.sub(r"(?<=/)(?=[0-9A-Za-z\u4e00-\u9fff])", " ", s)
        s = re.sub(r"(?<=[\u4e00-\u9fff])(?=\d)", " ", s)

    return re.sub(r"[ \t]+", " ", s).strip()


def build_lines(items, normalize: bool = True, group: bool = True):
    """把一次识别的 items 组织成带位置/置信度的行。

    items: [(text, (x1, y1, x2, y2), score), ...]
    返回: [{"text", "score", "y", "height"}, ...]
    """
    items = [it for it in items if it[0].strip()]
    if not items:
        return []

    heights = [max(1.0, it[1][3] - it[1][1]) for it in items]
    median_height = statistics.median(heights)

    # --raw-only：每个识别框单独一行，不合并。
    if not group:
        lines = []
        for text, box, score in items:
            line = normalize_line(text) if normalize else text.strip()
            if not line:
                continue
            lines.append(
                {
                    "text": line,
                    "raw_text": text.strip(),
                    "score": float(score),
                    "y": (box[1] + box[3]) * 0.5,
                    "height": max(1.0, box[3] - box[1]),
                    "box": [float(box[0]), float(box[1]), float(box[2]), float(box[3])],
                }
            )
        lines.sort(key=lambda line: line["y"])
        return lines

    row_tolerance = max(2.0, median_height * 0.5)
    items.sort(key=lambda it: ((it[1][1] + it[1][3]) * 0.5, it[1][0]))

    rows = []
    for item in items:
        center_y = (item[1][1] + item[1][3]) * 0.5
        if not rows or abs(center_y - rows[-1]["cy"]) > row_tolerance:
            rows.append({"cy": center_y, "items": [item]})
        else:
            row = rows[-1]
            row["items"].append(item)
            row["cy"] = sum((it[1][1] + it[1][3]) * 0.5 for it in row["items"]) / len(
                row["items"]
            )

    lines = []
    for row in rows:
        row["items"].sort(key=lambda it: it[1][0])
        line = ""
        previous_right = None
        scores = []
        x1 = y1 = None
        x2 = y2 = None
        for text, box, score in row["items"]:
            text = text.strip()
            if not text:
                continue
            if line and previous_right is not None:
                gap = box[0] - previous_right
                if gap >= max(2.0, median_height * 0.25):
                    line += " "
            line += text
            previous_right = box[2] if previous_right is None else max(previous_right, box[2])
            scores.append(float(score))
            x1 = box[0] if x1 is None else min(x1, box[0])
            y1 = box[1] if y1 is None else min(y1, box[1])
            x2 = box[2] if x2 is None else max(x2, box[2])
            y2 = box[3] if y2 is None else max(y2, box[3])
        raw_line = line.strip()
        line = normalize_line(line) if normalize else raw_line
        if line:
            lines.append(
                {
                    "text": line,
                    "raw_text": raw_line,
                    "score": sum(scores) / len(scores) if scores else 0.0,
                    "y": row["cy"],
                    "height": median_height,
                    "box": [
                        float(x1 if x1 is not None else 0.0),
                        float(y1 if y1 is not None else 0.0),
                        float(x2 if x2 is not None else 0.0),
                        float(y2 if y2 is not None else 0.0),
                    ],
                }
            )

    return lines


def build_text(items, normalize: bool = True, group: bool = True) -> str:
    lines = build_lines(items, normalize=normalize, group=group)
    return "".join(line["text"] + "\n" for line in lines)


def make_variants(image, count: int):
    """生成 count 张轻微扰动的图像用于多次识别。

    同一张图、同一模型重复推理结果是完全一致的，必须引入轻微差异，
    模型才会在不同 pass 里给出不同候选（例如 Kitsuki / Kisuki）。
    扰动包括缩放重采样、亮度、锐度、噪声和 JPEG 质量，不改变尺寸和排版。
    """
    if count <= 1:
        return [(image, (1.0, 0.0, 0.0))]

    import cv2
    import numpy as np

    variants = [(image, (1.0, 0.0, 0.0))]
    for index in range(1, count):
        img = image.copy()
        height, width = img.shape[:2]

        # 几何扰动：先放大/缩小再重采样回原尺寸，不裁掉边缘内容。
        # 这样文字的抗锯齿和像素落点会变化，但排版和坐标保持不变。
        if index % 2:
            upscaled = cv2.resize(img, None, fx=2.0, fy=2.0, interpolation=cv2.INTER_CUBIC)
            img = cv2.resize(upscaled, (width, height), interpolation=cv2.INTER_AREA)
        else:
            downscaled = cv2.resize(img, None, fx=0.75, fy=0.75, interpolation=cv2.INTER_AREA)
            img = cv2.resize(downscaled, (width, height), interpolation=cv2.INTER_CUBIC)

        # 亮度/对比度
        alpha = 1.0 + (0.04 if index % 2 else -0.035)
        beta = 4 if index % 2 else -4
        img = cv2.convertScaleAbs(img, alpha=alpha, beta=beta)

        # 模糊 / 锐化交替，逼近不同渲染/压缩条件
        if index % 3 == 0:
            img = cv2.GaussianBlur(img, (3, 3), 0)
        elif index % 3 == 1:
            blur = cv2.GaussianBlur(img, (0, 0), 1.0)
            img = cv2.addWeighted(img, 1.4, blur, -0.4, 0)

        # 轻微高斯噪声
        rng = np.random.default_rng(20261108 + index)
        noise = rng.normal(0.0, 2.5, img.shape).astype(np.int16)
        img = np.clip(img.astype(np.int16) + noise, 0, 255).astype(np.uint8)

        # JPEG 压缩
        quality = (92, 85, 96, 88)[index % 4]
        ok, buffer = cv2.imencode(".jpg", img, [int(cv2.IMWRITE_JPEG_QUALITY), quality])
        if ok:
            img = cv2.imdecode(buffer, cv2.IMREAD_COLOR)

        if img.shape[:2] != image.shape[:2]:
            img = cv2.resize(img, (image.shape[1], image.shape[0]))
        variants.append((img, (1.0, 0.0, 0.0)))

    return variants


def remap_items(items, transform):
    """把扰动图上的检测框映射回原图坐标，保证多次识别的行能对齐。"""
    scale, origin_x, origin_y = transform
    if abs(scale - 1.0) < 1e-9 and abs(origin_x) < 1e-9 and abs(origin_y) < 1e-9:
        return items
    mapped = []
    for text, box, score in items:
        mapped.append(
            (
                text,
                (
                    (box[0] - origin_x) / scale,
                    (box[1] - origin_y) / scale,
                    (box[2] - origin_x) / scale,
                    (box[3] - origin_y) / scale,
                ),
                score,
            )
        )
    return mapped


def choose_vote(candidates):
    """对同一行的多个候选做投票。

    candidates: [{"text", "score", ...}, ...]
    规则：
      1. 先按完整字符串计数，出现次数最多的胜出；
      2. 次数打平时，用字符串相似度找“中心候选”（medoid），
         并以平均置信度做最终 tie-break。
    返回 (winner_text, details)
    """
    if not candidates:
        return "", []

    counts = Counter(item["text"] for item in candidates)
    scores = {}
    for item in candidates:
        scores.setdefault(item["text"], []).append(item["score"])

    details = [
        (text, count, sum(scores[text]) / len(scores[text]))
        for text, count in counts.most_common()
    ]

    best_count = max(counts.values())
    exact_winners = [text for text, count in counts.items() if count == best_count]
    if len(exact_winners) == 1:
        return exact_winners[0], details

    # 次数相同：选与其他候选整体最相似的那个，避免选到离群结果。
    unique_texts = list(counts)
    support = {}
    for left in unique_texts:
        total = 0.0
        for right in unique_texts:
            ratio = SequenceMatcher(None, left, right).ratio()
            total += counts[right] * ratio
        support[left] = total
    winner = max(
        unique_texts,
        key=lambda text: (support[text], counts[text], sum(scores[text]) / len(scores[text])),
    )
    return winner, details


def vote_lines(passes):
    """跨多次识别按 y 位置对齐行，再逐行投票。"""
    all_lines = [line for lines in passes for line in lines]
    if not all_lines:
        return [], []

    median_height = statistics.median(line["height"] for line in all_lines)
    tolerance = max(4.0, median_height * 0.5)

    all_lines.sort(key=lambda line: line["y"])
    clusters = []
    for line in all_lines:
        if not clusters or abs(line["y"] - clusters[-1]["y"]) > tolerance:
            clusters.append({"y": line["y"], "lines": [line]})
        else:
            cluster = clusters[-1]
            cluster["lines"].append(line)
            cluster["y"] = sum(item["y"] for item in cluster["lines"]) / len(cluster["lines"])

    results = []
    for cluster in clusters:
        winner, details = choose_vote(cluster["lines"])
        boxes = [line.get("box") for line in cluster["lines"] if line.get("box")]
        box = [0.0, 0.0, 0.0, 0.0]
        if boxes:
            box = [
                min(item[0] for item in boxes),
                min(item[1] for item in boxes),
                max(item[2] for item in boxes),
                max(item[3] for item in boxes),
            ]
        winner_lines = [line for line in cluster["lines"] if line["text"] == winner]
        raw_text = winner_lines[0].get("raw_text", winner) if winner_lines else winner
        score = (
            sum(line["score"] for line in winner_lines) / len(winner_lines)
            if winner_lines
            else 0.0
        )
        results.append(
            {
                "text": winner,
                "raw_text": raw_text,
                "score": score,
                "y": cluster["y"],
                "box": box,
                "details": details,
                "candidates": [
                    {"text": text, "votes": count, "score": avg_score}
                    for text, count, avg_score in details
                ],
                "votes": len(cluster["lines"]),
            }
        )
    return results


# ---------------------------------------------------------------------------
# 图片 / 窗口输入
# ---------------------------------------------------------------------------

def load_image(path: str):
    import cv2
    import numpy as np

    data = np.fromfile(path, dtype=np.uint8)
    image = cv2.imdecode(data, cv2.IMREAD_COLOR)
    if image is None:
        raise RuntimeError(f"无法读取图片：{path}")
    return image


def capture_window(title_substring: str):
    """截取标题包含指定子串的窗口客户区（Windows）。"""
    if sys.platform != "win32":
        raise RuntimeError("--window 仅支持 Windows，请改用 --image")

    from PIL import ImageGrab
    import cv2
    import numpy as np

    user32 = ctypes.windll.user32
    user32.SetProcessDPIAware()

    class RECT(ctypes.Structure):
        _fields_ = [
            ("left", ctypes.c_long),
            ("top", ctypes.c_long),
            ("right", ctypes.c_long),
            ("bottom", ctypes.c_long),
        ]

    class POINT(ctypes.Structure):
        _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]

    WNDENUMPROC = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)

    needle = title_substring.lower()
    best = {"hwnd": None, "area": 0, "title": ""}

    def callback(hwnd, _lparam):
        length = user32.GetWindowTextLengthW(hwnd)
        if length <= 0:
            return True
        buffer = ctypes.create_unicode_buffer(length + 1)
        user32.GetWindowTextW(hwnd, buffer, length + 1)
        title = buffer.value
        if needle not in title.lower():
            return True
        if not user32.IsWindowVisible(hwnd) or user32.IsIconic(hwnd):
            return True
        rect = RECT()
        if not user32.GetClientRect(hwnd, ctypes.byref(rect)):
            return True
        area = (rect.right - rect.left) * (rect.bottom - rect.top)
        if area > best["area"]:
            best.update(hwnd=hwnd, area=area, title=title)
        return True

    user32.EnumWindows(WNDENUMPROC(callback), 0)
    if best["hwnd"] is None:
        raise RuntimeError(f'没有找到标题包含 "{title_substring}" 的可见窗口')

    hwnd = best["hwnd"]
    rect = RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rect))
    origin = POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(origin))
    width = rect.right - rect.left
    height = rect.bottom - rect.top
    if width <= 0 or height <= 0:
        raise RuntimeError("窗口客户区尺寸为 0")

    image = ImageGrab.grab(
        bbox=(origin.x, origin.y, origin.x + width, origin.y + height),
        all_screens=True,
    )
    rgb = np.array(image)
    return cv2.cvtColor(rgb, cv2.COLOR_RGB2BGR)


# ---------------------------------------------------------------------------
# PaddleOCR 3.x 产线
# ---------------------------------------------------------------------------

def create_ocr(args):
    from paddleocr import PaddleOCR

    models_root = Path(args.models) if args.models else default_models_dir()
    det_dir = Path(args.det_model_dir) if args.det_model_dir else models_root / "det"
    rec_dir = Path(args.rec_model_dir) if args.rec_model_dir else models_root / "rec"
    if not (det_dir / "inference.json").exists() and not (det_dir / "inference.pdmodel").exists():
        raise RuntimeError(f"检测模型目录不完整：{det_dir}")
    if not (rec_dir / "inference.json").exists() and not (rec_dir / "inference.pdmodel").exists():
        raise RuntimeError(f"识别模型目录不完整：{rec_dir}")

    kwargs = dict(
        text_detection_model_name=args.det_model_name,
        text_recognition_model_name=args.rec_model_name,
        text_detection_model_dir=str(det_dir),
        text_recognition_model_dir=str(rec_dir),
        use_doc_orientation_classify=False,
        use_doc_unwarping=False,
        use_textline_orientation=False,
        text_det_limit_side_len=args.det_limit,
        text_det_limit_type="max",
        text_det_thresh=args.det_thresh,
        text_det_box_thresh=args.box_thresh,
        text_det_unclip_ratio=args.unclip,
        device=args.device,
        cpu_threads=args.threads,
        # 重要：Paddle 3.3 + PP-OCRv6 在 oneDNN 下会报 PIR 属性错误，必须关掉。
        enable_mkldnn=False,
    )
    # PaddleOCR 初始化时会往 stdout 打日志；重定向到 stderr，保证 stdout 只有文本。
    with contextlib.redirect_stdout(sys.stderr):
        ocr = PaddleOCR(**kwargs)
    return ocr


def run_ocr(ocr, image, args):
    with contextlib.redirect_stdout(sys.stderr):
        results = ocr.predict(input=image, text_rec_score_thresh=args.min_score)

    items = []
    for result in results:
        data = getattr(result, "json", None)
        if callable(data):
            data = data()
        if isinstance(data, dict):
            data = data.get("res", data)
        if not isinstance(data, dict):
            continue

        texts = data.get("rec_texts") or []
        scores = data.get("rec_scores") or []
        boxes = data.get("rec_boxes")
        if boxes is None:
            boxes = data.get("rec_polys") or []
        for index, text in enumerate(texts):
            score = float(scores[index]) if index < len(scores) else 1.0
            if score < args.min_score:
                continue
            box = boxes[index] if index < len(boxes) else [0, 0, 0, 0]
            box = list(map(float, box))
            if len(box) == 4:
                x1, y1, x2, y2 = box
            else:
                xs = [float(p[0]) for p in box]
                ys = [float(p[1]) for p in box]
                x1, y1, x2, y2 = min(xs), min(ys), max(xs), max(ys)
            items.append((str(text), (x1, y1, x2, y2), score))
    return items


def _send_message(payload):
    """向 GUI 发送一行 JSON（stdout 只允许 JSON）。"""
    sys.stdout.write(json.dumps(payload, ensure_ascii=False) + "\n")
    sys.stdout.flush()


def _prepare_serve_image(request):
    """复用 CLI 的图片读取/裁剪/放大逻辑。"""
    import cv2

    image = load_image(request["image"])
    crop = request.get("crop")
    if crop:
        x, y, w, h = (int(v) for v in crop)
        image = image[y : y + h, x : x + w]
        if image.size == 0:
            raise RuntimeError("--crop 区域与图片没有交集")

    upscale = float(request.get("upscale", 1.0))
    if abs(upscale - 1.0) > 1e-6:
        image = cv2.resize(
            image, None, fx=upscale, fy=upscale, interpolation=cv2.INTER_CUBIC
        )
    return image


def serve(args) -> int:
    """常驻模式：模型只加载一次，后续请求复用同一个 OCR 引擎。

    启动后先输出 {"type":"ready"}；之后逐行读取 stdin 的 JSON 请求，
    每行返回一个 JSON 响应。Paddle 的日志全部走 stderr，不会污染协议。
    """
    try:
        if args.device.lower().startswith("gpu"):
            import paddle

            if (
                not paddle.device.is_compiled_with_cuda()
                or paddle.device.cuda.device_count() < 1
            ):
                _send_message(
                    {
                        "type": "error",
                        "error": (
                            "当前安装的是 CPU 版 paddlepaddle，未编译 CUDA，"
                            "无法使用 GPU。请安装 paddlepaddle-gpu 并配置 "
                            "CUDA/cuDNN，或取消 GPU 加速。"
                        ),
                    }
                )
                return 1
        ocr = create_ocr(args)
    except Exception as exc:  # noqa: BLE001
        _send_message({"type": "error", "error": str(exc)})
        return 1

    _send_message({"type": "ready", "device": args.device})

    for raw_line in sys.stdin:
        line = raw_line.strip()
        if not line:
            continue
        request_id = None
        try:
            request = json.loads(line)
            request_id = request.get("id")
            image = _prepare_serve_image(request)
            repeat = max(1, min(9, int(request.get("repeat", 3))))
            raw_only = bool(request.get("raw_only", False))

            started = time.perf_counter()
            passes = []
            for variant, transform in make_variants(image, repeat):
                items = remap_items(run_ocr(ocr, variant, args), transform)
                passes.append(
                    build_lines(items, normalize=not raw_only, group=not raw_only)
                )

            if repeat > 1:
                rows = vote_lines(passes)
            else:
                rows = passes[0] if passes else []
            text = "".join(row["text"] + "\n" for row in rows)

            _send_message(
                {
                    "id": request_id,
                    "ok": True,
                    "text": text,
                    # 保留逐行结构：文字、坐标、置信度、原始行序。
                    # text 继续保留，兼容旧的复制/保存路径。
                    "lines": rows,
                    "line_count": len(rows),
                    "seconds": round(time.perf_counter() - started, 2),
                }
            )
        except Exception as exc:  # noqa: BLE001
            _send_message({"id": request_id, "ok": False, "error": str(exc)})

    return 0


def parse_crop(value: str):
    parts = [p.strip() for p in value.split(",")]
    if len(parts) != 4:
        raise argparse.ArgumentTypeError("--crop 格式应为 x,y,w,h")
    try:
        return tuple(int(p) for p in parts)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("--crop 需要四个整数") from exc


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="NimbyRails 时刻表 OCR：输出界面源文本（PaddleOCR 3.x）",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    source = parser.add_mutually_exclusive_group(required=False)
    source.add_argument("--image", help="输入图片路径")
    source.add_argument("--window", help="截取标题包含该子串的窗口（Windows）")
    parser.add_argument(
        "--serve",
        action="store_true",
        help="常驻模式：从 stdin 读取 JSON 请求，向 stdout 输出 JSON 结果（GUI 使用）",
    )

    parser.add_argument("--out", help="同时把文本写入文件（UTF-8）")
    parser.add_argument("--raw-only", action="store_true", help="每个识别框一行，不做空格规范化")
    parser.add_argument("--crop", type=parse_crop, help="只识别该区域：x,y,w,h")
    parser.add_argument("--upscale", type=float, default=1.0, help="识别前放大倍数")
    parser.add_argument("--min-score", type=float, default=0.5, help="丢弃低于该置信度的文本框")
    parser.add_argument(
        "--repeat",
        type=int,
        default=3,
        help="多次识别次数（1=关闭），结果逐行投票；建议 3~5",
    )
    parser.add_argument(
        "--vote-debug", action="store_true", help="把每次识别的候选和逐行投票明细打到 stderr"
    )

    parser.add_argument("--models", default=str(default_models_dir()), help="模型根目录")
    parser.add_argument("--det-model-dir", help="检测模型目录（默认 <models>/det）")
    parser.add_argument("--rec-model-dir", help="识别模型目录（默认 <models>/rec）")
    parser.add_argument("--det-model-name", default="PP-OCRv6_medium_det")
    parser.add_argument("--rec-model-name", default="PP-OCRv6_medium_rec")

    parser.add_argument("--det-limit", type=int, default=1600, help="检测输入最长边")
    parser.add_argument("--det-thresh", type=float, default=0.2, help="检测二值化阈值")
    parser.add_argument("--box-thresh", type=float, default=0.45, help="检测框得分阈值")
    parser.add_argument("--unclip", type=float, default=1.4, help="检测框外扩系数")
    parser.add_argument("--threads", type=int, default=8, help="CPU 线程数")
    parser.add_argument("--device", default="cpu", help="cpu 或 gpu:0")
    return parser


def main() -> int:
    # 某些启动方式（无控制台的窗口进程）下 sys.stdout/stderr 可能是 None，
    # 这里兜底成 devnull，避免 Paddle 写日志时抛 NoneType 异常。
    if sys.stdout is None:
        sys.stdout = open(os.devnull, "w", encoding="utf-8")
    if sys.stderr is None:
        sys.stderr = open(os.devnull, "w", encoding="utf-8")

    # 控制台/管道统一 UTF-8，避免 ▶/■/日文在 GBK 控制台下报错。
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace", newline="\n")
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

    parser = build_parser()
    args = parser.parse_args()
    if args.repeat < 1 or args.repeat > 9:
        parser.error("--repeat 需要在 1~9 之间")
    if not args.serve and args.raw_only and args.repeat > 1:
        print("提示：--raw-only 模式不做多次投票，按 1 次识别输出", file=sys.stderr)
        args.repeat = 1
    if args.models:
        if not args.det_model_dir:
            args.det_model_dir = str(Path(args.models) / "det")
        if not args.rec_model_dir:
            args.rec_model_dir = str(Path(args.models) / "rec")

    # GUI 常驻模式：模型只加载一次，之后循环处理 stdin 的请求。
    if args.serve:
        return serve(args)

    if not args.image and not args.window:
        parser.error("--image 或 --window 必须指定（--serve 模式除外）")

    import cv2

    if args.window:
        image = capture_window(args.window)
    else:
        image = load_image(args.image)

    if args.crop:
        x, y, w, h = args.crop
        image = image[y : y + h, x : x + w]
        if image.size == 0:
            raise RuntimeError("--crop 区域与图片没有交集")

    if args.upscale and abs(args.upscale - 1.0) > 1e-6:
        image = cv2.resize(
            image, None, fx=args.upscale, fy=args.upscale, interpolation=cv2.INTER_CUBIC
        )

    ocr = create_ocr(args)

    variants = make_variants(image, args.repeat)
    passes = []
    for index, (variant, transform) in enumerate(variants):
        items = remap_items(run_ocr(ocr, variant, args), transform)
        lines = build_lines(
            items,
            normalize=not args.raw_only,
            group=not args.raw_only,
        )
        passes.append(lines)
        if args.vote_debug:
            print(f"[pass {index + 1}/{len(variants)}] {len(lines)} 行", file=sys.stderr)

    if args.repeat > 1:
        voted = vote_lines(passes)
        text = "".join(row["text"] + "\n" for row in voted)
        disagreements = sum(1 for row in voted if len(row["details"]) > 1)
        if args.vote_debug:
            for row in voted:
                detail = " | ".join(
                    f"{text!r} x{count} ({score:.3f})" for text, count, score in row["details"]
                )
                print(f"y={row['y']:.1f} -> {row['text']!r}  [{detail}]", file=sys.stderr)
        else:
            print(
                f"多次识别 {args.repeat} 次，逐行投票完成（{disagreements} 行存在候选分歧）",
                file=sys.stderr,
            )
    else:
        lines = passes[0] if passes else []
        text = "".join(line["text"] + "\n" for line in lines)

    sys.stdout.write(text)
    sys.stdout.flush()

    if args.out:
        with open(args.out, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)

    print(
        f"完成：{args.repeat} 次识别，输出 {text.count(chr(10))} 行文本",
        file=sys.stderr,
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except BrokenPipeError:
        raise SystemExit(0)
    except Exception as exc:  # noqa: BLE001 - 命令行工具统一输出中文错误
        print(f"错误：{exc}", file=sys.stderr)
        raise SystemExit(1)
