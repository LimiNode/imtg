// Run from the checkout root. Use a new result directory for each variant.
import {appendFileSync, mkdirSync, writeFileSync} from "node:fs";
import {spawnSync} from "node:child_process";
import {join, resolve} from "node:path";

const [binary, directory, mode] = process.argv.slice(2);
if (!binary || !directory || !["smoke", "full"].includes(mode)) {
    throw Error("usage: node resources.mjs executable new-output-directory smoke|full");
}
mkdirSync(directory);
const csv = join(directory, "resources.csv");
const header = "profile,n,length,limit,budget,phase,count,elapsed_ns,writers,hold_ns,longest_ns,probes," +
    "scanned,points,hits,physical_bytes,decodes,puts,erases,canonical_bytes,max_canonical,resumes," +
    "max_claims,payload,max_payload,max_returned,allocs,allocated,max_allocated,seed_peak,peak," +
    "decode_calls,decode_ns,decode_bytes,digest_calls,digest_ns,digest_bytes,key_calls,key_ns,key_bytes," +
    "project_calls,project_ns,project_bytes";
writeFileSync(csv, header + "\n", {flag: "wx"});

function run(...args) {
    const path = resolve(directory, args.join("-") + ".mdbx");
    const result = spawnSync(binary, [path, ...args], {encoding: "utf8", timeout: 300000});
    if (result.status !== 0 || !result.stdout.trim()) {
        throw Error(args.join(",") + ": " + (result.error ?? result.stderr));
    }
    for (const row of result.stdout.trim().split(/\r?\n/)) {
        const line = [...args, row].join(",");
        if (line.split(",").length !== header.split(",").length) throw Error(line);
        appendFileSync(csv, line + "\n");
    }
    console.log("OK", ...args);
}

const mib = 1024 * 1024;
for (const length of mode === "full" ? [128, 4096, 65536, mib] : [65536]) {
    for (const profile of ["IMS1", "IMS2"]) run(profile, 16, length, 0, 128 * mib);
    for (const n of mode === "full" ? [64, 256, 1024] : [64]) {
        for (const limit of mode === "full" ? [8, 64, 1024] : [1024]) {
            for (const budget of mode === "full" ? [128 * mib, 4 * mib] : [4 * mib]) {
                for (const profile of ["IMS1", "IMS2"]) run(profile, n, length, limit, budget);
            }
        }
    }
}
