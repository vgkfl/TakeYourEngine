#!/usr/bin/env python3
"""Summarize preserved paired CSVs; optionally render standalone figures."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import statistics


def render_figures(root, summary):
    from reportlab.graphics import renderSVG
    from reportlab.graphics.charts.barcharts import VerticalBarChart
    from reportlab.graphics.shapes import Drawing, Line, Polygon, Rect, String
    from reportlab.lib.colors import HexColor
    colors = [HexColor(c) for c in ("#8892a6", "#447bcc", "#9460c9")]
    drawing = Drawing(1200, 420)
    drawing.add(Rect(0, 0, 1200, 420, fillColor=HexColor("#ffffff"), strokeColor=None))
    drawing.add(String(600, 390, "Apple M5 Pro | Release | 1280 x 720 | 101 instances | 3 x 600 frames",
                       textAnchor="middle", fontSize=16))
    for panel, (key, title) in enumerate(zip(
            ("submit_cpu_us", "gpu_us", "wait_wall_us"),
            ("CPU submission", "GPU execution", "Blocking wait (wall)"))):
        x = 65 + panel * 395
        results = [summary["modes"][m][key] for m in ("baseline", "graph", "shadow")]
        top = max(r["p95"] / 1000 for r in results) * 1.25
        chart = VerticalBarChart()
        chart.x, chart.y, chart.width, chart.height = x, 85, 300, 235
        chart.data = [[r["p50"] / 1000 for r in results]]
        chart.categoryAxis.categoryNames = ["Previous", "Graph", "Shadow"]
        chart.valueAxis.valueMin, chart.valueAxis.valueMax, chart.valueAxis.valueStep = 0, top, top / 4
        chart.valueAxis.labelTextFormat = "%.3f"
        chart.valueAxis.visibleGrid = True
        chart.valueAxis.gridStrokeColor = HexColor("#e3e7ed")
        chart.groupSpacing, chart.barSpacing = 12, 0
        for i, color in enumerate(colors):
            chart.bars[(0, i)].fillColor = color
        drawing.add(chart)
        drawing.add(String(x + 150, 345, title, textAnchor="middle", fontSize=14))
        drawing.add(String(x - 35, 325, "ms", fontSize=11))
        for i, result in enumerate(results):
            middle = x + (i + .5) * 100
            y = 85 + 235 * result["p95"] / 1000 / top
            drawing.add(Line(middle - 12, y, middle + 12, y, strokeWidth=2))
            drawing.add(String(middle, 58, f"P50 {result['p50'] / 1000:.4f}",
                               textAnchor="middle", fontSize=10))
            drawing.add(String(middle, 43, f"P95 {result['p95'] / 1000:.4f}",
                               textAnchor="middle", fontSize=10))
    drawing.add(String(600, 16, "Bars: P50. Black marks: P95. CPU, GPU and wait are separate measurements; do not add them.",
                       textAnchor="middle", fontSize=11))
    renderSVG.drawToFile(drawing, str(root / "performance-comparison.svg"))

    graph = json.loads((root / "gpu-pass-graph.json").read_text())
    positions = {1: (280, 515), 2: (280, 380), 3: (720, 515), 4: (500, 240), 5: (500, 110)}
    names = {1: ("Clear", "Target color + view depth"), 2: ("Sky", "Load color + view depth"),
             3: ("Directional shadow", "1024 x 1024 Depth32"),
             4: ("Forward", "Static / skin / instances + 3 x 3 PCF"),
             5: ("Output", "Present / offscreen readback")}
    drawing = Drawing(1000, 650)
    drawing.add(Rect(0, 0, 1000, 650, fillColor=HexColor("#ffffff"), strokeColor=None))
    for p in graph["passes"]:
        x, y = positions[p["id"]]
        for dep in p["dependsOn"]:
            dx, dy = positions[dep]
            end_x, end_y = x, y + 34
            drawing.add(Line(dx, dy - 34, end_x, end_y, strokeColor=HexColor("#46556b"), strokeWidth=2))
            drawing.add(Polygon([end_x, end_y, end_x - 5, end_y + 9, end_x + 5, end_y + 9],
                                fillColor=HexColor("#46556b"), strokeColor=None))
    for p in graph["passes"]:
        x, y = positions[p["id"]]
        drawing.add(Rect(x - 180, y - 33, 360, 66, rx=8, ry=8,
                         fillColor=HexColor("#eaf0fa"), strokeColor=HexColor("#416da9")))
        name, detail = names[p["id"]]
        drawing.add(String(x, y + 7, f"{p['id']}. {name}", textAnchor="middle", fontSize=15))
        drawing.add(String(x, y - 16, detail, textAnchor="middle", fontSize=12))
    drawing.add(String(500, 615, "Accepted GPU execution graph", textAnchor="middle", fontSize=21))
    drawing.add(String(500, 587, "Actual encoded order: " + " > ".join(str(p["id"]) for p in graph["passes"]),
                       textAnchor="middle", fontSize=13))
    drawing.add(String(500, 45, "Clear / Sky / Forward fuse when adjacent and attachments are compatible.",
                       textAnchor="middle", fontSize=12))
    drawing.add(String(500, 25, "Each World owns its plan; in-flight slots keep targets, the accepted plan and GPU pins alive.",
                       textAnchor="middle", fontSize=12))
    renderSVG.drawToFile(drawing, str(root / "gpu-pass-graph.svg"))


def host_summary(root, host_prefix):
    result = {"runs": {}, "unit": "milliseconds", "steady_samples_per_run": 1000, "sha256": {}}
    for mode in ("graph", "shadow", "no-present", "logic-only"):
        prefix = host_prefix if mode in ("graph", "shadow") else "final-host"
        paths = [root / f"{prefix}-{mode}-{i}" for i in (1, 2, 3)]
        if not all(p.is_dir() for p in paths):
            raise ValueError(f"{mode}: missing final Host run")
        runs = []
        for path in paths:
            frame = json.loads((path / "frame-summary.json").read_text())
            if frame["steady_intervals"] != 1000 or frame["crowd_proof"]["characters"] != 100:
                raise ValueError(f"{path}: different workload")
            for evidence in path.glob("*"):
                if evidence.is_file() and evidence.suffix in (".csv", ".json"):
                    result["sha256"][str(evidence.relative_to(root))] = hashlib.sha256(evidence.read_bytes()).hexdigest()
            phases = {}
            for name in ("actor", "authoring", "renderer"):
                csv_path = path / f"{name}.csv"
                if not csv_path.is_file():
                    continue
                for row in csv.DictReader(csv_path.open()):
                    if row["scope"] != "steady_after_100_frames":
                        continue
                    count = int(row["count"])
                    phases[row["phase"]] = {"mean_wall_ms": int(row["wall_ns"]) / count / 1e6,
                                            "mean_cpu_ms": int(row["thread_cpu_ns"]) / count / 1e6}
            runs.append({"path": path.name, "frame": frame, "phases": phases})
        result["runs"][mode] = runs
    (root / "host-performance-summary.json").write_text(json.dumps(result, indent=2) + "\n")


def quantile(values, fraction):
    values = sorted(values)
    at = (len(values) - 1) * fraction
    lo = int(at)
    hi = min(lo + 1, len(values) - 1)
    return values[lo] + (values[hi] - values[lo]) * (at - lo)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("--figures", action="store_true")
    parser.add_argument("--host", action="store_true")
    parser.add_argument("--backend-prefix", default="verified")
    parser.add_argument("--host-prefix", default="verified-host")
    args = parser.parse_args()
    root = args.evidence.resolve()
    summary = {"unit": "microseconds", "method": "linear interpolation", "modes": {}}
    keys = ["submit_wall_us", "submit_cpu_us", "wait_wall_us", "wait_cpu_us", "gpu_us"]
    fingerprints = {}
    for mode in ("baseline", "graph", "shadow"):
        files = sorted(root.glob(args.backend_prefix + "-" + mode + "-100-*.csv"))
        if len(files) != 3:
            raise ValueError(f"{mode}: expected three complete runs")
        rows = []
        for path in files:
            data = list(csv.DictReader(path.open()))
            if len(data) != 600 or [int(r["sample"]) for r in data] != list(range(600)):
                raise ValueError(f"{path}: incomplete or reordered samples")
            converted = [{k: float(v) for k, v in row.items()} for row in data]
            if any(r["draws"] != 2 or r["instances"] != 101 or r["gpu_us"] <= 0 for r in converted):
                raise ValueError(f"{path}: different workload or missing GPU timestamp")
            rows += converted
            fingerprints[path.name] = hashlib.sha256(path.read_bytes()).hexdigest()
        summary["modes"][mode] = {"samples": len(rows), "runs": len(files)}
        for key in keys:
            values = [r[key] for r in rows]
            summary["modes"][mode][key] = {
                "mean": statistics.mean(values), "p50": statistics.median(values),
                "p95": quantile(values, .95), "p99": quantile(values, .99), "max": max(values),
            }
    summary["sha256"] = fingerprints
    (root / "performance-summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary["modes"], indent=2))
    if args.host:
        host_summary(root, args.host_prefix)
    if not args.figures:
        return
    render_figures(root, summary)


if __name__ == "__main__":
    main()
