import "../kvspace";
import "../home.css";
import "./styles.css";
import { historyTables, leaderboard } from "./core.js";

const { versions, labels } = JSON.parse(document.getElementById("measurements")!.textContent!);
const controls = document.querySelector<HTMLFormElement>("#comparison")!;
const results = document.querySelector<HTMLElement>("#ranking")!;
const archive = document.querySelector<HTMLElement>("#archive")!;
const program = document.querySelector<HTMLSelectElement>("#program")!;
const language = document.querySelector<HTMLAnchorElement>("#language")!;
const query = new URLSearchParams(location.search);

function compare(): void {
  const selection = new FormData(controls);
  const reference = String(selection.get("reference"));
  const size = String(selection.get("size"));
  const expanded = new Set(Array.from(results.querySelectorAll<HTMLDetailsElement>("details[open]"), row => row.dataset.program));
  results.innerHTML = leaderboard(versions[0], labels, reference, Number(size));
  for (const row of results.querySelectorAll<HTMLDetailsElement>("details")) row.open = expanded.has(row.dataset.program);
  document.querySelector("#direction")!.textContent = `${labels[reference]} ÷ v9 · ${labels.higher}`;
  archive.innerHTML = historyTables(versions, labels, program.value, Number(size));
  const parameters = new URLSearchParams({ reference, size, program: program.value });
  history.replaceState(null, "", "?" + parameters + location.hash);
  language.search = parameters.toString();
}

controls.onchange = compare;
program.onchange = compare;
for (const option of controls.querySelectorAll("input")) {
  if (query.get(option.name) === option.value) option.checked = true;
}
const selectedProgram = query.get("program");
if (Array.from(program.options).some(option => option.value === selectedProgram)) program.value = selectedProgram!;
if (query.has("size") || query.has("reference") || selectedProgram) compare();
