import "./kvspace";
import "./home.css";
import { highlightExamples } from "./highlight";

highlightExamples();

const isZh = document.documentElement.lang.startsWith("zh");
const copiedLabel = isZh ? "已复制" : "Copied";
document.querySelectorAll<HTMLButtonElement>("[data-copy]").forEach((btn) => {
  btn.addEventListener("click", async () => {
    const target = document.querySelector(btn.dataset.copy!)!;
    const text = target.textContent!.trim();
    const label = btn.textContent;
    try {
      await navigator.clipboard.writeText(text);
      btn.textContent = copiedLabel;
      setTimeout(() => (btn.textContent = label), 1200);
    } catch {
      window.getSelection()?.selectAllChildren(target);
    }
  });
});
