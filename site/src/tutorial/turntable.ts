export function turntable(source: string, side: number, title: string) {
  const panel = document.createElement("div");
  const view = document.createElement("div");
  const controls = document.createElement("label");
  const slider = document.createElement("input");
  const angle = document.createElement("output");
  const count = side * side;
  view.className = "turntable";
  view.setAttribute("role", "img");
  view.setAttribute("aria-label", title);
  view.style.backgroundImage = `url("${source}")`;
  view.style.backgroundSize = side * 100 + "%";
  slider.type = "range";
  slider.max = String(count - 1);
  slider.setAttribute("aria-label", title);
  controls.append(slider, angle);
  panel.append(view, controls);

  function show(index: number) {
    const step = 100 / (side - 1);
    view.style.backgroundPosition = `${index % side * step}% ${Math.floor(index / side) * step}%`;
    slider.valueAsNumber = index;
    angle.value = Math.round(index / count * 360) + "°";
    slider.setAttribute("aria-valuetext", angle.value);
  }
  slider.oninput = () => show(slider.valueAsNumber);
  let origin = 0;
  view.onpointerdown = event => {
    if (!event.isPrimary || event.button !== 0) return;
    origin = slider.valueAsNumber - event.clientX / view.clientWidth * count;
    view.setPointerCapture(event.pointerId);
  };
  view.onpointermove = event => {
    if (!view.hasPointerCapture(event.pointerId)) return;
    const index = Math.round(origin + event.clientX / view.clientWidth * count);
    show((index % count + count) % count);
  };
  show(0);
  return panel;
}
