"""Vẽ box từ log chạy trên ESP32-P4 lên ảnh test.

Đọc các dòng "BOX,ảnh,stt,class_id,class,score,x1,y1,x2,y2" mà main.cpp in ra (tọa độ trên ảnh RGB888 width x height),
đổi sang tọa độ ảnh gốc rồi vẽ: đỏ = defect, xanh = good (giống Data/images/test_<k>_expected.jpg).

    idf.py monitor | tee log.txt          # hoặc copy log từ terminal vào log.txt
    python tools/draw_boxes.py log.txt    # ảnh ra ở boxes_out/test_<k>_chip.jpg
"""
import argparse
import glob
import os
import re
import sys
from collections import defaultdict

from PIL import Image, ImageDraw

IMAGES_DIR = os.path.join(os.path.dirname(__file__), '..', 'main', 'Data', 'images')
COLORS = {0: (0, 200, 0), 1: (230, 0, 0)}  # 0 = good, 1 = defect
BOX_RE = re.compile(r'BOX,(\d+),(\d+),(\d+),(\w+),([\d.]+),([-\d.]+),([-\d.]+),([-\d.]+),([-\d.]+)')


def parse_log(path):
    boxes = defaultdict(list)
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = BOX_RE.search(line)
            if m:
                k, _, cls, name, score, x1, y1, x2, y2 = m.groups()
                boxes[int(k)].append((int(cls), name, float(score), float(x1), float(y1), float(x2), float(y2)))
    return boxes


def draw_image(k, dets, images_dir, out_dir):
    rgb_png = glob.glob(os.path.join(images_dir, f'test_{k}_rgb888_*x*.png'))
    if not rgb_png:
        print(f'Ảnh {k}: không tìm thấy test_{k}_rgb888_*.png')
        return
    w, h = map(int, re.search(r'_(\d+)x(\d+)\.png$', rgb_png[0]).groups())
    original = os.path.join(images_dir, f'test_{k}_original.jpg')
    img = Image.open(original if os.path.exists(original) else rgb_png[0]).convert('RGB')
    sx, sy = img.width / w, img.height / h  # tọa độ trong log tính trên ảnh RGB888

    draw = ImageDraw.Draw(img)
    thick = max(2, round(img.width / 300))
    for cls, name, score, x1, y1, x2, y2 in dets:
        color = COLORS.get(cls, (255, 255, 0))
        box = (x1 * sx, y1 * sy, x2 * sx, y2 * sy)
        draw.rectangle(box, outline=color, width=thick)
        label = f'{name} {score:.2f}'
        tx, ty = box[0], max(0, box[1] - 12)
        draw.rectangle(draw.textbbox((tx, ty), label), fill=color)
        draw.text((tx, ty), label, fill=(255, 255, 255))

    os.makedirs(out_dir, exist_ok=True)
    out = os.path.join(out_dir, f'test_{k}_chip.jpg')
    img.save(out, quality=95)
    n_def = sum(d[0] == 1 for d in dets)
    print(f'Ảnh {k}: {len(dets)} box (good {len(dets) - n_def}, defect {n_def}) -> {out}')


def main():
    sys.stdout.reconfigure(encoding='utf-8')  # console Windows mặc định cp1252, không in được tiếng Việt
    ap =argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('log', help='file log từ idf.py monitor')
    ap.add_argument('--images', default=IMAGES_DIR, help='thư mục ảnh test (mặc định main/Data/images)')
    ap.add_argument('--out', default='boxes_out', help='thư mục ghi ảnh kết quả')
    args = ap.parse_args()

    boxes = parse_log(args.log)
    if not boxes:
        print('Không tìm thấy dòng BOX nào trong log')
        return
    for k in sorted(boxes):
        draw_image(k, boxes[k], args.images, args.out)


if __name__ == '__main__':
    main()
