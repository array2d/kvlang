import "./home";
import "./kvtree.css";

const keys = document.querySelector<HTMLElement>("#keys")!;
const branches = new Map(Array.from(keys.querySelectorAll("a"), link => [decodeURIComponent(link.hash.slice(1)), link]));
const inspector = document.querySelector<HTMLElement>("#inspector")!;
const panels = new Map<string, HTMLElement>();
for (const panel of inspector.querySelectorAll<HTMLElement>("[data-path]")) {
  panels.set(panel.dataset.path!, panel);
  panels.set(panel.querySelector("code[id]")!.textContent!, panel);
}
const language = document.querySelector<HTMLAnchorElement>("#language")!;
const locations = document.querySelectorAll<HTMLAnchorElement>(".locations a");
const steps = document.querySelectorAll<HTMLAnchorElement>(".binding-steps a");
const explorer = document.querySelector<HTMLElement>(".explorer")!;

function reveal(): void {
  const path = decodeURIComponent(location.hash.slice(1)) || "/lib/score/";
  const panel = panels.get(path);
  language.hash = location.hash;
  inspector.querySelector<HTMLElement>("article:not([hidden])")!.hidden = true;
  for (const item of document.querySelectorAll("main [aria-current]")) item.removeAttribute("aria-current");
  if (!panel) {
    document.getElementById("missing")!.hidden = false;
    return;
  }
  panel.hidden = false;
  const visiblePath = panel.dataset.path!;
  const link = branches.get(visiblePath)!;
  for (let folder = link.closest("details"); folder; folder = folder.parentElement!.closest("details")) {
    folder.open = true;
  }
  link.setAttribute("aria-current", "location");
  for (const item of locations) {
    const target = item.hash.slice(1);
    const matches = visiblePath.startsWith(target) || visiblePath === target.slice(0, -1) ||
      (target === "/vthread/1/2/" && visiblePath.startsWith("/vthread/"));
    if (matches) item.setAttribute("aria-current", "location");
  }
  for (const step of steps) {
    if (step.hash.slice(1) === visiblePath) step.setAttribute("aria-current", "step");
  }
  if (link.offsetTop < keys.scrollTop || link.offsetTop + link.offsetHeight > keys.scrollTop + keys.clientHeight) {
    keys.scrollTop = link.offsetTop - keys.clientHeight / 3;
  }
}

function visit(path: string): void {
  if (path !== location.hash) history.pushState(null, "", path);
  reveal();
  if (explorer.getBoundingClientRect().top < 0 || inspector.getBoundingClientRect().top > innerHeight - 160) {
    explorer.scrollIntoView({ block: "start" });
  }
}

document.querySelector("main")!.addEventListener("click", event => {
  const link = (event.target as Element).closest<HTMLAnchorElement>('a[href^="#/"]');
  if (!link || event.metaKey || event.ctrlKey || event.shiftKey || event.altKey) return;
  event.preventDefault();
  visit(link.hash);
  if (link.closest(".binding, #inspector") && event.detail === 0) {
    const heading = inspector.querySelector<HTMLElement>("article:not([hidden]) h2")!;
    heading.tabIndex = -1;
    heading.focus({ preventScroll: true });
  }
});
document.querySelector("#expand")!.addEventListener("click", () => {
  for (const branch of keys.querySelectorAll("details")) branch.open = true;
});
document.querySelector("#collapse")!.addEventListener("click", () => {
  for (const branch of keys.querySelectorAll("details")) branch.open = false;
  visit("#/");
});
window.addEventListener("hashchange", reveal);
reveal();
