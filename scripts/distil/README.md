# Adult filter student

1. Arch VM: `sh scripts/distil/collect.sh /path/to/screenplus` (re-run to resume; `rm -r data/crawl` crawls again).
2. Copy `scripts/distil/data/` to the PC: `scp -P 2222 -r coolninja@127.0.0.1:<repo>/scripts/distil/data scripts/distil/`
3. PC: `pip install torch torchvision --index-url https://download.pytorch.org/whl/cu128` then `pip install timm transformers onnx onnxruntime-gpu onnxconverter-common pillow numpy`
4. `python scripts/distil/label.py` (all teachers; resumable). Optional: hand-label rows of `data/disagree.csv` into `data/hand.csv` as `key,0|1`.
5. `python scripts/distil/train.py` (`--resume` after a stop; `--model convnext_nano` etc. to compare).
6. `python scripts/distil/export.py` → `out/adult-student.onnx`, its size, SHA-256 and threshold for app.h.

`data/` holds adult pictures: it stays out of git (`.gitignore`).
