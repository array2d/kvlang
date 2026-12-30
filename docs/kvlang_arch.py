import argparse
from pathlib import Path
from xml.etree import ElementTree as xml

WIDTH, HEIGHT = 1240, 632
INK, MUTED, LINE = "#211f20", "#595653", "#d9d5cf"
TEAL, CLAY, BLUE = "#096d65", "#a14023", "#345392"


def architecture(language):
    def label(english, chinese):
        return chinese if language == "zh" else english

    svg = xml.Element("svg", xmlns="http://www.w3.org/2000/svg", width=str(WIDTH), height=str(HEIGHT),
                      viewBox=f"0 0 {WIDTH} {HEIGHT}")
    diagram = xml.Element("diagram", name=language)
    model = xml.SubElement(diagram, "mxGraphModel", pageWidth=str(WIDTH), pageHeight=str(HEIGHT))
    root = xml.SubElement(model, "root")
    xml.SubElement(root, "mxCell", id="0")
    xml.SubElement(root, "mxCell", id="1", parent="0")

    def cell(x, y, width, height, style, value=""):
        item = xml.SubElement(root, "mxCell", id=str(len(root)), parent="1", vertex="1", style=style, value=value)
        xml.SubElement(item, "mxGeometry", x=str(x), y=str(y), width=str(width), height=str(height),
                       attrib={"as": "geometry"})

    def box(x, y, width, height, fill, border="none", radius=12):
        xml.SubElement(svg, "rect", x=str(x), y=str(y), width=str(width), height=str(height),
                       rx=str(radius), fill=fill, stroke=border, attrib={"stroke-width": "1.5"})
        cell(x, y, width, height, f"rounded=1;absoluteArcSize=1;arcSize={2*radius};fillColor={fill};strokeColor={border};")

    def text(x, y, value, size=20, color=INK, bold=False, mono=False):
        font = "Menlo,monospace" if mono else "Arial,PingFang SC,sans-serif"
        xml.SubElement(svg, "text", x=str(x), y=str(y), fill=color, attrib={
            "font-family": font, "font-size": str(size), "font-weight": "bold" if bold else "normal"
        }).text = value
        width = sum(size if ord(character) > 255 else size * 0.63 for character in value)
        cell(x, y - size, min(WIDTH - x, round(width)), size * 1.3,
             f"text;align=left;spacing=0;fontFamily={font.split(',')[0]};fontSize={size};fontColor={color};fontStyle={int(bold)};", value)

    def arrow(x, y, end, color):
        xml.SubElement(svg, "path", d=f"M{x} {y}H{end}m-10 -9 10 9-10 9", stroke=color, fill="none",
                       attrib={"stroke-width": "3", "stroke-linejoin": "round", "stroke-linecap": "round"})
        item = xml.SubElement(root, "mxCell", id=str(len(root)), parent="1", edge="1",
                              style=f"strokeColor={color};strokeWidth=3;endArrow=open;")
        geometry = xml.SubElement(item, "mxGeometry", relative="1", attrib={"as": "geometry"})
        for position, name in ((x, "sourcePoint"), (end, "targetPoint")):
            xml.SubElement(geometry, "mxPoint", x=str(position), y=str(y), attrib={"as": name})

    box(0, 0, WIDTH, HEIGHT, "#fffefa", radius=0)
    text(40, 49, "kvlang", 28, INK, True, True)
    text(167, 48, label("Execution model", "执行架构"), 21, MUTED)
    text(444, 48, ".kv → kvlanglayout → /lib/", 19, TEAL, mono=True)
    text(799, 48, ".c .cu .rs → rwkernellayout → /lib/", 19, CLAY, mono=True)
    box(40, 72, 1160, 1.5, LINE, radius=0)
    for x, title, subtitle, color in (
        (40, "rwfunc", label("KVSpace address space", "KVSpace 统一寻址"), TEAL),
        (446, "rwkernel", label("Compiled code", "编译产物"), CLAY),
        (866, "ISA", label("Target machine instructions", "目标架构的机器指令"), BLUE),
    ):
        text(x, 142, title, 48, color, True, True)
        text(x, 181, subtitle, 24, INK, True)
    arrow(246, 126, 413, TEAL)
    text(275, 112, "v9 · CPU", 20, TEAL, True, True)
    arrow(705, 126, 832, CLAY)
    text(744, 112, ".isa", 20, CLAY, True, True)
    box(40, 207, 338, 300, "#edf7f4", "#b2d8d0", 18)
    text(62, 251, "/lib/score", 24, TEAL, True, True)
    for y, key, meaning in ((298, ".param", label("types", "参数类型")), (338, ".text", label("instructions", "指令槽"))):
        box(72, y - 24, 2, 18, "#78b9ad", radius=0)
        box(72, y - 6, 16, 2, "#78b9ad", radius=0)
        text(99, y, key, 21, INK, mono=True)
        text(201, y, meaning, 20, MUTED)
    box(60, 371, 298, 115, TEAL)
    text(80, 407, "runtimec3", 20, "#ffffff", True, True)
    text(80, 440, "interpretrwfunc", 23, "#ffffff", True, True)
    text(80, 470, label("Interpret each instruction", "逐条解释执行"), 19, "#e0f7ef")
    box(446, 207, 337, 300, "#fff2ea", "#eac1ae", 18)
    text(468, 251, "/lib/_score", 24, CLAY, True, True)
    text(468, 298, ".isa", 20, CLAY, True, True)
    text(550, 298, "cpu/arm/aarch64", 19, mono=True)
    text(468, 338, "cpu/aarch64", 19, CLAY, True, True)
    text(611, 338, label("machine code", "机器码"), 19)
    box(466, 371, 297, 115, CLAY)
    arrow(358, 428, 460, TEAL)
    text(486, 407, "runtimec3", 20, "#ffffff", True, True)
    text(486, 440, "launchrwkernel", 23, "#ffffff", True, True)
    text(486, 470, label("Dispatch by architecture", "向匹配的架构发射"), 19, "#ffede6")
    box(763, 405, 58, 3, CLAY, radius=0)
    box(819, 277, 3, 161, CLAY, radius=0)
    for y, device, targets, note in (
        (207, "CPU", "aarch64   x86_64", label("Host executable pages", "本机进程可执行页")),
        (366, "GPU", "sm_75  ·  _sum", "nvcc → cudaLaunchKernel"),
    ):
        arrow(820, y + 71, 854, CLAY)
        box(866, y, 334, 141, "#f0f4fc", "#c1d0e9", 18)
        text(889, y + 39, device, 24, BLUE, True, True)
        text(889, y + 80, targets, 24, INK, True, True)
        text(889, y + 116, note, 20, MUTED)
    box(40, 539, 1160, 66, "#252828", radius=13)
    text(63, 579, label("Example", "执行示例"), 20, "#f8f5ee", True)
    for x, value, color in ((216, "score(3, 4, 5)", "#9ee4d8"), (493, "_score · aarch64", "#ffc3a7"),
                            (796, "madd  →  mul", "#bcd4ff"), (1111, "289", "#ffffff")):
        text(x, 580, value, 23, color, True, True)
    for x in (430, 741, 1028):
        arrow(x, 572, x + 32, "#d2d5d4")
    return svg, diagram


def main():
    arguments = argparse.ArgumentParser()
    arguments.add_argument("--lang", choices=["en", "zh"], default="en")
    arguments.add_argument("--output", type=Path, required=True)
    options = arguments.parse_args()
    if options.output.suffix == ".drawio":
        document = xml.Element("mxfile", host="drawio")
        for language in ("en", "zh"):
            document.append(architecture(language)[1])
    else:
        document = architecture(options.lang)[0]
    xml.indent(document)
    xml.ElementTree(document).write(options.output, encoding="utf-8", xml_declaration=True)


if __name__ == "__main__":
    main()
