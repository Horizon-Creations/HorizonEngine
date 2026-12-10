import sys
from PIL import Image, ImageDraw
# py sheet.py OUT.jpg label1=file1 label2=file2 ...   2 columns, each 640x360
items = [a.split("=", 1) for a in sys.argv[2:]]
cols = 2; w, h = 640, 360
rows = (len(items) + cols - 1) // cols
sheet = Image.new("RGB", (cols * w, rows * (h + 24)), (20, 20, 20))
d = ImageDraw.Draw(sheet)
for i, (label, f) in enumerate(items):
    x, y = (i % cols) * w, (i // cols) * (h + 24)
    d.text((x + 6, y + 6), label, fill=(255, 255, 255))
    sheet.paste(Image.open(f).convert("RGB").resize((w, h), Image.LANCZOS), (x, y + 24))
sheet.save(sys.argv[1], quality=88)
