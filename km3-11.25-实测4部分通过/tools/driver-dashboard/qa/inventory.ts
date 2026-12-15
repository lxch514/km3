import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFile } from "node:fs/promises";

const sourceSha256 =
  "7b7a9743926323d33172cb6bf771bd0d0a5af16f9a562728031c1b9c16766b11";

// Parse source CSV records, not application seed. Quoted commas/newlines and
// escaped quotes are data; splitting on commas would silently change cells.
const parseCsv = (text: string): string[][] => {
  const rows: string[][] = [];
  let row: string[] = [];
  let cell = "";
  let quoted = false;

  for (let index = 0; index < text.length; index += 1) {
    const character = text[index];

    if (character === '"') {
      if (quoted && text[index + 1] === '"') {
        cell += '"';
        index += 1;
      } else {
        quoted = !quoted;
      }
    } else if (character === "," && !quoted) {
      row.push(cell);
      cell = "";
    } else if ((character === "\n" || character === "\r") && !quoted) {
      if (character === "\r" && text[index + 1] === "\n") {
        index += 1;
      }

      row.push(cell);
      rows.push(row);
      row = [];
      cell = "";
    } else {
      cell += character;
    }
  }

  assert.equal(quoted, false, "CSV引号必须完整闭合");

  if (cell !== "" || row.length > 0) {
    rows.push([...row, cell]);
  }

  return rows;
};

export interface SourceRow {
  line: number;
  name: string;
  model: string;
  quantityLabel: string;
  connection: string;
  note: string;
}

const sourceRows = (
  rows: string[][],
  first: number,
  last: number
): SourceRow[] =>
  Array.from({ length: last - first + 1 }, (_, index) => {
    const line = first + index;
    const row = rows[line - 1];
    assert.ok(row && row.length === 26, `CSV第${line}行必须保留26格`);
    const [name, model, quantityLabel, connection, note] = row;
    assert.ok(
      name !== undefined &&
        model !== undefined &&
        quantityLabel !== undefined &&
        connection !== undefined &&
        note !== undefined
    );

    return { line, name, model, quantityLabel, connection, note };
  });

export const verifyInventorySource = async (csv: string) => {
  const bytes = await readFile(csv);
  assert.equal(bytes.length, 10_008, "独立CSV原字节长度变化，需人工复核");
  assert.equal(
    createHash("sha256").update(bytes).digest("hex"),
    sourceSha256,
    "独立CSV源hash变化，不能从应用seed自动重写oracle"
  );
  const rows = parseCsv(bytes.toString("utf-8").replace(/^\uFEFF/u, ""));
  assert.equal(rows.length, 208);
  assert.ok(rows.every((row) => row.length === 26));
  assert.ok(rows.every((row) => row.slice(5).every((cell) => cell === "")));
  const direct = sourceRows(rows, 13, 28);
  const indirect = sourceRows(rows, 32, 61);
  const modules = sourceRows(rows, 5, 9);
  const excluded = sourceRows(rows, 65, 83);
  assert.deepEqual(
    [direct.length, indirect.length, modules.length, excluded.length],
    [16, 30, 5, 19]
  );

  return {
    direct,
    indirect,
    items: [...direct, ...indirect],
    modules,
    excluded,
    sourceSha256,
  };
};
