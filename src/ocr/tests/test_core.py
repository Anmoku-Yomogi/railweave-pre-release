#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""独立 OCR 后端的非 Paddle 单元测试。

不加载 PaddleOCR / cv2，只验证文本还原、行结构、投票和模型路径回退。
真实推理请运行：
    python nimby_ocr.py --image <png> --repeat 1
"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

OCR_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(OCR_ROOT))

import nimby_ocr  # noqa: E402


class CoreTests(unittest.TestCase):
    def test_normalize_line_restores_spacing(self) -> None:
        self.assertEqual(
            nimby_ocr.normalize_line("06:29:00▶06:30:00 [1] 佐世保/Sasebo 6E"),
            "06:29:00 ▶ 06:30:00 [1] 佐世保/Sasebo 6E",
        )
        self.assertEqual(
            nimby_ocr.normalize_line("07:10:3407:29:00 [12] 大分/Oita 1W"),
            "07:10:34 07:29:00 [12] 大分/Oita 1W",
        )

    def test_build_lines_keeps_boxes_and_scores(self) -> None:
        items = [
            ("06:29:00 ▶ 06:30:00 [1] 佐世保/Sasebo 6E", (10, 20, 500, 40), 0.91),
            ("06:35:50 ▶ 06:37:50 [2] 早岐/Haiki 6S", (10, 50, 500, 70), 0.88),
        ]
        lines = nimby_ocr.build_lines(items)
        self.assertEqual(len(lines), 2)
        self.assertEqual(lines[0]["box"], [10.0, 20.0, 500.0, 40.0])
        self.assertAlmostEqual(lines[0]["score"], 0.91)
        self.assertIn("raw_text", lines[0])
        self.assertLess(lines[0]["y"], lines[1]["y"])

    def test_raw_only_does_not_group(self) -> None:
        items = [
            ("06:29:00", (10, 20, 100, 40), 0.9),
            ("▶ 06:30:00", (110, 20, 220, 40), 0.9),
        ]
        lines = nimby_ocr.build_lines(items, group=False)
        self.assertEqual(len(lines), 2)
        self.assertEqual(lines[0]["text"], "06:29:00")

    def test_vote_lines_keeps_candidates(self) -> None:
        pass1 = [
            {"text": "A", "raw_text": "A", "score": 0.8, "y": 10.0, "height": 10.0},
            {"text": "B", "raw_text": "B", "score": 0.7, "y": 30.0, "height": 10.0},
        ]
        pass2 = [
            {"text": "A", "raw_text": "A", "score": 0.9, "y": 10.5, "height": 10.0},
            {"text": "C", "raw_text": "C", "score": 0.6, "y": 30.5, "height": 10.0},
        ]
        rows = nimby_ocr.vote_lines([pass1, pass2])
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["text"], "A")
        self.assertGreaterEqual(len(rows[0]["candidates"]), 1)
        self.assertEqual(rows[0]["votes"], 2)

    def test_models_fall_back_to_sibling_project(self) -> None:
        models = nimby_ocr.default_models_dir()
        self.assertTrue(models.exists(), models)
        self.assertTrue(
            (models / "det").exists() or (models / "rec").exists(), models
        )


if __name__ == "__main__":
    unittest.main()
