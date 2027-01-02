export async function depthProbe(panel: HTMLElement, image: HTMLImageElement, source: string) {
  const [response] = await Promise.all([fetch(source), image.decode()]);
  const depth = new Float32Array(await response.arrayBuffer());
  const width = image.naturalWidth;
  const height = image.naturalHeight;
  if (depth.length !== width * height) throw new Error("Depth and color dimensions differ");
  const canvas = document.createElement("canvas");
  canvas.width = width;
  canvas.height = height;
  canvas.tabIndex = 0;
  canvas.setAttribute("aria-label", image.alt);
  const context = canvas.getContext("2d")!;
  const map = context.createImageData(width, height);
  depth.forEach((value, index) => {
    map.data.fill((1 - value) * 255, index * 4, index * 4 + 3);
    map.data[index * 4 + 3] = 255;
  });
  const controls = document.createElement("label");
  const toggle = document.createElement("input");
  toggle.type = "checkbox";
  const sample = document.createElement("output");
  controls.append(toggle, panel.dataset.depth!, sample);
  let column = Math.floor(width / 2);
  let row = Math.floor(height / 2);
  function draw(x: number, y: number) {
    column = Math.min(Math.max(Math.floor(x), 0), width - 1);
    row = Math.min(Math.max(Math.floor(y), 0), height - 1);
    sample.value = `depth[${row},${column}] = ${depth[row * width + column]}`;
    if (toggle.checked) context.putImageData(map, 0, 0);
    else {
      context.clearRect(0, 0, width, height);
      context.drawImage(image, 0, 0);
    }
    context.beginPath();
    context.arc(column + 0.5, row + 0.5, 4, 0, 2 * Math.PI);
    context.lineWidth = 3;
    context.strokeStyle = "black";
    context.stroke();
    context.lineWidth = 1.5;
    context.strokeStyle = "white";
    context.stroke();
  }
  toggle.onchange = () => draw(column, row);
  canvas.onpointerdown = canvas.onpointermove = event => {
    const bounds = canvas.getBoundingClientRect();
    draw((event.clientX - bounds.left) * width / bounds.width, (event.clientY - bounds.top) * height / bounds.height);
  };
  const arrows: Record<string, number[]> = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] };
  canvas.onkeydown = event => {
    const offset = arrows[event.key];
    if (!offset) return;
    event.preventDefault();
    draw(column + offset[0], row + offset[1]);
  };
  draw(column, row);
  panel.append(canvas, controls);
}
