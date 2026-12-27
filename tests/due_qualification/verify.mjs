// Compare observations across ordinary and counter builds. No timing threshold.
import { readFileSync } from 'node:fs';
import { strict as check } from 'node:assert';
import { join } from 'node:path';

const phases = ['seed', 'zero', 'head10', 'tail10', 'uniform10', 'multi257',
    'renew_1000', 'retry_1000', 'reschedule_dense', 'dense256', 'four_writers', 'restart64'];
const samples = new Map();
const invariant = new Map();
const fields = ['claims', 'examined', 'writers', 'cursor_probes', 'scan_records', 'point_probes',
    'point_hits', 'read_bytes', 'effect_decodes', 'canonical_changes', 'hint_puts', 'hint_erases'];
const headerFields = ['build', 'profile', 'size', 'rep', 'phase', 'elapsed_ns', 'claims', 'examined',
    'file_bytes', 'writers', 'hold_ns', 'max_hold_ns', 'first_staged_ns', ...fields.slice(3)];

function load(path) {
    const [header, ...lines] = readFileSync(path, 'utf8').trimEnd().split(/\r?\n/);
    const names = header.split(',');
    check.deepEqual(names, headerFields);
    return lines.map(line => {
        const values = line.split(',');
        check.equal(values.length, names.length);
        const row = Object.fromEntries(names.map((name, i) => [name, values[i]]));
        for (const field of names) {
            if (['build', 'phase', 'profile'].includes(field)) continue;
            if (row.build === 'stock' && names.indexOf(field) >= 9) {
                check.equal(row[field], '');
                continue;
            }
            check.match(row[field], /^(0|[1-9][0-9]*)$/);
            row[field] = Number(row[field]);
            check.ok(Number.isSafeInteger(row[field]) && row[field] >= 0);
        }
        check.ok(row.elapsed_ns > 0 && row.file_bytes > 0);
        return row;
    });
}

const root = process.argv[2] ?? 'build';
const sizes = process.argv.length > 3 ? process.argv.slice(3).map(Number) : [1000, 10000, 100000, 1000000];
const combined = root.endsWith('.csv') ? load(root) : undefined;
if (combined) check.equal(combined.length, sizes.length * 156);
for (const n of sizes) {
    for (const build of ['stock', 'counted']) {
        const rows = combined ? combined.filter(row => row.size === n && row.build === build)
                              : load(join(root, build, 'series-' + n, 'samples.csv'));
        check.equal(rows.length, 78);
        for (const row of rows) {
            check.equal(row.size, n);
            check.equal(row.build, build);
            check.ok(row.rep >= 1 && row.rep <= 3);
            check.ok(['IMS1', 'IMS2'].includes(row.profile));
            const indexed = row.profile === 'IMS2';
            check.ok([...phases, indexed ? 'rebuild' : 'convert'].includes(row.phase));
            const key = [n, row.profile, row.phase].join(':');
            const id = [key, row.rep, build].join(':');
            check.ok(!samples.has(id), 'duplicate: ' + id);
            samples.set(id, row);
            if (build === 'stock') continue;
            const stock = samples.get(key + ':' + row.rep + ':stock');
            check.equal(row.examined, stock.examined);
            check.equal(row.claims, stock.claims);
            check.ok(row.writers >= 1 && row.max_hold_ns > 0 && row.hold_ns >= row.max_hold_ns);
            check.equal(row.first_staged_ns > 0, row.claims > 0);
            check.ok(row.first_staged_ns <= row.elapsed_ns);
            check.ok(row.cursor_probes >= row.scan_records && row.point_probes >= row.point_hits);
            const counts = fields.map(f => row[f]);
            if (invariant.has(key)) check.deepEqual(counts, invariant.get(key), key);
            else invariant.set(key, counts);
            const targets = { zero: 0, head10: 10, tail10: 10, uniform10: 10, multi257: 257,
                dense256: 256, four_writers: 256, restart64: 64, retry_1000: 1000 };
            check.equal(row.claims, targets[row.phase] ?? 0);
            if (row.phase === 'zero' || row.phase === 'tail10') {
                check.equal(row.examined, indexed ? row.claims : n);
            }
            if (indexed && row.phase in targets) {
                check.equal(row.examined, row.claims);
                check.equal(row.scan_records, row.claims);
                check.equal(row.cursor_probes, Math.max(1, row.claims));
                const changes = row.claims * (row.phase === 'retry_1000' ? 2 : 1);
                check.equal(row.hint_puts, changes);
                check.equal(row.hint_erases, changes);
                check.equal(row.canonical_changes, changes);
            }
            if (!indexed && row.phase !== 'convert') {
                check.equal(row.hint_puts + row.hint_erases, 0);
            }
            if (row.phase === 'seed' || row.phase === 'reschedule_dense') {
                check.equal(row.canonical_changes, n);
                const pending = Math.ceil(n / 8);
                check.equal(row.hint_puts, indexed ? (row.phase === 'seed' ? pending : n) : 0);
                check.equal(row.hint_erases, indexed && row.phase !== 'seed' ? pending : 0);
            }
            if (row.phase === 'renew_1000') {
                check.equal(row.canonical_changes, 1000);
                check.equal(row.hint_puts, indexed ? 1000 : 0);
                check.equal(row.hint_erases, indexed ? 1000 : 0);
            }
            if (['convert', 'rebuild'].includes(row.phase)) {
                check.equal(row.canonical_changes, 0);
                check.equal(row.hint_puts, n);
                check.equal(row.hint_erases, indexed ? n : 0);
            }
        }
    }
}

function median(key, build, field) {
    return [1, 2, 3].map(i => samples.get([key, i, build].join(':'))[field]).sort((a, b) => a - b)[1];
}
console.log('size,profile,phase,stock_median_us,counted_hold_median_us,counted_first_median_us,file_bytes,' + fields.join(','));
for (const [key, values] of invariant) {
    console.log([...key.split(':'), median(key, 'stock', 'elapsed_ns') / 1000,
        median(key, 'counted', 'hold_ns') / 1000, median(key, 'counted', 'first_staged_ns') / 1000,
        median(key, 'stock', 'file_bytes'), ...values].join(','));
}
console.error('verified ' + samples.size + ' samples, ' + invariant.size + ' matched groups');
