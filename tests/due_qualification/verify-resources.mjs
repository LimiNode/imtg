// Verify saved aggregate evidence and compare the same full workload.
import {readFileSync} from "node:fs";
import assert from "node:assert/strict";

const paths = process.argv.slice(2);
assert.equal(paths.length, 3, "pass baseline, bounded and optimized resources.csv");
const mib = 1024 * 1024;
const rows = paths.map((path, variant) => {
    const [names, ...lines] = readFileSync(path, "utf8").trim().split(/\r?\n/);
    const header = names.split(",");
    const result = new Map();
    for (const line of lines) {
        const columns = line.split(",");
        assert.equal(columns.length, header.length);
        const row = Object.fromEntries(header.map((h, i) => [h,
            ["phase", "profile"].includes(h) ? columns[i] : Number(columns[i])]));
        for (const [k,v] of Object.entries(row)) {
            if (k !== "phase" && k !== "profile") assert(Number.isSafeInteger(v) && v >= 0);
        }
        const {phase, profile, n, length, limit, budget, count} = row;
        const key = [phase, profile, n, length, limit, budget].join(",");
        assert(!result.has(key), key);
        result.set(key, row);
        assert(row.allocated > 0 && row.allocs > 0 && row.decode_calls === row.decodes);
        if (phase === "claim") {
            assert.equal(count, n);
            assert.equal(row.payload, n * length);
            assert.equal(row.max_payload, row.max_claims * length);
            assert(row.max_returned >= row.max_payload && row.max_claims <= limit);
            assert.equal(row.writers, row.resumes + 1);
            assert.equal(row.decodes, (profile === "IMS2" ? 3 : 1) * n);
            if (variant || profile === "IMS1") {
                assert(row.max_payload <= budget, key);
                // One scan/lookup plus one old value for each mutation. Count
                // both here; only the first is charged to discovery.
                if (profile === "IMS2") assert(row.max_canonical <= 2 * budget, key);
            }
        }
    }
    assert.equal(result.size, 184);
    for (const profile of ["IMS1", "IMS2"]) {
        for (const length of [128, 4096, 65536, mib]) {
            for (const phase of ["OE1", "OE2", "renew", "retry", "terminal"]) {
                const row = result.get([phase, profile, 16, length, 0, 128 * mib].join(","));
                assert.equal(row.count, ["retry", "terminal"].includes(phase) ? 8 : 16);
                assert(row.digest_calls >= row.count);
            }
            for (const n of [64, 256, 1024]) {
                for (const limit of [8, 64, 1024]) {
                    for (const budget of [4 * mib, 128 * mib]) {
                        assert(result.has(["claim", profile, n, length, limit, budget].join(",")));
                    }
                }
            }
        }
    }
    return result;
});

for (const [k, after] of rows[2]) {
    const before = rows[1].get(k);
    if (after.phase === "claim") {
        for (const name of ["max_claims", "writers", "canonical_bytes", "max_returned", "decodes"]) {
            assert.equal(before[name], after[name], k + ": " + name);
        }
    }
}
const key = ["claim", "IMS2", 1024, mib, 1024, 128 * mib].join(",");
assert.equal(rows[0].get(key).max_claims, 1024);
assert.equal(rows[2].get(key).max_claims, 127);
assert(rows[2].get(key).allocated < rows[1].get(key).allocated);
console.log("PASS: 3 x 184 complete samples, bounded pages and preserved coverage");
