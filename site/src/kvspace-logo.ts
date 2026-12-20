import mark from "../public/img/kvlang-mark.svg?raw";
import { walk, dance, projectPose } from "./kvspace-motion.js";

const image = document.querySelector<HTMLImageElement>(".wordmark img")!;
const wordmark = image.parentElement!;
const logo = new DOMParser().parseFromString(mark, "image/svg+xml").documentElement;
const [body, shadow] = logo.querySelectorAll("path");
const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)");
const durations = new Map([[walk, 800], [dance, 1600]]);
let motion = walk;
let frame: number;
let previous: number;
let phase = 0;

function animate(now: number) {
  const requested = wordmark.matches(":hover, :focus-visible") ? dance : walk;
  const duration = requested === motion ? durations.get(motion)! : 280;
  phase += Math.max(0, now - previous) / duration;
  previous = now;
  if (phase >= 1) {
    motion = requested;
    phase %= 1;
  }
  const [person, projection] = projectPose(motion(phase));
  body.setAttribute("d", person);
  shadow.setAttribute("d", projection);
  frame = requestAnimationFrame(animate);
}

function update() {
  cancelAnimationFrame(frame);
  if (reducedMotion.matches) {
    logo.replaceWith(image);
    return;
  }
  image.replaceWith(logo);
  previous = performance.now();
  frame = requestAnimationFrame(animate);
}

logo.setAttribute("aria-hidden", "true");
reducedMotion.addEventListener("change", update);
update();
