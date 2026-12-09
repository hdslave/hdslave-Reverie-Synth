#!/usr/bin/env python3
"""Order the SP-16 audio thread's functions so one callback's code spreads over the instruction cache.

usage: sp16-code-order.py OBJECT.o SYMBOLS.clap src/fx.h ROUNDS SCENE.lines[:WEIGHT] ...

The functions tagged REVERIE_AUDIO_CODE sit together in the clap, in the order of the REVERIE_PLACE_* numbers in
src/fx.h. The cache has 256 sets of four 32-byte lines: a set that one callback gives more than four code lines
keeps reloading them. Each SCENE.lines is the report of tools/qemu-callback-lines.c for one benchmark scene.
OBJECT.o is the plug-in's own object (its section table has each placed function's size and alignment) and
SYMBOLS.clap the same link as the clap with its symbol table (where each function landed). The search swaps and
moves functions to lower the code lines past four a set, summed over the scenes, and prints the table for
src/fx.h: the best of four random walks of ROUNDS steps. tools/sp16-code-order.sh measures the scenes and runs this.
"""
import math, random, re, subprocess, sys

LINE_BITS, SETS, WAYS = 5, 256, 4
ATTEMPTS = 4
SECTION = ".text.sorted.reverie."
END = "end"  # the marker after the group (src/reverie.cpp): it keeps the code that follows where it is
FIXTURE_ADDRESS = 0x10000  # where the ARM link puts a program that is not position independent


def readelf(*arguments):
    return subprocess.check_output(["arm-linux-gnueabi-readelf", *arguments], text=True).splitlines()


