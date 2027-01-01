import mark from "../public/img/kvlang-mark.svg?raw";
import { animateLogo } from "./kvspace-motion.js";
import { initializeTheme } from "./kvspace-theme.js";
import "./kvspace.css";

animateLogo(document.querySelector<HTMLImageElement>(".brand img")!, mark);
initializeTheme("theme");

const projects = document.querySelector<HTMLDetailsElement>(".top .projects")!;
document.addEventListener("click", event => {
  if (!projects.contains(event.target as Node)) projects.open = false;
});
projects.addEventListener("focusout", event => {
  if (event.relatedTarget && !projects.contains(event.relatedTarget as Node)) projects.open = false;
});
projects.addEventListener("keydown", event => {
  if (event.key === "Escape" && projects.open) {
    projects.open = false;
    projects.querySelector("summary")!.focus();
  }
});
