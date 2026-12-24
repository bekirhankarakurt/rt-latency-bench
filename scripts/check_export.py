"""Check that the histograms in a `rtlb --json` export agree with its statistics."""
import json
import sys
from collections import Counter


def main() -> None:
    with open(sys.argv[1], encoding="utf-8") as source:
        export = json.load(source)

    merged: Counter = Counter()
    overflow = 0
    for thread in export["threads"]:
        histogram = thread["histogram"]
        bins = {edge: count for edge, count in histogram["bins"]}
        if sum(bins.values()) + histogram["overflow"] != thread["samples"]:
            sys.exit(f"thread {thread['id']}: histogram does not hold every sample")
        merged.update(bins)
        overflow += histogram["overflow"]

    total = export["histogram"]
    if merged != Counter(dict(total["bins"])) or overflow != total["overflow"]:
        sys.exit("per-thread histograms do not add up to the merged one")
    print(f"{len(export['threads'])} thread histograms match the merged one")


if __name__ == "__main__":
    main()