def main():
    if len(sys.argv) < 6:
        sys.exit(__doc__)
    unit, clap, header, rounds = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
    reports = [a.rsplit(":", 1) if re.search(r":[0-9.]+$", a) else [a, "1"] for a in sys.argv[5:]]
    places = {int(number): name for name, number in re.findall(r"#define REVERIE_PLACE_(\w+) (\d+)", open(header).read())}

    # The object's placed sections: index -> [place number, size, alignment], then one function of each.
    sections = {}
    for row in readelf("-SW", unit):
        found = re.match(r"\s*\[\s*(\d+)\]\s+" + re.escape(SECTION) + r"(\d+)\s+PROGBITS\s+\w+\s+\w+\s+(\w+)\s.*\s(\d+)\s*$", row)
        if found:
            sections[int(found.group(1))] = [int(found.group(2)), int(found.group(3), 16), int(found.group(4))]
    text_end = 0
    for row in readelf("-SW", clap):
        found = re.match(r"\s*\[\s*\d+\]\s+\.text\s+PROGBITS\s+(\w+)\s+\w+\s+(\w+)", row)
        if found:
            text_end = int(found.group(1), 16) + int(found.group(2), 16)
    inside = {}  # mangled function name -> (section index, offset in it)
    for row in readelf("-sW", unit):
        part = row.split()
        if len(part) == 8 and part[3] == "FUNC" and part[6].isdigit() and int(part[6]) in sections:
            inside[part[7]] = (int(part[6]), int(part[1], 16) & ~1)
    start = {}  # section index -> address in the clap
    for row in readelf("-sW", clap):
        part = row.split()
        if len(part) == 8 and part[3] == "FUNC" and part[7] in inside:
            index, offset = inside[part[7]]
            start[index] = (int(part[1], 16) & ~1) - offset
    blocks = sorted(([start[i]] + sections[i] for i in sections if i in start))  # [address, place, size, alignment]
    for name in sorted(set(places.values()) - {places[b[1]] for b in blocks}):
        print(f"# {name}: not a function of its own in the clap (inlined); it keeps a number", file=sys.stderr)
    for block, following in zip(blocks, blocks[1:]):
        end = block[0] + block[2]
        if following[0] != -(-end // following[3]) * following[3]:
            sys.exit(f"{places[following[1]]} does not follow {places[block[1]]}: the placed functions are not together")
    if 1 << LINE_BITS > blocks[-1][3]:
        sys.exit("the end marker's alignment is under a cache line")
    if places[blocks[-1][1]] != END:
        sys.exit("the group does not finish with its end marker")
    marker = blocks.pop()  # the code from here on moves only by whole multiples of the marker's alignment
    first, last = blocks[0][0], marker[0]

    scenes = []
    for path, weight in reports:
        base, fixture, code = None, None, {}
        for row in open(path):
            if row.startswith("MAP ") and row.rstrip().endswith("/Reverie.clap") and base is None:
                base = int(row[4:].split("-")[0], 16)
            elif row.startswith("MAP ") and row.rstrip().endswith("/bench") and fixture is None:
                fixture = int(row[4:].split("-")[0], 16)
            elif row.startswith("CODE "):
                _, pc, size = row.split()
                code[int(pc, 16)] = int(size)
        if base is None or fixture is None or not code:
            sys.exit(f"{path}: no plug-in or fixture mapping, or no code listed")
        # The mappings are the emulator's own addresses. The fixture links at FIXTURE_ADDRESS, which gives the
        # guest's offset; the listed code is in guest addresses.
        base -= fixture - FIXTURE_ADDRESS
        fixed, after, ran = set(), set(), [[] for _ in blocks]
        for pc, size in code.items():
            offset = pc - base
            if first <= offset < last:
                i = max(k for k, b in enumerate(blocks) if b[0] <= offset)
                ran[i].append((offset - blocks[i][0], size))
            elif last <= offset < text_end:
                after.update((pc >> LINE_BITS, (pc + size - 1) >> LINE_BITS))
            else:
                fixed.update((pc >> LINE_BITS, (pc + size - 1) >> LINE_BITS))
        count = [0] * SETS
        for line in fixed:
            count[line % SETS] += 1
        # A block's lines for each start within a cache line that its alignment allows.
        shapes = [{k: sorted({(k + o + d) >> LINE_BITS for o, s in instructions for d in (0, s - 1)})
                   for k in range(0, 1 << LINE_BITS, min(blocks[i][3], 1 << LINE_BITS))}
                  for i, instructions in enumerate(ran)]
        scenes.append((path, float(weight), base, count, shapes, sorted(after)))

    def cost(order, detail=False):
        total, rows = 0.0, []
        for path, weight, base, fixed, shapes, after in scenes:
            at, count = base + first, fixed[:]
            for i in order:
                at = -(-at // blocks[i][3]) * blocks[i][3]
                line = at >> LINE_BITS
                for r in shapes[i][at & 31]:
                    count[(line + r) % SETS] += 1
                at += blocks[i][2]
            moved = (-(-at // marker[3]) * marker[3] - (base + marker[0])) >> LINE_BITS
            for line in after:
                count[(line + moved) % SETS] += 1
            over = sum(c - WAYS for c in count if c > WAYS)
            total += weight * over
            rows.append((path, over, sum(count)))
        return (total, rows) if detail else total

    built = list(range(len(blocks)))
    before = cost(built, True)
    best, best_cost = built[:], before[0]
    for attempt in range(ATTEMPTS):  # each from the order as built, with its own random walk
        random.seed(attempt + 1)
        current, current_cost, heat = built[:], before[0], 3.0
        for _ in range(rounds):
            trial = current[:]
            if random.random() < 0.5:
                i, j = random.sample(range(len(trial)), 2)
                trial[i], trial[j] = trial[j], trial[i]
            else:
                moved = trial.pop(random.randrange(len(trial)))
                trial.insert(random.randrange(len(trial) + 1), moved)
            trial_cost = cost(trial)
            if trial_cost <= current_cost or random.random() < math.exp((current_cost - trial_cost) / heat):
                current, current_cost = trial, trial_cost
            if current_cost < best_cost:
                best, best_cost = current[:], current_cost
            heat = max(0.05, heat * 0.9995)
    after = cost(best, True)
    print("code lines past four a set (and code lines in all), as built -> proposed")
    for (path, was, lines), (_, now, _) in zip(before[1], after[1]):
        print(f"  {path.split('/')[-1]:24s} {was:4d} -> {now:4d}   ({lines})")
    print(f"weighted total {before[0]:.0f} -> {after[0]:.0f}")
    placed = [places[blocks[i][1]] for i in best]
    placed += sorted(set(places.values()) - set(placed) - {END})  # inlined ones keep a number
    for number, name in enumerate(placed, 10):
        print(f"#define REVERIE_PLACE_{name} {number:02d}")
    print(f"#define REVERIE_PLACE_{END} 99")


if __name__ == "__main__":
    main()
