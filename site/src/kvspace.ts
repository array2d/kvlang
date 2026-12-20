import mark from "../public/img/kvlang-mark.svg?raw";
import { animateLogo } from "./kvspace-motion.js";
import { initializeTheme } from "./kvspace-theme.js";
import "./kvspace.css";

animateLogo(document.querySelector<HTMLImageElement>(".brand img")!, mark);
initializeTheme("theme");
