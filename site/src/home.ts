import "./kvspace";
import "./home.css";
import { highlightExamples } from "./highlight";

highlightExamples();

const tabs = Array.from(document.querySelectorAll<HTMLButtonElement>('#workflow [role="tab"]'));
function selectProgram(selected: HTMLButtonElement) {
  for (const tab of tabs) {
    const active = tab === selected;
    tab.setAttribute("aria-selected", String(active));
    tab.tabIndex = active ? 0 : -1;
    document.getElementById(tab.getAttribute("aria-controls")!)!.hidden = !active;
  }
  selected.focus();
}
tabs.forEach((tab, index) => {
  const navigation = new Map([
    ["ArrowLeft", (index + tabs.length - 1) % tabs.length],
    ["ArrowRight", (index + 1) % tabs.length],
    ["Home", 0], ["End", tabs.length - 1],
  ]);
  tab.addEventListener("click", () => selectProgram(tab));
  tab.addEventListener("keydown", event => {
    const next = navigation.get(event.key);
    if (next === undefined) return;
    event.preventDefault();
    selectProgram(tabs[next]);
  });
});

const isZh = document.documentElement.lang.startsWith("zh");
const copiedLabel = isZh ? "已复制" : "Copied";
document.querySelectorAll<HTMLButtonElement>("[data-copy]").forEach((btn) => {
  const label = btn.textContent;
  let restoreLabel: number;
  btn.addEventListener("click", async () => {
    const target = document.querySelector(btn.dataset.copy!)!;
    const [signature, body, ...functions] = Array.from(target.querySelectorAll("pre"), block => block.textContent!);
    const text = signature ? [signature + " " + body, ...functions].join("\n\n") : target.textContent!.trim();
    try {
      await navigator.clipboard.writeText(text);
      clearTimeout(restoreLabel);
      btn.textContent = copiedLabel;
      restoreLabel = window.setTimeout(() => (btn.textContent = label), 1200);
    } catch {
      window.getSelection()?.selectAllChildren(target);
    }
  });
});
