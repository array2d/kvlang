function parseCsv(text) {
  const table = [];
  let row = [];
  let field = "";
  let quoted = false;
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (quoted) {
      if (c === '"') {
        if (text[i + 1] === '"') {
          field += '"';
          i++;
        } else {
          quoted = false;
        }
      } else {
        field += c;
      }
    } else if (c === '"') {
      quoted = true;
    } else if (c === ",") {
      row.push(field);
      field = "";
    } else if (c === "\n") {
      row.push(field);
      table.push(row);
      row = [];
      field = "";
    } else if (c !== "\r") {
      field += c;
    }
  }
  if (field !== "" || row.length) {
    row.push(field);
    table.push(row);
  }
  const [header, ...rows] = table;
  if (quoted || !rows.length || rows.some(row => row.length !== header.length)) throw new Error("Invalid benchmark CSV");
  return rows.map(row => Object.fromEntries(header.map((heading, index) => [heading, row[index]])));
}

const measured = ["fused", "interpreted", "c", "rust", "python"];
const storage = ["shm", "fs", "redis", "c", "rust", "python"];

function escapeHtml(text) {
  return String(text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
}

function duration(value) {
  if (value === null) return "—";
  const unit = value < 1e3 ? 0 : value < 1e6 ? 1 : value < 1e9 ? 2 : 3;
  return `${Number((value / 1000 ** unit).toPrecision(4))} ${["ns", "µs", "ms", "s"][unit]}`;
}

function ratioText(value) {
  return value === null ? "—" : `${Number(value.toPrecision(4))}×`;
}

function ratio(times, reference) {
  return times.fused > 0 ? times[reference] / times.fused : null;
}

export function snapshot(name, text) {
  const rows = parseCsv(text);
  const first = rows[0];
  const revision = Number(first.harness_rev || 1);
  const methods = revision === 6 ? measured : storage.filter(method =>
    rows.some(row => row[`kvlang_${method}_ns`] || row[`${method}_ns`]));
  const programs = {};
  for (const row of rows) {
    if (row.valid !== "True" || ["version", "commit", "cpu", "timestamp", "samples", "harness_rev"].some(key => row[key] !== first[key]))
      throw new Error(`${name}: inconsistent measurement for ${row.case} ${row.input}`);
    const times = {};
    for (const method of methods) {
      const raw = row[`kvlang_${method}_ns`] ?? row[`${method}_ns`];
      const time = raw === "" ? null : Number(raw);
      if ((time === null && revision === 6) || (time !== null && (!Number.isSafeInteger(time) || time < 0)))
        throw new Error(`${name}: invalid time for ${row.case} ${method}`);
      times[method] = time;
    }
    (programs[row.case] ??= []).push({ input: row.input, times });
  }
  const size = point => Number(point.input.match(/\d+/)[0]);
  for (const points of Object.values(programs)) {
    if (points.length !== 3 || new Set(points.map(size)).size !== 3) throw new Error(`${name}: expected three input sizes`);
    points.sort((left, right) => size(left) - size(right));
  }
  return {
    version: first.version, date: first.timestamp.slice(0, 10), processor: first.cpu,
    commit: first.commit, samples: first.samples, revision, methods, programs,
    toolchain: `GCC ${first.c_ver} · Rust ${first.rust_ver} · Python ${first.python_ver} · ${first.native_opt}`,
    url: `https://raw.githubusercontent.com/array2d/kvlang/master/benchmark/results/${name}`,
  };
}

export function comparisons(latest, labels) {
  const rows = Object.values(latest.programs).flat();
  return measured.slice(1).map(method => {
    const values = rows.map(row => ratio(row.times, method)).filter(value => value !== null).sort((a, b) => a - b);
    const middle = Math.floor(values.length / 2);
    const median = values.length ? (values[middle] + values[Math.floor((values.length - 1) / 2)]) / 2 : null;
    return {
      method, label: labels[method], median, value: ratioText(median),
      wins: rows.filter(row => row.times.fused < row.times[method]).length, count: rows.length,
      checked: method === "interpreted" ? "checked" : "",
    };
  }).sort((left, right) => right.median - left.median);
}

function timesTable(points, methods, labels, selected, exact) {
  const order = [...methods].sort((left, right) =>
    (points[selected].times[left] ?? Infinity) - (points[selected].times[right] ?? Infinity));
  const column = index => index === selected ? ' class="chosen"' : "";
  const headers = points.map(({ input }, index) => `<th scope="col"${column(index)}>${escapeHtml(input).replace(",", ",<wbr>")}</th>`);
  const rows = order.map(method => {
    const cells = points.map(({ times }, index) => {
      const value = times[method];
      return `<td${column(index)}>${exact ? (value ?? "—") : duration(value)}</td>`;
    });
    return `<tr><th scope="row">${labels[method]}</th>${cells.join("")}</tr>`;
  });
  return `<table><caption>${exact ? labels.exact : labels.historicalOrder} · ${escapeHtml(points[selected].input)} ↑</caption>
    <thead><tr><th scope="col">${labels.method}</th>${headers.join("")}</tr></thead>
    <tbody>${rows.join("")}</tbody></table>`;
}

export function leaderboard(latest, labels, reference, selected) {
  const rows = Object.entries(latest.programs).map(([name, points]) => ({
    name, points, ...points[selected], rate: ratio(points[selected].times, reference),
  })).sort((left, right) => (right.rate ?? -1) - (left.rate ?? -1) || left.name.localeCompare(right.name));
  const maximum = Math.max(...rows.map(row => row.rate));
  const role = method => method === reference ? "reference" : method;
  const header = measured.map(method => `<span class="${role(method)}">${labels[method]}</span>`).join("");
  const lines = rows.map(({ name, rate, input, times, points }) => {
    const cells = measured.map(method => `<span class="time ${role(method)}"><span>${labels[method]}</span> ${duration(times[method])}</span>`).join("");
    const width = maximum > 0 ? 100 * rate / maximum : 0;
    return `<details class="program" data-program="${escapeHtml(name)}">
      <summary class="ranking">
        <span class="program-name">${escapeHtml(name)}</span>
        <span class="size">${escapeHtml(input)}</span>
        <span class="ratio ${rate > 1 ? "faster" : ""}"><span class="track"><span style="width:${width}%"></span></span>${ratioText(rate)}</span>
        ${cells}
      </summary>
      <div class="timings">${timesTable(points, measured, labels, selected, true)}</div>
    </details>`;
  });
  return `<div class="ranking columns"><span>${labels.program}</span><span>${labels.input}</span>
    <span>${labels[reference]} ÷ v9 ↓</span>${header}</div>${lines.join("")}`;
}

export function historyTables(versions, labels, program, selected) {
  return versions.map(version => {
    const points = version.programs[program];
    return `<section class="snapshot">
      <div><h3><code>${escapeHtml(program)}</code> · ${escapeHtml(version.version)} <span>${version.date}</span></h3>
        <p>${escapeHtml(version.processor)}</p>
        <p>${labels.revision} ${version.revision} · ${labels["revision" + version.revision]}</p>
        <a href="${version.url}">${labels.raw} ↗</a></div>
      ${timesTable(points, version.methods, labels, selected, false)}
    </section>`;
  }).join("");
}
